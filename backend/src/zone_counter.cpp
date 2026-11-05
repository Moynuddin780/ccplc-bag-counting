#include "zone_counter.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

#include "yolo_decoder.hpp"

namespace ccplc {

namespace {

constexpr size_t kTrailPoints = 10;

void pushTrail(std::vector<Point2>& trail, float x, float y) {
    trail.push_back({x, y});
    if (trail.size() > kTrailPoints) trail.erase(trail.begin());
}

float cross(const Point2& o, const Point2& a, const Point2& b) {
    return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
}

bool segmentsCross(const Point2& p1, const Point2& p2, const Point2& q1, const Point2& q2) {
    const float d1 = cross(q1, q2, p1), d2 = cross(q1, q2, p2), d3 = cross(p1, p2, q1), d4 = cross(p1, p2, q2);
    return ((d1 > 0.f) != (d2 > 0.f)) && ((d3 > 0.f) != (d4 > 0.f));
}

Detection shifted(const Detection& d, float dx, float dy) {
    Detection o = d;
    o.x1 += dx;
    o.x2 += dx;
    o.y1 += dy;
    o.y2 += dy;
    return o;
}

}  // namespace

ZoneCounter::ZoneCounter(Params params) : p_(params) {
    if (p_.numClasses < 1) p_.numClasses = 1;
}

void ZoneCounter::setZone(const Zone& floor, const Zone& roof) {
    zone_ = floor;
    top_ = (floor.size() >= 3 && roof.size() == floor.size()) ? roof : Zone{};
    rebuildFaces();
    resetFlow();
}

void ZoneCounter::setLine(const CountLine& line) {
    line_ = line;
    resetFlow();
}

void ZoneCounter::setMode(Mode mode) {
    if (mode != mode_) resetFlow();
    mode_ = mode;
}

void ZoneCounter::resetFlow() {
    flowX_ = flowY_ = 0.f;
    flowSamples_ = 0;
}

// The picture outline of a box is the union of its faces: floor, roof and one wall per floor edge.
void ZoneCounter::rebuildFaces() {
    faces_.clear();
    if (zone_.size() < 3) return;
    faces_.push_back(zone_);
    if (top_.empty()) return;
    faces_.push_back(top_);
    for (size_t i = 0, n = zone_.size(); i < n; ++i) {
        const size_t j = (i + 1) % n;
        faces_.push_back({zone_[i], zone_[j], top_[j], top_[i]});
    }
}

bool ZoneCounter::insideVolume(float x, float y) const {
    for (const auto& f : faces_) if (pointInPolygon(x, y, f)) return true;
    return false;
}

bool ZoneCounter::touchesVolume(float x1, float y1, float x2, float y2) const {
    if (faces_.empty()) return false;
    const float mx = (x1 + x2) * 0.5f, my = (y1 + y2) * 0.5f;
    for (const auto& [x, y] : {std::pair{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}, {mx, my}, {mx, y1}, {mx, y2}, {x1, my}, {x2, my}}) {
        if (insideVolume(x, y)) return true;  // part of the bag is inside the box
    }
    const Point2 r[4] = {{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}};
    for (const auto& f : faces_) {
        for (size_t i = 0, n = f.size(); i < n; ++i) {
            const Point2& a = f[i];
            const Point2& b = f[(i + 1) % n];
            if (a[0] >= x1 && a[0] <= x2 && a[1] >= y1 && a[1] <= y2) return true;  // a zone corner within the bag
            for (int k = 0; k < 4; ++k) if (segmentsCross(a, b, r[k], r[(k + 1) % 4])) return true;
        }
    }
    return false;
}

// True when the track moved from the back side of the line to the arrow side, through the segment.
// Works in normalised coordinates: side tests are unaffected by the frame's aspect ratio.
bool ZoneCounter::crossedLine(const Track& t, int frameW, int frameH) const {
    if (!line_.set) return false;
    const float W = static_cast<float>(std::max(1, frameW)), H = static_cast<float>(std::max(1, frameH));
    const float ax = t.px / W, ay = t.py / H, bx = t.cx / W, by = t.cy / H;
    const float dx = line_.x2 - line_.x1, dy = line_.y2 - line_.y1;
    auto side = [&](float x, float y) { return dx * (y - line_.y1) - dy * (x - line_.x1); };  // > 0: arrow side
    const float sa = side(ax, ay), sb = side(bx, by);
    if (!(sa < 0.f && sb >= 0.f)) return false;
    // ... and the movement segment straddles the line's extent (not beside an end of it).
    const float mx = bx - ax, my = by - ay;
    const float c1 = mx * (line_.y1 - ay) - my * (line_.x1 - ax);
    const float c2 = mx * (line_.y2 - ay) - my * (line_.x2 - ax);
    return (c1 <= 0.f && c2 >= 0.f) || (c1 >= 0.f && c2 <= 0.f);
}

// Beyond the zone = further along the bags' travel direction than any corner of the box, within the
// belt's width around it. Needs a few counted bags to know the direction.
bool ZoneCounter::beyondZone(float cx, float cy, int frameW, int frameH) const {
    if (mode_ == Mode::Line) {
        if (!line_.set) return false;
        const float x = cx / std::max(1, frameW), y = cy / std::max(1, frameH);
        return (line_.x2 - line_.x1) * (y - line_.y1) - (line_.y2 - line_.y1) * (x - line_.x1) > 0.f;
    }
    const float mag = std::hypot(flowX_, flowY_);
    if (zone_.size() < 3 || flowSamples_ < 3 || mag < 0.5f) return false;
    const float fx = flowX_ / mag, fy = flowY_ / mag;  // along the belt
    const float W = static_cast<float>(std::max(1, frameW)), H = static_cast<float>(std::max(1, frameH));
    float maxAlong = -std::numeric_limits<float>::max();
    float minAcross = std::numeric_limits<float>::max(), maxAcross = -std::numeric_limits<float>::max();
    for (const Zone* z : {&zone_, &top_}) {
        for (const auto& p : *z) {
            const float x = p[0] * W, y = p[1] * H;
            maxAlong = std::max(maxAlong, x * fx + y * fy);
            minAcross = std::min(minAcross, -x * fy + y * fx);
            maxAcross = std::max(maxAcross, -x * fy + y * fx);
        }
    }
    const float margin = 0.02f * std::max(W, H);
    const float widen = 0.5f * (maxAcross - minAcross);
    const float across = -cx * fy + cy * fx;
    return cx * fx + cy * fy > maxAlong + margin && across >= minAcross - widen && across <= maxAcross + widen;
}

void ZoneCounter::reset() {
    tracks_.clear();
    views_.clear();
}

bool ZoneCounter::pointInPolygon(float x, float y, const std::vector<Point2>& poly) {
    bool inside = false;
    const size_t n = poly.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const float xi = poly[i][0], yi = poly[i][1], xj = poly[j][0], yj = poly[j][1];
        if (((yi > y) != (yj > y)) && (x < (xj - xi) * (y - yi) / (yj - yi) + xi)) inside = !inside;
    }
    return inside;
}

