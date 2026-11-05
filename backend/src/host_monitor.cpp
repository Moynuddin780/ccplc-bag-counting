#include "host_monitor.hpp"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

#include <dxrt/dxrt_api.h>
#include <dxrt/ipc_wrapper/ipc_client_wrapper.h>
#include <dxrt/ipc_wrapper/ipc_message.h>

#include "log.hpp"

extern char** environ;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace ccplc {

namespace {

double round1(double v) { return std::round(v * 10.0) / 10.0; }

std::string readTrim(const fs::path& p) {
    std::ifstream in(p);
    std::string s;
    std::getline(in, s);
    return s;
}

// x86: x86_pkg_temp / coretemp "Package id 0"; ARM (RK3588 …): soc / cpu thermal zones.
double cpuTemperature() {
    std::error_code ec;
    double best = -1;
    int bestRank = 99;
    for (const auto& z : fs::directory_iterator("/sys/class/thermal", ec)) {
        const std::string name = z.path().filename().string();
        if (name.rfind("thermal_zone", 0) != 0) continue;
        const std::string type = readTrim(z.path() / "type");
        int rank = type == "x86_pkg_temp" ? 0
                   : (type.find("soc") != std::string::npos || type.find("cpu") != std::string::npos) ? 1
                   : type == "acpitz" ? 5 : 3;
        const std::string raw = readTrim(z.path() / "temp");
        if (raw.empty()) continue;
        const double t = std::atof(raw.c_str()) / 1000.0;
        if (t <= 0 || t > 150) continue;
        if (rank < bestRank || (rank == bestRank && t > best)) {
            best = t;
            bestRank = rank;
        }
    }
    return best;
}

}  // namespace

HostMonitor::HostMonitor() = default;

HostMonitor::~HostMonitor() { stop(); }

void HostMonitor::start() {
    if (running_.exchange(true)) return;
    sampler_ = std::thread(&HostMonitor::samplerLoop, this);
    npu_ = std::thread(&HostMonitor::npuLoop, this);
}

void HostMonitor::stop() {
    {
        std::lock_guard<std::mutex> lock(stopMu_);
        if (!running_.exchange(false)) return;
    }
    stopCv_.notify_all();
    const pid_t c = child_.load();
    if (c > 0) kill(c, SIGTERM);  // unblocks the reader (EOF)
    if (sampler_.joinable()) sampler_.join();
    if (npu_.joinable()) npu_.join();
}

bool HostMonitor::wait(std::chrono::milliseconds d) {
    std::unique_lock<std::mutex> lock(stopMu_);
    stopCv_.wait_for(lock, d, [this] { return !running_.load(); });
    return running_.load();
}

HostMonitor::Snapshot HostMonitor::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return snap_;
}

void HostMonitor::samplerLoop() {
    unsigned long long prevIdle = 0, prevTotal = 0;
    const int cores = static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
    do {
        unsigned long long user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
        {
            std::ifstream in("/proc/stat");
            std::string cpu;
            in >> cpu >> user >> nice >> sys >> idle >> iowait >> irq >> softirq >> steal;
        }
        const unsigned long long idleAll = idle + iowait;
        const unsigned long long total = user + nice + sys + idleAll + irq + softirq + steal;
        const double dTotal = static_cast<double>(total - prevTotal), dIdle = static_cast<double>(idleAll - prevIdle);
        const double cpu = (prevTotal && dTotal > 0) ? 100.0 * (1.0 - dIdle / dTotal) : 0.0;
        prevTotal = total;
        prevIdle = idleAll;

        unsigned long long memTotal = 0, memAvail = 0;
        {
            std::ifstream in("/proc/meminfo");
            std::string key, unit;
            unsigned long long v = 0;
            while (in >> key >> v >> unit) {
                if (key == "MemTotal:") memTotal = v;
                else if (key == "MemAvailable:") memAvail = v;
            }
        }
        double load1 = 0;
        {
            std::ifstream in("/proc/loadavg");
            in >> load1;
        }
        const double temp = cpuTemperature();

        std::lock_guard<std::mutex> lock(mu_);
        snap_.cpuPercent = round1(cpu);
        snap_.cpuTempC = temp >= 0 ? round1(temp) : -1;
        snap_.cpuCores = cores;
        snap_.load1 = load1;
        snap_.memTotalMb = memTotal / 1024;
        snap_.memUsedMb = (memTotal - memAvail) / 1024;
        snap_.memPercent = memTotal ? round1(100.0 * (memTotal - memAvail) / memTotal) : 0;
    } while (wait(1000ms));
}

