#include "gst_reader.hpp"

#include <atomic>
#include <chrono>
#include <mutex>

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <opencv2/imgproc.hpp>

#include "log.hpp"

namespace ccplc {

namespace {

std::once_flag g_initOnce;
bool g_available = false;
std::string g_why;

void rankFirst(const char* name) {
    if (GstPluginFeature* f = gst_registry_find_feature(gst_registry_get(), name, GST_TYPE_ELEMENT_FACTORY)) {
        gst_plugin_feature_set_rank(f, GST_RANK_PRIMARY + 100);
        gst_object_unref(f);
    }
}

// Runs a tiny pipeline through the GPU post-processor: proves the VA driver and the render node work.
bool selfTest(std::string& why) {
    GError* err = nullptr;
    GstElement* p = gst_parse_launch(
        "videotestsrc num-buffers=3 ! video/x-raw,width=320,height=240 ! vapostproc ! video/x-raw,format=BGRx,width=160,height=120 ! fakesink",
        &err);
    if (!p) {
        why = err ? err->message : "cannot build the test pipeline";
        if (err) g_error_free(err);
        return false;
    }
    gst_element_set_state(p, GST_STATE_PLAYING);
    GstBus* bus = gst_element_get_bus(p);
    GstMessage* m = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    bool ok = m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS;
    if (!ok) {
        if (m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
            GError* e = nullptr;
            gst_message_parse_error(m, &e, nullptr);
            why = e ? e->message : "GPU test pipeline failed";
            if (e) g_error_free(e);
        } else {
            why = "GPU test pipeline timed out";
        }
    }
    if (m) gst_message_unref(m);
    gst_object_unref(bus);
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(p);
    return ok;
}

std::string codecName(const std::string& factory) {
    if (factory.find("265") != std::string::npos || factory.find("hevc") != std::string::npos) return "HEVC";
    if (factory.find("264") != std::string::npos) return "H264";
    if (factory.find("jpeg") != std::string::npos) return "MJPEG";
    if (factory.find("vp9") != std::string::npos) return "VP9";
    if (factory.find("av1") != std::string::npos) return "AV1";
    return factory;
}

}  // namespace

struct GstReader::Impl {
    Options o;
    GstElement* pipeline = nullptr;
    GstElement* src = nullptr;
    GstElement* decode = nullptr;
    GstElement* post = nullptr;
    GstElement* filter = nullptr;
    GstElement* sink = nullptr;
    GstSample* sample = nullptr;  // grabbed frame
    bool firstPending = false;    // open() pulled the first frame: the first grab() returns it
    std::atomic<bool> linked{false}, eos{false};
    mutable std::mutex mu;  // fields below are written from GStreamer streaming threads
    int width = 0, height = 0;
    double fps = 0;
    std::string codec, error;
    bool gpu = false;

    ~Impl() { close(); }

