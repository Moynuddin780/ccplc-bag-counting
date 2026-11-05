// One conveyor belt's video pipeline:
//
//   capture thread  RTSP substream / recorded file → grab every frame (keeps the decoder in sync),
//                   retrieve + submit only the frames the NPU will run (≤ max_infer_fps, ≤ N in flight)
//   NPU callback    → onInference() queues the result (never blocks the runtime)
//   worker thread   tracker + counting zone → session counts; draws + JPEG-encodes the preview only
//                   while someone is watching the MJPEG stream
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/core.hpp>

#include "config.hpp"
#include "detector.hpp"
#include "rate_meter.hpp"
#include "types.hpp"
#include "zone_counter.hpp"

namespace ccplc {

class CameraSource : public DetectionSink {
public:
    using CountListener = std::function<void(int belt, const std::string& className)>;

    CameraSource(int belt, const AppConfig& config, Detector& detector, CountListener onCount);
    ~CameraSource() override;

    CameraSource(const CameraSource&) = delete;
    CameraSource& operator=(const CameraSource&) = delete;

    // (Re)starts the pipeline. Per-pipeline counts and tracks start from zero; session totals are untouched.
    // Blocks until the previous capture thread has exited (up to the RTSP timeout).
    void start(const CameraConfig& camera, const std::string& videoDir);
    // Same, but on this source's control thread: returns at once (used by the HTTP API).
    void requestStart(const CameraConfig& camera, const std::string& videoDir);
    void stop();
    // Counting geometry and threshold, applied live (no restart, counts kept).
    void setCounting(const std::string& mode, const Zone& zone, const Zone& zoneTop, const CountLine& line,
                     float minConfidence);

    SourceStats stats() const;

    void addViewer() { ++viewers_; }
    void removeViewer() { --viewers_; }
    // Blocks until a preview frame newer than lastSeq exists. False on timeout.
    bool waitFrame(uint64_t& lastSeq, std::vector<uint8_t>& jpeg, std::chrono::milliseconds timeout);
    // Non-blocking: the newest preview frame if it is newer than lastSeq.
    bool latestFrame(uint64_t& lastSeq, std::vector<uint8_t>& jpeg) const;
    // Latest raw frame (no overlays), downscaled to maxWidth — for the counting-zone editor.
    std::vector<uint8_t> snapshot(int maxWidth) const;

    void onInference(InferenceResult&& result) override;

    // Live feed URL for a main-stream URL: Dahua/Imou subtype=0→1, /stream1→/stream2, Hikvision 101→102.
    static std::string deriveSubstream(const std::string& mainUrl);


private:
    void captureLoop(uint64_t generation, std::string target, std::string mainUrl, std::string aspect, int rotate,
                     bool isVideo);
    void controlLoop();
    void stopLocked();
    double resolveAspect(const std::string& setting, const std::string& target, const std::string& mainUrl, int w, int h);
    void workerLoop();
    void setState(uint64_t generation, const std::string& state, const std::string& error);
    bool sleepInterruptible(std::chrono::milliseconds duration);  // false if stopped meanwhile
    // `flash` (e.g. "+1 PCC") lights the zone up for a moment after a bag is counted.
    void render(const cv::Mat& frame, const std::vector<TrackView>& tracks, const Zone& zone, const Zone& zoneTop,
                const CountLine& line, const std::string& flash);
    std::string className(int classId) const;

    const int belt_;
    const PipelineSettings pipeline_;
    const ModelSettings model_;
    Detector& detector_;
    CountListener onCount_;

    // lifecycle: start/stop are serialised; requestStart hands the newest config to the control thread
    std::mutex lifecycleMu_;
    std::mutex ctlMu_;
    std::condition_variable ctlCv_;
    bool hasPending_ = false, ctlStop_ = false;
    CameraConfig pendingCfg_;
    std::string pendingDir_;
    std::thread control_;

    // capture
    std::atomic<uint64_t> generation_{0};
    std::atomic<bool> capturing_{false};
    std::thread capture_;
    std::mutex stopMu_;
    std::condition_variable stopCv_;
    std::atomic<int> inflight_{0};
    std::atomic<uint64_t> submitted_{0}, dropped_{0};
    RateMeter captureRate_, inferRate_;
    std::atomic<double> latencyMs_{0};

    // results → worker
    std::mutex queueMu_;
    std::condition_variable queueCv_;
    std::deque<InferenceResult> queue_;
    bool workerStop_ = false;
    std::thread worker_;
    uint64_t lastGeneration_ = 0, lastSeq_ = 0;  // worker thread only
    bool haveSeq_ = false;
    int64_t flashUntilMs_ = 0;  // worker thread only: count flash on the preview
    std::string flashLabel_;

    // status + tracker
    mutable std::mutex mu_;
    SourceStats stats_;
    ZoneCounter counter_;

    // preview
    mutable std::mutex frameMu_;
    std::condition_variable frameCv_;
    std::vector<uint8_t> jpeg_;
    uint64_t frameSeq_ = 0;
    cv::Mat lastFrame_;
    std::atomic<int> viewers_{0};
    std::atomic<float> pixelAspect_{1.f};
    std::atomic<float> minConfidence_{0.4f};
    double mainAspect_ = 0;  // capture thread only: main-stream width/height, probed once per start
    int linkRttMs_ = 0;      // capture thread only: round trip to the camera at the last connect
};

}  // namespace ccplc
