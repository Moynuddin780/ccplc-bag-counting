#include "detector.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <sstream>

#include <dxrt/dxrt_api.h>
#include <opencv2/imgproc.hpp>

#include "log.hpp"

namespace fs = std::filesystem;

namespace ccplc {

struct Detector::Job {
    DetectionSink* sink;
    uint64_t generation;
    uint64_t seq;
    cv::Mat frame;
    float scaleX, scaleY;
    int padX, padY;
    int bufIndex;
    std::chrono::steady_clock::time_point submittedAt;
};

namespace {

uint32_t boundFromName(const std::string& name) {
    using B = dxrt::InferenceOption::BOUND_OPTION;
    if (name == "NPU_0") return B::NPU_0;
    if (name == "NPU_1") return B::NPU_1;
    if (name == "NPU_2") return B::NPU_2;
    if (name == "NPU_01") return B::NPU_01;
    if (name == "NPU_12") return B::NPU_12;
    if (name == "NPU_02") return B::NPU_02;
    return B::NPU_ALL;
}

// "3.3.2" / "v7" → {3,3,2} / {7}
std::vector<int> versionNumbers(const std::string& v) {
    std::vector<int> out;
    int cur = -1;
    for (char c : v) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            cur = (cur < 0 ? 0 : cur * 10) + (c - '0');
        } else if (cur >= 0) {
            out.push_back(cur);
            cur = -1;
        }
    }
    if (cur >= 0) out.push_back(cur);
    return out;
}

bool versionAtLeast(const std::string& have, const std::string& need) {
    const auto a = versionNumbers(have), b = versionNumbers(need);
    for (size_t i = 0; i < std::max(a.size(), b.size()); ++i) {
        const int x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
        if (x != y) return x > y;
    }
    return true;
}

std::string shapeString(const std::vector<int64_t>& shape) {
    std::ostringstream s;
    s << '[';
    for (size_t i = 0; i < shape.size(); ++i) s << (i ? ", " : "") << shape[i];
    return s.str() + ']';
}

}  // namespace

Detector::Detector(const ModelSettings& settings) : settings_(settings) {
    info_.modelPath = settings.path;
    info_.npuBound = settings.npuBound;
    info_.bufferCount = settings.bufferCount;
    try {
        info_.runtimeVersion = dxrt::Configuration::GetInstance().GetVersion();
    } catch (...) {
    }

    if (!fs::is_regular_file(settings.path)) {
        info_.error = "model file not found: " + settings.path;
        LOG_ERROR("detector", info_.error);
        return;
    }

    try {
        dxrt::InferenceOption option;
        option.boundOption = boundFromName(settings.npuBound);
        option.bufferCount = settings.bufferCount;
        auto engine = std::make_unique<dxrt::InferenceEngine>(settings.path, option);

        // Same compatibility rule as DX-APP's minversionforRTandCompiler().
        info_.modelVersion = engine->GetModelVersion();
        if (!versionAtLeast(info_.runtimeVersion, "3.0.0") || !versionAtLeast(info_.modelVersion, "v7")) {
            info_.error = "model/runtime version mismatch (runtime " + info_.runtimeVersion + ", model " +
                          info_.modelVersion + "): recompile the model with DX-COM";
            LOG_ERROR("detector", info_.error);
            return;
        }

        const auto inputs = engine->GetInputs();
        if (inputs.empty()) throw std::runtime_error("model has no inputs");
        const auto& inShape = inputs.front().shape();
        // DX-COM detection models take NHWC uint8 RGB: [1, H, W, 3].
        if (inShape.size() != 4 || inShape[3] != 3 || inputs.front().type() != dxrt::DataType::UINT8) {
            throw std::runtime_error("unsupported input " + shapeString(inShape) + " (expected uint8 NHWC [1,H,W,3])");
        }
        info_.inputHeight = static_cast<int>(inShape[1]);
        info_.inputWidth = static_cast<int>(inShape[2]);

        const auto outputs = engine->GetOutputs();
        if (outputs.empty()) throw std::runtime_error("model has no outputs");
        info_.outputShape = outputs.front().shape();
        if (outputs.front().type() != dxrt::DataType::FLOAT) throw std::runtime_error("output tensor is not float32");
        layout_ = detectLayout(info_.outputShape, static_cast<int>(settings.classNames.size()), settings.outputLayout);
        info_.outputLayout = layoutName(layout_);
        if (layout_ == OutputLayout::Unknown) {
            throw std::runtime_error("cannot decode output " + shapeString(info_.outputShape) + " with " +
                                     std::to_string(settings.classNames.size()) +
                                     " classes — check model.class_names / model.output_layout");
        }

        engine->RegisterCallback([this](dxrt::TensorPtrs& outs, void* userArg) -> int {
            auto* job = static_cast<Job*>(userArg);
            if (!job) return 0;
            if (outs.empty() || !outs.front()) {
                onOutput(job, {}, nullptr);
            } else {
                onOutput(job, outs.front()->shape(), static_cast<const float*>(outs.front()->data()));
            }
            return 0;
        });

        const size_t bytes = static_cast<size_t>(info_.inputWidth) * info_.inputHeight * 3;
        buffers_.assign(settings.bufferCount, std::vector<uint8_t>(bytes));
        for (int i = settings.bufferCount - 1; i >= 0; --i) freeBuffers_.push_back(i);
        engine_ = std::move(engine);
        info_.ready = true;

        LOG_INFO("detector", "model " << settings.path << " (compiler " << info_.modelVersion << ", DX-RT "
                                      << info_.runtimeVersion << ")");
        LOG_INFO("detector", "input " << info_.inputWidth << "x" << info_.inputHeight << " uint8 NHWC, output "
                                      << shapeString(info_.outputShape) << " → " << info_.outputLayout << ", "
                                      << settings.npuBound << ", " << settings.bufferCount << " buffers");
    } catch (const std::exception& e) {
        info_.error = std::string("NPU engine failed: ") + e.what();
        LOG_ERROR("detector", info_.error);
        engine_.reset();
    }
}

