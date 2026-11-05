// Loading sessions (one per belt), owned by the backend so counting continues with no browser open.
//
//   stopped ──start──▶ running ──pause──▶ paused ──start──▶ running
//      ▲                  │                  │
//      └──── stop / force-stop ◀─────────────┘     (stop writes a report record)
//
// Bags beyond the PCC+OPC target are booked as "replaced" (a session without a target counts open-ended). State is saved to data/sessions.json
// (debounced, atomic) and finished sessions + manual entries are appended to data/history.jsonl.
#pragma once

#include <atomic>
#include <condition_variable>
#include <ctime>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "json.hpp"

namespace ccplc {

struct Session {
    std::string id;
    std::string vessel, shipment, destination;
    int pccTarget = 0, opcTarget = 0, warnThreshold = 100;
    std::string state = "stopped";  // running | paused | stopped
    bool forceStopped = false;
    std::string forceReason;
    bool alarmAck = false;
    int pcc = 0, opc = 0, repPcc = 0, repOpc = 0;  // automatic + manual
    int manualPcc = 0, manualOpc = 0;              // manual share of the above
    std::time_t startedAt = 0, endedAt = 0;
};

class SessionManager {
public:
    struct Result {
        int status = 200;  // HTTP status to return
        nlohmann::json body;
    };
    using Clock = std::function<std::time_t()>;

    SessionManager(std::string dataDir, int belts, Clock clock = nullptr);
    ~SessionManager();

    SessionManager(const SessionManager&) = delete;
    SessionManager& operator=(const SessionManager&) = delete;

    // Called by the camera pipeline for every counted bag. product is "PCC" or "OPC".
    void onBagCounted(int belt, const std::string& product);

    nlohmann::json list() const;
    Result update(int belt, const nlohmann::json& patch);
    Result start(int belt);
    Result pause(int belt);
    Result stop(int belt);
    // A conveyor belt was removed: forget its shipment setup. False while a session runs / is paused.
    bool resetBelt(int belt);
    bool validBelt(int belt) const { return belt >= 1 && belt <= count_.load(); }
    // Belts are added at run time (no fixed number): make room for belts 1..n.
    void ensureBelts(int n);
    Result forceStop(int belt, const std::string& reason);
    Result ackAlarm(int belt);
    Result manualEntry(int belt, const std::string& product, int count, const std::string& remark);

    // from/to: YYYY-MM-DD inclusive ("" = open). shift: A/B/C/"" . belt: 0 = all. Active sessions included.
    nlohmann::json reports(const std::string& from, const std::string& to, const std::string& shift, int belt) const;
    std::string reportsCsv(const std::string& from, const std::string& to, const std::string& shift, int belt) const;

    void flush();  // write sessions.json now

private:
    nlohmann::json toJson(int belt, const Session& s) const;
    nlohmann::json reportRecord(int belt, const Session& s) const;
    void addBags(Session& s, bool pcc, int n);
    void endSession(int belt, Session& s);
    void load();
    void markDirtyLocked();
    void flusherLoop();
    static Result error(int status, const std::string& message);

    std::string sessionsFile_, historyFile_;
    Clock clock_;
    mutable std::mutex mu_;
    std::vector<Session> sessions_;
    std::atomic<int> count_{0};  // sessions_.size(), readable without the lock
    std::vector<nlohmann::json> history_;
    bool dirty_ = false;
    bool stopping_ = false;
    std::condition_variable cv_;
    std::thread flusher_;
};

}  // namespace ccplc
