#include "http_server.hpp"

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <future>
#include <set>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#include "file_util.hpp"
#include "camera_control.hpp"
#include "link_probe.hpp"
#include "httplib.h"
#include "log.hpp"
#include "system_info.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace ccplc {

namespace {

constexpr int kSnapshotWidth = 1280;
const char* kJson = "application/json";

void sendJson(httplib::Response& res, int status, const json& body) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(body.dump(), kJson);
}

void sendError(httplib::Response& res, int status, const std::string& message) {
    sendJson(res, status, json{{"error", message}});
}

bool parseBody(const httplib::Request& req, httplib::Response& res, json& out) {
    out = json::parse(req.body.empty() ? "{}" : req.body, nullptr, false);
    if (out.is_discarded()) {
        sendError(res, 400, "request body is not valid JSON");
        return false;
    }
    return true;
}

int beltOf(const httplib::Request& req) {
    try {
        return std::stoi(req.matches[1]);
    } catch (...) {
        return -1;
    }
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

std::string sanitizeFileName(const std::string& name) {
    std::string base = fs::path(name).filename().string();
    std::string out;
    for (char c : base) out += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '_';
    while (!out.empty() && out[0] == '.') out.erase(0, 1);
    return out.empty() ? "video.mp4" : out.substr(0, 200);
}

bool isVideoFile(const std::string& name) {
    static const char* kExt[] = {".mp4", ".mkv", ".avi", ".mov", ".m4v", ".ts", ".webm", ".h264", ".h265", ".hevc"};
    const std::string ext = lower(fs::path(name).extension().string());
    return std::any_of(std::begin(kExt), std::end(kExt), [&](const char* e) { return ext == e; });
}

std::string base64(const std::vector<uint8_t>& in) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const uint32_t v = (in[i] << 16) | (in[i + 1] << 8) | in[i + 2];
        out += T[v >> 18];
        out += T[(v >> 12) & 63];
        out += T[(v >> 6) & 63];
        out += T[v & 63];
    }
    if (i < in.size()) {
        const uint32_t v = (in[i] << 16) | (i + 1 < in.size() ? in[i + 1] << 8 : 0);
        out += T[v >> 18];
        out += T[(v >> 12) & 63];
        out += i + 1 < in.size() ? T[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

std::string fourcc(double v) {
    const int f = static_cast<int>(v);
    std::string s;
    for (int i = 0; i < 4; ++i) {
        const char c = static_cast<char>((f >> (8 * i)) & 0xFF);
        if (std::isprint(static_cast<unsigned char>(c)) && c != ' ') s += static_cast<char>(std::toupper(c));
    }
    return s;
}

// Opens the URL once and reads one frame (TEST button). withFrame: also return it as a JPEG
// (≤ 960 px wide) so the operator can draw the counting zone before the camera is saved.
json probeStream(const std::string& url, int timeoutMs, bool withFrame = false) {
    const auto t0 = std::chrono::steady_clock::now();
    json out = {{"url", util::maskCredentials(url)}};
    // Reachability first: a precise reason, and timeouts sized for the link (slow Wi-Fi / mesh links
    // need tens of seconds for an RTSP handshake). Bounded so the TEST request stays under a minute and a half.
    const net::Link link = net::probeLink(url, std::max(timeoutMs, 10000));
    if (link.rttMs < 0) {
        out["ok"] = false;
        out["error"] = link.problem;
        return out;
    }
    out["linkRttMs"] = link.rttMs;
    const std::string slow = link.rttMs >= net::kSlowLinkMs ? net::slowLinkNote(link.rttMs) : "";
    if (!slow.empty()) out["warning"] = slow;
    const int openMs = std::min(60000, net::openTimeoutMs(timeoutMs, link.rttMs));
    const int readMs = std::min(20000, net::readTimeoutMs(timeoutMs, link.rttMs));
    cv::VideoCapture cap;
    bool opened = false;
    try {
        opened = cap.open(url, cv::CAP_FFMPEG, {cv::CAP_PROP_OPEN_TIMEOUT_MSEC, openMs, cv::CAP_PROP_READ_TIMEOUT_MSEC, readMs});
    } catch (...) {
    }
    if (!opened) {
        out["ok"] = false;
        out["error"] = "the camera answers, but the stream did not open (check the URL path, user name / password, or the "
                       "camera's client limit)" + (slow.empty() ? std::string() : " · " + slow);
        return out;
    }
    cv::Mat frame;
    if (!cap.read(frame) || frame.empty()) {
        out["ok"] = false;
        out["error"] = "connected, but no video frame arrived";
        return out;
    }
    const double fps = cap.get(cv::CAP_PROP_FPS);
    out["ok"] = true;
    out["width"] = frame.cols;
    out["height"] = frame.rows;
    out["fps"] = fps > 0 && fps < 240 ? std::round(fps * 10) / 10 : 0;
    out["codec"] = fourcc(cap.get(cv::CAP_PROP_FOURCC));
    if (withFrame) {
        cv::Mat small = frame;
        if (frame.cols > 960) cv::resize(frame, small, cv::Size(), 960.0 / frame.cols, 960.0 / frame.cols, cv::INTER_AREA);
        std::vector<uint8_t> jpg;
        cv::imencode(".jpg", small, jpg, {cv::IMWRITE_JPEG_QUALITY, 82});
        out["frame"] = base64(jpg);
    }
    out["elapsedMs"] = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    return out;
}

// TCP connect with a timeout: is the LED board / MQTT broker / HTTP endpoint reachable?
json tcpReachable(const std::string& host, const std::string& port, int timeoutMs) {
    const auto t0 = std::chrono::steady_clock::now();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        return {{"ok", false}, {"error", "cannot resolve " + host}};
    }
    json out = {{"ok", false}, {"error", "no answer within " + std::to_string(timeoutMs) + " ms"}};
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        const int fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            pollfd p{fd, POLLOUT, 0};
            rc = ::poll(&p, 1, timeoutMs) == 1 ? 0 : -1;
            if (rc == 0) {
                int err = 0;
                socklen_t len = sizeof(err);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
                if (err != 0) {
                    rc = -1;
                    out["error"] = std::string("connection refused (") + std::strerror(err) + ")";
                }
            }
        }
        ::close(fd);
        if (rc == 0) {
            out = {{"ok", true}, {"elapsedMs", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()}};
            break;
        }
    }
    freeaddrinfo(res);
    return out;
}

