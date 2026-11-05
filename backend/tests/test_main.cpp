// Unit tests for the NPU-independent logic: YOLO decoding, tracking/zone counting, sessions.
// Run: ctest --test-dir build --output-on-failure   (or ./build/ccplc_tests)
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "file_util.hpp"
#include "session_manager.hpp"
#include "yolo_decoder.hpp"
#include "zone_counter.hpp"
#include "link_probe.hpp"
#include "camera_control.hpp"
#include "crypto.hpp"
#include "xml_lite.hpp"
#include "vessel_store.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace ccplc;
namespace fs = std::filesystem;

static int g_failed = 0, g_checks = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(cond)) {                                                                    \
            ++g_failed;                                                                   \
            std::cerr << "  FAIL " << __FILE__ << ":" << __LINE__ << "  " #cond << "\n"; \
        }                                                                                 \
    } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))

static void run(const char* name, const std::function<void()>& fn) {
    const int before = g_failed;
    fn();
    std::cout << (g_failed == before ? "[ OK ] " : "[FAIL] ") << name << "\n";
}

static std::string tempDir() {
    char tmpl[] = "/tmp/ccplc-test-XXXXXX";
    return mkdtemp(tmpl);
}

static Detection box(float cx, float cy, float half, float score, int cls) {
    return Detection{cx - half, cy - half, cx + half, cy + half, score, cls};
}

