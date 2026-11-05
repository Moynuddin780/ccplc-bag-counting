#include "camera_manager.hpp"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <filesystem>

#include "file_util.hpp"
#include "log.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace ccplc {

namespace {

constexpr size_t kMaxField = 1024;

json zoneToJson(const Zone& zone) {
    json out = json::array();
    for (const auto& p : zone) out.push_back({std::round(p[0] * 1e4) / 1e4, std::round(p[1] * 1e4) / 1e4});
    return out;
}

// Returns false (and leaves `out` untouched) unless `j` is 0 or 3..8 points inside 0..1.
bool zoneFromJson(const json& j, Zone& out) {
    if (!j.is_array()) return false;
    Zone zone;
    for (const auto& p : j) {
        if (!p.is_array() || p.size() != 2 || !p[0].is_number() || !p[1].is_number()) return false;
        const float x = p[0].get<float>(), y = p[1].get<float>();
        if (!(x >= 0.f && x <= 1.f && y >= 0.f && y <= 1.f)) return false;
        zone.push_back({x, y});
    }
    if (!zone.empty() && (zone.size() < 3 || zone.size() > 8)) return false;
    out = std::move(zone);
    return true;
}

// The roof of a 3-D zone: [] (flat zone) or exactly one corner per floor corner.
bool roofFits(const Zone& floor, const Zone& roof) { return roof.empty() || (floor.size() >= 3 && roof.size() == floor.size()); }

double round1(double v) { return std::round(v * 10.0) / 10.0; }

json lineToJson(const CountLine& l) {
    if (!l.set) return nullptr;
    auto r = [](float v) { return std::round(v * 1e4) / 1e4; };
    return {{"x1", r(l.x1)}, {"y1", r(l.y1)}, {"x2", r(l.x2)}, {"y2", r(l.y2)}};
}

// null / missing = no line. Returns false for a malformed line.
bool lineFromJson(const json& j, CountLine& out) {
    if (j.is_null()) {
        out = CountLine{};
        return true;
    }
    if (!j.is_object()) return false;
    CountLine l;
    for (const char* k : {"x1", "y1", "x2", "y2"}) {
        if (!j.contains(k) || !j[k].is_number()) return false;
        const float v = j[k].get<float>();
        if (!(v >= 0.f && v <= 1.f)) return false;
    }
    l.x1 = j["x1"].get<float>();
    l.y1 = j["y1"].get<float>();
    l.x2 = j["x2"].get<float>();
    l.y2 = j["y2"].get<float>();
    if (std::hypot(l.x2 - l.x1, l.y2 - l.y1) < 0.02f) return false;  // degenerate
    l.set = true;
    out = l;
    return true;
}

}  // namespace

CameraManager::CameraManager(const AppConfig& config, Detector& detector, SessionManager& sessions)
    : config_(config),
      sessions_(sessions),
      configFile_(config.resolve(config.server.dataDir) + "/cameras.json"),
      videoDir_(config.resolve(config.server.dataDir) + "/videos"),
      detector_(detector),
      cameras_(static_cast<size_t>(std::max(1, config.pipeline.belts))) {
    std::error_code ec;
    fs::create_directories(videoDir_, ec);
    load();  // may grow cameras_ to the belts added at run time
    for (int belt = 1; belt <= static_cast<int>(cameras_.size()); ++belt) sources_.push_back(makeSource(belt));
    sessions_.ensureBelts(static_cast<int>(cameras_.size()));
}

std::unique_ptr<CameraSource> CameraManager::makeSource(int belt) {
    return std::make_unique<CameraSource>(belt, config_, detector_, [this](int b, const std::string& className) {
        const auto it = config_.model.classProduct.find(className);
        if (it != config_.model.classProduct.end()) sessions_.onBagCounted(b, it->second);
    });
}

int CameraManager::belts() const {
    std::shared_lock<std::shared_mutex> lock(slotsMu_);
    return static_cast<int>(sources_.size());
}

CameraSource* CameraManager::src(int belt) const {
    std::shared_lock<std::shared_mutex> lock(slotsMu_);
    return belt >= 1 && belt <= static_cast<int>(sources_.size()) ? sources_[belt - 1].get() : nullptr;
}

