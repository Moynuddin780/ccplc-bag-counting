// DX-M1 NPU detector shared by every camera.
//
// One dxrt::InferenceEngine bound to all NPU cores (NPU_ALL) is fed through RunAsync from a fixed
// pool of input buffers. The runtime callback only decodes the output tensor (cheap) and hands the
// result to the camera's own worker thread, so the NPU callback thread is never blocked by drawing
// or JPEG encoding — the same split DX-APP's async runners use.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "config.hpp"
#include "rate_meter.hpp"
#include "types.hpp"
#include "yolo_decoder.hpp"

namespace dxrt {
class InferenceEngine;
}

namespace ccplc {

struct InferenceResult {
    uint64_t generation = 0;
    uint64_t seq = 0;
    cv::Mat frame;  // full-resolution BGR frame the detections belong to
    std::vector<Detection> detections;
    double latencyMs = 0;
};

class DetectionSink {
public:
    virtual ~DetectionSink() = default;
    virtual void onInference(InferenceResult&& result) = 0;  // called on the runtime callback thread
};

class Detector {
public:
    enum class Submit { Ok, Busy, NotReady, Failed };

    struct Info {
        bool ready = false;
        std::string error;
        std::string modelPath, modelVersion, runtimeVersion, outputLayout, npuBound;
        int inputWidth = 0, inputHeight = 0, bufferCount = 0;
        std::vector<int64_t> outputShape;
    };

    struct Stats {
        int inflight = 0;
        double throughputFps = 0;
        double avgLatencyMs = 0;
        uint64_t completed = 0, failed = 0;
    };

    explicit Detector(const ModelSettings& settings);
    ~Detector();

    Detector(const Detector&) = delete;
    Detector& operator=(const Detector&) = delete;

    bool ready() const { return engine_ != nullptr; }
    const Info& info() const { return info_; }
    Stats stats() const;

    // Non-blocking: returns Busy when every input buffer is in flight (caller drops the frame).
    // pixelAspect > 1 stretches the frame horizontally first (anamorphic substreams); detections are
    // returned in the original frame's pixels either way.
    Submit submit(DetectionSink* sink, uint64_t generation, uint64_t seq, const cv::Mat& bgr, float pixelAspect = 1.f);

    // Wait until no job is in flight (shutdown). Returns false on timeout.
    bool drain(std::chrono::milliseconds timeout);

private:
    struct Job;
    void onOutput(Job* job, const std::vector<int64_t>& shape, const float* data);
    void releaseBuffer(int index);

    ModelSettings settings_;
    Info info_;
    OutputLayout layout_ = OutputLayout::Unknown;
    std::unique_ptr<dxrt::InferenceEngine> engine_;

    std::vector<std::vector<uint8_t>> buffers_;
    std::vector<int> freeBuffers_;
    int active_ = 0;  // submitted jobs whose result handler has not finished yet
    mutable std::mutex mu_;
    std::condition_variable drained_;
    std::mutex submitMu_;  // RunAsync is called from several camera threads

    std::atomic<uint64_t> completed_{0}, failed_{0};
    std::atomic<double> avgLatencyMs_{0};
    RateMeter throughput_;
};

}  // namespace ccplc
