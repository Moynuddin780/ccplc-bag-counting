#include "config.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "json.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace ccplc {

namespace {

template <typename T>
void read(const json& j, const char* key, T& out) {
    if (j.contains(key) && !j.at(key).is_null()) out = j.at(key).get<T>();
}

void envString(const char* name, std::string& out) {
    if (const char* v = std::getenv(name); v && *v) out = v;
}

void envInt(const char* name, int& out) {
    if (const char* v = std::getenv(name); v && *v) out = std::stoi(v);
}

void envDouble(const char* name, double& out) {
    if (const char* v = std::getenv(name); v && *v) out = std::stod(v);
}

}  // namespace

AppConfig AppConfig::load(const std::string& root, const std::string& file) {
    AppConfig cfg;
    cfg.root = fs::absolute(root).lexically_normal().string();

    if (!file.empty() && fs::exists(file)) {
        std::ifstream in(file);
        json j;
        try {
            in >> j;
        } catch (const std::exception& e) {
            throw std::runtime_error("invalid JSON in " + file + ": " + e.what());
        }
        cfg.file = file;

        if (j.contains("model")) {
            const auto& m = j["model"];
            read(m, "path", cfg.model.path);
            read(m, "class_names", cfg.model.classNames);
            read(m, "class_product", cfg.model.classProduct);
            read(m, "conf_threshold", cfg.model.confThreshold);
            read(m, "nms_threshold", cfg.model.nmsThreshold);
            read(m, "output_layout", cfg.model.outputLayout);
            read(m, "npu_bound", cfg.model.npuBound);
            read(m, "buffer_count", cfg.model.bufferCount);
        }
        if (j.contains("pipeline")) {
            const auto& p = j["pipeline"];
            read(p, "belts", cfg.pipeline.belts);
            read(p, "max_infer_fps", cfg.pipeline.maxInferFps);
            read(p, "max_inflight_per_camera", cfg.pipeline.maxInflightPerCamera);
            read(p, "rtsp_transport", cfg.pipeline.rtspTransport);
            read(p, "hw_decode", cfg.pipeline.hwDecode);
            read(p, "capture", cfg.pipeline.capture);
            read(p, "gpu_max_width", cfg.pipeline.gpuMaxWidth);
            read(p, "rtsp_timeout_ms", cfg.pipeline.rtspTimeoutMs);
            read(p, "reconnect_delay_ms", cfg.pipeline.reconnectDelayMs);
            read(p, "stream_max_width", cfg.pipeline.streamMaxWidth);
            read(p, "jpeg_quality", cfg.pipeline.jpegQuality);
            read(p, "track_ttl_ms", cfg.pipeline.trackTtlMs);
            read(p, "track_max_distance", cfg.pipeline.trackMaxDistance);
            read(p, "min_hits", cfg.pipeline.minHits);
        }
        if (j.contains("server")) {
            const auto& s = j["server"];
            read(s, "host", cfg.server.host);
            read(s, "port", cfg.server.port);
            read(s, "data_dir", cfg.server.dataDir);
            read(s, "static_dir", cfg.server.staticDir);
            read(s, "min_threads", cfg.server.minThreads);
            read(s, "max_threads", cfg.server.maxThreads);
            read(s, "max_upload_mb", cfg.server.maxUploadMb);
            read(s, "log_level", cfg.server.logLevel);
        }
    }

    envString("CCPLC_HOST", cfg.server.host);
    envInt("CCPLC_PORT", cfg.server.port);
    envString("CCPLC_DATA_DIR", cfg.server.dataDir);
    envString("CCPLC_STATIC_DIR", cfg.server.staticDir);
    envString("CCPLC_LOG_LEVEL", cfg.server.logLevel);
    envString("CCPLC_MODEL_PATH", cfg.model.path);
    envString("CCPLC_NPU_BOUND", cfg.model.npuBound);
    envString("CCPLC_RTSP_TRANSPORT", cfg.pipeline.rtspTransport);
    envString("CCPLC_HW_DECODE", cfg.pipeline.hwDecode);
    envString("CCPLC_CAPTURE", cfg.pipeline.capture);
    envDouble("CCPLC_MAX_INFER_FPS", cfg.pipeline.maxInferFps);

    // Initial number of belt / camera slots; more are created whenever a belt or camera is added.
    if (cfg.pipeline.belts < 1) throw std::runtime_error("pipeline.belts must be at least 1");
    if (cfg.model.bufferCount < 1) throw std::runtime_error("model.buffer_count must be >= 1");
    if (cfg.pipeline.maxInflightPerCamera < 1) throw std::runtime_error("pipeline.max_inflight_per_camera must be >= 1");
    if (cfg.pipeline.maxInferFps <= 0) throw std::runtime_error("pipeline.max_infer_fps must be > 0");
    return cfg;
}

std::string AppConfig::resolve(const std::string& path) const {
    if (path.empty()) return path;
    fs::path p(path);
    return (p.is_absolute() ? p : fs::path(root) / p).lexically_normal().string();
}

}  // namespace ccplc
