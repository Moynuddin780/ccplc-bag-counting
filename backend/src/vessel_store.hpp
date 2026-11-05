// Saved vessels (master data) for the shipment setup: picking one on the dashboard fills the vessel
// name, shipment no. and destination. Stored in data/vessels.json (atomic writes); the first run seeds
// the vessels the dashboard used to have built in.
#pragma once

#include <mutex>
#include <string>
#include <vector>

#include "json.hpp"

namespace ccplc {

class VesselStore {
public:
    struct Result {
        int status = 200;  // HTTP status to return
        nlohmann::json body;
    };

    explicit VesselStore(std::string dataDir);

    nlohmann::json list() const;  // sorted by name
    Result add(const nlohmann::json& body);              // {vessel, shipment?, destination?}
    Result update(int id, const nlohmann::json& body);   // any of the same fields
    Result remove(int id);

private:
    struct Vessel {
        int id = 0;
        std::string vessel, shipment, destination;
    };

    static nlohmann::json toJson(const Vessel& v);
    // Applies the fields present in `body` to `v`; returns an error message, empty when valid.
    std::string apply(const nlohmann::json& body, Vessel& v) const;
    bool persistLocked() const;

    std::string file_;
    mutable std::mutex mu_;
    std::vector<Vessel> vessels_;
    int nextId_ = 1;
};

}  // namespace ccplc