    void close() {
        if (sample) {
            gst_sample_unref(sample);
            sample = nullptr;
        }
        if (pipeline) {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
        src = decode = post = filter = sink = nullptr;
        firstPending = false;
        linked = false;
        eos = false;
    }

    // rtspsrc: only the video track is set up (no audio bandwidth, no audio decoding).
    static gboolean onSelectStream(GstElement*, guint, GstCaps* caps, gpointer) {
        const GstStructure* s = gst_caps_get_structure(caps, 0);
        const gchar* media = gst_structure_get_string(s, "media");
        return media && g_str_equal(media, "video");
    }

    static void onRtspPad(GstElement*, GstPad* pad, gpointer self) {
        auto* d = static_cast<Impl*>(self);
        GstCaps* caps = gst_pad_get_current_caps(pad);
        if (!caps) caps = gst_pad_query_caps(pad, nullptr);
        const GstStructure* s = gst_caps_get_structure(caps, 0);
        const gchar* media = gst_structure_get_string(s, "media");
        const gchar* enc = gst_structure_get_string(s, "encoding-name");
        if (media && g_str_equal(media, "video")) {
            GstPad* sinkPad = gst_element_get_static_pad(d->decode, "sink");
            if (!gst_pad_is_linked(sinkPad)) gst_pad_link(pad, sinkPad);
            gst_object_unref(sinkPad);
            if (enc) {
                gchar* low = g_ascii_strdown(enc, -1);
                std::lock_guard<std::mutex> lock(d->mu);
                d->codec = codecName(low);
                g_free(low);
            }
        }
        gst_caps_unref(caps);
    }

    static void onDecodedPad(GstElement*, GstPad* pad, gpointer self) {
        auto* d = static_cast<Impl*>(self);
        GstCaps* caps = gst_pad_get_current_caps(pad);
        if (!caps) caps = gst_pad_query_caps(pad, nullptr);
        const gchar* name = gst_structure_get_name(gst_caps_get_structure(caps, 0));
        if (g_str_has_prefix(name, "video/")) {
            GstPad* sinkPad = gst_element_get_static_pad(d->post, "sink");
            if (!gst_pad_is_linked(sinkPad) && gst_pad_link(pad, sinkPad) == GST_PAD_LINK_OK) d->linked = true;
            gst_object_unref(sinkPad);
        }
        gst_caps_unref(caps);
    }

    // The decoded frame size reaches the GPU post-processor: size the output (≤ maxWidth, same shape).
    static GstPadProbeReturn onDecodedCaps(GstPad*, GstPadProbeInfo* info, gpointer self) {
        auto* d = static_cast<Impl*>(self);
        GstEvent* ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(ev) != GST_EVENT_CAPS) return GST_PAD_PROBE_OK;
        GstCaps* caps = nullptr;
        gst_event_parse_caps(ev, &caps);
        const GstStructure* s = gst_caps_get_structure(caps, 0);
        int w = 0, h = 0, fn = 0, fd = 1;
        gst_structure_get_int(s, "width", &w);
        gst_structure_get_int(s, "height", &h);
        gst_structure_get_fraction(s, "framerate", &fn, &fd);
        if (w <= 0 || h <= 0) return GST_PAD_PROBE_OK;
        {
            std::lock_guard<std::mutex> lock(d->mu);
            d->width = w;
            d->height = h;
            if (fn > 0 && fd > 0) d->fps = static_cast<double>(fn) / fd;
        }
        GstCaps* out;
        if (d->o.maxWidth > 0 && w > d->o.maxWidth) {
            // Large stream: scaled on the GPU to BGRx. Width a multiple of 32: vapostproc (GStreamer 1.24)
            // writes BGRx frames of other widths into a mis-sized buffer and aborts the process.
            const int tw = std::max(32, d->o.maxWidth & ~31);
            const int th = std::max(2, static_cast<int>(std::lround(static_cast<double>(h) * tw / w / 2.0)) * 2);
            out = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "BGRx", "width", G_TYPE_INT, tw, "height", G_TYPE_INT, th, nullptr);
        } else {
            // Small stream: native pixels as NV12, converted on the CPU exactly like FFmpeg does — a GPU
            // rescale by a few percent softens the picture enough to cost detections.
            out = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT, w, "height", G_TYPE_INT, h, nullptr);
        }
        g_object_set(d->filter, "caps", out, nullptr);
        gst_caps_unref(out);
        return GST_PAD_PROBE_OK;
    }

    bool fail(std::string& error, const std::string& why) {
        error = why;
        close();
        return false;
    }

    // Pending error on the bus (non-blocking); records end-of-stream.
    bool busError(std::string& why) {
        if (!pipeline) return false;
        GstBus* bus = gst_element_get_bus(pipeline);
        bool failed = false;
        while (GstMessage* m = gst_bus_pop_filtered(bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
            if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS) {
                eos = true;
            } else {
                GError* e = nullptr;
                gchar* dbg = nullptr;
                gst_message_parse_error(m, &e, &dbg);
                why = e ? e->message : "pipeline error";
                failed = true;
                if (e) g_error_free(e);
                g_free(dbg);
            }
            gst_message_unref(m);
        }
        gst_object_unref(bus);
        return failed;
    }

    // Waits up to timeoutMs for a frame, watching the bus for errors.
    GstSample* pull(int timeoutMs, std::string& why) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            if (busError(why)) return nullptr;
            if (GstSample* s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 100 * GST_MSECOND)) return s;
            if (gst_app_sink_is_eos(GST_APP_SINK(sink))) {
                eos = true;
                why = "end of stream";
                return nullptr;
            }
        }
        why = "no video frame for " + std::to_string(timeoutMs / 1000) + " s";
        return nullptr;
    }

    void findDecoder() {
        GstIterator* it = gst_bin_iterate_recurse(GST_BIN(decode));
        GValue v = G_VALUE_INIT;
        bool done = false;
        while (!done) {
            switch (gst_iterator_next(it, &v)) {
                case GST_ITERATOR_OK: {
                    auto* el = GST_ELEMENT(g_value_get_object(&v));
                    GstElementFactory* f = gst_element_get_factory(el);
                    const gchar* klass = f ? gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_KLASS) : nullptr;
                    if (klass && g_strrstr(klass, "Decoder") && g_strrstr(klass, "Video")) {
                        const std::string name = GST_OBJECT_NAME(f);
                        std::lock_guard<std::mutex> lock(mu);
                        gpu = name.rfind("va", 0) == 0;
                        if (codec.empty()) codec = codecName(name);
                        done = true;
                    }
                    g_value_reset(&v);
                    break;
                }
                case GST_ITERATOR_RESYNC:
                    gst_iterator_resync(it);
                    break;
                default:
                    done = true;
            }
        }
        g_value_unset(&v);
        gst_iterator_free(it);
    }
};

