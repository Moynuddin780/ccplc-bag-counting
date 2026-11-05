// Owns the per-belt camera configuration (data/cameras.json), the CameraSource pipelines and the
// recorded-video library (data/videos). Counted bags are forwarded to the SessionManager.
#pragma once

#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include "camera_source.hpp"
#include "config.hpp"
#include "detector.hpp"
#include "json.hpp"
#include "session_manager.hpp"
#include "types.hpp"

namespace ccplc {

class CameraManager {
public:
    struct Result {
        int status = 200;
        nlohmann::json body;
    };

    CameraManager(const AppConfig& config, Detector& detector, SessionManager& sessions);
    ~CameraManager();

    void startAll();
    void stopAll();

    // Belt / camera slots: config pipeline.belts at start, one more whenever a belt or camera is added
    // and no slot is free (no upper limit). Slots are never deleted, so CameraSource references stay valid.
    int belts() const;
    bool validBelt(int belt) const { return belt >= 1 && belt <= belts(); }
    CameraSource& source(int belt);

    nlohmann::json camerasJson() const;  // configuration (for the Camera Configuration page)
    nlohmann::json statusJson() const;   // live pipeline metrics (for the dashboard)

    Result updateCamera(int belt, const nlohmann::json& patch);
    // Reserves the first free slot. requireSource=false adds a conveyor belt whose camera is set later.
    Result addCamera(const nlohmann::json& body, bool requireSource = true);
    Result removeCamera(int belt);                 // 409 while a loading session is open on it
    void restartPipeline(int belt);                // reconnect (e.g. after the camera's stream settings changed)
    std::string cameraUrl(int belt) const;         // the belt's main RTSP URL (or its substream URL), "" if none
    Result setZone(int belt, const nlohmann::json& points, const nlohmann::json& roof);  // roof: [] = flat zone

    std::string videoDir() const { return videoDir_; }
    nlohmann::json listVideos() const;
    Result deleteVideo(const std::string& name);
    static bool safeVideoName(const std::string& name);

private:
    nlohmann::json cameraJson(int belt, const CameraConfig& c) const;
    nlohmann::json persistJson(const CameraConfig& c) const;
    void load();
    bool persistLocked() const;
    std::unique_ptr<CameraSource> makeSource(int belt);
    CameraSource* src(int belt) const;                // nullptr for an unknown belt
    std::vector<CameraSource*> allSources() const;    // snapshot, in belt order

    const AppConfig& config_;
    SessionManager& sessions_;
    std::string configFile_, videoDir_;
    Detector& detector_;
    // Lock order: slotsMu_ before mu_. slotsMu_ guards the size of sources_ (and the append of a slot).
    mutable std::shared_mutex slotsMu_;
    mutable std::mutex mu_;
    std::vector<CameraConfig> cameras_;
    std::vector<std::unique_ptr<CameraSource>> sources_;
};

}  // namespace ccplc
