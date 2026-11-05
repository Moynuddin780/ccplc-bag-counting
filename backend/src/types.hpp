// Plain data types shared across the CCPLC backend.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ccplc {

using Point2 = std::array<float, 2>;  // normalised (0..1) image coordinates
using Zone = std::vector<Point2>;     // counting zone polygon, 3..8 corners

// The counting zone is a 3-D box standing on the belt: `zone` is its floor (the corners clicked on the
// belt) and `zoneTop` its roof, one corner above each floor corner. An empty roof is a flat zone.

// Counting line (tripwire), normalised. Bags are counted when they cross it towards the arrow side,
// i.e. the left-hand normal of p1→p2 in image coordinates (y down): a line drawn left→right counts
// bags moving down the picture.
struct CountLine {
    float x1 = 0.15f, y1 = 0.55f, x2 = 0.85f, y2 = 0.55f;
    bool set = false;
};

struct Detection {
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0;  // pixels
    float score = 0;
    int classId = 0;
};

struct CameraConfig {
    bool added = false;           // slot in use (cameras are added / removed from the dashboard)
    std::string name;             // e.g. "Loading Point 1"
    std::string location;
    bool enabled = true;          // false: pipeline stopped, configuration kept
    std::string source = "rtsp";  // "rtsp" | "video"
    std::string stream = "sub";   // which RTSP URL the live pipeline opens: "sub" | "main"
    std::string rtsp;             // main stream URL
    std::string substream;        // substream URL; empty = derived from the main stream
    std::string camUser = "admin";
    std::string camNote;
    std::string video;            // file in data/videos when source == "video"
    // Picture shape of the live feed: "auto" = match the main stream (fixes squeezed D1 substreams),
    // "native" = use pixels as delivered, or a fixed "16:9" / "4:3".
    std::string aspect = "auto";
    int rotate = 0;  // clockwise degrees applied right after decoding: 0 | 90 | 180 | 270
    float minConfidence = 0.40f;     // per-camera detection score threshold
    std::string countMode = "zone";  // "zone" | "line"
    Zone zone;
    Zone zoneTop;  // roof of the 3-D zone (same corner count as `zone`), empty = flat
    CountLine line;
    // LED / dot-matrix display settings, persisted for the IoT Display page.
    std::string displayIp, displayPort = "8899", displayProto = "TCP", displayContent = "TOTAL+REPLACED",
                refreshMs = "500";
};

// Live metrics of one camera pipeline, exposed by /api/status.
struct SourceStats {
    std::string state = "idle";  // idle | connecting | live | error
    std::string error;
    std::string kind;            // rtsp | video
    std::string streamUsed;      // sub | main | video
    std::string url;             // the URL actually opened, credentials masked
    std::string codec;
    int width = 0, height = 0;
    double pixelAspect = 1.0;    // horizontal stretch applied to reach the true picture shape
    double nominalFps = 0;       // what the stream/file advertises
    double captureFps = 0;       // frames decoded per second
    double inferFps = 0;         // NPU results per second
    double npuLatencyMs = 0;     // submit → result, averaged
    uint64_t submitted = 0, dropped = 0;
    int activeTracks = 0;
    int linkRttMs = -1;                 // TCP round trip to the camera at the last connect (-1: unknown)
    std::string decoder;                // "gpu" (GStreamer + VA-API) | "cpu" (FFmpeg)
    int procWidth = 0, procHeight = 0;  // size the pipeline works on (GPU-scaled frames are smaller)
    std::map<std::string, int> counts;  // bags counted since this pipeline (re)started
    std::string countMode = "zone";
    Zone zone;
    Zone zoneTop;
    CountLine line;
};

}  // namespace ccplc