std::string padCount(int v, int width = 5) {
    std::string s = std::to_string(std::max(0, v));
    return s.size() >= static_cast<size_t>(width) ? s : std::string(width - s.size(), '0') + s;
}

}  // namespace

HttpServer::HttpServer(const AppConfig& config, Detector& detector, CameraManager& cameras, SessionManager& sessions,
                       VesselStore& vessels, HostMonitor& monitor)
    : config_(config),
      detector_(detector),
      cameras_(cameras),
      sessions_(sessions),
      vessels_(vessels),
      monitor_(monitor),
      svr_(std::make_unique<httplib::Server>()),
      started_(std::chrono::steady_clock::now()) {
    const size_t minThreads = static_cast<size_t>(std::max(4, config.server.minThreads));
    const size_t maxThreads = static_cast<size_t>(std::max(config.server.minThreads, config.server.maxThreads));
    // Each MJPEG viewer occupies a worker for as long as it watches: size the pool for that.
    svr_->new_task_queue = [minThreads, maxThreads] { return new httplib::ThreadPool(minThreads, maxThreads); };
    svr_->set_payload_max_length(static_cast<size_t>(config.server.maxUploadMb) * 1024 * 1024);
    svr_->set_read_timeout(std::chrono::seconds(30));
    svr_->set_write_timeout(std::chrono::seconds(10));
    svr_->set_keep_alive_max_count(1000);
    routes();
}

HttpServer::~HttpServer() = default;

double HttpServer::uptimeSec() const {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count();
}

bool HttpServer::listen() {
    LOG_INFO("http", "listening on http://" << config_.server.host << ":" << config_.server.port);
    const bool ok = svr_->listen(config_.server.host, config_.server.port);
    if (!ok && !stopping_) LOG_ERROR("http", "cannot listen on " << config_.server.host << ":" << config_.server.port);
    return ok || stopping_;
}

void HttpServer::stop() {
    stopping_ = true;
    svr_->stop();
}

