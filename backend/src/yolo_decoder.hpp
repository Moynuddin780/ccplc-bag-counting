// Decodes YOLO detection tensors produced by DX-COM compiled models.
//
//   end2end  [1, N, 6]          x1, y1, x2, y2, score, class   (NMS inside the model, e.g. yolov8s_ccplc.dxnn)
//   raw      [1, 4+nc, A]       cx, cy, w, h, class scores…    (Ultralytics YOLOv8/v11 head, NMS on CPU)
//   raw_t    [1, A, 4+nc]       same, anchors first
//
// Coordinates are in model-input pixels; the caller undoes the letterbox.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "types.hpp"

namespace ccplc {

enum class OutputLayout { Unknown, EndToEnd, Raw, RawTransposed };

std::string layoutName(OutputLayout layout);

// `forced` is the model.output_layout setting: "auto", "end2end" or "raw".
OutputLayout detectLayout(const std::vector<int64_t>& shape, int numClasses, const std::string& forced = "auto");

std::vector<Detection> decodeYolo(OutputLayout layout, const float* data, const std::vector<int64_t>& shape,
                                  int numClasses, float confThreshold, float nmsThreshold);

float iou(const Detection& a, const Detection& b);

// Class-aware non-maximum suppression; returns survivors sorted by score.
std::vector<Detection> nms(std::vector<Detection> dets, float iouThreshold);

}  // namespace ccplc