Detector::~Detector() {
    if (!drain(std::chrono::seconds(5))) LOG_WARN("detector", "NPU jobs still in flight at shutdown");
    engine_.reset();
}

Detector::Stats Detector::stats() const {
    Stats s;
    {
        std::lock_guard<std::mutex> lock(mu_);
        s.inflight = active_;
    }
    s.throughputFps = throughput_.rate();
    s.avgLatencyMs = avgLatencyMs_.load();
    s.completed = completed_.load();
    s.failed = failed_.load();
    return s;
}

Detector::Submit Detector::submit(DetectionSink* sink, uint64_t generation, uint64_t seq, const cv::Mat& bgr,
                                  float pixelAspect) {
    if (!engine_) return Submit::NotReady;
    if (bgr.empty()) return Submit::Failed;

    int idx = -1;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (freeBuffers_.empty()) return Submit::Busy;
        idx = freeBuffers_.back();
        freeBuffers_.pop_back();
        ++active_;
    }

    // Centred letterbox + BGR→RGB straight into the NPU input buffer (DX-APP LetterboxPreprocessor).
    const int W = info_.inputWidth, H = info_.inputHeight;
    const float aspect = pixelAspect > 0.f ? pixelAspect : 1.f;
    const float shownWidth = bgr.cols * aspect;  // width once square pixels are restored
    const float scale = std::min(static_cast<float>(W) / shownWidth, static_cast<float>(H) / bgr.rows);
    const int nw = std::max(1, std::min(W, static_cast<int>(std::round(shownWidth * scale))));
    const int nh = std::max(1, std::min(H, static_cast<int>(std::round(bgr.rows * scale))));
    const int padX = (W - nw) / 2, padY = (H - nh) / 2;

    cv::Mat input(H, W, CV_8UC3, buffers_[idx].data());
    input.setTo(cv::Scalar(114, 114, 114));
    cv::Mat resized;
    cv::resize(bgr, resized, cv::Size(nw, nh), 0, 0, cv::INTER_LINEAR);
    cv::Mat roi = input(cv::Rect(padX, padY, nw, nh));
    cv::cvtColor(resized, roi, cv::COLOR_BGR2RGB);

    auto* job = new Job{sink, generation, seq, bgr, static_cast<float>(nw) / bgr.cols, static_cast<float>(nh) / bgr.rows,
                        padX, padY, idx, std::chrono::steady_clock::now()};
    int rc = -1;
    try {
        std::lock_guard<std::mutex> lock(submitMu_);
        rc = engine_->RunAsync(buffers_[idx].data(), job);
    } catch (const std::exception& e) {
        LOG_ERROR("detector", "RunAsync failed: " << e.what());
        rc = -1;
    }
    if (rc < 0) {
        delete job;
        releaseBuffer(idx);
        {
            std::lock_guard<std::mutex> lock(mu_);
            --active_;
        }
        drained_.notify_all();
        ++failed_;
        return Submit::Failed;
    }
    return Submit::Ok;
}

void Detector::releaseBuffer(int index) {
    std::lock_guard<std::mutex> lock(mu_);
    freeBuffers_.push_back(index);
}

void Detector::onOutput(Job* rawJob, const std::vector<int64_t>& shape, const float* data) {
    std::unique_ptr<Job> job(rawJob);
    InferenceResult result;
    result.generation = job->generation;
    result.seq = job->seq;
    result.frame = job->frame;

    try {
        if (data) {
            auto dets = decodeYolo(layout_, data, shape, static_cast<int>(settings_.classNames.size()),
                                   settings_.confThreshold, settings_.nmsThreshold);
            const float maxW = static_cast<float>(job->frame.cols), maxH = static_cast<float>(job->frame.rows);
            for (auto& d : dets) {
                d.x1 = std::clamp((d.x1 - job->padX) / job->scaleX, 0.f, maxW);
                d.y1 = std::clamp((d.y1 - job->padY) / job->scaleY, 0.f, maxH);
                d.x2 = std::clamp((d.x2 - job->padX) / job->scaleX, 0.f, maxW);
                d.y2 = std::clamp((d.y2 - job->padY) / job->scaleY, 0.f, maxH);
                if (d.x2 - d.x1 >= 2.f && d.y2 - d.y1 >= 2.f) result.detections.push_back(d);
            }
        } else {
            ++failed_;
        }
    } catch (const std::exception& e) {
        LOG_ERROR("detector", "output decode failed: " << e.what());
        ++failed_;
    }

    // The input buffer is free as soon as the output is decoded.
    releaseBuffer(job->bufIndex);

    result.latencyMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - job->submittedAt).count();
    avgLatencyMs_ = avgLatencyMs_.load() * 0.9 + result.latencyMs * 0.1;
    ++completed_;
    throughput_.tick();

    try {
        if (job->sink) job->sink->onInference(std::move(result));
    } catch (const std::exception& e) {
        LOG_ERROR("detector", "result handler failed: " << e.what());
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        --active_;
    }
    drained_.notify_all();
}

bool Detector::drain(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mu_);
    return drained_.wait_for(lock, timeout, [this] { return active_ == 0; });
}

}  // namespace ccplc