int ZoneCounter::majority(const Track& t) const {
    return static_cast<int>(std::max_element(t.votes.begin(), t.votes.end()) - t.votes.begin());
}

std::vector<int> ZoneCounter::update(const std::vector<Detection>& dets, int frameW, int frameH, int64_t nowMs) {
    std::vector<int> counted;
    const float longSide = static_cast<float>(std::max(1, std::max(frameW, frameH)));
    const bool hasZone = zone_.size() >= 3;
    const float W = static_cast<float>(std::max(1, frameW)), H = static_cast<float>(std::max(1, frameH));

    // ---- greedy association, cheapest pair first ----
    // Each track is compared at its last position and at the position predicted from its speed; the
    // better of the two counts, so fast bags near the camera keep their track.
    std::vector<std::tuple<float, size_t, size_t>> pairs;  // cost, track, detection
    for (size_t t = 0; t < tracks_.size(); ++t) {
        const Track& tr = tracks_[t];
        const float dt = static_cast<float>(std::min<int64_t>(nowMs - tr.lastSeenMs, p_.ttlMs));
        const float sx = tr.vx * dt, sy = tr.vy * dt;
        const Detection predicted = shifted(tr.box, sx, sy);
        for (size_t d = 0; d < dets.size(); ++d) {
            const float overlap = std::max(iou(tr.box, dets[d]), iou(predicted, dets[d]));
            const float cx = (dets[d].x1 + dets[d].x2) * 0.5f;
            const float cy = (dets[d].y1 + dets[d].y2) * 0.5f;
            const float dist = std::min(std::hypot(cx - tr.cx, cy - tr.cy), std::hypot(cx - tr.cx - sx, cy - tr.cy - sy)) / longSide;
            if (overlap < 0.1f && dist > p_.maxDistance) continue;
            pairs.emplace_back((1.f - overlap) + dist, t, d);
        }
    }
    std::sort(pairs.begin(), pairs.end());

    std::vector<bool> trackUsed(tracks_.size(), false), detUsed(dets.size(), false);
    std::vector<bool> seen(tracks_.size(), false);
    for (const auto& [cost, t, d] : pairs) {
        if (trackUsed[t] || detUsed[d]) continue;
        trackUsed[t] = detUsed[d] = true;
        Track& tr = tracks_[t];
        const float ncx = (dets[d].x1 + dets[d].x2) * 0.5f, ncy = (dets[d].y1 + dets[d].y2) * 0.5f;
        const float dtm = static_cast<float>(std::max<int64_t>(1, nowMs - tr.lastSeenMs));
        const float ivx = (ncx - tr.cx) / dtm, ivy = (ncy - tr.cy) / dtm;
        tr.vx = tr.hits == 1 ? ivx : 0.5f * tr.vx + 0.5f * ivx;
        tr.vy = tr.hits == 1 ? ivy : 0.5f * tr.vy + 0.5f * ivy;
        tr.box = dets[d];
        tr.px = tr.cx;
        tr.py = tr.cy;
        tr.cx = ncx;
        tr.cy = ncy;
        if (dets[d].classId >= 0 && dets[d].classId < p_.numClasses) tr.votes[dets[d].classId] += dets[d].score;
        tr.hits += 1;
        tr.lastSeenMs = nowMs;
        pushTrail(tr.trail, ncx, ncy);
        seen[t] = true;
    }

    // New tracks, strongest detection first; a box mostly covering an already-tracked bag is a duplicate.
    std::vector<size_t> fresh;
    for (size_t d = 0; d < dets.size(); ++d) if (!detUsed[d]) fresh.push_back(d);
    std::sort(fresh.begin(), fresh.end(), [&](size_t a, size_t b) { return dets[a].score > dets[b].score; });
    for (size_t d : fresh) {
        bool duplicate = false;
        for (size_t t = 0; t < tracks_.size() && !duplicate; ++t) {
            if (!seen[t]) continue;
            const Detection& o = tracks_[t].box;
            const float inter = std::max(0.f, std::min(o.x2, dets[d].x2) - std::max(o.x1, dets[d].x1)) *
                                std::max(0.f, std::min(o.y2, dets[d].y2) - std::max(o.y1, dets[d].y1));
            const float smaller = std::min((o.x2 - o.x1) * (o.y2 - o.y1), (dets[d].x2 - dets[d].x1) * (dets[d].y2 - dets[d].y1));
            duplicate = iou(o, dets[d]) > 0.45f || (smaller > 0.f && inter / smaller > 0.6f && iou(o, dets[d]) > 0.2f);
        }
        if (duplicate) continue;
        const float cx = (dets[d].x1 + dets[d].x2) * 0.5f, cy = (dets[d].y1 + dets[d].y2) * 0.5f;
        const bool insideNow = hasZone && mode_ == Mode::Zone && insideVolume(cx / W, cy / H);
        Track tr{nextId_++, dets[d], cx, cy, cx, cy, 0.f, 0.f, std::vector<float>(p_.numClasses, 0.f), 1, nowMs,
                 false, insideNow, !insideNow, insideNow, false, false, {}};
        // A bag that first shows up beyond the zone has already gone through it.
        tr.passed = beyondZone(cx, cy, frameW, frameH);
        pushTrail(tr.trail, cx, cy);
        if (dets[d].classId >= 0 && dets[d].classId < p_.numClasses) tr.votes[dets[d].classId] = dets[d].score;
        tracks_.push_back(std::move(tr));
        seen.push_back(true);
    }

    // ---- zone test + counting ----
    auto learnFlow = [&](const Track& tr) {
        const float speed = std::hypot(tr.vx, tr.vy);
        if (speed <= 1e-6f) return;
        const float ux = tr.vx / speed, uy = tr.vy / speed;
        flowX_ = flowSamples_ == 0 ? ux : 0.8f * flowX_ + 0.2f * ux;
        flowY_ = flowSamples_ == 0 ? uy : 0.8f * flowY_ + 0.2f * uy;
        ++flowSamples_;
    };
    for (size_t t = 0; t < tracks_.size(); ++t) {
        if (!seen[t]) continue;
        Track& tr = tracks_[t];
        if (mode_ == Mode::Line) {
            tr.inside = false;
            if (!tr.counted && !tr.passed && tr.hits >= p_.minHits && crossedLine(tr, frameW, frameH)) {
                tr.counted = tr.passed = true;
                counted.push_back(majority(tr));
            }
            continue;
        }
        tr.inside = hasZone && insideVolume(tr.cx / W, tr.cy / H);
        tr.touching = tr.inside || (hasZone && touchesVolume(tr.box.x1 / W, tr.box.y1 / H, tr.box.x2 / W, tr.box.y2 / H));
        if (tr.inside) tr.everInside = true;
        else tr.seenOutside = true;
        if (tr.inside && tr.seenOutside && !tr.counted && !tr.passed && tr.hits >= p_.minHits) {
            tr.counted = true;  // still drawn (as COUNTED) until it has gone through the box
            counted.push_back(majority(tr));
            learnFlow(tr);
        }
        if (tr.counted && !tr.inside) tr.passed = true;
        if (!tr.passed && !tr.inside && tr.everInside && beyondZone(tr.cx, tr.cy, frameW, frameH)) tr.passed = true;
    }

    // ---- expire, publish views ----
    views_.clear();
    std::vector<Track> alive;
    alive.reserve(tracks_.size());
    for (size_t t = 0; t < tracks_.size(); ++t) {
        Track& tr = tracks_[t];
        if (nowMs - tr.lastSeenMs > p_.ttlMs) continue;
        views_.push_back(TrackView{tr.id, tr.box, majority(tr), tr.counted, tr.inside, seen[t], tr.passed, tr.touching, tr.trail});
        alive.push_back(std::move(tr));
    }
    tracks_ = std::move(alive);
    return counted;
}

}  // namespace ccplc
