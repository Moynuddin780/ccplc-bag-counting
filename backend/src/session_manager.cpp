#include "session_manager.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <sstream>

#include "file_util.hpp"
#include "log.hpp"

using json = nlohmann::json;

namespace ccplc {

namespace {

constexpr size_t kMaxText = 160;

// Accepts 3000, "3000" or "" (→ 0). Returns false for anything else.
bool toCount(const json& v, int& out) {
    try {
        if (v.is_number_integer() || v.is_number_unsigned()) {
            out = v.get<int>();
        } else if (v.is_number_float()) {
            out = static_cast<int>(v.get<double>());
        } else if (v.is_string()) {
            const auto s = v.get<std::string>();
            out = s.empty() ? 0 : std::stoi(s);
        } else {
            return false;
        }
    } catch (...) {
        return false;
    }
    return out >= 0 && out <= 10'000'000;
}

std::string csvEscape(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string out = "\"";
    for (char c : s) out += (c == '"') ? std::string("\"\"") : std::string(1, c);
    return out + "\"";
}

}  // namespace

SessionManager::Result SessionManager::error(int status, const std::string& message) {
    return Result{status, json{{"error", message}}};
}

SessionManager::SessionManager(std::string dataDir, int belts, Clock clock)
    : sessionsFile_(dataDir + "/sessions.json"),
      historyFile_(dataDir + "/history.jsonl"),
      clock_(clock ? std::move(clock) : Clock([] { return std::time(nullptr); })),
      sessions_(static_cast<size_t>(std::max(belts, 1))) {
    count_ = static_cast<int>(sessions_.size());
    load();
    flusher_ = std::thread(&SessionManager::flusherLoop, this);
}

SessionManager::~SessionManager() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (flusher_.joinable()) flusher_.join();
    flush();
}

void SessionManager::load() {
    if (auto text = util::readFile(sessionsFile_)) {
        try {
            const json j = json::parse(*text);
            // Belts added at run time are in the file too: grow to the highest belt saved.
            size_t highest = sessions_.size();
            for (const auto& [key, value] : j.items()) {
                const int b = std::atoi(key.c_str());
                if (b > 0 && value.is_object()) highest = std::max(highest, static_cast<size_t>(b));
            }
            sessions_.resize(highest);
            count_ = static_cast<int>(sessions_.size());
            for (size_t i = 0; i < sessions_.size(); ++i) {
                const std::string key = std::to_string(i + 1);
                if (!j.contains(key)) continue;
                const json& s = j[key];
                Session& d = sessions_[i];
                d.id = s.value("id", "");
                d.vessel = s.value("vessel", "");
                d.shipment = s.value("shipment", "");
                d.destination = s.value("destination", "");
                d.pccTarget = s.value("pccTarget", 0);
                d.opcTarget = s.value("opcTarget", 0);
                d.warnThreshold = s.value("warnThreshold", 100);
                d.state = s.value("state", "stopped");
                d.forceStopped = s.value("forceStopped", false);
                d.forceReason = s.value("forceReason", "");
                d.alarmAck = s.value("alarmAck", false);
                d.pcc = s.value("pcc", 0);
                d.opc = s.value("opc", 0);
                d.repPcc = s.value("repPcc", 0);
                d.repOpc = s.value("repOpc", 0);
                d.manualPcc = s.value("manualPcc", 0);
                d.manualOpc = s.value("manualOpc", 0);
                d.startedAt = s.value("startedAt", static_cast<std::time_t>(0));
                d.endedAt = s.value("endedAt", static_cast<std::time_t>(0));
                if (d.state != "running" && d.state != "paused") d.state = "stopped";
            }
            LOG_INFO("sessions", "restored " << sessionsFile_);
        } catch (const std::exception& e) {
            LOG_ERROR("sessions", "ignoring unreadable " << sessionsFile_ << ": " << e.what());
        }
    }

    if (auto text = util::readFile(historyFile_)) {
        std::istringstream lines(*text);
        std::string line;
        size_t bad = 0;
        while (std::getline(lines, line)) {
            if (line.empty()) continue;
            try {
                history_.push_back(json::parse(line));
            } catch (...) {
                ++bad;  // a torn last line after a power cut is skipped, not fatal
            }
        }
        LOG_INFO("sessions", "loaded " << history_.size() << " history records" << (bad ? " (" + std::to_string(bad) + " unreadable lines skipped)" : ""));
    }
}

