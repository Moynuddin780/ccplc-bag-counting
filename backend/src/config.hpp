// Application configuration: config/ccplc.json, overridable by CCPLC_* environment variables.
#pragma once

#include <map>
#include <string>
#include <vector>

namespace ccplc {

struct ModelSettings {
    std::string path = "models/yolov8s_ccplc.dxnn";
    std::vector<std::string> classNames{"OpcBag", "PccBag"};
    // Detector class → product counted in a loading session ("PCC" / "OPC").
    std::map<std::string, std::string> classProduct{{"OpcBag", "OPC"}, {"PccBag", "PCC"}};
    float confThreshold = 0.40f;
    float nmsThreshold = 0.45f;
    std::string outputLayout = "auto";  // auto | end2end | raw
    std::string npuBound = "NPU_ALL";   // NPU_ALL | NPU_0 | NPU_1 | NPU_2 | NPU_01 | NPU_12 | NPU_02
    int bufferCount = 8;                // in-flight NPU jobs (≈ throughput × latency, 197 fps × 30 ms ≈ 6)
};

struct PipelineSettings {
    int belts = 5;
    double maxInferFps = 30.0;      // per camera; 5 × 30 = 150 fps stays under the NPU's ~197 fps
    int maxInflightPerCamera = 2;   // fairness between cameras + keeps results in order
    std::string rtspTransport = "tcp";  // tcp avoids the smeared frames caused by UDP packet loss
    std::string hwDecode = "none";  // none | any  (OpenCV FFMPEG hardware decode, falls back to CPU)
    // auto: GStreamer with GPU (VA-API) decoding when the GPU works here, else OpenCV/FFmpeg. ffmpeg: always CPU.
    std::string capture = "auto";
    int gpuMaxWidth = 1280;         // GPU decoding: frames wider than this are scaled down on the GPU (0 = never)
    int rtspTimeoutMs = 5000;
    int reconnectDelayMs = 3000;
    int streamMaxWidth = 1280;      // MJPEG preview width; detection always runs on the full frame
    int jpegQuality = 75;
    int trackTtlMs = 1500;          // forget a bag not seen for this long
    float trackMaxDistance = 0.15f; // max centre jump between results, fraction of the frame's long side
    int minHits = 2;                // detections needed before a bag can be counted
};

struct ServerSettings {
    std::string host = "0.0.0.0";
    int port = 8000;
    std::string dataDir = "data";
    std::string staticDir;          // optional: serve the built frontend from here
    int minThreads = 16;
    int maxThreads = 128;           // each open MJPEG viewer holds one thread
    int maxUploadMb = 4096;
    std::string logLevel = "info";
};

struct AppConfig {
    std::string root;  // base directory for relative paths
    std::string file;  // config file that was loaded ("" = defaults)
    ModelSettings model;
    PipelineSettings pipeline;
    ServerSettings server;

    // Loads `file` (missing file = defaults), then applies CCPLC_* environment overrides.
    static AppConfig load(const std::string& root, const std::string& file);

    std::string resolve(const std::string& path) const;  // relative → root/path
};

}  // namespace ccplc