CameraSource& CameraManager::source(int belt) {
    CameraSource* s = src(belt);
    if (!s) throw std::out_of_range("unknown belt " + std::to_string(belt));
    return *s;
}

std::vector<CameraSource*> CameraManager::allSources() const {
    std::shared_lock<std::shared_mutex> lock(slotsMu_);
    std::vector<CameraSource*> out;
    for (const auto& s : sources_) out.push_back(s.get());
    return out;
}

CameraManager::~CameraManager() { stopAll(); }

void CameraManager::load() {
    const auto text = util::readFile(configFile_);
    if (!text) {
        LOG_INFO("cameras", "no " << configFile_ << " yet — all belts unconfigured");
        return;
    }
    try {
        const json j = json::parse(*text);
        size_t highest = cameras_.size();  // belts added at run time are saved too
        for (const auto& [key, value] : j.items()) {
            const int b = std::atoi(key.c_str());
            if (b > 0 && value.is_object()) highest = std::max(highest, static_cast<size_t>(b));
        }
        cameras_.resize(highest);
        for (size_t i = 0; i < cameras_.size(); ++i) {
            const std::string key = std::to_string(i + 1);
            if (!j.contains(key)) continue;
            const json& c = j[key];
            CameraConfig& d = cameras_[i];
            d.name = c.value("name", "");
            // Files written before cameras could be added/removed: a slot with any source is in use.
            d.added = c.contains("added") ? c.value("added", false)
                                          : !(c.value("rtsp", "").empty() && c.value("substream", "").empty() &&
                                              c.value("video", "").empty() && c.value("name", "").empty());
            d.location = c.value("location", "");
            d.enabled = c.value("enabled", true);
            d.source = c.value("source", "rtsp") == "video" ? "video" : "rtsp";
            d.stream = c.value("stream", "sub") == "main" ? "main" : "sub";
            d.minConfidence = std::clamp(c.value("minConfidence", 0.40f), 0.05f, 0.95f);
            d.countMode = c.value("countMode", "zone") == "line" ? "line" : "zone";
            if (c.contains("line") && !lineFromJson(c["line"], d.line)) {
                LOG_WARN("cameras", "belt " << key << ": ignoring invalid counting line");
            }
            d.rtsp = c.value("rtsp", "");
            d.substream = c.value("substream", "");
            d.camUser = c.value("camUser", "admin");
            d.camNote = c.value("camNote", "");
            d.video = c.value("video", "");
            d.aspect = c.value("aspect", "auto");
            d.rotate = c.value("rotate", 0);
            if (d.rotate != 0 && d.rotate != 90 && d.rotate != 180 && d.rotate != 270) d.rotate = 0;
            if (c.contains("zone") && !zoneFromJson(c["zone"], d.zone)) {
                LOG_WARN("cameras", "belt " << key << ": ignoring invalid zone");
            }
            if (c.contains("zoneTop") && (!zoneFromJson(c["zoneTop"], d.zoneTop) || !roofFits(d.zone, d.zoneTop))) {
                LOG_WARN("cameras", "belt " << key << ": ignoring invalid zone roof (flat zone)");
                d.zoneTop.clear();
            }
            d.displayIp = c.value("displayIp", "");
            d.displayPort = c.value("displayPort", "8899");
            d.displayProto = c.value("displayProto", "TCP");
            d.displayContent = c.value("displayContent", "TOTAL+REPLACED");
            d.refreshMs = c.value("refreshMs", "500");
        }
        LOG_INFO("cameras", "loaded " << configFile_);
    } catch (const std::exception& e) {
        LOG_ERROR("cameras", "cannot read " << configFile_ << ": " << e.what());
    }
}

bool CameraManager::persistLocked() const {
    json j = json::object();
    for (size_t i = 0; i < cameras_.size(); ++i) j[std::to_string(i + 1)] = persistJson(cameras_[i]);
    if (!util::writeFileAtomic(configFile_, j.dump(2))) {
        LOG_ERROR("cameras", "failed to write " << configFile_);
        return false;
    }
    return true;
}

void CameraManager::startAll() {
    std::vector<CameraConfig> snapshot;
    {
        std::lock_guard<std::mutex> lock(mu_);
        snapshot = cameras_;
    }
    const auto sources = allSources();
    for (size_t i = 0; i < sources.size() && i < snapshot.size(); ++i) sources[i]->start(snapshot[i], videoDir_);
}

