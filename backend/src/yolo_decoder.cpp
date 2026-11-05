#include "yolo_decoder.hpp"

#include <algorithm>

namespace ccplc {

namespace {
constexpr int64_t kMaxEndToEndRows = 1000;  // end2end heads emit ≤ a few hundred boxes; raw heads emit thousands
}

std::string layoutName(OutputLayout layout) {
    switch (layout) {
        case OutputLayout::EndToEnd: return "end2end";
        case OutputLayout::Raw: return "raw";
        case OutputLayout::RawTransposed: return "raw_transposed";
        default: return "unknown";
    }
}

OutputLayout detectLayout(const std::vector<int64_t>& shape, int numClasses, const std::string& forced) {
    if (shape.size() < 2) return OutputLayout::Unknown;
    const int64_t last = shape.back();
    const int64_t prev = shape[shape.size() - 2];
    const int64_t channels = 4 + numClasses;

    const bool e2e = (last == 6 || last == 7) && prev <= kMaxEndToEndRows;
    if (forced == "end2end") return (last >= 6) ? OutputLayout::EndToEnd : OutputLayout::Unknown;
    if (forced != "raw" && e2e) return OutputLayout::EndToEnd;
    if (prev == channels) return OutputLayout::Raw;
    if (last == channels) return OutputLayout::RawTransposed;
    return OutputLayout::Unknown;
}

float iou(const Detection& a, const Detection& b) {
    const float ix1 = std::max(a.x1, b.x1), iy1 = std::max(a.y1, b.y1);
    const float ix2 = std::min(a.x2, b.x2), iy2 = std::min(a.y2, b.y2);
    const float inter = std::max(0.f, ix2 - ix1) * std::max(0.f, iy2 - iy1);
    const float areaA = std::max(0.f, a.x2 - a.x1) * std::max(0.f, a.y2 - a.y1);
    const float areaB = std::max(0.f, b.x2 - b.x1) * std::max(0.f, b.y2 - b.y1);
    const float uni = areaA + areaB - inter;
    return uni > 0.f ? inter / uni : 0.f;
}

std::vector<Detection> nms(std::vector<Detection> dets, float iouThreshold) {
    std::sort(dets.begin(), dets.end(), [](const Detection& a, const Detection& b) { return a.score > b.score; });
    std::vector<Detection> keep;
    std::vector<bool> removed(dets.size(), false);
    for (size_t i = 0; i < dets.size(); ++i) {
        if (removed[i]) continue;
        keep.push_back(dets[i]);
        for (size_t j = i + 1; j < dets.size(); ++j) {
            if (!removed[j] && dets[j].classId == dets[i].classId && iou(dets[i], dets[j]) > iouThreshold) {
                removed[j] = true;
            }
        }
    }
    return keep;
}

std::vector<Detection> decodeYolo(OutputLayout layout, const float* data, const std::vector<int64_t>& shape,
                                  int numClasses, float confThreshold, float nmsThreshold) {
    std::vector<Detection> dets;
    if (!data || shape.size() < 2) return dets;
    const int64_t d1 = shape[shape.size() - 2];
    const int64_t d2 = shape.back();

    if (layout == OutputLayout::EndToEnd) {
        for (int64_t r = 0; r < d1; ++r) {
            const float* row = data + r * d2;
            if (row[4] < confThreshold) continue;
            const int cls = static_cast<int>(row[5]);
            if (cls < 0 || (numClasses > 0 && cls >= numClasses)) continue;
            dets.push_back(Detection{row[0], row[1], row[2], row[3], row[4], cls});
        }
        return dets;
    }

    if (layout == OutputLayout::Raw || layout == OutputLayout::RawTransposed) {
        const bool channelsFirst = layout == OutputLayout::Raw;
        const int64_t anchors = channelsFirst ? d2 : d1;
        const int64_t channels = channelsFirst ? d1 : d2;
        const int classes = static_cast<int>(channels - 4);
        auto at = [&](int64_t c, int64_t a) { return channelsFirst ? data[c * anchors + a] : data[a * channels + c]; };

        for (int64_t a = 0; a < anchors; ++a) {
            int best = -1;
            float bestScore = confThreshold;
            for (int c = 0; c < classes; ++c) {
                const float s = at(4 + c, a);
                if (s > bestScore) {
                    bestScore = s;
                    best = c;
                }
            }
            if (best < 0) continue;
            const float cx = at(0, a), cy = at(1, a), w = at(2, a), h = at(3, a);
            dets.push_back(Detection{cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2, bestScore, best});
        }
        return nms(std::move(dets), nmsThreshold);
    }
    return dets;
}

}  // namespace ccplc