int main() {
    run("layout detection", [] {
        CHECK(detectLayout({1, 300, 6}, 2) == OutputLayout::EndToEnd);
        CHECK(detectLayout({1, 6, 8400}, 2) == OutputLayout::Raw);
        CHECK(detectLayout({1, 8400, 6}, 2) == OutputLayout::RawTransposed);
        CHECK(detectLayout({1, 84, 8400}, 80) == OutputLayout::Raw);
        CHECK(detectLayout({1, 300, 6}, 2, "raw") == OutputLayout::RawTransposed);  // forced: 300 anchors x (4+2)
        CHECK(detectLayout({1, 10}, 2) == OutputLayout::Unknown);
    });

    run("end2end decode keeps rows above threshold", [] {
        const std::vector<float> out = {10, 10, 50, 50, 0.9f, 1,  //
                                        0, 0, 5, 5, 0.2f, 0,      //
                                        60, 60, 90, 90, 0.8f, 0};
        const auto d = decodeYolo(OutputLayout::EndToEnd, out.data(), {1, 3, 6}, 2, 0.4f, 0.45f);
        CHECK_EQ(d.size(), 2u);
        CHECK_EQ(d[0].classId, 1);
        CHECK(d[1].x2 == 90.f);
    });

    run("raw decode + class-aware NMS", [] {
        // channels-first [1, 6, 4]: rows cx, cy, w, h, cls0, cls1 ; 4 anchors
        const std::vector<float> out = {
            100, 102, 300, 100,  // cx
            100, 101, 300, 100,  // cy
            40, 40, 40, 40,      // w
            40, 40, 40, 40,      // h
            0.9f, 0.8f, 0.7f, 0.1f,  // class 0
            0.1f, 0.1f, 0.1f, 0.6f,  // class 1
        };
        const auto d = decodeYolo(OutputLayout::Raw, out.data(), {1, 6, 4}, 2, 0.4f, 0.45f);
        CHECK_EQ(d.size(), 3u);  // anchor 1 suppressed by anchor 0; anchor 3 (class 1) overlaps but other class
        CHECK(d[0].score > 0.89f);
        CHECK_EQ(d[0].classId, 0);
    });

    run("point in polygon", [] {
        const Zone sq{{0.2f, 0.2f}, {0.8f, 0.2f}, {0.8f, 0.8f}, {0.2f, 0.8f}};
        CHECK(ZoneCounter::pointInPolygon(0.5f, 0.5f, sq));
        CHECK(!ZoneCounter::pointInPolygon(0.1f, 0.5f, sq));
        CHECK(!ZoneCounter::pointInPolygon(0.9f, 0.9f, sq));
    });

    const Zone middle{{0.4f, 0.0f}, {0.6f, 0.0f}, {0.6f, 1.0f}, {0.4f, 1.0f}};  // vertical band, 1000x500 frame

    run("a bag crossing the zone is counted once", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);
        int counted = 0;
        for (int i = 0; i <= 40; ++i) counted += static_cast<int>(c.update({box(25.f * i, 250, 40, 0.9f, 1)}, 1000, 500, i * 40).size());
        CHECK_EQ(counted, 1);
    });

    run("no zone means no count", [] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        int counted = 0;
        for (int i = 0; i <= 40; ++i) counted += static_cast<int>(c.update({box(25.f * i, 250, 40, 0.9f, 1)}, 1000, 500, i * 40).size());
        CHECK_EQ(counted, 0);
    });

    run("flickering label counts once, as the majority class", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);
        std::vector<int> counted;
        for (int i = 0; i <= 40; ++i) {
            const int cls = (i % 3 == 0) ? 0 : 1;  // mostly class 1
            for (int k : c.update({box(25.f * i, 250, 40, 0.9f, cls)}, 1000, 500, i * 40)) counted.push_back(k);
        }
        CHECK_EQ(counted.size(), 1u);
        CHECK(!counted.empty() && counted[0] == 1);
    });

    run("short detection dropout does not double count", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);
        int counted = 0;
        for (int i = 0; i <= 40; ++i) {
            std::vector<Detection> dets;
            if (i < 18 || i > 21) dets.push_back(box(25.f * i, 250, 40, 0.9f, 0));  // missed for 4 frames inside the zone
            counted += static_cast<int>(c.update(dets, 1000, 500, i * 40).size());
        }
        CHECK_EQ(counted, 1);
    });

    run("two bags side by side count twice", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);
        int counted = 0;
        for (int i = 0; i <= 40; ++i) {
            counted += static_cast<int>(
                c.update({box(25.f * i, 120, 40, 0.9f, 0), box(25.f * i, 380, 40, 0.9f, 1)}, 1000, 500, i * 40).size());
        }
        CHECK_EQ(counted, 2);
    });

    run("a box that first appears inside the zone is not counted", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);
        int counted = 0;
        for (int i = 0; i < 30; ++i) counted += static_cast<int>(c.update({box(500, 250, 40, 0.9f, 0)}, 1000, 500, i * 40).size());
        CHECK_EQ(counted, 0);
    });

    run("a duplicate box on a counted bag is ignored", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);
        int counted = 0;
        for (int i = 0; i <= 40; ++i) {
            std::vector<Detection> dets{box(25.f * i, 250, 60, 0.9f, 1)};
            if (i >= 14 && i <= 30) dets.push_back(Detection{25.f * i - 80, 210, 25.f * i + 30, 320, 0.45f, 1});  // second, offset box
            counted += static_cast<int>(c.update(dets, 1000, 500, i * 40).size());
        }
        CHECK_EQ(counted, 1);
    });

    run("a one-frame false positive is not counted", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);
        int counted = static_cast<int>(c.update({box(500, 250, 40, 0.9f, 0)}, 1000, 500, 0).size());
        for (int i = 1; i < 60; ++i) counted += static_cast<int>(c.update({}, 1000, 500, i * 40).size());
        CHECK_EQ(counted, 0);
    });

    // 3-D zone: floor on the belt at y 0.6..0.8, roof 0.3 higher. A bag riding at y = 0.5 is above the
    // floor — inside the box, but outside a flat zone.
    const Zone floor{{0.4f, 0.6f}, {0.6f, 0.6f}, {0.6f, 0.8f}, {0.4f, 0.8f}};
    const Zone roof{{0.4f, 0.3f}, {0.6f, 0.3f}, {0.6f, 0.5f}, {0.4f, 0.5f}};

    run("3-D zone: a bag passing through the box is counted once", [&] {
        ZoneCounter flat({1500, 0.15f, 2, 2}), box3d({1500, 0.15f, 2, 2});
        flat.setZone(floor);
        box3d.setZone(floor, roof);
        CHECK(box3d.insideVolume(0.5f, 0.45f) && !flat.insideVolume(0.5f, 0.45f));
        int nFlat = 0, n3d = 0;
        for (int i = 0; i <= 40; ++i) {
            nFlat += static_cast<int>(flat.update({box(25.f * i, 225, 40, 0.9f, 1)}, 1000, 500, i * 40).size());
            n3d += static_cast<int>(box3d.update({box(25.f * i, 225, 40, 0.9f, 1)}, 1000, 500, i * 40).size());
        }
        CHECK_EQ(nFlat, 0);
        CHECK_EQ(n3d, 1);
    });

    run("3-D zone: a roof that does not match the floor is ignored", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(floor, Zone{{0.4f, 0.3f}, {0.6f, 0.3f}, {0.5f, 0.5f}});
        CHECK(c.zoneTop().empty());
        CHECK(!c.insideVolume(0.5f, 0.45f));
    });

    run("a counted bag stays boxed through the zone, then disappears", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);  // x 400..600 of a 1000 px frame
        bool boxedBefore = false, countedInsideBoxed = false, boxedAfterExit = false, touchedBeforeInside = false;
        for (int i = 0; i <= 40; ++i) {
            const float x = 25.f * i;
            c.update({box(x, 250, 40, 0.9f, 1)}, 1000, 500, i * 40);
            for (const auto& t : c.tracks()) {
                if (x < 360) boxedBefore |= !t.passed;
                if (x > 360 && x < 400) touchedBeforeInside |= t.touching && !t.inside;  // box edge over the zone, centre not yet
                if (t.counted && t.inside) countedInsideBoxed |= !t.passed;
                if (x > 660) boxedAfterExit |= !t.passed;
            }
        }
        CHECK(boxedBefore && touchedBeforeInside && countedInsideBoxed && !boxedAfterExit);
    });

    run("touching the 3-D box: overlap, corner inside the bag, no overlap", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(floor, roof);
        CHECK(c.touchesVolume(0.30f, 0.40f, 0.42f, 0.45f));   // right edge over the box's left wall
        CHECK(c.touchesVolume(0.35f, 0.25f, 0.65f, 0.85f));   // bag larger than the box: box corners inside it
        CHECK(!c.touchesVolume(0.05f, 0.05f, 0.20f, 0.20f));  // far away
    });

    run("bags re-appearing beyond the zone are not boxed, bags before it are", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setZone(middle);
        int64_t now = 0, counted = 0;
        for (int bag = 0; bag < 3; ++bag) {  // three bags travel left → right: the direction is learned
            for (int i = 0; i <= 40; ++i, now += 40) counted += c.update({box(25.f * i, 250, 40, 0.9f, 0)}, 1000, 500, now).size();
            now += 2000;  // let the track expire
            c.update({}, 1000, 500, now);
        }
        CHECK_EQ(counted, 3);
        c.update({box(900, 250, 40, 0.9f, 0), box(100, 250, 40, 0.9f, 0)}, 1000, 500, now += 40);
        bool beyondBoxed = false, beforeBoxed = false;
        for (const auto& t : c.tracks()) (t.box.x1 > 500 ? beyondBoxed : beforeBoxed) |= !t.passed;
        CHECK(!beyondBoxed && beforeBoxed);
    });

    run("line: bags on the counted side are not boxed", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setLine(CountLine{0.2f, 0.5f, 0.8f, 0.5f, true});
        c.setMode(ZoneCounter::Mode::Line);
        c.update({box(500, 400, 30, 0.9f, 1), box(500, 100, 30, 0.9f, 1)}, 1000, 500, 0);
        bool belowBoxed = false, aboveBoxed = false;
        for (const auto& t : c.tracks()) (t.box.y1 > 250 ? belowBoxed : aboveBoxed) |= !t.passed;
        CHECK(!belowBoxed && aboveBoxed);
    });

    // Line drawn left→right at y = 0.5 of a 1000x500 frame: the arrow points down the picture.
    const CountLine across{0.2f, 0.5f, 0.8f, 0.5f, true};

    run("line: a bag moving down across the line is counted once", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setLine(across);
        c.setMode(ZoneCounter::Mode::Line);
        int counted = 0;
        for (int i = 0; i <= 40; ++i) counted += static_cast<int>(c.update({box(500, 50.f + 10.f * i, 30, 0.9f, 1)}, 1000, 500, i * 40).size());
        CHECK_EQ(counted, 1);
    });

    run("line: a bag moving the other way is not counted", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setLine(across);
        c.setMode(ZoneCounter::Mode::Line);
        int counted = 0;
        for (int i = 0; i <= 40; ++i) counted += static_cast<int>(c.update({box(500, 450.f - 10.f * i, 30, 0.9f, 1)}, 1000, 500, i * 40).size());
        CHECK_EQ(counted, 0);
    });

    run("line: passing beside the end of the line is not counted", [&] {
        ZoneCounter c({1500, 0.15f, 2, 2});
        c.setLine(across);
        c.setMode(ZoneCounter::Mode::Line);
        int counted = 0;
        for (int i = 0; i <= 40; ++i) counted += static_cast<int>(c.update({box(900, 50.f + 10.f * i, 30, 0.9f, 1)}, 1000, 500, i * 40).size());
        CHECK_EQ(counted, 0);
    });

    run("session lifecycle, overflow to replaced, history", [] {
        const std::string dir = tempDir();
        std::time_t now = 1790000000;  // fixed clock
        {
            SessionManager s(dir, 5, [&] { return now; });
            CHECK_EQ(s.update(1, {{"vessel", "MV Test"}, {"pccTarget", "3"}, {"opcTarget", 1}}).status, 200);
            CHECK_EQ(s.update(1, {{"pccTarget", -5}}).status, 400);
            CHECK_EQ(s.start(1).status, 200);
            CHECK_EQ(s.update(1, {{"vessel", "changed while running"}}).status, 409);

            for (int i = 0; i < 3; ++i) s.onBagCounted(1, "PCC");
            s.onBagCounted(1, "OPC");
            s.onBagCounted(1, "OPC");  // target 4 reached → replaced
            s.onBagCounted(2, "PCC");  // belt 2 not running → ignored
            auto b1 = s.list()["1"];
            CHECK_EQ(b1["pcc"].get<int>(), 3);
            CHECK_EQ(b1["opc"].get<int>(), 1);
            CHECK_EQ(b1["repOpc"].get<int>(), 1);
            CHECK_EQ(s.list()["2"]["pcc"].get<int>(), 0);

            CHECK_EQ(s.pause(1).status, 200);
            s.onBagCounted(1, "PCC");  // paused → ignored
            CHECK_EQ(s.list()["1"]["repPcc"].get<int>(), 0);

            CHECK_EQ(s.manualEntry(1, "PCC", 2, "").status, 400);  // remark required
            CHECK_EQ(s.manualEntry(1, "PCC", 2, "CAM-01 link down").status, 200);
            CHECK_EQ(s.list()["1"]["repPcc"].get<int>(), 2);
            CHECK_EQ(s.list()["1"]["manualPcc"].get<int>(), 2);

            CHECK_EQ(s.forceStop(1, "  ").status, 400);
            CHECK_EQ(s.stop(1).status, 200);
            CHECK_EQ(s.stop(1).status, 409);

            const auto rep = s.reports("", "", "", 0);
            CHECK_EQ(rep["sessions"].size(), 1u);
            CHECK_EQ(rep["sessions"][0]["status"].get<std::string>(), "Completed");
            CHECK_EQ(rep["sessions"][0]["total"].get<int>(), 7);
            CHECK_EQ(rep["manual"].size(), 1u);
            CHECK(s.reportsCsv("", "", "", 0).find("MV Test") != std::string::npos);
            CHECK_EQ(s.reports("2000-01-01", "2000-01-02", "", 0)["sessions"].size(), 0u);

            // a running session survives a restart
            CHECK_EQ(s.update(2, {{"pccTarget", 10}}).status, 200);
            CHECK_EQ(s.start(2).status, 200);
            s.onBagCounted(2, "PCC");
        }
        {
            SessionManager s(dir, 5, [&] { return now; });
            auto b2 = s.list()["2"];
            CHECK_EQ(b2["state"].get<std::string>(), "running");
            CHECK_EQ(b2["pcc"].get<int>(), 1);
            CHECK_EQ(s.reports("", "", "", 0)["sessions"].size(), 2u);  // 1 finished + 1 in progress
            CHECK_EQ(s.forceStop(2, "belt jam").status, 200);
            CHECK_EQ(s.reports("", "", "", 2)["sessions"][0]["status"].get<std::string>(), "Force Stopped");
        }
        fs::remove_all(dir);
    });

    run("a session without a target counts open-ended", [] {
        const std::string dir = tempDir();
        {
            SessionManager s(dir, 5, [] { return std::time_t{1790000000}; });
            CHECK_EQ(s.start(3).status, 200);
            for (int i = 0; i < 5; ++i) s.onBagCounted(3, "PCC");
            s.onBagCounted(3, "OPC");
            auto b3 = s.list()["3"];
            CHECK_EQ(b3["pcc"].get<int>(), 5);
            CHECK_EQ(b3["opc"].get<int>(), 1);
            CHECK_EQ(b3["repPcc"].get<int>() + b3["repOpc"].get<int>(), 0);
            CHECK_EQ(s.stop(3).status, 200);
            CHECK_EQ(s.reports("", "", "", 3)["sessions"][0]["status"].get<std::string>(), "Completed");
        }
        fs::remove_all(dir);
    });

    run("camera link probe: refused, reachable, timeouts scale with the round trip", [] {
        // a listener on an ephemeral port stands in for a camera
        const int srv = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof addr;
        CHECK(bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 && listen(srv, 4) == 0 &&
              getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        const std::string port = std::to_string(ntohs(addr.sin_port));
        const auto up = net::probeLink("rtsp://admin:p%40ss:w@rd@127.0.0.1:" + port + "/Streaming/Channels/101?x=1", 2000);
        CHECK(up.rttMs >= 0 && up.problem.empty());
        close(srv);
        const auto down = net::probeLink("rtsp://127.0.0.1:" + port + "/stream", 2000);
        CHECK(down.rttMs < 0 && down.problem.find("refuses") != std::string::npos);
        CHECK(net::probeLink("rtsp://no-such-camera.invalid/s", 2000).problem.find("resolve") != std::string::npos);
        CHECK_EQ(net::openTimeoutMs(5000, 1), 8014);
        CHECK_EQ(net::openTimeoutMs(5000, 2500), 43000);   // slow Wi-Fi link: ~6 round trips + margin
        CHECK_EQ(net::openTimeoutMs(5000, 20000), 90000);  // capped
        CHECK_EQ(net::readTimeoutMs(5000, 2500), 17500);
    });

    run("vessel list: seed, add, duplicate, update, remove, persist", [] {
        const std::string dir = tempDir();
        {
            VesselStore v(dir);
            CHECK_EQ(v.list().size(), 4u);  // first run: the built-in vessels
            CHECK_EQ(v.add({{"vessel", "  MV Test Carrier "}, {"shipment", "SHP-1"}, {"destination", "Mongla"}}).status, 201);
            CHECK_EQ(v.add({{"vessel", "mv test carrier"}}).status, 409);  // names are unique, any case
            CHECK_EQ(v.add({{"vessel", ""}}).status, 400);
            CHECK_EQ(v.add({{"vessel", std::string(81, 'x')}}).status, 400);
            const auto list = v.list();
            int id = 0;
            for (const auto& x : list) if (x["vessel"] == "MV Test Carrier") id = x["id"].get<int>();
            CHECK(id > 0);
            CHECK_EQ(v.update(id, {{"destination", "Payra"}}).body["destination"].get<std::string>(), "Payra");
            CHECK_EQ(v.update(id, {{"vessel", "MV Padma Glory"}}).status, 409);
            CHECK_EQ(v.update(999, {{"vessel", "x"}}).status, 404);
            CHECK_EQ(v.remove(list[0]["id"].get<int>()).status, 200);
            CHECK_EQ(v.remove(list[0]["id"].get<int>()).status, 404);
        }
        {
            VesselStore v(dir);  // reloaded from data/vessels.json, not re-seeded
            CHECK_EQ(v.list().size(), 4u);
            bool found = false;
            for (const auto& x : v.list()) found = found || (x["vessel"] == "MV Test Carrier" && x["destination"] == "Payra");
            CHECK(found);
        }
        fs::remove_all(dir);
    });

    run("removing a belt clears its shipment setup, never a running session", [] {
        const std::string dir = tempDir();
        SessionManager s(dir, 5, [] { return std::time_t{1790000000}; });
        CHECK_EQ(s.update(4, {{"vessel", "MV Old"}, {"pccTarget", 50}}).status, 200);
        CHECK_EQ(s.start(4).status, 200);
        CHECK(!s.resetBelt(4));
        CHECK_EQ(s.stop(4).status, 200);
        CHECK(s.resetBelt(4));
        CHECK_EQ(s.list()["4"]["vessel"].get<std::string>(), "");
        CHECK_EQ(s.list()["4"]["pccTarget"].get<int>(), 0);
        fs::remove_all(dir);
    });

    run("belts are added beyond the initial count and survive a restart", [] {
        const std::string dir = tempDir();
        {
            SessionManager s(dir, 8, [] { return std::time_t{1790000000}; });
            CHECK(!s.validBelt(12));
            s.ensureBelts(12);
            CHECK(s.validBelt(12));
            CHECK_EQ(s.list().size(), 12u);
            CHECK_EQ(s.update(12, {{"vessel", "MV Twelve"}, {"pccTarget", 5}}).status, 200);
            s.ensureBelts(10);  // never shrinks
            CHECK_EQ(s.list().size(), 12u);
            s.flush();
        }
        {
            SessionManager s(dir, 8, [] { return std::time_t{1790000000}; });  // config still says 8
            CHECK_EQ(s.list().size(), 12u);
            CHECK_EQ(s.list()["12"]["vessel"].get<std::string>(), "MV Twelve");
        }
        fs::remove_all(dir);
    });

    run("hashes and digest auth match their published test vectors", [] {
        CHECK_EQ(crypto::md5Hex("abc"), "900150983cd24fb0d6963f7d28e17f72");
        CHECK_EQ(crypto::md5Hex(""), "d41d8cd98f00b204e9800998ecf8427e");
        const auto sha = crypto::sha1({'a', 'b', 'c'});
        CHECK_EQ(crypto::base64(sha), "qZk+NkcGgWq6PiVxeFDCbJzQ2J0=");  // a9993e36…d89d
        CHECK_EQ(crypto::base64(std::string("Ma")), "TWE=");
        // RFC 2617 §3.5
        const std::string h = camctl::digestAuthorization(
            R"(Digest realm="testrealm@host.com", qop="auth,auth-int", nonce="dcd98b7102dd2f0e8b11d0f600bfb0c093", opaque="5ccc069c403ebaf9f0171e9517f40e41")",
            "GET", "/dir/index.html", "Mufasa", "Circle Of Life", 1, "0a4f113b");
        CHECK(h.find("response=\"6629fae49393a05397450978507c4ef1\"") != std::string::npos);
        CHECK(h.find("opaque=\"5ccc069c403ebaf9f0171e9517f40e41\"") != std::string::npos);
        // ONVIF Application Programmer's Guide, WS-UsernameToken example
        const std::vector<uint8_t> nonce = {0x2c, 0xaa, 0x88, 0xe8, 0x6f, 0xc0, 0x8a, 0x42, 0x82, 0x42, 0xb3, 0x74, 0xce, 0xa6, 0x45, 0x96};
        CHECK_EQ(crypto::base64(nonce), "LKqI6G/AikKCQrN0zqZFlg==");
        CHECK_EQ(camctl::wsseDigest(nonce, "2010-09-16T07:50:45Z", "userpassword"), "tuOSpGlFlIXsozq4HFNeeGeFLEI=");
    });

    run("camera API parsing: RTSP target, ISAPI options, XML", [] {
        const auto t = camctl::targetFromRtsp("rtsp://admin:p%40ss:w@192.168.68.101:554/Streaming/Channels/102");
        CHECK_EQ(t.host, "192.168.68.101");
        CHECK_EQ(t.user, "admin");
        CHECK_EQ(t.password, "p@ss:w");
        CHECK_EQ(t.isapiChannel, 1);
        CHECK_EQ(camctl::targetFromRtsp("rtsp://u:p@10.0.0.5/h264/ch3/main/av_stream").isapiChannel, 3);
        CHECK_EQ(camctl::targetFromRtsp("rtsp://10.0.0.6:8554/Streaming/Channels/1602").isapiChannel, 16);
        const auto res = camctl::isapiResolutions(
            R"(<StreamingChannel><Video><videoResolutionWidth opt="640,640,1280">640</videoResolutionWidth>)"
            R"(<videoResolutionHeight opt="360,480,720">480</videoResolutionHeight></Video></StreamingChannel>)");
        CHECK_EQ(res.size(), 3u);
        CHECK(res[0].width == 1280 && res[0].height == 720 && res[2].width == 640 && res[2].height == 360);
        const std::string x = R"(<tr2:Profiles token="p1"><tr2:Name>main</tr2:Name><tr2:VideoEncoder token="ve1"><tt:Encoding>H265</tt:Encoding>)"
                              R"(<tt:Resolution><tt:Width>2688</tt:Width><tt:Height>1520</tt:Height></tt:Resolution></tr2:VideoEncoder></tr2:Profiles>)"
                              R"(<tr2:Profiles token="p2"><tr2:Name>sub &amp; co</tr2:Name></tr2:Profiles>)";
        const auto profiles = xml::all(x, "Profiles");
        CHECK_EQ(profiles.size(), 2u);
        CHECK_EQ(xml::attr(profiles[0], "token"), "p1");
        CHECK_EQ(xml::attr(xml::first(profiles[0], "VideoEncoder"), "token"), "ve1");
        CHECK_EQ(xml::text(profiles[0], "Width"), "2688");
        CHECK_EQ(xml::text(profiles[1], "Name"), "sub & co");
        std::string doc = "<a><b:videoResolutionWidth>2560</b:videoResolutionWidth></a>";
        CHECK(xml::setText(doc, "videoResolutionWidth", "1280") && doc.find(">1280<") != std::string::npos);
    });

    run("credentials are masked", [] {
        CHECK_EQ(util::maskCredentials("rtsp://admin:secret@10.0.0.1:554/s"), "rtsp://admin:***@10.0.0.1:554/s");
        CHECK_EQ(util::maskCredentials("rtsp://10.0.0.1/s"), "rtsp://10.0.0.1/s");
        CHECK_EQ(util::maskCredentials("Secret_1@10.0.0.1:554/s"), "***@10.0.0.1:554/s");
        CHECK_EQ(util::maskCredentials("rtsp://token@10.0.0.1/s"), "rtsp://***@10.0.0.1/s");
    });

    std::cout << "\n" << (g_checks - g_failed) << "/" << g_checks << " checks passed\n";
    return g_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