void CameraManager::stopAll() {
    for (auto* s : allSources()) s->stop();
}

json CameraManager::persistJson(const CameraConfig& c) const {
    return {
        {"added", c.added}, {"name", c.name}, {"location", c.location}, {"enabled", c.enabled}, {"source", c.source},
        {"stream", c.stream}, {"rtsp", c.rtsp}, {"substream", c.substream}, {"camUser", c.camUser},
        {"camNote", c.camNote}, {"video", c.video}, {"aspect", c.aspect}, {"rotate", c.rotate},
        {"minConfidence", std::round(c.minConfidence * 100) / 100}, {"countMode", c.countMode},
        {"zone", zoneToJson(c.zone)}, {"zoneTop", zoneToJson(c.zoneTop)}, {"line", lineToJson(c.line)},
        {"displayIp", c.displayIp}, {"displayPort", c.displayPort}, {"displayProto", c.displayProto},
        {"displayContent", c.displayContent}, {"refreshMs", c.refreshMs},
    };
}

json CameraManager::cameraJson(int belt, const CameraConfig& c) const {
    json j = persistJson(c);
    j["belt"] = belt;
    j["derivedSubstream"] = c.substream.empty() ? util::maskCredentials(CameraSource::deriveSubstream(c.rtsp)) : "";
    return j;
}

json CameraManager::camerasJson() const {
    std::lock_guard<std::mutex> lock(mu_);
    json out = json::object();
    for (size_t i = 0; i < cameras_.size(); ++i) out[std::to_string(i + 1)] = cameraJson(static_cast<int>(i + 1), cameras_[i]);
    return out;
}

json CameraManager::statusJson() const {
    json out = json::object();
    const auto sources = allSources();
    for (size_t i = 0; i < sources.size(); ++i) {
        const SourceStats s = sources[i]->stats();
        json counts = json::object();
        for (const auto& [k, v] : s.counts) counts[k] = v;
        std::string source, video, name;
        bool enabled = true, added = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            source = cameras_[i].source;
            video = cameras_[i].video;
            name = cameras_[i].name;
            enabled = cameras_[i].enabled;
            added = cameras_[i].added;
        }
        out[std::to_string(i + 1)] = {
            {"added", added}, {"state", s.state}, {"error", s.error}, {"name", name}, {"enabled", enabled}, {"source", source},
            {"video", video}, {"url", s.url}, {"streamUsed", s.streamUsed}, {"countMode", s.countMode},
            {"line", lineToJson(s.line)},
            {"codec", s.codec}, {"width", s.width}, {"height", s.height}, {"pixelAspect", std::round(s.pixelAspect * 1000) / 1000},
            {"nominalFps", round1(s.nominalFps)},
            {"captureFps", round1(s.captureFps)}, {"inferFps", round1(s.inferFps)},
            {"npuLatencyMs", round1(s.npuLatencyMs)}, {"submitted", s.submitted}, {"dropped", s.dropped},
            {"activeTracks", s.activeTracks}, {"linkRttMs", s.linkRttMs}, {"decoder", s.decoder},
            {"procWidth", s.procWidth}, {"procHeight", s.procHeight}, {"counts", counts}, {"zone", zoneToJson(s.zone)},
            {"zoneTop", zoneToJson(s.zoneTop)},
        };
    }
    return out;
}