void SessionManager::markDirtyLocked() {
    dirty_ = true;
    cv_.notify_all();
}

void SessionManager::flusherLoop() {
    std::unique_lock<std::mutex> lock(mu_);
    while (!stopping_) {
        cv_.wait(lock, [this] { return dirty_ || stopping_; });
        if (stopping_) break;
        // Debounce: bags arrive in bursts, one write per second is plenty.
        cv_.wait_for(lock, std::chrono::seconds(1), [this] { return stopping_; });
        lock.unlock();
        flush();
        lock.lock();
    }
}

void SessionManager::flush() {
    json out = json::object();
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!dirty_ && !stopping_) return;
        for (size_t i = 0; i < sessions_.size(); ++i) {
            const Session& s = sessions_[i];
            out[std::to_string(i + 1)] = {
                {"id", s.id}, {"vessel", s.vessel}, {"shipment", s.shipment}, {"destination", s.destination},
                {"pccTarget", s.pccTarget}, {"opcTarget", s.opcTarget}, {"warnThreshold", s.warnThreshold},
                {"state", s.state}, {"forceStopped", s.forceStopped}, {"forceReason", s.forceReason},
                {"alarmAck", s.alarmAck}, {"pcc", s.pcc}, {"opc", s.opc}, {"repPcc", s.repPcc}, {"repOpc", s.repOpc},
                {"manualPcc", s.manualPcc}, {"manualOpc", s.manualOpc}, {"startedAt", s.startedAt},
                {"endedAt", s.endedAt},
            };
        }
        dirty_ = false;
    }
    if (!util::writeFileAtomic(sessionsFile_, out.dump(2))) {
        LOG_ERROR("sessions", "failed to write " << sessionsFile_);
        std::lock_guard<std::mutex> lock(mu_);
        dirty_ = true;  // retry on the next change
    }
}

json SessionManager::toJson(int belt, const Session& s) const {
    const int total = s.pcc + s.opc;
    const int target = s.pccTarget + s.opcTarget;
    return {
        {"belt", belt}, {"id", s.id}, {"vessel", s.vessel}, {"shipment", s.shipment},
        {"destination", s.destination}, {"pccTarget", s.pccTarget}, {"opcTarget", s.opcTarget},
        {"warnThreshold", s.warnThreshold}, {"state", s.state}, {"forceStopped", s.forceStopped},
        {"forceReason", s.forceReason}, {"alarmAck", s.alarmAck}, {"pcc", s.pcc}, {"opc", s.opc},
        {"repPcc", s.repPcc}, {"repOpc", s.repOpc}, {"manualPcc", s.manualPcc}, {"manualOpc", s.manualOpc},
        {"total", total}, {"totalTarget", target}, {"remaining", std::max(target - total, 0)},
        {"startedAt", s.startedAt ? util::isoLocal(s.startedAt) : ""},
        {"endedAt", s.endedAt ? util::isoLocal(s.endedAt) : ""},
        {"shift", s.startedAt ? util::shiftOf(s.startedAt) : ""},
    };
}

json SessionManager::list() const {
    std::lock_guard<std::mutex> lock(mu_);
    json out = json::object();
    for (size_t i = 0; i < sessions_.size(); ++i) out[std::to_string(i + 1)] = toJson(static_cast<int>(i + 1), sessions_[i]);
    return out;
}

void SessionManager::addBags(Session& s, bool pcc, int n) {
    const int target = s.pccTarget + s.opcTarget;
    for (int i = 0; i < n; ++i) {
        const bool overTarget = target > 0 && s.pcc + s.opc >= target;  // no target: an open-ended count
        if (pcc) (overTarget ? s.repPcc : s.pcc) += 1;
        else (overTarget ? s.repOpc : s.opc) += 1;
    }
}

