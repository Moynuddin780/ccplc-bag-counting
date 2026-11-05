#include "camera_source.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <map>

#include <pthread.h>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#include "file_util.hpp"
#ifdef CCPLC_HAVE_GSTREAMER
#include "gst_reader.hpp"
#endif
#include "link_probe.hpp"
#include "log.hpp"

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace ccplc {

namespace {

constexpr size_t kMaxQueuedResults = 16;
constexpr int kSnapshotQuality = 85;

// BGR, matching the dashboard palette.
const cv::Scalar kOpc(59, 169, 242);    // #F2A93B
const cv::Scalar kPcc(232, 193, 63);    // #3FC1E8
const cv::Scalar kOther(113, 191, 47);  // #2FBF71
const cv::Scalar kZone(74, 213, 255);   // #FFD54A
const cv::Scalar kCount(94, 197, 34);   // #22C55E — zone flash when a bag is counted
const cv::Scalar kActive(26, 140, 255);  // #FF8C1A — a bag is touching / inside the zone

cv::Scalar colorFor(const std::string& name) {
    if (name == "OpcBag") return kOpc;
    if (name == "PccBag") return kPcc;
    return kOther;
}

std::string replaceOnce(std::string s, const std::string& from, const std::string& to) {
    const auto pos = s.find(from);
    if (pos != std::string::npos) s.replace(pos, from.size(), to);
    return s;
}

std::string fourccName(double value) {
    const int f = static_cast<int>(value);
    std::string s;
    for (int i = 0; i < 4; ++i) {
        const char c = static_cast<char>((f >> (8 * i)) & 0xFF);
        if (std::isprint(static_cast<unsigned char>(c)) && c != ' ') s += static_cast<char>(std::toupper(c));
    }
    return s;
}

int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The decoder behind one connection: GStreamer with GPU decoding when available, else OpenCV/FFmpeg.
class FrameReader {
public:
    bool open(const std::string& target, bool isVideo, int openMs, int readMs, const PipelineSettings& p, bool tryGpu,
              std::string& error) {
#ifdef CCPLC_HAVE_GSTREAMER
        if (tryGpu) {
            gst_ = std::make_unique<GstReader>();
            GstReader::Options o;
            o.url = target;
            o.file = isVideo;
            o.openTimeoutMs = openMs;
            o.readTimeoutMs = readMs;
            o.maxWidth = p.gpuMaxWidth;
            if (gst_->open(o, error)) return true;
            gst_.reset();
            return false;
        }
#else
        (void)tryGpu;
#endif
        std::vector<int> params{cv::CAP_PROP_OPEN_TIMEOUT_MSEC, openMs, cv::CAP_PROP_READ_TIMEOUT_MSEC, readMs};
        if (p.hwDecode == "any") {
            params.push_back(cv::CAP_PROP_HW_ACCELERATION);
            params.push_back(cv::VIDEO_ACCELERATION_ANY);
        }
        try {
            if (cv_.open(target, cv::CAP_FFMPEG, params)) return true;
            error = isVideo ? "cannot open the video file" : "the stream did not open";
        } catch (const std::exception& e) {
            error = e.what();
        }
        return false;
    }

    bool grab() {
#ifdef CCPLC_HAVE_GSTREAMER
        if (gst_) return gst_->grab();
#endif
        return cv_.grab();
    }
    bool retrieve(cv::Mat& frame) {
#ifdef CCPLC_HAVE_GSTREAMER
        if (gst_) return gst_->retrieve(frame);
#endif
        return cv_.retrieve(frame);
    }
    void rewind() {
#ifdef CCPLC_HAVE_GSTREAMER
        if (gst_) {
            gst_->rewind();
            return;
        }
#endif
        cv_.set(cv::CAP_PROP_POS_FRAMES, 0);
    }
    int width() {
#ifdef CCPLC_HAVE_GSTREAMER
        if (gst_) return gst_->width();
#endif
        return static_cast<int>(cv_.get(cv::CAP_PROP_FRAME_WIDTH));
    }
    int height() {
#ifdef CCPLC_HAVE_GSTREAMER
        if (gst_) return gst_->height();
#endif
        return static_cast<int>(cv_.get(cv::CAP_PROP_FRAME_HEIGHT));
    }
    double fps() {
#ifdef CCPLC_HAVE_GSTREAMER
        if (gst_) return gst_->fps();
#endif
        return cv_.get(cv::CAP_PROP_FPS);
    }
    std::string codec() {
#ifdef CCPLC_HAVE_GSTREAMER
        if (gst_) return gst_->codec();
#endif
        return fourccName(cv_.get(cv::CAP_PROP_FOURCC));
    }
    bool gpu() {
#ifdef CCPLC_HAVE_GSTREAMER
        if (gst_) return gst_->gpu();
#endif
        return false;
    }
    void release() {
#ifdef CCPLC_HAVE_GSTREAMER
        gst_.reset();
#endif
        cv_.release();
    }

private:
#ifdef CCPLC_HAVE_GSTREAMER
    std::unique_ptr<GstReader> gst_;
#endif
    cv::VideoCapture cv_;
};

}  // namespace

CameraSource::CameraSource(int belt, const AppConfig& config, Detector& detector, CountListener onCount)
    : belt_(belt),
      pipeline_(config.pipeline),
      model_(config.model),
      detector_(detector),
      onCount_(std::move(onCount)),
      counter_(ZoneCounter::Params{config.pipeline.trackTtlMs, config.pipeline.trackMaxDistance,
                                   config.pipeline.minHits, static_cast<int>(config.model.classNames.size())}) {
    worker_ = std::thread(&CameraSource::workerLoop, this);
    control_ = std::thread(&CameraSource::controlLoop, this);
}

CameraSource::~CameraSource() {
    {
        std::lock_guard<std::mutex> lock(ctlMu_);
        ctlStop_ = true;
        hasPending_ = false;
    }
    ctlCv_.notify_all();
    if (control_.joinable()) control_.join();
    stop();
    // Results for this source may still be inside the runtime; the manager drains the detector
    // before destroying sources, this is only a safety net.
    for (int i = 0; i < 200 && inflight_.load() > 0; ++i) std::this_thread::sleep_for(10ms);
    {
        std::lock_guard<std::mutex> lock(queueMu_);
        workerStop_ = true;
    }
    queueCv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

std::string CameraSource::deriveSubstream(const std::string& mainUrl) {
    if (mainUrl.find("subtype=0") != std::string::npos) return replaceOnce(mainUrl, "subtype=0", "subtype=1");
    if (mainUrl.find("/stream1") != std::string::npos) return replaceOnce(mainUrl, "/stream1", "/stream2");
    if (mainUrl.find("/Channels/101") != std::string::npos) return replaceOnce(mainUrl, "/Channels/101", "/Channels/102");
    if (mainUrl.find("/media/video1") != std::string::npos) return replaceOnce(mainUrl, "/media/video1", "/media/video2");
    return mainUrl;
}

std::string CameraSource::className(int classId) const {
    if (classId >= 0 && classId < static_cast<int>(model_.classNames.size())) return model_.classNames[classId];
    return std::to_string(classId);
}

void CameraSource::requestStart(const CameraConfig& camera, const std::string& videoDir) {
    {
        std::lock_guard<std::mutex> lock(ctlMu_);
        pendingCfg_ = camera;
        pendingDir_ = videoDir;
        hasPending_ = true;
    }
    {
        std::lock_guard<std::mutex> lock(mu_);  // immediate feedback for the dashboard
        stats_.state = !camera.added ? "unused" : camera.enabled ? "connecting" : "disabled";
        stats_.error.clear();
    }
    ctlCv_.notify_all();
}

void CameraSource::controlLoop() {
    pthread_setname_np(pthread_self(), ("ctl-b" + std::to_string(belt_)).c_str());
    std::unique_lock<std::mutex> lock(ctlMu_);
    while (true) {
        ctlCv_.wait(lock, [this] { return hasPending_ || ctlStop_; });
        if (ctlStop_) return;
        const CameraConfig cfg = pendingCfg_;  // only the newest request matters
        const std::string dir = pendingDir_;
        hasPending_ = false;
        lock.unlock();
        start(cfg, dir);
        lock.lock();
    }
}

void CameraSource::start(const CameraConfig& camera, const std::string& videoDir) {
    std::lock_guard<std::mutex> life(lifecycleMu_);
    stopLocked();
    const uint64_t gen = ++generation_;
    const bool isVideo = camera.source == "video";
    std::string target, used;
    if (isVideo) {
        if (!camera.video.empty()) target = (fs::path(videoDir) / camera.video).string();
        used = "video";
    } else {
        const std::string sub = camera.substream.empty() ? deriveSubstream(camera.rtsp) : camera.substream;
        // The selected stream; when only one URL is filled in, that one.
        if (camera.stream == "main" && !camera.rtsp.empty()) {
            target = camera.rtsp;
            used = "main";
        } else if (!sub.empty()) {
            target = sub;
            used = sub == camera.rtsp ? "main" : "sub";
        } else {
            target = camera.rtsp;
            used = "main";
        }
    }
    if (!camera.enabled || !camera.added) target.clear();

    {
        std::lock_guard<std::mutex> lock(mu_);
        stats_ = SourceStats{};
        stats_.kind = isVideo ? "video" : "rtsp";
        stats_.streamUsed = used;
        stats_.countMode = camera.countMode;
        stats_.zone = camera.zone;
        stats_.zoneTop = camera.zoneTop;
        stats_.line = camera.line;
        stats_.url = isVideo ? camera.video : util::maskCredentials(target);
        if (!camera.added) stats_.state = "unused";
        else if (!camera.enabled) stats_.state = "disabled";
        counter_.reset();
        counter_.setZone(camera.zone, camera.zoneTop);
        counter_.setLine(camera.line);
        counter_.setMode(camera.countMode == "line" ? ZoneCounter::Mode::Line : ZoneCounter::Mode::Zone);
    }
    minConfidence_ = camera.minConfidence;
    submitted_ = 0;
    dropped_ = 0;
    latencyMs_ = 0;
    captureRate_.reset();
    inferRate_.reset();
    {
        std::lock_guard<std::mutex> lock(frameMu_);
        jpeg_.clear();
        lastFrame_.release();
    }

    if (target.empty()) {
        if (camera.added) LOG_INFO("cam" + std::to_string(belt_), (camera.enabled ? "no source configured" : "disabled"));
        return;
    }
    LOG_INFO("cam" + std::to_string(belt_), "starting " << (isVideo ? "video " : "RTSP ") << util::maskCredentials(target));
    mainAspect_ = 0;
    pixelAspect_ = 1.f;
    capturing_ = true;
    capture_ = std::thread(&CameraSource::captureLoop, this, gen, target, camera.rtsp, camera.aspect, camera.rotate, isVideo);
}

void CameraSource::stop() {
    {
        std::lock_guard<std::mutex> lock(ctlMu_);
        hasPending_ = false;  // a stop wins over a queued restart
    }
    std::lock_guard<std::mutex> life(lifecycleMu_);
    stopLocked();
}

void CameraSource::stopLocked() {
    {
        std::lock_guard<std::mutex> lock(stopMu_);
        capturing_ = false;
    }
    stopCv_.notify_all();
    frameCv_.notify_all();
    if (capture_.joinable()) capture_.join();
}

void CameraSource::setCounting(const std::string& mode, const Zone& zone, const Zone& zoneTop, const CountLine& line,
                               float minConfidence) {
    std::lock_guard<std::mutex> lock(mu_);
    counter_.setZone(zone, zoneTop);
    counter_.setLine(line);
    counter_.setMode(mode == "line" ? ZoneCounter::Mode::Line : ZoneCounter::Mode::Zone);
    stats_.countMode = mode;
    stats_.zone = zone;
    stats_.zoneTop = counter_.zoneTop();
    stats_.line = line;
    minConfidence_ = minConfidence;
}

bool CameraSource::sleepInterruptible(std::chrono::milliseconds duration) {
    std::unique_lock<std::mutex> lock(stopMu_);
    stopCv_.wait_for(lock, duration, [this] { return !capturing_.load(); });
    return capturing_.load();
}

void CameraSource::setState(uint64_t generation, const std::string& state, const std::string& error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (generation != generation_.load()) return;
    if (stats_.state != state || stats_.error != error) {
        const std::string tag = "cam" + std::to_string(belt_);
        if (state == "error") LOG_WARN(tag, error);
        else LOG_INFO(tag, state << (error.empty() ? std::string() : " — " + error));
    }
    stats_.state = state;
    stats_.error = error;
}

SourceStats CameraSource::stats() const {
    SourceStats s;
    {
        std::lock_guard<std::mutex> lock(mu_);
        s = stats_;
    }
    s.captureFps = captureRate_.rate();
    s.inferFps = inferRate_.rate();
    s.npuLatencyMs = latencyMs_.load();
    s.submitted = submitted_.load();
    s.dropped = dropped_.load();
    return s;
}

double CameraSource::resolveAspect(const std::string& setting, const std::string& target, const std::string& mainUrl,
                                   int w, int h) {
    if (w <= 0 || h <= 0) return 1.0;
    const double frameAspect = static_cast<double>(w) / h;
    double wanted = frameAspect;
    if (setting == "16:9") wanted = 16.0 / 9.0;
    else if (setting == "4:3") wanted = 4.0 / 3.0;
    else if (setting == "auto" && !mainUrl.empty() && mainUrl != target) {
        // The sensor's shape never changes: probe the main stream once per URL, not on every restart.
        static std::mutex cacheMu;
        static std::map<std::string, double> cache;
        if (mainAspect_ <= 0) {
            std::lock_guard<std::mutex> lock(cacheMu);
            if (auto it = cache.find(mainUrl); it != cache.end()) mainAspect_ = it->second;
        }
        if (mainAspect_ <= 0) {  // learn the sensor's real shape from the main stream
            cv::VideoCapture probe;
            cv::Mat f;
            try {
                const int rtt = linkRttMs_;  // same camera: the substream's link is the main stream's
                if (probe.open(mainUrl, cv::CAP_FFMPEG,
                               {cv::CAP_PROP_OPEN_TIMEOUT_MSEC, net::openTimeoutMs(pipeline_.rtspTimeoutMs, std::max(0, rtt)),
                                cv::CAP_PROP_READ_TIMEOUT_MSEC, net::readTimeoutMs(pipeline_.rtspTimeoutMs, std::max(0, rtt))}) &&
                    probe.read(f) && !f.empty()) {
                    mainAspect_ = static_cast<double>(f.cols) / f.rows;
                    std::lock_guard<std::mutex> lock(cacheMu);
                    cache[mainUrl] = mainAspect_;
                    LOG_INFO("cam" + std::to_string(belt_), "main stream is " << f.cols << "x" << f.rows);
                }
            } catch (...) {
            }
        }
        if (mainAspect_ > 0) wanted = mainAspect_;
    }
    const double pa = wanted / frameAspect;
    return std::abs(pa - 1.0) < 0.03 ? 1.0 : pa;
}

void CameraSource::captureLoop(uint64_t gen, std::string target, std::string mainUrl, std::string aspect, int rotate,
                               bool isVideo) {
    const int rotateCode = rotate == 90 ? cv::ROTATE_90_CLOCKWISE
                           : rotate == 180 ? cv::ROTATE_180
                           : rotate == 270 ? cv::ROTATE_90_COUNTERCLOCKWISE : -1;
    const std::string tag = "cam" + std::to_string(belt_);
    pthread_setname_np(pthread_self(), ("cap-b" + std::to_string(belt_)).c_str());  // visible in top -H / htop
    uint64_t seq = 0;
    // Exponential backoff between failed attempts (3, 6, 12, 24, 48, 60 s): cameras with few RTSP
    // sessions keep a half-opened session for a while, and retrying every 3 s can keep them full forever
    // (and trips "illegal login" locks on some models).
    int attempts = 0;
#ifdef CCPLC_HAVE_GSTREAMER
    bool useGpu = pipeline_.capture != "ffmpeg" && GstReader::available();
#else
    bool useGpu = false;
#endif
    auto backoff = [&]() {
        const int ms = std::min(60000, pipeline_.reconnectDelayMs << std::min(attempts, 5));
        ++attempts;
        return std::chrono::milliseconds(ms);
    };

    while (capturing_) {
        setState(gen, "connecting", "");

        int openMs = pipeline_.rtspTimeoutMs, readMs = pipeline_.rtspTimeoutMs;
        std::string slowNote;
        if (!isVideo) {
            const net::Link link = net::probeLink(target, std::max(pipeline_.rtspTimeoutMs, 10000));
            linkRttMs_ = link.rttMs;
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (gen == generation_.load()) stats_.linkRttMs = link.rttMs;
            }
            if (link.rttMs < 0) {
                const auto wait = backoff();
                setState(gen, "error", link.problem + " — retrying in " + std::to_string(wait.count() / 1000) + " s");
                if (!sleepInterruptible(wait)) break;
                continue;
            }
            openMs = net::openTimeoutMs(pipeline_.rtspTimeoutMs, link.rttMs);
            readMs = net::readTimeoutMs(pipeline_.rtspTimeoutMs, link.rttMs);
            if (link.rttMs >= net::kSlowLinkMs) {
                slowNote = net::slowLinkNote(link.rttMs);
                setState(gen, "connecting", slowNote + " · opening can take up to " + std::to_string(openMs / 1000) + " s");
            }
        }

        FrameReader cap;
        std::string openError;
        bool opened = cap.open(target, isVideo, openMs, readMs, pipeline_, useGpu, openError);
        if (!opened && useGpu && openError.rfind("no video frame", 0) != 0) {
            // Not a timeout: maybe GStreamer / the GPU cannot handle this stream. If the CPU decoder can,
            // keep using it for this source (until its next restart).
            const std::string gpuError = openError;
            opened = cap.open(target, isVideo, openMs, readMs, pipeline_, false, openError);
            if (opened) {
                LOG_WARN(tag, "GPU decoding failed (" << gpuError << ") — decoding this " << (isVideo ? "recording" : "camera") << " on the CPU");
                useGpu = false;
            }
        }
        if (!opened) {
            const auto wait = backoff();
            setState(gen, "error",
                     std::string(isVideo ? "cannot open the video file"
                                         : "the camera answers, but the RTSP stream did not open (check the URL path, "
                                           "user name / password, or the camera's client limit)") +
                         (slowNote.empty() ? std::string() : " · " + slowNote) + " — retrying in " +
                         std::to_string(wait.count() / 1000) + " s");
            if (!sleepInterruptible(wait)) break;
            continue;
        }

        double fps = cap.fps();
        if (fps <= 0 || fps > 240) fps = isVideo ? 25.0 : 0.0;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (gen == generation_.load()) {
                stats_.width = cap.width();
                stats_.height = cap.height();
                stats_.nominalFps = fps;
                stats_.codec = cap.codec();
                stats_.decoder = cap.gpu() ? "gpu" : "cpu";
            }
        }
        LOG_INFO(tag, "decoding on the " << (cap.gpu() ? "GPU (GStreamer + VA-API)" : "CPU (FFmpeg)"));
        const SourceStats opened_ = stats();
        const double pa = isVideo && aspect == "auto" ? 1.0 : resolveAspect(aspect, target, mainUrl, opened_.width, opened_.height);
        // A rotated feed is first stretched to square pixels, so everything downstream sees an undistorted picture.
        const bool squareFirst = rotateCode >= 0 && pa != 1.0;
        pixelAspect_ = squareFirst ? 1.f : static_cast<float>(pa);
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (gen == generation_.load()) {
                stats_.pixelAspect = squareFirst ? 1.0 : pa;
                if (rotateCode == cv::ROTATE_90_CLOCKWISE || rotateCode == cv::ROTATE_90_COUNTERCLOCKWISE) {
                    std::swap(stats_.width, stats_.height);
                }
            }
        }
        setState(gen, "live", slowNote);  // live, with a warning about a slow camera link
        LOG_INFO(tag, "stream " << opened_.width << "x" << opened_.height << " @ " << fps << " fps " << opened_.codec
                                << (pa != 1.0 ? ", pixel aspect " + std::to_string(pa).substr(0, 5) : std::string()));

        const auto frameDuration = std::chrono::duration<double>(1.0 / (fps > 0 ? fps : 25.0));
        auto nextDue = std::chrono::steady_clock::now();
        // Token bucket: at most max_infer_fps on average, but tolerant of network jitter
        // (a 25 fps camera whose frames arrive 30/50 ms apart is not throttled).
        double credit = 1.0;
        auto lastGrab = std::chrono::steady_clock::now();
        int failures = 0;

        while (capturing_) {
            if (isVideo) {  // play recordings at their own speed
                nextDue += std::chrono::duration_cast<std::chrono::steady_clock::duration>(frameDuration);
                const auto now = std::chrono::steady_clock::now();
                if (now > nextDue + 1s) nextDue = now;
                std::this_thread::sleep_until(nextDue);
            }

            const auto grabStart = std::chrono::steady_clock::now();
            if (!cap.grab()) {
                if (isVideo && ++failures <= 3) {
                    cap.rewind();  // loop the recording
                    continue;
                }
                // A read that fails at once (a hiccup right after PLAY on a slow link, a corrupt packet) is
                // retried a few times: reopening costs tens of seconds there. A read that timed out is not.
                if (!isVideo && ++failures <= 5 && std::chrono::steady_clock::now() - grabStart < 1s) {
                    std::this_thread::sleep_for(100ms);
                    continue;
                }
                break;
            }
            failures = 0;
            attempts = 0;  // frames are flowing: the next problem starts from a short retry
            captureRate_.tick();

            const auto now = std::chrono::steady_clock::now();
            credit = std::min(1.5, credit + std::chrono::duration<double>(now - lastGrab).count() * pipeline_.maxInferFps);
            lastGrab = now;
            if (credit < 1.0) continue;
            if (inflight_.load() >= pipeline_.maxInflightPerCamera) {
                ++dropped_;
                continue;
            }

            cv::Mat frame;  // fresh buffer: the detector keeps a reference until the result is handled
            if (!cap.retrieve(frame) || frame.empty()) continue;
            credit -= 1.0;
            if (rotateCode >= 0) {
                cv::Mat src = frame;
                if (squareFirst) cv::resize(frame, src, cv::Size(static_cast<int>(std::round(frame.cols * pa)), frame.rows));
                cv::Mat turned;
                cv::rotate(src, turned, rotateCode);
                frame = turned;
            }
            {
                std::lock_guard<std::mutex> lock(mu_);
                stats_.procWidth = frame.cols;
                stats_.procHeight = frame.rows;
            }

            ++inflight_;
            if (!detector_.ready()) {  // no model: still show the camera, without detections
                onInference(InferenceResult{gen, seq++, frame, {}, 0});
                continue;
            }
            const auto res = detector_.submit(this, gen, seq++, frame, pixelAspect_.load());
            if (res == Detector::Submit::Ok) {
                ++submitted_;
            } else {
                --inflight_;
                ++dropped_;
            }
        }

        cap.release();
        if (!capturing_) break;
        const auto wait = backoff();
        setState(gen, "error", std::string(isVideo ? "video playback stopped" : "stream lost") +
                                   (slowNote.empty() ? std::string() : " · " + slowNote) + " — retrying in " +
                                   std::to_string(wait.count() / 1000) + " s");
        if (!sleepInterruptible(wait)) break;
    }
}

