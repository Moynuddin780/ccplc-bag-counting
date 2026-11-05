// Multi-object tracker + 3-D counting zone.
//
// The zone is a box standing on the belt: a floor polygon plus a roof (one corner above each floor
// corner). A bag is inside the box when its centre lies inside the box's outline in the picture
// (floor, roof or any side wall). Each detection is matched to an existing track (IoU first, then
// centre distance, both against the track's position predicted from its speed). A track is counted
// exactly once, when its centre moves from outside the box into it, after it has been seen `minHits`
// times. A box that first appears inside the zone (a duplicate box on the same bag, a bag re-acquired
// after a missed detection, a static false positive) is never counted, so the zone must be drawn
// where bags are already visible before they reach it.
//
// A counted bag stays boxed (as COUNTED) while it moves through the box, so the operator sees it pass;
// once it has left the box it is "passed": still tracked (never counted twice) but no longer drawn.
// Tracks that leave the box, or that first appear beyond it in the direction the bags travel (learned
// from the counted bags), are passed as well — after the zone the operator sees no boxes. Bags whose
// box touches the zone are flagged so the preview can light the zone up as they enter it.
//
// A new detection that mostly overlaps a bag already tracked in this frame is treated as a
// duplicate box and does not start a track. The product class is the score-weighted majority over
// the track's life, so a bag whose label flickers between OPC and PCC is counted once.
#pragma once

#include <cstdint>
#include <vector>

#include "types.hpp"

namespace ccplc {

struct TrackView {
    int id = 0;
    Detection box;     // latest box, pixels
    int classId = 0;   // majority class
    bool counted = false;
    bool inside = false;
    bool seenNow = false;   // matched in the latest update
    bool passed = false;    // through the zone (or beyond it): not drawn
    bool touching = false;  // the bag's box overlaps the zone (entering / inside)
    std::vector<Point2> trail;  // recent centres, pixels, oldest first
};

class ZoneCounter {
public:
    struct Params {
        int ttlMs = 1500;
        float maxDistance = 0.15f;  // fraction of the frame's long side
        int minHits = 2;
        int numClasses = 2;
    };

    explicit ZoneCounter(Params params);

    enum class Mode { Zone, Line };

    // Normalised corners. Fewer than 3 floor corners = zone counting disabled; a roof with a different
    // corner count than the floor is ignored (flat zone).
    void setZone(const Zone& floor, const Zone& roof = {});
    void setLine(const CountLine& line);
    void setMode(Mode mode);
    const Zone& zone() const { return zone_; }
    const Zone& zoneTop() const { return top_; }
    const CountLine& line() const { return line_; }
    Mode mode() const { return mode_; }
    void reset();                    // drop every track (counts live outside this class)

    // Returns the class id of every bag counted by this update.
    std::vector<int> update(const std::vector<Detection>& dets, int frameW, int frameH, int64_t nowMs);

    const std::vector<TrackView>& tracks() const { return views_; }

    static bool pointInPolygon(float x, float y, const std::vector<Point2>& poly);
    // Inside the picture outline of the box (floor, roof or a side wall); normalised coordinates.
    bool insideVolume(float x, float y) const;
    // Does the rectangle (normalised) overlap the box's outline at all?
    bool touchesVolume(float x1, float y1, float x2, float y2) const;

private:
    struct Track {
        int id;
        Detection box;
        float cx, cy;
        float px, py;          // centre at the previous sighting (line mode)
        float vx, vy;          // smoothed speed, pixels per ms
        std::vector<float> votes;
        int hits;
        int64_t lastSeenMs;
        bool counted;
        bool inside;
        bool seenOutside;
        bool everInside;
        bool passed;
        bool touching = false;
        std::vector<Point2> trail;
    };

    int majority(const Track& t) const;
    bool crossedLine(const Track& t, int frameW, int frameH) const;
    bool beyondZone(float cx, float cy, int frameW, int frameH) const;
    void rebuildFaces();
    void resetFlow();

    Params p_;
    Mode mode_ = Mode::Zone;
    CountLine line_;
    Zone zone_, top_;
    std::vector<Zone> faces_;    // floor, roof and side walls of the box
    std::vector<Track> tracks_;
    std::vector<TrackView> views_;
    int nextId_ = 1;
    // Travel direction of the counted bags (normalised picture units), to recognise bags beyond the zone.
    float flowX_ = 0.f, flowY_ = 0.f;
    int flowSamples_ = 0;
};

}  // namespace ccplc