CameraManager::Result CameraManager::updateCamera(int belt, const json& patch) {
    if (!validBelt(belt)) return Result{404, {{"error", "unknown belt"}}};
    if (!patch.is_object()) return Result{400, {{"error", "expected a JSON object"}}};

    CameraConfig next;
    bool restart = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        next = cameras_[belt - 1];
    }
    const CameraConfig before = next;

    auto text = [&](const char* key, std::string& field) -> std::string {
        if (!patch.contains(key)) return "";
        if (!patch[key].is_string()) return std::string(key) + " must be text";
        std::string v = patch[key].get<std::string>();
        v.erase(0, v.find_first_not_of(" \t\r\n"));
        v.erase(v.find_last_not_of(" \t\r\n") + 1);
        if (v.size() > kMaxField) return std::string(key) + " is too long";
        field = v;
        return "";
    };
    for (auto [key, field] : std::initializer_list<std::pair<const char*, std::string*>>{
             {"name", &next.name}, {"location", &next.location},
             {"rtsp", &next.rtsp}, {"substream", &next.substream}, {"camUser", &next.camUser},
             {"camNote", &next.camNote}, {"video", &next.video}, {"displayIp", &next.displayIp},
             {"displayPort", &next.displayPort}, {"displayProto", &next.displayProto},
             {"displayContent", &next.displayContent}, {"refreshMs", &next.refreshMs}}) {
        if (auto err = text(key, *field); !err.empty()) return Result{400, {{"error", err}}};
    }
    // Only URLs sent in this request are checked: an old invalid URL must not block saving other fields.
    for (const auto& [key, url] : {std::pair<const char*, const std::string*>{"rtsp", &next.rtsp}, {"substream", &next.substream}}) {
        if (patch.contains(key) && !url->empty() && url->rfind("rtsp://", 0) != 0 && url->rfind("rtsps://", 0) != 0) {
            return Result{400, {{"error", std::string(key == std::string("rtsp") ? "main stream" : "substream") +
                                              " URL must start with rtsp:// or rtsps://"}}};
        }
    }
    if (patch.contains("added")) {
        if (!patch["added"].is_boolean()) return Result{400, {{"error", "added must be true or false"}}};
        next.added = patch["added"].get<bool>();
    }
    if (!next.added) return Result{404, {{"error", "no camera on belt " + std::to_string(belt) + " — add one first"}}};
    if (patch.contains("enabled")) {
        if (!patch["enabled"].is_boolean()) return Result{400, {{"error", "enabled must be true or false"}}};
        next.enabled = patch["enabled"].get<bool>();
    }
    if (patch.contains("stream")) {
        const std::string st = patch["stream"].is_string() ? patch["stream"].get<std::string>() : "";
        if (st != "sub" && st != "main") return Result{400, {{"error", "stream must be sub or main"}}};
        next.stream = st;
    }
    if (patch.contains("minConfidence")) {
        if (!patch["minConfidence"].is_number()) return Result{400, {{"error", "minConfidence must be a number"}}};
        const float v = patch["minConfidence"].get<float>();
        if (v < 0.05f || v > 0.95f) return Result{400, {{"error", "minConfidence must be between 0.05 and 0.95"}}};
        next.minConfidence = v;
    }
    if (patch.contains("countMode")) {
        const std::string m = patch["countMode"].is_string() ? patch["countMode"].get<std::string>() : "";
        if (m != "zone" && m != "line") return Result{400, {{"error", "countMode must be zone or line"}}};
        next.countMode = m;
    }
    if (patch.contains("zone") && !zoneFromJson(patch["zone"], next.zone)) {
        return Result{400, {{"error", "a zone is 3 to 8 [x, y] points between 0 and 1 (or [] to remove it)"}}};
    }
    if (patch.contains("zoneTop")) {
        if (!zoneFromJson(patch["zoneTop"], next.zoneTop) || !roofFits(next.zone, next.zoneTop)) {
            return Result{400, {{"error", "zoneTop (the roof of the 3-D zone) needs one [x, y] point per zone corner, or []"}}};
        }
    } else if (!roofFits(next.zone, next.zoneTop)) {
        next.zoneTop.clear();  // the floor changed shape: a stale roof would not fit
    }
    if (patch.contains("line") && !lineFromJson(patch["line"], next.line)) {
        return Result{400, {{"error", "line must be {x1,y1,x2,y2} between 0 and 1 (or null)"}}};
    }
    if (patch.contains("aspect")) {
        const std::string a = patch["aspect"].is_string() ? patch["aspect"].get<std::string>() : "";
        if (a != "auto" && a != "native" && a != "16:9" && a != "4:3") {
            return Result{400, {{"error", "aspect must be auto, native, 16:9 or 4:3"}}};
        }
        next.aspect = a;
    }
    if (patch.contains("rotate")) {
        int r = -1;
        if (patch["rotate"].is_number_integer()) r = patch["rotate"].get<int>();
        else if (patch["rotate"].is_string()) r = std::atoi(patch["rotate"].get<std::string>().c_str());
        if (r != 0 && r != 90 && r != 180 && r != 270) return Result{400, {{"error", "rotate must be 0, 90, 180 or 270"}}};
        next.rotate = r;
    }
    if (patch.contains("source")) {
        const std::string src = patch["source"].is_string() ? patch["source"].get<std::string>() : "";
        if (src != "rtsp" && src != "video") return Result{400, {{"error", "source must be rtsp or video"}}};
        next.source = src;
    }
    if (next.source == "video") {
        if (!safeVideoName(next.video) || !fs::is_regular_file(fs::path(videoDir_) / next.video)) {
            return Result{400, {{"error", "recorded video not found: " + next.video}}};
        }
    }

    restart = next.added != before.added || next.source != before.source || next.rtsp != before.rtsp ||
              next.substream != before.substream ||
              next.aspect != before.aspect || next.rotate != before.rotate || next.stream != before.stream ||
              next.enabled != before.enabled ||
              (next.source == "video" && next.video != before.video);
    {
        std::lock_guard<std::mutex> lock(mu_);
        cameras_[belt - 1] = next;
        if (!persistLocked()) return Result{500, {{"error", "could not save the camera configuration"}}};
    }
    if (restart) {
        LOG_INFO("cameras", "belt " << belt << " source changed — restarting pipeline");
        src(belt)->requestStart(next, videoDir_);  // async: the HTTP reply does not wait for the camera
    } else {
        src(belt)->setCounting(next.countMode, next.zone, next.zoneTop, next.line, next.minConfidence);
    }
    json body = cameraJson(belt, next);
    body["restarted"] = restart;
    return Result{200, body};
}

