// GStreamer capture with GPU decoding (Intel VA-API):
//
//   rtspsrc (TCP, video track only) ─┐
//   filesrc (recordings) ────────────┴─▶ decodebin (vah264dec / vah265dec ranked first)
//        ─▶ vapostproc ─▶ appsink   streams wider than maxWidth: scaled on the GPU to BGRx (same shape);
//                                    others: native NV12, converted on the CPU like FFmpeg does
//
// Decoding (and scaling of big streams) runs on the iGPU, so a 4–6 MP camera costs the CPU only the
// copy of a ≤1280 px frame. The decoded (native) size, frame rate and codec are reported as the stream's. Used when
// GstReader::init() finds a working VA-API device; otherwise the OpenCV/FFmpeg reader is used.
#pragma once

#include <memory>
#include <string>

#include <opencv2/core.hpp>

namespace ccplc {

class GstReader {
public:
    struct Options {
        std::string url;          // rtsp://… or a file path
        bool file = false;
        int openTimeoutMs = 10000;
        int readTimeoutMs = 10000;
        int maxWidth = 1280;      // GPU downscale above this width (0 = native)
        int latencyMs = 200;      // RTSP jitter buffer
    };

    // Once per process: gst_init, VA decoders ranked first, and a test pipeline on the GPU.
    // False (with the reason) when GStreamer or VA-API is not usable here.
    static bool init(std::string& why);
    static bool available();

    GstReader();
    ~GstReader();
    GstReader(const GstReader&) = delete;
    GstReader& operator=(const GstReader&) = delete;

    bool open(const Options& options, std::string& error);  // waits for the first frame
    bool grab();                    // next frame (≤ readTimeout); false on error / end of file
    bool retrieve(cv::Mat& bgr);    // the grabbed frame as BGR
    bool rewind();                  // recordings: back to the first frame
    bool atEnd() const;             // recording finished
    void close();

    int width() const;    // decoded (native) size
    int height() const;
    double fps() const;
    std::string codec() const;  // H264 / HEVC / …
    bool gpu() const;           // decoded on the GPU
    std::string lastError() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace ccplc