bool GstReader::init(std::string& why) {
    std::call_once(g_initOnce, [] {
        if (!gst_init_check(nullptr, nullptr, nullptr)) {
            g_why = "GStreamer could not be initialised";
            return;
        }
        for (const char* f : {"rtspsrc", "decodebin", "vapostproc", "appsink"}) {
            if (GstElementFactory* ef = gst_element_factory_find(f)) {
                gst_object_unref(ef);
            } else {
                g_why = std::string("GStreamer element '") + f + "' is missing";
                return;
            }
        }
        for (const char* f : {"vah264dec", "vah265dec", "vajpegdec", "vavp9dec", "vaav1dec"}) rankFirst(f);
        g_available = selfTest(g_why);
    });
    why = g_why;
    return g_available;
}

bool GstReader::available() { return g_available; }

GstReader::GstReader() : d_(std::make_unique<Impl>()) {}
GstReader::~GstReader() = default;

bool GstReader::open(const Options& options, std::string& error) {
    close();
    d_->o = options;
    Impl& d = *d_;
    d.pipeline = gst_pipeline_new(nullptr);
    d.decode = gst_element_factory_make("decodebin", nullptr);
    d.post = gst_element_factory_make("vapostproc", nullptr);
    d.filter = gst_element_factory_make("capsfilter", nullptr);
    d.sink = gst_element_factory_make("appsink", nullptr);
    d.src = gst_element_factory_make(options.file ? "filesrc" : "rtspsrc", nullptr);
    if (!d.pipeline || !d.decode || !d.post || !d.filter || !d.sink || !d.src) return d.fail(error, "cannot create the GStreamer elements");

    GstCaps* initial = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", nullptr);
    g_object_set(d.filter, "caps", initial, nullptr);
    gst_caps_unref(initial);
    // Live cameras: always the newest frame. Recordings: every frame, paced by the reader.
    g_object_set(d.sink, "sync", FALSE, "max-buffers", options.file ? 4 : 1, "drop", options.file ? FALSE : TRUE, nullptr);
    if (options.file) {
        g_object_set(d.src, "location", options.url.c_str(), nullptr);
    } else {
        g_object_set(d.src, "location", options.url.c_str(), "protocols", 4 /* TCP */, "latency", options.latencyMs,
                     "tcp-timeout", static_cast<guint64>(std::max(options.readTimeoutMs, 5000)) * 1000, nullptr);
        g_signal_connect(d.src, "select-stream", G_CALLBACK(Impl::onSelectStream), &d);
        g_signal_connect(d.src, "pad-added", G_CALLBACK(Impl::onRtspPad), &d);
    }
    gst_bin_add_many(GST_BIN(d.pipeline), d.src, d.decode, d.post, d.filter, d.sink, nullptr);
    if (options.file && !gst_element_link(d.src, d.decode)) return d.fail(error, "cannot link the file source");
    if (!gst_element_link_many(d.post, d.filter, d.sink, nullptr)) return d.fail(error, "cannot link the GPU post-processor");
    g_signal_connect(d.decode, "pad-added", G_CALLBACK(Impl::onDecodedPad), &d);
    GstPad* postSink = gst_element_get_static_pad(d.post, "sink");
    gst_pad_add_probe(postSink, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, Impl::onDecodedCaps, &d, nullptr);
    gst_object_unref(postSink);

    if (gst_element_set_state(d.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        std::string why = "the pipeline did not start";
        d.busError(why);
        return d.fail(error, why);
    }
    std::string why;
    d.sample = d.pull(options.openTimeoutMs, why);
    if (!d.sample) return d.fail(error, why);
    d.firstPending = true;
    d.findDecoder();
    return true;
}

bool GstReader::grab() {
    Impl& d = *d_;
    if (!d.pipeline) return false;
    if (d.firstPending) {  // the first frame, pulled by open()
        d.firstPending = false;
        return true;
    }
    if (d.sample) {  // grabbed but never retrieved: like cv::VideoCapture, grab() moves to the next frame
        gst_sample_unref(d.sample);
        d.sample = nullptr;
    }
    std::string why;
    d.sample = d.pull(d.o.readTimeoutMs, why);
    if (!d.sample) {
        std::lock_guard<std::mutex> lock(d.mu);
        d.error = why;
    }
    return d.sample != nullptr;
}

bool GstReader::retrieve(cv::Mat& bgr) {
    Impl& d = *d_;
    if (!d.sample) return false;
    GstSample* s = d.sample;
    d.sample = nullptr;
    d.firstPending = false;
    GstVideoInfo info;
    bool ok = false;
    GstBuffer* buf = gst_sample_get_buffer(s);
    if (GstCaps* caps = gst_sample_get_caps(s); buf && caps && gst_video_info_from_caps(&info, caps)) {
        GstVideoFrame frame;  // honours the buffer's own plane offsets / strides (GstVideoMeta)
        if (gst_video_frame_map(&frame, &info, buf, GST_MAP_READ)) {
            const int w = GST_VIDEO_FRAME_WIDTH(&frame), h = GST_VIDEO_FRAME_HEIGHT(&frame);
            if (GST_VIDEO_FRAME_FORMAT(&frame) == GST_VIDEO_FORMAT_NV12) {
                const cv::Mat y(h, w, CV_8UC1, GST_VIDEO_FRAME_PLANE_DATA(&frame, 0), static_cast<size_t>(GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0)));
                const cv::Mat uv(h / 2, w / 2, CV_8UC2, GST_VIDEO_FRAME_PLANE_DATA(&frame, 1),
                                 static_cast<size_t>(GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 1)));
                cv::cvtColorTwoPlane(y, uv, bgr, cv::COLOR_YUV2BGR_NV12);
            } else {
                const cv::Mat view(h, w, CV_8UC4, GST_VIDEO_FRAME_PLANE_DATA(&frame, 0), static_cast<size_t>(GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0)));
                cv::cvtColor(view, bgr, cv::COLOR_BGRA2BGR);  // copies out of the GStreamer buffer
            }
            gst_video_frame_unmap(&frame);
            ok = !bgr.empty();
        }
    }
    gst_sample_unref(s);
    return ok;
}

bool GstReader::rewind() {
    Impl& d = *d_;
    if (!d.pipeline) return false;
    d.eos = false;
    const bool ok = gst_element_seek_simple(d.pipeline, GST_FORMAT_TIME,
                                            static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT), 0);
    std::string why;
    d.busError(why);  // drop the old end-of-stream
    d.eos = false;
    return ok;
}

bool GstReader::atEnd() const { return d_->eos.load(); }
void GstReader::close() { d_->close(); }

int GstReader::width() const {
    std::lock_guard<std::mutex> lock(d_->mu);
    return d_->width;
}
int GstReader::height() const {
    std::lock_guard<std::mutex> lock(d_->mu);
    return d_->height;
}
double GstReader::fps() const {
    std::lock_guard<std::mutex> lock(d_->mu);
    return d_->fps;
}
std::string GstReader::codec() const {
    std::lock_guard<std::mutex> lock(d_->mu);
    return d_->codec;
}
bool GstReader::gpu() const {
    std::lock_guard<std::mutex> lock(d_->mu);
    return d_->gpu;
}
std::string GstReader::lastError() const {
    std::lock_guard<std::mutex> lock(d_->mu);
    return d_->error;
}

}  // namespace ccplc
