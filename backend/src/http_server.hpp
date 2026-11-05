// REST API + MJPEG preview streams (cpp-httplib).
#pragma once

#include <atomic>
#include <chrono>
#include <memory>

#include "camera_manager.hpp"
#include "config.hpp"
#include "detector.hpp"
#include "host_monitor.hpp"
#include "session_manager.hpp"
#include "vessel_store.hpp"

namespace httplib {
class Server;
}

namespace ccplc {

class HttpServer {
public:
    HttpServer(const AppConfig& config, Detector& detector, CameraManager& cameras, SessionManager& sessions,
               VesselStore& vessels, HostMonitor& monitor);
    ~HttpServer();

    bool listen();  // blocks until stop()
    void stop();

private:
    void routes();
    double uptimeSec() const;

    const AppConfig& config_;
    Detector& detector_;
    CameraManager& cameras_;
    SessionManager& sessions_;
    VesselStore& vessels_;
    HostMonitor& monitor_;
    std::unique_ptr<httplib::Server> svr_;
    std::atomic<bool> stopping_{false};
    std::chrono::steady_clock::time_point started_;
};

}  // namespace ccplc