void SessionManager::onBagCounted(int belt, const std::string& product) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return;
    Session& s = sessions_[belt - 1];
    if (s.state != "running") return;  // paused / stopped: bags are not booked
    if (product == "PCC") addBags(s, true, 1);
    else if (product == "OPC") addBags(s, false, 1);
    else return;
    markDirtyLocked();
}

SessionManager::Result SessionManager::update(int belt, const json& patch) {
    if (!patch.is_object()) return error(400, "expected a JSON object");
    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return error(404, "unknown belt");
    Session& s = sessions_[belt - 1];
    if (s.state == "running") return error(409, "pause or stop the session before changing its setup");

    Session next = s;
    for (const char* key : {"vessel", "shipment", "destination"}) {
        if (!patch.contains(key)) continue;
        if (!patch[key].is_string()) return error(400, std::string(key) + " must be text");
        std::string v = patch[key].get<std::string>();
        if (v.size() > kMaxText) return error(400, std::string(key) + " is too long");
        if (std::string(key) == "vessel") next.vessel = v;
        else if (std::string(key) == "shipment") next.shipment = v;
        else next.destination = v;
    }
    for (const char* key : {"pccTarget", "opcTarget", "warnThreshold"}) {
        if (!patch.contains(key)) continue;
        int v = 0;
        if (!toCount(patch[key], v)) return error(400, std::string(key) + " must be a whole number ≥ 0");
        if (std::string(key) == "pccTarget") next.pccTarget = v;
        else if (std::string(key) == "opcTarget") next.opcTarget = v;
        else next.warnThreshold = v;
    }
    s = next;
    markDirtyLocked();
    return Result{200, toJson(belt, s)};
}

SessionManager::Result SessionManager::start(int belt) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return error(404, "unknown belt");
    Session& s = sessions_[belt - 1];
    if (s.state == "running") return error(409, "session is already running");
    if (s.state == "stopped") {
        const std::time_t now = clock_();
        s.id = "B" + std::to_string(belt) + "-" + util::compactLocal(now);
        s.pcc = s.opc = s.repPcc = s.repOpc = s.manualPcc = s.manualOpc = 0;
        s.startedAt = now;
        s.endedAt = 0;
        s.forceStopped = false;
        s.forceReason.clear();
        LOG_INFO("sessions", "belt " << belt << " started " << s.id << " (" << s.vessel << ", target " << (s.pccTarget + s.opcTarget > 0 ? std::to_string(s.pccTarget + s.opcTarget) : std::string("none")) << ")");
    }
    s.state = "running";
    s.alarmAck = false;
    markDirtyLocked();
    return Result{200, toJson(belt, s)};
}

void SessionManager::ensureBelts(int n) {
    std::lock_guard<std::mutex> lock(mu_);
    if (n <= static_cast<int>(sessions_.size())) return;
    sessions_.resize(static_cast<size_t>(n));
    count_ = n;
    markDirtyLocked();
}

bool SessionManager::resetBelt(int belt) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return false;
    Session& s = sessions_[belt - 1];
    if (s.state != "stopped") return false;
    s = Session{};
    markDirtyLocked();
    return true;
}

SessionManager::Result SessionManager::pause(int belt) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return error(404, "unknown belt");
    Session& s = sessions_[belt - 1];
    if (s.state != "running") return error(409, "session is not running");
    s.state = "paused";
    markDirtyLocked();
    return Result{200, toJson(belt, s)};
}