void CameraSource::onInference(InferenceResult&& result) {
    --inflight_;
    {
        std::lock_guard<std::mutex> lock(queueMu_);
        if (queue_.size() >= kMaxQueuedResults) queue_.pop_front();
        queue_.push_back(std::move(result));
    }
    queueCv_.notify_one();
}

void CameraSource::workerLoop() {
    pthread_setname_np(pthread_self(), ("post-b" + std::to_string(belt_)).c_str());
    while (true) {
        InferenceResult r;
        bool more = false;
        {
            std::unique_lock<std::mutex> lock(queueMu_);
            queueCv_.wait(lock, [this] { return workerStop_ || !queue_.empty(); });
            if (queue_.empty()) return;  // workerStop_
            r = std::move(queue_.front());
            queue_.pop_front();
            more = !queue_.empty();
        }

        if (r.generation != generation_.load()) continue;  // result from before a restart
        if (r.generation != lastGeneration_) {
            lastGeneration_ = r.generation;
            haveSeq_ = false;
        }
        // Three NPU cores can finish out of order: never step the tracker back in time.
        if (haveSeq_ && r.seq <= lastSeq_) continue;
        lastSeq_ = r.seq;
        haveSeq_ = true;

        inferRate_.tick();
        if (r.latencyMs > 0) latencyMs_ = latencyMs_.load() * 0.9 + r.latencyMs * 0.1;

        const float minConf = minConfidence_.load();
        r.detections.erase(std::remove_if(r.detections.begin(), r.detections.end(),
                                          [minConf](const Detection& d) { return d.score < minConf; }),
                           r.detections.end());

        std::vector<int> counted;
        std::vector<TrackView> tracks;
        Zone zone, zoneTop;
        CountLine line;
        bool lineMode = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            counted = counter_.update(r.detections, r.frame.cols, r.frame.rows, steadyMs());
            tracks = counter_.tracks();
            zone = counter_.zone();
            zoneTop = counter_.zoneTop();
            line = counter_.line();
            lineMode = counter_.mode() == ZoneCounter::Mode::Line;
            for (int c : counted) stats_.counts[className(c)] += 1;
            stats_.activeTracks = static_cast<int>(tracks.size());
        }
        for (int c : counted) {
            LOG_DEBUG("cam" + std::to_string(belt_), "counted " << className(c));
            if (onCount_) onCount_(belt_, className(c));
        }
        if (!counted.empty()) {
            const std::string name = className(counted.back());
            const std::string product = name.rfind("Pcc", 0) == 0 ? "PCC" : name.rfind("Opc", 0) == 0 ? "OPC" : name;
            flashLabel_ = "+" + std::to_string(counted.size()) + " " + (counted.size() == 1 ? product : "BAGS");
            flashUntilMs_ = steadyMs() + 700;
        }

        {
            std::lock_guard<std::mutex> lock(frameMu_);
            lastFrame_ = r.frame;
        }
        // Only the newest frame is drawn, and only for an open preview.
        if (viewers_.load() > 0 && !more) {
            render(r.frame, tracks, lineMode ? Zone{} : zone, lineMode ? Zone{} : zoneTop, lineMode ? line : CountLine{},
                   steadyMs() < flashUntilMs_ ? flashLabel_ : std::string());
        }
    }
}

