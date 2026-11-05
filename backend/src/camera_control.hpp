// Camera-side stream settings: read each stream's codec / resolution / frame rate and the resolutions
// the camera offers, and change a stream's resolution — so the operator never has to log in to the
// camera's own web page.
//
// Two protocols, picked automatically per camera:
//   * Hikvision ISAPI  (/ISAPI/Streaming/channels/N01 = main, N02 = sub), HTTP digest auth;
//   * ONVIF            (Media2, Media1 as a fallback) — Dahua, Uniview, Axis, most other brands.
//     Profile 1 is the main stream, profile 2 the substream. WS-Security UsernameToken auth, with the
//     camera's clock offset applied; HTTP digest is answered too when a camera asks for it.
// The camera address and credentials come from the RTSP URL (rtsp://user:password@host:554/…).
#pragma once

#include <string>
#include <vector>

#include "json.hpp"

namespace ccplc::camctl {

struct Resolution {
    int width = 0, height = 0;
};

struct StreamInfo {
    std::string id;     // "main" | "sub" | "third"
    std::string name;   // the camera's name for it (profile / channel)
    std::string codec;  // H264 | H265 | MJPEG …
    int width = 0, height = 0;
    double fps = 0;        // configured frame-rate limit
    int bitrateKbps = 0;   // configured bitrate limit
    std::vector<Resolution> resolutions;  // offered for this stream (current codec)
    std::string uri;       // RTSP URL the camera reports for it (no credentials), may be empty
    std::string token, encoderToken;  // protocol handles (ONVIF profile / encoder configuration)
};

struct CameraInfo {
    bool ok = false;
    std::string protocol;  // "isapi" | "onvif"
    std::string vendor, model;
    std::vector<StreamInfo> streams;
    std::string error;
};

struct SetResult {
    bool ok = false;
    int status = 200;  // HTTP status for the API reply
    std::string error;
    std::string note;  // e.g. "the camera restarts its stream"
};

// timeoutMs: per HTTP request (slow camera links need more).
CameraInfo readCamera(const std::string& rtspUrl, int timeoutMs);
SetResult setResolution(const std::string& rtspUrl, const std::string& stream, int width, int height, int timeoutMs);

nlohmann::json toJson(const CameraInfo& info);

// ---- parsing helpers, exposed for unit tests ----
struct Target {
    std::string host, user, password;
    int httpPort = 80;
    int isapiChannel = 1;  // from /Streaming/Channels/N01
};
Target targetFromRtsp(const std::string& rtspUrl);
std::vector<Resolution> isapiResolutions(const std::string& capabilitiesXml);  // paired opt lists
std::string digestAuthorization(const std::string& challenge, const std::string& method, const std::string& uri,
                                const std::string& user, const std::string& password, int nc, const std::string& cnonce);
std::string wsseDigest(const std::vector<uint8_t>& nonce, const std::string& created, const std::string& password);

}  // namespace ccplc::camctl