json SessionManager::reportRecord(int belt, const Session& s) const {
    const int target = s.pccTarget + s.opcTarget;
    std::string status = s.state != "stopped" ? "In Progress"
                         : s.forceStopped    ? "Force Stopped"
                         : (target <= 0 || s.pcc + s.opc >= target ? "Completed" : "Under-Delivered");
    return {
        {"kind", "session"}, {"id", s.id}, {"belt", belt},
        {"date", s.startedAt ? util::dateLocal(s.startedAt) : ""},
        {"shift", s.startedAt ? util::shiftOf(s.startedAt) : ""},
        {"vessel", s.vessel}, {"shipment", s.shipment}, {"destination", s.destination},
        {"pccTarget", s.pccTarget}, {"opcTarget", s.opcTarget},
        {"pcc", s.pcc}, {"opc", s.opc}, {"repPcc", s.repPcc}, {"repOpc", s.repOpc},
        {"replaced", s.repPcc + s.repOpc}, {"manual", s.manualPcc + s.manualOpc},
        {"total", s.pcc + s.opc + s.repPcc + s.repOpc}, {"status", status}, {"remark", s.forceReason},
        {"startedAt", s.startedAt ? util::isoLocal(s.startedAt) : ""},
        {"endedAt", s.endedAt ? util::isoLocal(s.endedAt) : ""},
        {"startedEpoch", s.startedAt},
    };
}

void SessionManager::endSession(int belt, Session& s) {
    s.state = "stopped";
    s.endedAt = clock_();
    if (!s.id.empty()) {
        json rec = reportRecord(belt, s);
        history_.push_back(rec);
        if (!util::appendLine(historyFile_, rec.dump())) LOG_ERROR("sessions", "failed to append " << historyFile_);
        LOG_INFO("sessions", "belt " << belt << " " << rec["status"].get<std::string>() << " " << s.id
                                     << " total=" << rec["total"].get<int>());
    }
    markDirtyLocked();
}

SessionManager::Result SessionManager::stop(int belt) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return error(404, "unknown belt");
    Session& s = sessions_[belt - 1];
    if (s.state == "stopped") return error(409, "session is already stopped");
    endSession(belt, s);
    return Result{200, toJson(belt, s)};
}

SessionManager::Result SessionManager::forceStop(int belt, const std::string& reason) {
    std::string trimmed = reason;
    trimmed.erase(0, trimmed.find_first_not_of(" \t\r\n"));
    if (trimmed.empty()) return error(400, "a reason is required for a force stop");
    if (trimmed.size() > 500) return error(400, "reason is too long");
    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return error(404, "unknown belt");
    Session& s = sessions_[belt - 1];
    if (s.state == "stopped") return error(409, "session is already stopped");
    s.forceStopped = true;
    s.forceReason = trimmed;
    endSession(belt, s);
    return Result{200, toJson(belt, s)};
}

SessionManager::Result SessionManager::ackAlarm(int belt) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return error(404, "unknown belt");
    sessions_[belt - 1].alarmAck = true;
    markDirtyLocked();
    return Result{200, toJson(belt, sessions_[belt - 1])};
}

SessionManager::Result SessionManager::manualEntry(int belt, const std::string& product, int count,
                                                   const std::string& remark) {
    if (product != "PCC" && product != "OPC") return error(400, "product must be PCC or OPC");
    if (count <= 0 || count > 100000) return error(400, "count must be between 1 and 100000");
    std::string trimmed = remark;
    trimmed.erase(0, trimmed.find_first_not_of(" \t\r\n"));
    if (trimmed.empty()) return error(400, "a remark is required for a manual entry");
    if (trimmed.size() > 500) return error(400, "remark is too long");

    std::lock_guard<std::mutex> lock(mu_);
    if (!validBelt(belt)) return error(404, "unknown belt");
    Session& s = sessions_[belt - 1];
    if (s.state == "stopped") return error(409, "belt " + std::to_string(belt) + " has no active session");

    addBags(s, product == "PCC", count);
    (product == "PCC" ? s.manualPcc : s.manualOpc) += count;
    const std::time_t now = clock_();
    json rec = {{"kind", "manual"}, {"sessionId", s.id}, {"belt", belt}, {"date", util::dateLocal(now)},
                {"shift", util::shiftOf(now)}, {"at", util::isoLocal(now)}, {"vessel", s.vessel},
                {"shipment", s.shipment}, {"product", product}, {"count", count}, {"remark", trimmed}};
    history_.push_back(rec);
    if (!util::appendLine(historyFile_, rec.dump())) LOG_ERROR("sessions", "failed to append " << historyFile_);
    LOG_WARN("sessions", "manual entry belt " << belt << ": +" << count << " " << product << " (" << trimmed << ")");
    markDirtyLocked();
    return Result{200, toJson(belt, s)};
}