void CameraSource::render(const cv::Mat& frame, const std::vector<TrackView>& tracks, const Zone& zone,
                          const Zone& zoneTop, const CountLine& line, const std::string& flash) {
    const double pa = pixelAspect_.load();
    const double shownWidth = frame.cols * pa;
    const double s = shownWidth > pipeline_.streamMaxWidth ? pipeline_.streamMaxWidth / shownWidth : 1.0;
    const double sx = s * pa, sy = s;  // frame pixels → preview pixels
    cv::Mat out;
    if (sx == 1.0 && sy == 1.0) out = frame.clone();
    else cv::resize(frame, out, cv::Size(std::max(1, static_cast<int>(std::round(frame.cols * sx))),
                                         std::max(1, static_cast<int>(std::round(frame.rows * sy)))),
                    0, 0, sx < 1.0 ? cv::INTER_AREA : cv::INTER_LINEAR);

    const double font = std::max(0.45, out.cols / 1280.0 * 0.55);
    const int thick = std::max(1, static_cast<int>(std::round(out.cols / 640.0)));

    // Zone state: idle (yellow), a bag touching / inside it (orange, brighter), a bag just counted (green).
    bool active = false;
    for (const auto& t : tracks) active = active || (t.seenNow && !t.passed && t.touching);
    const cv::Scalar zoneCol = !flash.empty() ? kCount : active ? kActive : kZone;

    std::vector<cv::Point> floor, roof;
    cv::Rect bounds;
    const bool box3d = zone.size() >= 3 && zoneTop.size() == zone.size();
    if (zone.size() >= 3) {  // the counting box: tinted faces first, its wireframe goes over the bags
        auto toPixels = [&](const Zone& z) {
            std::vector<cv::Point> pts;
            for (const auto& p : z) pts.emplace_back(static_cast<int>(p[0] * out.cols), static_cast<int>(p[1] * out.rows));
            return pts;
        };
        floor = toPixels(zone);
        if (box3d) roof = toPixels(zoneTop);
        std::vector<std::vector<cv::Point>> faces{floor};
        if (box3d) {
            faces.push_back(roof);
            for (size_t i = 0, n = floor.size(); i < n; ++i) {
                const size_t j = (i + 1) % n;
                faces.push_back({floor[i], floor[j], roof[j], roof[i]});
            }
        }
        std::vector<cv::Point> all = floor;
        all.insert(all.end(), roof.begin(), roof.end());
        bounds = cv::boundingRect(all);
        const cv::Rect box = bounds & cv::Rect(0, 0, out.cols, out.rows);
        if (box.area() > 0) {
            cv::Mat region = out(box);
            cv::Mat tinted = region.clone();
            for (const auto& face : faces) {  // one call per face: overlapping faces must not cancel out
                std::vector<cv::Point> local;
                for (const auto& p : face) local.emplace_back(p.x - box.x, p.y - box.y);
                cv::fillPoly(tinted, std::vector<std::vector<cv::Point>>{local}, zoneCol, cv::LINE_AA);
            }
            const double alpha = !flash.empty() ? 0.32 : active ? 0.26 : 0.16;
            cv::addWeighted(tinted, alpha, region, 1.0 - alpha, 0, region);
        }
    }

    if (line.set) {  // tripwire + an arrow towards the counting side
        const cv::Point2f p1(line.x1 * out.cols, line.y1 * out.rows), p2(line.x2 * out.cols, line.y2 * out.rows);
        cv::line(out, p1, p2, kZone, thick + 2, cv::LINE_AA);
        const cv::Point2f mid = (p1 + p2) * 0.5f, d = p2 - p1;
        const float len = std::max(1.f, std::hypot(d.x, d.y));
        const cv::Point2f n(-d.y / len, d.x / len);
        const float arrow = std::max(18.f, out.cols / 40.f);
        cv::arrowedLine(out, mid, mid + n * arrow, kZone, thick + 1, cv::LINE_AA, 0, 0.45);
        cv::putText(out, "IN", mid + n * (arrow + 14.f), cv::FONT_HERSHEY_SIMPLEX, font, kZone, 1, cv::LINE_AA);
    }

    // Bags: a trail of their recent centres, the box, and the centre dot that decides the count. A bag
    // touching the zone is shaded; a counted bag turns green (COUNTED) while it goes through the box and
    // is no longer drawn once it has left it.
    auto shade = [&](const cv::Rect& r, const cv::Scalar& c, double alpha) {
        const cv::Rect roi = r & cv::Rect(0, 0, out.cols, out.rows);
        if (roi.area() <= 0) return;
        cv::Mat region = out(roi);
        cv::Mat fill(region.size(), region.type(), c);
        cv::addWeighted(fill, alpha, region, 1.0 - alpha, 0, region);
    };
    struct Label {
        std::string text;
        cv::Point at;
        cv::Scalar color;
    };
    std::vector<Label> labels;  // drawn last, above the zone's wireframe
    for (const auto& t : tracks) {
        if (!t.seenNow || t.passed) continue;
        const std::string name = className(t.classId);
        const bool countedIn = t.counted && t.inside;
        const cv::Scalar color = countedIn ? kCount : colorFor(name);
        const cv::Point p1(static_cast<int>(t.box.x1 * sx), static_cast<int>(t.box.y1 * sy));
        const cv::Point p2(static_cast<int>(t.box.x2 * sx), static_cast<int>(t.box.y2 * sy));

        if (t.trail.size() >= 2) {
            std::vector<cv::Point> path;
            for (const auto& c : t.trail) path.emplace_back(static_cast<int>(c[0] * sx), static_cast<int>(c[1] * sy));
            cv::polylines(out, std::vector<std::vector<cv::Point>>{path}, false, color, std::max(1, thick), cv::LINE_AA);
        }
        if (t.touching || countedIn) shade(cv::Rect(p1, p2), color, countedIn ? 0.30 : 0.20);
        cv::rectangle(out, p1, p2, color, t.touching || countedIn ? thick + 2 : thick, cv::LINE_AA);
        const cv::Point centre((p1.x + p2.x) / 2, (p1.y + p2.y) / 2);
        cv::circle(out, centre, thick + 3, t.inside ? kCount : color, cv::FILLED, cv::LINE_AA);
        cv::circle(out, centre, thick + 3, cv::Scalar(16, 16, 16), 1, cv::LINE_AA);

        const std::string product = name.rfind("Pcc", 0) == 0 ? "PCC" : name.rfind("Opc", 0) == 0 ? "OPC" : name;
        const std::string label = countedIn ? "COUNTED " + product
                                  : name + " " + std::to_string(static_cast<int>(t.box.score * 100)) + "%" +
                                        (t.touching ? "  IN ZONE" : "");
        labels.push_back({label, p1, color});
    }

    if (zone.size() >= 3) {  // wireframe over the bags: they read as being inside the box
        const int edge = !flash.empty() || active ? thick + 2 : thick + 1;
        cv::polylines(out, std::vector<std::vector<cv::Point>>{floor}, true, zoneCol, edge, cv::LINE_AA);
        if (box3d) {
            cv::polylines(out, std::vector<std::vector<cv::Point>>{roof}, true, zoneCol, edge, cv::LINE_AA);
            for (size_t i = 0; i < floor.size(); ++i) cv::line(out, floor[i], roof[i], zoneCol, edge, cv::LINE_AA);
        }
        if (!flash.empty()) {
            int base = 0;
            const cv::Size ts = cv::getTextSize(flash, cv::FONT_HERSHEY_DUPLEX, font * 1.3, 1, &base);
            const int x = std::clamp(bounds.x, 0, std::max(0, out.cols - ts.width - 12));
            const int y = std::clamp(bounds.y - ts.height - 14, 0, std::max(0, out.rows - ts.height - 12));
            cv::rectangle(out, cv::Point(x, y), cv::Point(x + ts.width + 12, y + ts.height + 12), kCount, cv::FILLED);
            cv::putText(out, flash, cv::Point(x + 6, y + ts.height + 5), cv::FONT_HERSHEY_DUPLEX, font * 1.3,
                        cv::Scalar(16, 16, 16), 1, cv::LINE_AA);
        }
    }

    for (const auto& l : labels) {
        int base = 0;
        const cv::Size ts = cv::getTextSize(l.text, cv::FONT_HERSHEY_SIMPLEX, font, 1, &base);
        const int top = std::max(0, l.at.y - ts.height - 8);
        cv::rectangle(out, cv::Point(l.at.x, top), cv::Point(l.at.x + ts.width + 8, top + ts.height + 8), l.color, cv::FILLED);
        cv::putText(out, l.text, cv::Point(l.at.x + 4, top + ts.height + 3), cv::FONT_HERSHEY_SIMPLEX, font,
                    cv::Scalar(16, 16, 16), 1, cv::LINE_AA);
    }

    std::vector<uint8_t> buf;
    cv::imencode(".jpg", out, buf, {cv::IMWRITE_JPEG_QUALITY, pipeline_.jpegQuality});
    {
        std::lock_guard<std::mutex> lock(frameMu_);
        jpeg_ = std::move(buf);
        ++frameSeq_;
    }
    frameCv_.notify_all();
}