void HttpServer::routes() {
    auto& svr = *svr_;

    svr.set_logger([](const httplib::Request& req, const httplib::Response& res) {
        if (req.path.rfind("/api/stream/", 0) == 0 || req.path == "/api/status" || req.path.rfind("/api/snapshot/", 0) == 0) return;
        if (res.status >= 500) LOG_ERROR("http", req.method << " " << req.path << " → " << res.status);
        else if (res.status >= 400) LOG_WARN("http", req.method << " " << req.path << " → " << res.status);
        else LOG_DEBUG("http", req.method << " " << req.path << " → " << res.status);
    });

    svr.set_exception_handler([](const httplib::Request& req, httplib::Response& res, std::exception_ptr ep) {
        std::string what = "internal error";
        try {
            if (ep) std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            what = e.what();
        } catch (...) {
        }
        LOG_ERROR("http", req.method << " " << req.path << ": " << what);
        sendError(res, 500, what);
    });

    // ---------------- health / info ----------------
    svr.Get("/api/health", [this](const httplib::Request&, httplib::Response& res) {
        sendJson(res, 200, {{"ok", true}, {"version", CCPLC_VERSION}, {"uptimeSec", static_cast<long long>(uptimeSec())},
                            {"npuReady", detector_.ready()}, {"npuError", detector_.info().error}});
    });

    svr.Get("/api/model", [this](const httplib::Request&, httplib::Response& res) {
        const auto& i = detector_.info();
        sendJson(res, 200, {{"ready", i.ready}, {"error", i.error}, {"modelPath", i.modelPath},
                            {"modelVersion", i.modelVersion}, {"runtimeVersion", i.runtimeVersion},
                            {"inputWidth", i.inputWidth}, {"inputHeight", i.inputHeight},
                            {"outputShape", i.outputShape}, {"outputLayout", i.outputLayout},
                            {"npuBound", i.npuBound}, {"bufferCount", i.bufferCount},
                            {"classes", config_.model.classNames}, {"classProduct", config_.model.classProduct},
                            {"confThreshold", config_.model.confThreshold}, {"maxInferFps", config_.pipeline.maxInferFps}});
    });

    svr.Get("/api/system", [this](const httplib::Request&, httplib::Response& res) {
        sendJson(res, 200, systemInfo(detector_, monitor_.snapshot(), config_.resolve(config_.server.dataDir), uptimeSec()));
    });

    // One poll feeds the whole dashboard.
    svr.Get("/api/status", [this](const httplib::Request&, httplib::Response& res) {
        const auto st = detector_.stats();
        sendJson(res, 200, {{"cameras", cameras_.statusJson()},
                            {"sessions", sessions_.list()},
                            {"npu", {{"ready", detector_.ready()}, {"error", detector_.info().error},
                                     {"throughputFps", std::round(st.throughputFps * 10) / 10},
                                     {"avgLatencyMs", std::round(st.avgLatencyMs * 10) / 10},
                                     {"inflight", st.inflight}}},
                            {"system", liveGauges(monitor_.snapshot())},
                            {"serverTime", util::isoLocal(std::time(nullptr))}});
    });

    // ---------------- cameras ----------------
    svr.Get("/api/cameras", [this](const httplib::Request&, httplib::Response& res) {
        sendJson(res, 200, cameras_.camerasJson());
    });

    svr.Put(R"(/api/cameras/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const auto r = cameras_.updateCamera(beltOf(req), body);
        sendJson(res, r.status, r.body);
    });

    svr.Post("/api/cameras", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const auto r = cameras_.addCamera(body);
        sendJson(res, r.status, r.body);
    });

    svr.Delete(R"(/api/cameras/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        const auto r = cameras_.removeCamera(beltOf(req));
        sendJson(res, r.status, r.body);
    });

    // Conveyor belts = camera slots. A belt can be added before its camera exists (no source yet);
    // removing one frees the slot (camera, counting geometry and shipment setup).
    svr.Post("/api/belts", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        if (!body.is_object()) return sendError(res, 400, "expected a JSON object");
        json patch = json::object();
        for (const char* key : {"name", "location"}) if (body.contains(key)) patch[key] = body[key];
        const auto r = cameras_.addCamera(patch, false);
        sendJson(res, r.status, r.body);
    });

    svr.Delete(R"(/api/belts/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        const auto r = cameras_.removeCamera(beltOf(req));
        sendJson(res, r.status, r.body);
    });

    // Saved vessels for the shipment setup.
    svr.Get("/api/vessels", [this](const httplib::Request&, httplib::Response& res) { sendJson(res, 200, vessels_.list()); });

    svr.Post("/api/vessels", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const auto r = vessels_.add(body);
        sendJson(res, r.status, r.body);
    });

    svr.Put(R"(/api/vessels/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const auto r = vessels_.update(std::atoi(req.matches[1].str().c_str()), body);
        sendJson(res, r.status, r.body);
    });

    svr.Delete(R"(/api/vessels/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        const auto r = vessels_.remove(std::atoi(req.matches[1].str().c_str()));
        sendJson(res, r.status, r.body);
    });

    svr.Put(R"(/api/cameras/(\d+)/zone)", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const auto r = cameras_.setZone(beltOf(req), body.value("points", json::array()), body.value("top", json::array()));
        sendJson(res, r.status, r.body);
    });

    // The camera's own stream settings (Hikvision ISAPI or ONVIF): codec, resolution, frame rate and the
    // resolutions each stream offers. Body {"rtsp"} = URL typed in the form (else the belt's saved one).
    auto deviceUrl = [this](int belt, const json& body) {
        std::string url = body.value("rtsp", "");
        if (url.empty()) url = body.value("substream", "");
        if (url.empty() && cameras_.validBelt(belt)) url = cameras_.cameraUrl(belt);
        return url;
    };
    auto deviceTimeout = [](const std::string& url) {
        // Same host as the RTSP URL; a slow camera link needs longer HTTP timeouts.
        const auto t = camctl::targetFromRtsp(url);
        const net::Link link = net::probeLink("http://" + t.host + ":" + std::to_string(t.httpPort) + "/", 8000);
        return link.rttMs < 0 ? -1 : std::clamp(8000 + 6 * link.rttMs, 8000, 45000);
    };

    svr.Post(R"(/api/cameras/(\d+)/device)", [this, deviceUrl, deviceTimeout](const httplib::Request& req, httplib::Response& res) {
        json body = json::object();
        if (!req.body.empty() && !parseBody(req, res, body)) return;
        const std::string url = deviceUrl(beltOf(req), body);
        if (url.rfind("rtsp://", 0) != 0 && url.rfind("rtsps://", 0) != 0) return sendError(res, 400, "enter the camera's RTSP URL first");
        const int timeout = deviceTimeout(url);
        if (timeout < 0) {
            return sendJson(res, 200, {{"ok", false}, {"error", "the camera's web service (port 80) does not answer"}, {"streams", json::array()}});
        }
        sendJson(res, 200, camctl::toJson(camctl::readCamera(url, timeout)));
    });

    svr.Post(R"(/api/cameras/(\d+)/device/resolution)", [this, deviceUrl, deviceTimeout](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const int belt = beltOf(req);
        const std::string url = deviceUrl(belt, body);
        const std::string stream = body.value("stream", "");
        const int width = body.value("width", 0), height = body.value("height", 0);
        if (url.rfind("rtsp://", 0) != 0 && url.rfind("rtsps://", 0) != 0) return sendError(res, 400, "enter the camera's RTSP URL first");
        if (width <= 0 || height <= 0) return sendError(res, 400, "width and height are required");
        const int timeout = deviceTimeout(url);
        if (timeout < 0) return sendError(res, 502, "the camera's web service (port 80) does not answer");
        const auto r = camctl::setResolution(url, stream, width, height, timeout);
        if (!r.ok) return sendError(res, r.status, r.error);
        // The camera restarts that stream: reconnect this belt now instead of waiting for "stream lost".
        if (r.note != "already set" && cameras_.validBelt(belt) &&
            camctl::targetFromRtsp(cameras_.cameraUrl(belt)).host == camctl::targetFromRtsp(url).host) {
            cameras_.restartPipeline(belt);
        }
        json out = camctl::toJson(camctl::readCamera(url, timeout));
        out["note"] = r.note;
        sendJson(res, 200, out);
    });

    // Probes the main stream and the substream in parallel (TEST button):
    //   {"rtsp", "substream", "frame": true|false, "frameFrom": "main"|"sub"}
    //   → {"main": {...}, "sub": {...}}  each {ok, width, height, fps, codec, url, error?, frame?}
    svr.Post(R"(/api/cameras/(\d+)/test)", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const std::string main = body.value("rtsp", "");
        const std::string subIn = body.value("substream", "");
        const bool wantFrame = body.value("frame", false);
        const std::string frameFrom = body.value("frameFrom", "sub");
        if (main.empty() && subIn.empty()) return sendError(res, 400, "enter a main stream or substream URL first");
        for (const std::string* u : {&main, &subIn}) {
            if (!u->empty() && u->rfind("rtsp://", 0) != 0 && u->rfind("rtsps://", 0) != 0) {
                return sendError(res, 400, "camera URLs must start with rtsp:// or rtsps://");
            }
        }
        const std::string sub = subIn.empty() ? CameraSource::deriveSubstream(main) : subIn;
        const int t = config_.pipeline.rtspTimeoutMs;

        // Many cameras allow only one client per substream: never open a second session for the URL this
        // belt's pipeline is already playing — report the running stream and its current picture instead.
        const int belt = beltOf(req);
        SourceStats running;
        CameraSource* src = nullptr;
        if (cameras_.validBelt(belt)) {
            src = &cameras_.source(belt);
            running = src->stats();
        }
        auto probe = [this, t, src, running](const std::string& url, bool withFrame) -> json {
            if (src && running.state == "live" && util::maskCredentials(url) == running.url) {
                json r = {{"ok", true}, {"url", running.url}, {"width", running.width}, {"height", running.height},
                          {"fps", std::round(running.nominalFps * 10) / 10}, {"codec", running.codec}, {"fromPipeline", true}};
                if (withFrame) {
                    const auto jpg = src->snapshot(960);
                    if (!jpg.empty()) r["frame"] = base64(jpg);
                }
                return r;
            }
            return probeStream(url, t, withFrame);
        };
        std::future<json> fMain, fSub;
        if (!main.empty()) fMain = std::async(std::launch::async, probe, main, wantFrame && frameFrom == "main");
        if (!sub.empty() && sub != main) fSub = std::async(std::launch::async, probe, sub, wantFrame && frameFrom != "main");
        json out = json::object();
        out["main"] = fMain.valid() ? fMain.get() : json(nullptr);
        out["sub"] = fSub.valid() ? fSub.get() : json(nullptr);
        out["derived"] = subIn.empty() && sub != main;
        sendJson(res, 200, out);
    });

    // ---------------- live preview ----------------
    svr.Get(R"(/api/stream/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        const int belt = beltOf(req);
        if (!cameras_.validBelt(belt)) return sendError(res, 404, "unknown belt");
        CameraSource* src = &cameras_.source(belt);
        src->addViewer();
        res.set_header("Cache-Control", "no-store");
        res.set_header("X-Accel-Buffering", "no");  // nginx: pass frames through immediately
        res.set_chunked_content_provider(
            "multipart/x-mixed-replace; boundary=frame",
            [this, src, last = uint64_t(0)](size_t, httplib::DataSink& sink) mutable {
                if (stopping_) return false;
                std::vector<uint8_t> jpeg;
                if (!src->waitFrame(last, jpeg, std::chrono::milliseconds(1000))) return !stopping_ && sink.is_writable();
                const std::string head = "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                                         std::to_string(jpeg.size()) + "\r\n\r\n";
                return sink.write(head.data(), head.size()) &&
                       sink.write(reinterpret_cast<const char*>(jpeg.data()), jpeg.size()) && sink.write("\r\n", 2);
            },
            [src](bool) { src->removeViewer(); });
    });

    // All live previews over ONE WebSocket. Browsers allow only 6 HTTP connections per host; one MJPEG
    // connection per tile used them all up and left saves queued behind the video.
    //   client → {"subscribe": [1, 2, 5]}   (the belts currently on screen; send again when it changes)
    //   server → binary frames: 1 byte belt number + JPEG
    svr.WebSocket("/api/live", [this](const httplib::Request&, httplib::ws::WebSocket& ws) {
        struct Shared {
            std::mutex mu;
            std::set<int> belts;
            std::atomic<bool> done{false};
        };
        auto sh = std::make_shared<Shared>();
        ws.set_read_timeout(1, 0);

        std::thread writer([this, sh, &ws] {
            std::map<int, uint64_t> last;
            std::set<int> viewing;
            while (!sh->done && !stopping_ && ws.is_open()) {
                std::set<int> want;
                {
                    std::lock_guard<std::mutex> lock(sh->mu);
                    want = sh->belts;
                }
                for (int b : want) {
                    if (viewing.insert(b).second) cameras_.source(b).addViewer();  // previews are rendered only when watched
                }
                for (auto it = viewing.begin(); it != viewing.end();) {
                    if (want.count(*it)) {
                        ++it;
                        continue;
                    }
                    cameras_.source(*it).removeViewer();
                    last.erase(*it);
                    it = viewing.erase(it);
                }
                bool sent = false;
                for (int b : viewing) {
                    std::vector<uint8_t> jpeg;
                    uint64_t seq = last[b];
                    if (!cameras_.source(b).latestFrame(seq, jpeg)) continue;
                    std::string msg;
                    msg.reserve(jpeg.size() + 1);
                    msg.push_back(static_cast<char>(b));
                    msg.append(reinterpret_cast<const char*>(jpeg.data()), jpeg.size());
                    if (!ws.send(msg.data(), msg.size())) {
                        sh->done = true;
                        break;
                    }
                    last[b] = seq;
                    sent = true;
                }
                if (!sent) std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            for (int b : viewing) cameras_.source(b).removeViewer();
            sh->done = true;
        });

        std::string msg;
        while (!sh->done && !stopping_) {
            const auto r = ws.read(msg);
            if (r == httplib::ws::Fail) break;
            if (r != httplib::ws::Text) continue;  // Timeout: just re-check the flags
            const json j = json::parse(msg, nullptr, false);
            if (j.is_discarded() || !j.contains("subscribe") || !j["subscribe"].is_array()) continue;
            std::set<int> belts;
            for (const auto& v : j["subscribe"]) {
                if (v.is_number_integer() && cameras_.validBelt(v.get<int>())) belts.insert(v.get<int>());
            }
            std::lock_guard<std::mutex> lock(sh->mu);
            sh->belts = std::move(belts);
        }
        sh->done = true;
        writer.join();
        ws.close();
    });

    svr.Get(R"(/api/snapshot/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        const int belt = beltOf(req);
        if (!cameras_.validBelt(belt)) return sendError(res, 404, "unknown belt");
        const auto jpeg = cameras_.source(belt).snapshot(kSnapshotWidth);
        if (jpeg.empty()) return sendError(res, 404, "no frame yet");
        res.set_header("Cache-Control", "no-store");
        res.set_content(reinterpret_cast<const char*>(jpeg.data()), jpeg.size(), "image/jpeg");
    });

    // ---------------- recorded videos ----------------
    svr.Get("/api/videos", [this](const httplib::Request&, httplib::Response& res) {
        sendJson(res, 200, cameras_.listVideos());
    });

    // Streams the upload straight to disk (multi-GB recordings never sit in memory).
    svr.Post("/api/videos", [this](const httplib::Request& req, httplib::Response& res, const httplib::ContentReader& reader) {
        if (!req.is_multipart_form_data()) return sendError(res, 400, "expected multipart/form-data with a 'file' field");
        const std::string dir = cameras_.videoDir();
        std::string finalName, tmpPath, error;
        std::ofstream out;
        bool inFile = false;
        size_t bytes = 0;

        const bool ok = reader(
            [&](const httplib::FormData& part) {
                inFile = false;
                if (part.name != "file" || !finalName.empty()) return true;
                const std::string clean = sanitizeFileName(part.filename);
                if (!isVideoFile(clean)) {
                    error = "unsupported file type — upload mp4, mkv, avi, mov, ts or webm";
                    return false;
                }
                finalName = util::compactLocal(std::time(nullptr)) + "_" + clean;
                tmpPath = dir + "/." + finalName + ".part";
                out.open(tmpPath, std::ios::binary | std::ios::trunc);
                if (!out) {
                    error = "cannot write to the video folder";
                    return false;
                }
                inFile = true;
                return true;
            },
            [&](const char* data, size_t len) {
                if (!inFile) return true;
                out.write(data, static_cast<std::streamsize>(len));
                bytes += len;
                return static_cast<bool>(out);
            });
        if (out.is_open()) out.close();

        std::error_code ec;
        if (!ok || !error.empty() || finalName.empty() || bytes == 0) {
            if (!tmpPath.empty()) fs::remove(tmpPath, ec);
            return sendError(res, 400, !error.empty() ? error : finalName.empty() ? "no 'file' field in the upload" : "upload failed or was empty");
        }
        fs::rename(tmpPath, fs::path(dir) / finalName, ec);
        if (ec) {
            fs::remove(tmpPath, ec);
            return sendError(res, 500, "could not store the video");
        }
        LOG_INFO("videos", "uploaded " << finalName << " (" << bytes / (1024 * 1024) << " MB)");
        sendJson(res, 200, {{"name", finalName}, {"bytes", bytes}});
    });

    // A still from a recording (≈ 1 s in), to draw the counting zone before the video runs on a belt.
    svr.Get(R"(/api/videos/([^/]+)/frame)", [this](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.matches[1];
        if (!CameraManager::safeVideoName(name)) return sendError(res, 400, "invalid file name");
        const std::string path = (fs::path(cameras_.videoDir()) / name).string();
        if (!fs::is_regular_file(path)) return sendError(res, 404, "video not found");
        cv::VideoCapture cap(path, cv::CAP_FFMPEG);
        if (!cap.isOpened()) return sendError(res, 422, "cannot read this video");
        const double fps = cap.get(cv::CAP_PROP_FPS);
        cap.set(cv::CAP_PROP_POS_FRAMES, fps > 0 && fps < 240 ? fps : 25);
        cv::Mat frame;
        if (!cap.read(frame) || frame.empty()) {
            cap.set(cv::CAP_PROP_POS_FRAMES, 0);
            if (!cap.read(frame) || frame.empty()) return sendError(res, 422, "the video has no readable frame");
        }
        res.set_header("X-Frame-Width", std::to_string(frame.cols));
        res.set_header("X-Frame-Height", std::to_string(frame.rows));
        if (frame.cols > 960) cv::resize(frame, frame, cv::Size(), 960.0 / frame.cols, 960.0 / frame.cols, cv::INTER_AREA);
        std::vector<uint8_t> jpg;
        cv::imencode(".jpg", frame, jpg, {cv::IMWRITE_JPEG_QUALITY, 85});
        res.set_header("Cache-Control", "no-store");
        res.set_content(reinterpret_cast<const char*>(jpg.data()), jpg.size(), "image/jpeg");
    });

    svr.Delete(R"(/api/videos/([^/]+))", [this](const httplib::Request& req, httplib::Response& res) {
        const auto r = cameras_.deleteVideo(req.matches[1]);
        sendJson(res, r.status, r.body);
    });

    // ---------------- LED / dot-matrix displays ----------------
    svr.Post("/api/displays/ping", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const std::string ip = body.value("ip", ""), port = body.value("port", "8899"), proto = body.value("proto", "TCP");
        if (ip.empty()) return sendError(res, 400, "display IP is empty");
        if (proto == "UDP") return sendJson(res, 200, {{"ok", false}, {"error", "UDP has no handshake — reachability cannot be checked"}});
        sendJson(res, 200, tcpReachable(ip, port, 2000));
    });

    // Polled by the LED boards: plain text, formatted by the belt's CONTENT setting.
    svr.Get(R"(/api/display/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        const int belt = beltOf(req);
        if (!cameras_.validBelt(belt)) return sendError(res, 404, "unknown belt");
        const json session = sessions_.list()[std::to_string(belt)];
        const json cam = cameras_.camerasJson()[std::to_string(belt)];
        const int total = session.value("pcc", 0) + session.value("opc", 0);
        const int replaced = session.value("repPcc", 0) + session.value("repOpc", 0);
        const int remaining = session.value("remaining", 0);
        const std::string content = cam.value("displayContent", "TOTAL+REPLACED");
        std::string text = content == "TOTAL" ? padCount(total)
                           : content == "REMAINING" ? padCount(remaining)
                           : "T:" + padCount(total) + " R:" + padCount(replaced);
        if (req.get_param_value("format") == "json") {
            return sendJson(res, 200, {{"belt", belt}, {"text", text}, {"total", total}, {"replaced", replaced},
                                       {"remaining", remaining}, {"state", session.value("state", "stopped")}});
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(text + "\r\n", "text/plain; charset=utf-8");
    });

    // ---------------- sessions ----------------
    svr.Get("/api/sessions", [this](const httplib::Request&, httplib::Response& res) {
        sendJson(res, 200, sessions_.list());
    });

    svr.Put(R"(/api/sessions/(\d+))", [this](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parseBody(req, res, body)) return;
        const auto r = sessions_.update(beltOf(req), body);
        sendJson(res, r.status, r.body);
    });

    svr.Post(R"(/api/sessions/(\d+)/(start|pause|stop|force-stop|ack|manual))",
             [this](const httplib::Request& req, httplib::Response& res) {
                 json body;
                 if (!parseBody(req, res, body)) return;
                 const int belt = beltOf(req);
                 const std::string action = req.matches[2];
                 SessionManager::Result r;
                 if (action == "start") r = sessions_.start(belt);
                 else if (action == "pause") r = sessions_.pause(belt);
                 else if (action == "stop") r = sessions_.stop(belt);
                 else if (action == "force-stop") r = sessions_.forceStop(belt, body.value("reason", ""));
                 else if (action == "ack") r = sessions_.ackAlarm(belt);
                 else {
                     int count = 0;
                     try {
                         count = body.contains("count") ? (body["count"].is_string() ? std::stoi(body["count"].get<std::string>()) : body["count"].get<int>()) : 0;
                     } catch (...) {
                         count = 0;
                     }
                     r = sessions_.manualEntry(belt, body.value("product", ""), count, body.value("remark", ""));
                 }
                 sendJson(res, r.status, r.body);
             });

    // ---------------- reports ----------------
    auto filters = [](const httplib::Request& req, std::string& from, std::string& to, std::string& shift, int& belt) {
        from = req.get_param_value("from");
        to = req.get_param_value("to");
        shift = req.get_param_value("shift");
        if (shift == "ALL") shift.clear();
        try {
            belt = req.has_param("belt") ? std::stoi(req.get_param_value("belt")) : 0;
        } catch (...) {
            belt = 0;
        }
    };

    svr.Get("/api/reports", [this, filters](const httplib::Request& req, httplib::Response& res) {
        std::string from, to, shift;
        int belt = 0;
        filters(req, from, to, shift, belt);
        sendJson(res, 200, sessions_.reports(from, to, shift, belt));
    });

    svr.Get("/api/reports.csv", [this, filters](const httplib::Request& req, httplib::Response& res) {
        std::string from, to, shift;
        int belt = 0;
        filters(req, from, to, shift, belt);
        const std::string name = "ccplc-report-" + (from.empty() ? std::string("all") : from) + (to.empty() ? "" : "_to_" + to) + ".csv";
        res.set_header("Content-Disposition", "attachment; filename=\"" + name + "\"");
        res.set_content("\xEF\xBB\xBF" + sessions_.reportsCsv(from, to, shift, belt), "text/csv; charset=utf-8");  // BOM: Excel-friendly
    });

    // ---------------- built frontend (optional, single-binary deployment) ----------------
    std::string spaDir;
    if (!config_.server.staticDir.empty()) {
        const std::string dir = config_.resolve(config_.server.staticDir);
        if (svr.set_mount_point("/", dir)) {
            spaDir = dir;
            LOG_INFO("http", "serving the dashboard from " << dir);
        } else {
            LOG_WARN("http", "static_dir " << dir << " does not exist — dashboard not served");
        }
    }
    svr.set_error_handler([spaDir](const httplib::Request& req, httplib::Response& res) {
        // Single-page app: unknown non-API paths get index.html so client-side views reload correctly.
        if (!spaDir.empty() && res.status == 404 && req.method == "GET" && req.path.rfind("/api/", 0) != 0) {
            if (auto html = util::readFile(spaDir + "/index.html")) {
                res.status = 200;
                res.set_header("Cache-Control", "no-cache");
                res.set_content(*html, "text/html; charset=utf-8");
                return;
            }
        }
        if (res.body.empty()) sendError(res, res.status, res.status == 404 ? "not found" : "request failed");
    });
}

}  // namespace ccplc