CameraManager::Result CameraManager::addCamera(const json& body, bool requireSource) {
    if (!body.is_object()) return Result{400, {{"error", "expected a JSON object"}}};
    const bool video = body.value("source", "rtsp") == "video";
    if (requireSource &&
        (video ? body.value("video", "").empty() : (body.value("rtsp", "").empty() && body.value("substream", "").empty()))) {
        return Result{400, {{"error", video ? "choose a recorded video" : "enter the camera's RTSP URL"}}};
    }
    int slot = 0;
    {
        std::unique_lock<std::shared_mutex> slots(slotsMu_);
        std::lock_guard<std::mutex> lock(mu_);
        for (size_t i = 0; i < cameras_.size(); ++i) {
            if (!cameras_[i].added) {
                slot = static_cast<int>(i + 1);
                break;
            }
        }
        if (!slot) {  // every slot is in use: open a new one (no upper limit)
            cameras_.emplace_back();
            sources_.push_back(makeSource(static_cast<int>(cameras_.size())));
            slot = static_cast<int>(cameras_.size());
            LOG_INFO("cameras", "opened belt / camera slot " << slot);
        }
        cameras_[slot - 1] = CameraConfig{};
        cameras_[slot - 1].added = true;  // reserved; released again if validation fails
    }
    sessions_.ensureBelts(slot);
    json patch = body;
    if (!patch.contains("name") || !patch["name"].is_string() || patch["name"].get<std::string>().empty()) {
        patch["name"] = "Loading Point " + std::to_string(slot);
    }
    Result r = updateCamera(slot, patch);
    if (r.status != 200) {
        std::lock_guard<std::mutex> lock(mu_);
        cameras_[slot - 1] = CameraConfig{};
        return r;
    }
    if (!r.body.value("restarted", false)) {  // a belt without a source yet: still leave the "unused" state
        CameraConfig c;
        {
            std::lock_guard<std::mutex> lock(mu_);
            c = cameras_[slot - 1];
        }
        src(slot)->requestStart(c, videoDir_);
    }
    LOG_INFO("cameras", (requireSource ? "camera" : "conveyor belt") << " added on belt " << slot << " (" << r.body.value("name", "") << ")");
    return r;
}

CameraManager::Result CameraManager::removeCamera(int belt) {
    if (!validBelt(belt)) return Result{404, {{"error", "unknown belt"}}};
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!cameras_[belt - 1].added) return Result{404, {{"error", "no camera on belt " + std::to_string(belt)}}};
    }
    const std::string state = sessions_.list()[std::to_string(belt)].value("state", "stopped");
    if (state != "stopped") {
        return Result{409, {{"error", "belt " + std::to_string(belt) + " has a " + state +
                                          " loading session — stop it before removing the belt / camera"}}};
    }
    CameraConfig cleared;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cameras_[belt - 1] = cleared;
        if (!persistLocked()) return Result{500, {{"error", "could not save the camera configuration"}}};
    }
    src(belt)->requestStart(cleared, videoDir_);
    sessions_.resetBelt(belt);  // the slot is free again: no stale vessel / targets when it is reused
    LOG_INFO("cameras", "belt " << belt << " removed (camera, counting geometry and shipment setup)");
    return Result{200, {{"removed", belt}}};
}

