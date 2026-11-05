// Host + NPU health for the Device Status page and the sidebar gauges.
#pragma once

#include <string>

#include "host_monitor.hpp"
#include "json.hpp"

namespace ccplc {

class Detector;

nlohmann::json npuCoresJson(const HostMonitor::Snapshot& snap);

// Compact live gauges (CPU, memory, NPU cores) — part of every /api/status poll.
nlohmann::json liveGauges(const HostMonitor::Snapshot& snap);

// Full Device Status payload.
nlohmann::json systemInfo(const Detector& detector, const HostMonitor::Snapshot& snap, const std::string& dataDir,
                          double uptimeSec);

}  // namespace ccplc