bool HostMonitor::spawnChild(int& readFd) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return false;

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // The server blocks SIGINT/SIGTERM in all threads and ignores SIGPIPE; give the child defaults.
    sigset_t none, defaults;
    sigemptyset(&none);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGTERM);
    sigaddset(&defaults, SIGINT);
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);

    char arg0[] = "ccplc_server";
    char arg1[] = "--npu-monitor";
    char* argv[] = {arg0, arg1, nullptr};
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, "/proc/self/exe", &actions, &attr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        LOG_WARN("monitor", "cannot start the NPU monitor: " << std::strerror(rc));
        return false;
    }
    child_ = pid;
    readFd = fds[0];
    return true;
}

void HostMonitor::npuLoop() {
    while (running_) {
        int fd = -1;
        if (!spawnChild(fd)) {
            if (!wait(10s)) break;
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            snap_.npuMonitorRunning = true;
        }
        FILE* in = fdopen(fd, "r");
        char line[256];
        std::vector<NpuCore> cycle;
        while (in && fgets(line, sizeof(line), in)) {
            NpuCore c;
            double usage = -1;
            if (std::sscanf(line, "NPU %d %d %lf %d %d %d", &c.device, &c.core, &usage, &c.temperatureC, &c.clockMhz,
                            &c.voltageMv) == 6) {
                c.usagePercent = usage < 0 ? -1 : round1(std::min(100.0, usage));
                cycle.push_back(c);
            } else if (std::strncmp(line, "END", 3) == 0) {
                std::lock_guard<std::mutex> lock(mu_);
                snap_.npu = cycle;
                cycle.clear();
            }
        }
        if (in) fclose(in);
        const pid_t c = child_.exchange(-1);
        if (c > 0) waitpid(c, nullptr, 0);
        {
            std::lock_guard<std::mutex> lock(mu_);
            snap_.npuMonitorRunning = false;
        }
        if (running_) LOG_WARN("monitor", "NPU monitor exited — restarting in 5 s");
        if (!wait(5s)) break;
    }
}

int HostMonitor::runNpuMonitorChild() {
    prctl(PR_SET_PDEATHSIG, SIGTERM);  // never outlive the server
    const pid_t parent = getppid();
    std::unique_ptr<dxrt::IPCClientWrapper> ipc;
    try {
        ipc = std::make_unique<dxrt::IPCClientWrapper>(dxrt::IPCDefaultType(), getpid());
        ipc->Initialize(false);
    } catch (...) {
        ipc.reset();  // no dxrtd: report temperatures only
    }

    while (getppid() == parent) {
        int devices = 0;
        try {
            devices = dxrt::DeviceStatus::GetDeviceCount();
        } catch (...) {
            devices = 0;
        }
        for (int dev = 0; dev < devices; ++dev) {
            try {
                auto st = dxrt::DeviceStatus::GetCurrentStatus(dev);
                for (int core = 0; core < 3; ++core) {
                    double usage = -1;
                    if (ipc) {
                        try {
                            dxrt::IPCClientMessage req;
                            dxrt::IPCServerMessage res;
                            req.code = dxrt::REQUEST_CODE::GET_USAGE;
                            req.deviceId = static_cast<uint32_t>(dev);
                            req.data = static_cast<uint64_t>(core);
                            req.pid = getpid();
                            ipc->SendToServer(res, req);
                            if (res.result == 0) usage = static_cast<double>(res.data) / 10.0;  // per-mille, as dxtop
                        } catch (...) {
                        }
                    }
                    std::printf("NPU %d %d %.1f %d %u %u\n", dev, core, usage, st.GetTemperature(core),
                                st.GetNpuClock(core), st.GetNpuVoltage(core));
                }
            } catch (...) {
            }
        }
        std::printf("END\n");
        if (std::fflush(stdout) != 0) return 0;  // server gone
        sleep(1);
    }
    return 0;
}

}  // namespace ccplc
