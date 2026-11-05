// Live host + NPU health, sampled once per second for the sidebar gauges and Device Status.
//
// CPU usage / temperature / memory come from /proc and /sys. Per-core NPU utilisation comes from
// the DX-RT service (dxrtd) over its IPC channel — the same GET_USAGE request `dxtop` makes. That
// request is sent from a small child process (this binary started as `ccplc_server --npu-monitor`)
// so it has its own pid and never shares the IPC channel the inference engine uses in the server
// process. The child also reads per-core temperature / clock / voltage and prints one line per core
// every second; it is restarted if it dies and exits when the server exits.
#pragma once

#include <sys/types.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ccplc {

class HostMonitor {
public:
    struct NpuCore {
        int device = 0, core = 0;
        double usagePercent = -1;  // -1 = unknown (dxrtd not reachable)
        int temperatureC = 0, clockMhz = 0, voltageMv = 0;
    };

    struct Snapshot {
        double cpuPercent = 0;
        double cpuTempC = -1;  // -1 = no sensor
        int cpuCores = 0;
        double load1 = 0;
        unsigned long long memTotalMb = 0, memUsedMb = 0;
        double memPercent = 0;
        std::vector<NpuCore> npu;
        bool npuMonitorRunning = false;
    };

    HostMonitor();
    ~HostMonitor();

    HostMonitor(const HostMonitor&) = delete;
    HostMonitor& operator=(const HostMonitor&) = delete;

    void start();
    void stop();
    Snapshot snapshot() const;

    // Entry point of the `--npu-monitor` child process. Never returns normally.
    static int runNpuMonitorChild();

private:
    void samplerLoop();
    void npuLoop();
    bool spawnChild(int& readFd);
    bool wait(std::chrono::milliseconds d);  // false when stopping

    mutable std::mutex mu_;
    Snapshot snap_;
    std::atomic<bool> running_{false};
    std::mutex stopMu_;
    std::condition_variable stopCv_;
    std::thread sampler_, npu_;
    std::atomic<pid_t> child_{-1};
};

}  // namespace ccplc