json SessionManager::reports(const std::string& from, const std::string& to, const std::string& shift,
                             int belt) const {
    auto keep = [&](const json& r) {
        const std::string date = r.value("date", "");
        if (!from.empty() && date < from) return false;
        if (!to.empty() && date > to) return false;
        if (!shift.empty() && r.value("shift", "") != shift) return false;
        if (belt > 0 && r.value("belt", 0) != belt) return false;
        return true;
    };

    std::lock_guard<std::mutex> lock(mu_);
    json sessions = json::array(), manual = json::array();
    for (const auto& r : history_) {
        if (!keep(r)) continue;
        (r.value("kind", "") == "manual" ? manual : sessions).push_back(r);
    }
    for (size_t i = 0; i < sessions_.size(); ++i) {
        const Session& s = sessions_[i];
        if (s.state == "stopped" || s.id.empty()) continue;
        json rec = reportRecord(static_cast<int>(i + 1), s);
        if (keep(rec)) sessions.push_back(rec);
    }
    std::sort(sessions.begin(), sessions.end(), [](const json& a, const json& b) {
        return a.value("startedAt", "") > b.value("startedAt", "");
    });
    std::sort(manual.begin(), manual.end(), [](const json& a, const json& b) { return a.value("at", "") > b.value("at", ""); });

    int pcc = 0, opc = 0, replaced = 0;
    for (const auto& r : sessions) {
        pcc += r.value("pcc", 0);
        opc += r.value("opc", 0);
        replaced += r.value("replaced", 0);
    }
    return {{"sessions", sessions}, {"manual", manual},
            {"totals", {{"pcc", pcc}, {"opc", opc}, {"replaced", replaced}, {"total", pcc + opc + replaced}}}};
}

std::string SessionManager::reportsCsv(const std::string& from, const std::string& to, const std::string& shift,
                                       int belt) const {
    const json r = reports(from, to, shift, belt);
    std::ostringstream out;
    out << "Date,Shift,Belt,Vessel,Shipment No,Destination,PCC Target,OPC Target,PCC,OPC,Replaced,Manual,Total,"
           "Status,Started,Ended,Remark\n";
    for (const auto& s : r["sessions"]) {
        out << csvEscape(s.value("date", "")) << ',' << csvEscape(s.value("shift", "")) << ',' << s.value("belt", 0)
            << ',' << csvEscape(s.value("vessel", "")) << ',' << csvEscape(s.value("shipment", "")) << ','
            << csvEscape(s.value("destination", "")) << ',' << s.value("pccTarget", 0) << ','
            << s.value("opcTarget", 0) << ',' << s.value("pcc", 0) << ',' << s.value("opc", 0) << ','
            << s.value("replaced", 0) << ',' << s.value("manual", 0) << ',' << s.value("total", 0) << ','
            << csvEscape(s.value("status", "")) << ',' << csvEscape(s.value("startedAt", "")) << ','
            << csvEscape(s.value("endedAt", "")) << ',' << csvEscape(s.value("remark", "")) << '\n';
    }
    if (!r["manual"].empty()) {
        out << "\nManual entries\nAt,Shift,Belt,Vessel,Shipment No,Product,Count,Remark\n";
        for (const auto& m : r["manual"]) {
            out << csvEscape(m.value("at", "")) << ',' << csvEscape(m.value("shift", "")) << ','
                << m.value("belt", 0) << ',' << csvEscape(m.value("vessel", "")) << ','
                << csvEscape(m.value("shipment", "")) << ',' << m.value("product", "") << ','
                << m.value("count", 0) << ',' << csvEscape(m.value("remark", "")) << '\n';
        }
    }
    return out.str();
}

}  // namespace ccplc
