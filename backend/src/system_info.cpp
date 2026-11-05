#include "system_info.hpp"

#include <sys/statvfs.h>
#include <unistd.h>

#include <cmath>

#include "detector.hpp"

using json = nlohmann::json;

namespace ccplc {

namespace {

double round1(double v) { return std::round(v * 10.0) / 10.0; }

json disk(const std::string& path) {
    struct statvfs st{};
    if (statvfs(path.c_str(), &st) != 0) return json::object();
    const double total = static_cast<double>(st.f_blocks) * st.f_frsize;
    const double avail = static_cast<double>(st.f_bavail) * st.f_frsize;
    return {{"totalGb", round1(total / 1e9)}, {"freeGb", round1(avail / 1e9)},
            {"usedPercent", total > 0 ? round1(100.0 * (1.0 - avail / total)) : 0.0}};
}

}  // namespace

json npuCoresJson(const HostMonitor::Snapshot& snap) {
    json cores = json::array();
    for (const auto& c : snap.npu) {
        cores.push_back({{"device", c.device}, {"core", c.core},
                         {"usagePercent", c.usagePercent < 0 ? json(nullptr) : json(c.usagePercent)},
                         {"temperatureC", c.temperatureC}, {"clockMhz", c.clockMhz}, {"voltageMv", c.voltageMv}});
    }
    return cores;
}

json liveGauges(const HostMonitor::Snapshot& snap) {
    return {{"cpuPercent", snap.cpuPercent},
            {"cpuTempC", snap.cpuTempC < 0 ? json(nullptr) : json(snap.cpuTempC)},
            {"memPercent", snap.memPercent},
            {"npuCores", npuCoresJson(snap)}};
}

json systemInfo(const Detector& detector, const HostMonitor::Snapshot& snap, const std::string& dataDir,
                double uptimeSec) {
    const auto& info = detector.info();
    const auto stats = detector.stats();
    char host[256] = {0};
    gethostname(host, sizeof(host) - 1);

    return {
        {"version", CCPLC_VERSION},
        {"hostname", host},
        {"uptimeSec", static_cast<long long>(uptimeSec)},
        {"cpu", {{"usedPercent", snap.cpuPercent}, {"temperatureC", snap.cpuTempC < 0 ? json(nullptr) : json(snap.cpuTempC)},
                 {"cores", snap.cpuCores}, {"load1", snap.load1}}},
        {"memory", {{"totalMb", snap.memTotalMb}, {"usedMb", snap.memUsedMb}, {"usedPercent", snap.memPercent}}},
        {"disk", disk(dataDir)},
        {"npu",
         {{"ready", info.ready}, {"error", info.error}, {"runtimeVersion", info.runtimeVersion},
          {"modelVersion", info.modelVersion}, {"bound", info.npuBound}, {"inflight", stats.inflight},
          {"bufferCount", info.bufferCount}, {"throughputFps", round1(stats.throughputFps)},
          {"avgLatencyMs", round1(stats.avgLatencyMs)}, {"completed", stats.completed}, {"failed", stats.failed},
          {"monitor", snap.npuMonitorRunning}, {"cores", npuCoresJson(snap)}}},
    };
}

}  // namespace ccplc