bool CameraSource::waitFrame(uint64_t& lastSeq, std::vector<uint8_t>& jpeg, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(frameMu_);
    // An idle camera simply times out, so the caller's loop never spins.
    frameCv_.wait_for(lock, timeout, [&] { return frameSeq_ != lastSeq && !jpeg_.empty(); });
    if (frameSeq_ == lastSeq || jpeg_.empty()) return false;
    lastSeq = frameSeq_;
    jpeg = jpeg_;
    return true;
}

bool CameraSource::latestFrame(uint64_t& lastSeq, std::vector<uint8_t>& jpeg) const {
    std::lock_guard<std::mutex> lock(frameMu_);
    if (frameSeq_ == lastSeq || jpeg_.empty()) return false;
    lastSeq = frameSeq_;
    jpeg = jpeg_;
    return true;
}

std::vector<uint8_t> CameraSource::snapshot(int maxWidth) const {
    cv::Mat frame;
    {
        std::lock_guard<std::mutex> lock(frameMu_);
        frame = lastFrame_;
    }
    std::vector<uint8_t> buf;
    if (frame.empty()) return buf;
    const double pa = pixelAspect_.load();
    const double shownWidth = frame.cols * pa;
    const double s = (maxWidth > 0 && shownWidth > maxWidth) ? maxWidth / shownWidth : 1.0;
    cv::Mat out = frame;
    if (pa != 1.0 || s != 1.0) {
        cv::resize(frame, out, cv::Size(std::max(1, static_cast<int>(std::round(frame.cols * pa * s))),
                                        std::max(1, static_cast<int>(std::round(frame.rows * s)))),
                   0, 0, cv::INTER_AREA);
    }
    cv::imencode(".jpg", out, buf, {cv::IMWRITE_JPEG_QUALITY, kSnapshotQuality});
    return buf;
}

}  // namespace ccplc
