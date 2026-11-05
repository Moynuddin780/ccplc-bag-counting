// Camera link checks: is the camera reachable, and how slow is the network path to it?
#pragma once

#include <algorithm>
#include <string>

namespace ccplc::net {

// TCP connect to the camera's RTSP port: the link's round-trip time, or why nothing answers.
struct Link {
    int rttMs = -1;       // < 0: not reachable
    std::string problem;  // operator-facing reason when not reachable
};
Link probeLink(const std::string& url, int timeoutMs);

// An RTSP open is ~6 round trips (TCP, OPTIONS, DESCRIBE twice for digest auth, SETUP, PLAY), so on a
// slow link (Wi-Fi bridge, mesh node, overloaded switch) the timeouts must grow with the round-trip time
// or every attempt is aborted half-way.
inline int openTimeoutMs(int baseMs, int rttMs) { return std::clamp(std::max(baseMs, 8000 + 14 * rttMs), baseMs, 90000); }
inline int readTimeoutMs(int baseMs, int rttMs) { return std::clamp(std::max(baseMs, 5000 + 5 * rttMs), baseMs, 30000); }

constexpr int kSlowLinkMs = 250;  // a wired camera answers in < 20 ms
std::string slowLinkNote(int rttMs);

}  // namespace ccplc::net
