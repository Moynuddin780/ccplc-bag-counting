#include "vessel_store.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <tuple>

#include "file_util.hpp"
#include "log.hpp"

namespace fs = std::filesystem;
using nlohmann::json;

namespace ccplc {

namespace {

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

VesselStore::VesselStore(std::string dataDir) : file_((fs::path(dataDir) / "vessels.json").string()) {
    if (const auto text = util::readFile(file_)) {
        try {
            const json j = json::parse(*text);
            nextId_ = j.value("nextId", 1);
            for (const auto& v : j.value("vessels", json::array())) {
                Vessel x{v.value("id", 0), v.value("vessel", ""), v.value("shipment", ""), v.value("destination", "")};
                if (x.id <= 0 || trim(x.vessel).empty()) continue;
                vessels_.push_back(x);
                nextId_ = std::max(nextId_, x.id + 1);
            }
            LOG_INFO("vessels", "loaded " << vessels_.size() << " saved vessels");
            return;
        } catch (const std::exception& e) {
            LOG_WARN("vessels", file_ << " is unreadable (" << e.what() << ") — starting with the default list");
        }
    }
    for (const auto& [vessel, shipment, destination] : std::initializer_list<std::array<const char*, 3>>{
             {"MV Karnaphuli Star", "SHP-2607-114", "Chattogram Anchorage"},
             {"MV Meghna Princess", "SHP-2607-109", "Mongla Port"},
             {"MV Padma Glory", "SHP-2606-097", "Payra Terminal"},
             {"MV Jamuna Trader", "SHP-2606-088", "Narayanganj Ghat"}}) {
        vessels_.push_back(Vessel{nextId_++, vessel, shipment, destination});
    }
    std::lock_guard<std::mutex> lock(mu_);
    persistLocked();
}

json VesselStore::toJson(const Vessel& v) {
    return {{"id", v.id}, {"vessel", v.vessel}, {"shipment", v.shipment}, {"destination", v.destination}};
}

json VesselStore::list() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<Vessel> sorted = vessels_;
    std::sort(sorted.begin(), sorted.end(), [](const Vessel& a, const Vessel& b) { return lower(a.vessel) < lower(b.vessel); });
    json out = json::array();
    for (const auto& v : sorted) out.push_back(toJson(v));
    return out;
}

std::string VesselStore::apply(const json& body, Vessel& v) const {
    if (!body.is_object()) return "expected a JSON object";
    for (auto [key, field, max] : {std::tuple<const char*, std::string*, size_t>{"vessel", &v.vessel, 80},
                                   {"shipment", &v.shipment, 40}, {"destination", &v.destination, 80}}) {
        if (!body.contains(key)) continue;
        if (!body[key].is_string()) return std::string(key) + " must be text";
        const std::string value = trim(body[key].get<std::string>());
        if (value.size() > max) return std::string(key) + " is too long (max " + std::to_string(max) + " characters)";
        if (std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 0x20; })) {
            return std::string(key) + " contains control characters";
        }
        *field = value;
    }
    if (v.vessel.empty()) return "enter the vessel name";
    for (const auto& o : vessels_) {
        if (o.id != v.id && lower(o.vessel) == lower(v.vessel)) return "dup:" + o.vessel;
    }
    return "";
}

VesselStore::Result VesselStore::add(const json& body) {
    std::lock_guard<std::mutex> lock(mu_);
    Vessel v;
    v.id = nextId_;
    if (const std::string err = apply(body, v); !err.empty()) {
        if (err.rfind("dup:", 0) == 0) return Result{409, {{"error", err.substr(4) + " is already in the vessel list"}}};
        return Result{400, {{"error", err}}};
    }
    ++nextId_;
    vessels_.push_back(v);
    if (!persistLocked()) {
        vessels_.pop_back();
        return Result{500, {{"error", "could not save the vessel list"}}};
    }
    LOG_INFO("vessels", "added " << v.vessel);
    return Result{201, toJson(v)};
}

VesselStore::Result VesselStore::update(int id, const json& body) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = std::find_if(vessels_.begin(), vessels_.end(), [id](const Vessel& v) { return v.id == id; });
    if (it == vessels_.end()) return Result{404, {{"error", "vessel not found"}}};
    Vessel next = *it;
    if (const std::string err = apply(body, next); !err.empty()) {
        if (err.rfind("dup:", 0) == 0) return Result{409, {{"error", err.substr(4) + " is already in the vessel list"}}};
        return Result{400, {{"error", err}}};
    }
    const Vessel before = *it;
    *it = next;
    if (!persistLocked()) {
        *it = before;
        return Result{500, {{"error", "could not save the vessel list"}}};
    }
    return Result{200, toJson(next)};
}

VesselStore::Result VesselStore::remove(int id) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = std::find_if(vessels_.begin(), vessels_.end(), [id](const Vessel& v) { return v.id == id; });
    if (it == vessels_.end()) return Result{404, {{"error", "vessel not found"}}};
    const Vessel removed = *it;
    vessels_.erase(it);
    if (!persistLocked()) {
        vessels_.push_back(removed);
        return Result{500, {{"error", "could not save the vessel list"}}};
    }
    LOG_INFO("vessels", "removed " << removed.vessel);
    return Result{200, {{"removed", id}}};
}

bool VesselStore::persistLocked() const {
    json arr = json::array();
    for (const auto& v : vessels_) arr.push_back(toJson(v));
    return util::writeFileAtomic(file_, json{{"nextId", nextId_}, {"vessels", arr}}.dump(2));
}

}  // namespace ccplc
