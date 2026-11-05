// CCPLC backend entry point.
//
//   ccplc_server [--root DIR] [--config FILE] [--port N] [--host ADDR] [--static DIR]
//
// Startup: config → NPU detector → sessions → camera pipelines → HTTP API.
// SIGINT/SIGTERM (Ctrl+C, `docker stop`): stop HTTP → stop cameras → drain NPU jobs → save sessions.
#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <pthread.h>
#include <string>
#include <thread>

#include <opencv2/core.hpp>

#include "camera_manager.hpp"
#include "config.hpp"
#include "detector.hpp"
#ifdef CCPLC_HAVE_GSTREAMER
#include "gst_reader.hpp"
#endif
#include "host_monitor.hpp"
#include "http_server.hpp"
#include "log.hpp"
#include "session_manager.hpp"
#include "vessel_store.hpp"

namespace fs = std::filesystem;
using namespace ccplc;

namespace {

void usage() {
    std::cout << "CCPLC bag-count backend " << CCPLC_VERSION << "\n\n"
              << "usage: ccplc_server [options]\n"
              << "  --root DIR      base directory for relative paths (default: current directory)\n"
              << "  --config FILE   configuration file (default: <root>/config/ccplc.json)\n"
              << "  --host ADDR     listen address (default 0.0.0.0, env CCPLC_HOST)\n"
              << "  --port N        listen port (default 8000, env CCPLC_PORT)\n"
              << "  --static DIR    also serve the built frontend from DIR (env CCPLC_STATIC_DIR)\n"
              << "  --version       print the version\n"
              << "  -h, --help      this help\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--npu-monitor") return HostMonitor::runNpuMonitorChild();

    std::string root = fs::current_path().string();
    std::string configFile, host, staticDir;
    int port = 0;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << name << " needs a value\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--root") root = next("--root");
        else if (a == "--config") configFile = next("--config");
        else if (a == "--host") host = next("--host");
        else if (a == "--port") port = std::stoi(next("--port"));
        else if (a == "--static") staticDir = next("--static");
        else if (a == "--version") {
            std::cout << CCPLC_VERSION << "\n";
            return 0;
        } else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else {
            std::cerr << "unknown option " << a << "\n";
            usage();
            return 2;
        }
    }
    if (configFile.empty()) configFile = (fs::path(root) / "config" / "ccplc.json").string();

    // Block termination signals in every thread; one dedicated thread waits for them below.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    std::signal(SIGPIPE, SIG_IGN);  // a viewer closing its tab must not kill the server

    AppConfig config;
    try {
        config = AppConfig::load(root, configFile);
    } catch (const std::exception& e) {
        std::cerr << "configuration error: " << e.what() << "\n";
        return 2;
    }
    if (!host.empty()) config.server.host = host;
    if (port > 0) config.server.port = port;
    if (!staticDir.empty()) config.server.staticDir = fs::absolute(staticDir).lexically_normal().string();  // CLI: relative to cwd
    log::setLevel(config.server.logLevel);

    // RTSP over TCP: UDP packet loss on busy plant networks smears frames and breaks detection.
    // The socket I/O timeout must outlast the slowest camera link (see net::readTimeoutMs); a
    // dead stream is still detected by the per-camera read timeout. FFmpeg ≥ 5 (libavformat 59) calls it
    // "timeout" — in older versions that name means "listen as a server", so they keep "stimeout".
    const std::string build = cv::getBuildInformation();
    const size_t at = build.find("avformat:");
    const size_t paren = at == std::string::npos ? std::string::npos : build.find('(', at);
    const int avformatMajor = paren == std::string::npos ? 0 : std::atoi(build.c_str() + paren + 1);
    const std::string ffmpegOptions = "rtsp_transport;" + config.pipeline.rtspTransport + (avformatMajor >= 59 ? "|timeout;" : "|stimeout;") +
                                      std::to_string(std::max(config.pipeline.rtspTimeoutMs, 30000) * 1000LL);
    setenv("OPENCV_FFMPEG_CAPTURE_OPTIONS", ffmpegOptions.c_str(), 0);

#ifdef CCPLC_HAVE_GSTREAMER
    if (config.pipeline.capture != "ffmpeg") {
        std::string why;
        if (GstReader::init(why)) LOG_INFO("main", "GPU video decoding: on (GStreamer + VA-API, frames ≤ " << config.pipeline.gpuMaxWidth << " px)");
        else LOG_WARN("main", "GPU video decoding unavailable (" << why << ") — decoding on the CPU (FFmpeg)");
    }
#endif
    LOG_INFO("main", "CCPLC backend " << CCPLC_VERSION << " — root " << config.root << ", config "
                                      << (config.file.empty() ? "(defaults)" : config.file));
    const std::string dataDir = config.resolve(config.server.dataDir);
    std::error_code ec;
    fs::create_directories(dataDir, ec);

    ModelSettings model = config.model;
    model.path = config.resolve(model.path);

    int exitCode = 0;
    {
        Detector detector(model);
        if (!detector.ready()) LOG_WARN("main", "running WITHOUT detection: " << detector.info().error);

        SessionManager sessions(dataDir, config.pipeline.belts);
        CameraManager cameras(config, detector, sessions);
        VesselStore vessels(dataDir);
        HostMonitor monitor;
        monitor.start();
        HttpServer http(config, detector, cameras, sessions, vessels, monitor);

        std::thread signalThread([&] {
            int sig = 0;
            sigwait(&signals, &sig);
            LOG_INFO("main", "received " << (sig == SIGTERM ? "SIGTERM" : "SIGINT") << " — shutting down");
            http.stop();
        });

        cameras.startAll();
        if (!http.listen()) {
            exitCode = 1;
            pthread_kill(signalThread.native_handle(), SIGTERM);  // release the signal thread
        }
        signalThread.join();

        monitor.stop();
        cameras.stopAll();
        if (!detector.drain(std::chrono::seconds(5))) LOG_WARN("main", "NPU jobs still pending after 5 s");
        sessions.flush();
    }
    LOG_INFO("main", "stopped");
    return exitCode;
}