void CameraManager::restartPipeline(int belt) {
    CameraConfig c;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (belt < 1 || belt > static_cast<int>(cameras_.size())) return;
        c = cameras_[belt - 1];
    }
    if (CameraSource* s = src(belt)) s->requestStart(c, videoDir_);
}

std::string CameraManager::cameraUrl(int belt) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (belt < 1 || belt > static_cast<int>(cameras_.size())) return "";
    const CameraConfig& c = cameras_[belt - 1];
    return c.rtsp.empty() ? c.substream : c.rtsp;
}

CameraManager::Result CameraManager::setZone(int belt, const json& points, const json& roof) {
    if (!validBelt(belt)) return Result{404, {{"error", "unknown belt"}}};
    Zone zone, top;
    if (!zoneFromJson(points, zone)) {
        return Result{400, {{"error", "a zone is 3 to 8 [x, y] points between 0 and 1 (or [] to remove it)"}}};
    }
    if (!zoneFromJson(roof, top) || !roofFits(zone, top)) {
        return Result{400, {{"error", "top (the roof of the 3-D zone) needs one [x, y] point per zone corner, or []"}}};
    }
    CameraConfig c;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cameras_[belt - 1].zone = zone;
        cameras_[belt - 1].zoneTop = top;
        if (!persistLocked()) return Result{500, {{"error", "could not save the zone"}}};
        c = cameras_[belt - 1];
    }
    src(belt)->setCounting(c.countMode, c.zone, c.zoneTop, c.line, c.minConfidence);
    LOG_INFO("cameras", "belt " << belt << " counting zone "
                                << (zone.empty() ? "removed" : "set (" + std::to_string(zone.size()) + " corners, " + (top.empty() ? "flat)" : "3-D)")));
    return Result{200, cameraJson(belt, c)};
}

bool CameraManager::safeVideoName(const std::string& name) {
    if (name.empty() || name.size() > 255 || name[0] == '.') return false;
    return name.find('/') == std::string::npos && name.find('\\') == std::string::npos &&
           name.find("..") == std::string::npos;
}

json CameraManager::listVideos() const {
    json out = json::array();
    std::vector<std::string> inUse;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (size_t i = 0; i < cameras_.size(); ++i) {
            if (cameras_[i].source == "video") inUse.push_back(cameras_[i].video + "#" + std::to_string(i + 1));
        }
    }
    std::error_code ec;
    std::vector<fs::directory_entry> entries;
    for (const auto& e : fs::directory_iterator(videoDir_, ec)) {
        if (e.is_regular_file() && safeVideoName(e.path().filename().string())) entries.push_back(e);
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.path().filename() > b.path().filename(); });
    for (const auto& e : entries) {
        const std::string name = e.path().filename().string();
        json belts = json::array();
        for (const auto& u : inUse) {
            const auto hash = u.rfind('#');
            if (u.substr(0, hash) == name) belts.push_back(std::stoi(u.substr(hash + 1)));
        }
        out.push_back({{"name", name}, {"bytes", e.file_size(ec)}, {"belts", belts}});
    }
    return out;
}

CameraManager::Result CameraManager::deleteVideo(const std::string& name) {
    if (!safeVideoName(name)) return Result{400, {{"error", "invalid file name"}}};
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (size_t i = 0; i < cameras_.size(); ++i) {
            if (cameras_[i].source == "video" && cameras_[i].video == name) {
                return Result{409, {{"error", "belt " + std::to_string(i + 1) + " is playing this video — stop it first"}}};
            }
        }
    }
    std::error_code ec;
    if (!fs::remove(fs::path(videoDir_) / name, ec)) return Result{404, {{"error", "video not found"}}};
    LOG_INFO("videos", "deleted " << name);
    return Result{200, {{"deleted", name}}};
}

}  // namespace ccplc
