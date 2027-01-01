#pragma once
#include "Hierarchy.hpp"
#include "core/Culling.hpp"
#include "RenderView.hpp"
#include "ClipPlanes.hpp"

namespace mobile {
inline bool sane(sr::Vec3d p) {
    return std::abs(p.x) < 32000000 && std::abs(p.z) < 32000000 && std::abs(p.y) < 1000000;
}
inline bool sane(sr::Box b) {
    return sane(b.min) && sane(b.max) && b.min.x < b.max.x && b.min.y < b.max.y && b.min.z < b.max.z &&
           b.max.x - b.min.x < 32 && b.max.y - b.min.y < 32 && b.max.z - b.min.z < 32;
}
// Reject only if all eight corners are strictly outside the same homogeneous plane.
inline bool outside(RenderView const &camera, sr::Vec3d eye, sr::Box box) {
    if (!camera.valid() || !sane(eye) || !sane(box))
        return false;
    unsigned mask = 15;
    auto row = [](Matrix const &m, int i, double x, double y, double z) {
        return m[i] * x + m[i + 4] * y + m[i + 8] * z + m[i + 12];
    };
    for (int i = 0; i < 8; ++i) {
        auto a = (i & 1 ? box.min.x : box.max.x) - eye.x, b = (i & 2 ? box.min.y : box.max.y) - eye.y,
             c = (i & 4 ? box.min.z : box.max.z) - eye.z;
        auto &v = camera.view;
        auto &p = camera.projection;
        double x = row(v, 0, a, b, c), y = row(v, 1, a, b, c), z = row(v, 2, a, b, c);
        double u = row(p, 0, x, y, z), t = row(p, 1, x, y, z), w = row(p, 3, x, y, z) + 0.1;
        mask &= (u > w ? 1 : 0) | (u < -w ? 2 : 0) | (t > w ? 4 : 0) | (t < -w ? 8 : 0);
        if (!mask)
            return false;
    }
    return true;
}
// A plane through the first solid cell can prove coverage of the entire box.
// Perspective extrema on each axis occur at corners when all depths have the same sign.
struct WallPlane {
    int axis = -1, cell = 0;
};
struct WallRect {
    WallPlane plane{};
    int u0{}, u1{}, v0{}, v1{};

    bool contains(WallPlane p, int a, int b, int c, int d) const {
        return p.axis >= 0 && plane.axis == p.axis && plane.cell == p.cell &&
               u0 <= a && b <= u1 && v0 <= c && d <= v1;
    }
};
// Per render pass and source. Every cell must be covered by verified rectangles.
struct WallCoverage {
    std::array<WallRect,4> recent{};
    unsigned hits{};
    bool hierarchy{};
    bool contains(WallPlane p, int a, int b, int c, int d) {
        for (size_t i=0; i<recent.size(); ++i) {
            if (!recent[i].contains(p,a,b,c,d)) continue;
            if (i) std::rotate(recent.begin(), recent.begin()+i, recent.begin()+i+1);
            return true;
        }
        return hierarchy && coveredByGroup(recent,p,a,b,c,d);
    }
    void remember(WallRect r) {
        for (size_t i=recent.size()-1; i; --i) recent[i] = recent[i-1];
        recent[0] = r;
    }
};
// Use the last slab entered by the ray, including for oblique walls.
inline WallPlane entryPlane(sr::Vec3d eye, sr::Vec3d target, std::array<int,3> hit) {
    double e[]{eye.x,eye.y,eye.z}, t[]{target.x,target.y,target.z};
    WallPlane plane;
    double latest = -1;
    for (int i=0; i<3; ++i) {
        double delta = t[i]-e[i];
        if (delta == 0) continue;
        double entry = (hit[i] + (delta < 0 ? 1.0 : 0.0) - e[i]) / delta;
        if (entry >= 0 && entry > latest) {
            latest = entry;
            plane = {i,hit[i]};
        }
    }
    return plane;
}
inline bool projectWall(sr::Vec3d eye, sr::Box box, WallPlane plane, WallRect &rect) {
    int axis = plane.axis;
    if (axis < 0 || axis > 2) return false;
    std::array<int,3> hit{};
    hit[axis] = plane.cell;
    double e[]{eye.x, eye.y, eye.z}, lo[]{box.min.x, box.min.y, box.min.z}, hi[]{box.max.x, box.max.y, box.max.z};
    double depth = hit[axis] + .5 - e[axis];
    if (std::abs(depth) < 1 || (depth > 0 ? lo[axis] <= hit[axis]+.5 : hi[axis] >= hit[axis]+.5))
        return false;
    int u = (axis+1)%3, v = (axis+2)%3;
    int first[3]{}, last[3]{};
    for (int i : {u,v}) {
        double a = depth / (lo[axis]-e[axis]), b = depth / (hi[axis]-e[axis]);
        double l = lo[i]-e[i], h = hi[i]-e[i];
        first[i] = int(std::floor(e[i] + std::min(a*l,b*l) - .0001));
        last[i] = int(std::floor(e[i] + std::max(a*h,b*h) + .0001));
    }
    rect = {plane, first[u], last[u], first[v], last[v]};
    return true;
}
template <class Solid>
bool coveredPlane(sr::Vec3d eye, sr::Box box, WallPlane plane, Solid &solid, int &budget, WallCoverage *proof = nullptr) {
    WallRect r;
    if (!projectWall(eye, box, plane, r)) return false;
    if (proof && budget > 0 && proof->contains(plane,r.u0,r.u1,r.v0,r.v1)) {
        ++proof->hits;
        return true;
    }
    if ((r.u1-r.u0+1)*(r.v1-r.v0+1) > std::min(32,budget)) return false;
    std::array<int,3> hit{};
    hit[plane.axis] = plane.cell;
    int u = (plane.axis+1)%3, v = (plane.axis+2)%3;
    for (hit[u] = r.u0; hit[u] <= r.u1; ++hit[u])
        for (hit[v] = r.v0; hit[v] <= r.v1; ++hit[v]) {
            --budget;
            if (!solid(hit[0],hit[1],hit[2])) return false;
        }
    if (proof) proof->remember(r);
    return true;
}
template <class Solid>
sr::Visibility checkBox(sr::Vec3d eye, sr::Box box, Solid solid, int &budget, double /*spacing*/ = 0.9, WallPlane *hint = nullptr, WallCoverage *proof = nullptr) {
    if (!sane(eye) || !sane(box))
        return sr::Visibility::Visible;
    sr::Vec3d mid{(box.min.x + box.max.x) * .5, (box.min.y + box.max.y) * .5, (box.min.z + box.max.z) * .5};
    // Only a fully contained projection can reuse the same-pass proof.
    if (hint && coveredPlane(eye, box, *hint, solid, budget, proof)) return sr::Visibility::Hidden;
    // The projection is fixed and the remaining budget can only shrink.
    WallPlane tried[7]; // hint plus six face rays
    int count = 0;
    if (hint && hint->axis >= 0) tried[count++] = *hint;
    for (auto face : {sr::Vec3d{box.min.x, mid.y, mid.z}, sr::Vec3d{box.max.x, mid.y, mid.z},
                      sr::Vec3d{mid.x, box.min.y, mid.z}, sr::Vec3d{mid.x, box.max.y, mid.z},
                      sr::Vec3d{mid.x, mid.y, box.min.z}, sr::Vec3d{mid.x, mid.y, box.max.z}}) {
        std::array<int,3> hit{};
        auto result = sr::castRay(eye, face, [&](int x, int y, int z) {
            if (!solid(x,y,z)) return false;
            hit = {x,y,z};
            return true;
        }, budget);
        if (result == sr::RayResult::Clear)
            return sr::Visibility::Visible;
        if (result == sr::RayResult::OutOfBudget)
            return sr::Visibility::Unknown;
        auto plane = entryPlane(eye, face, hit);
        if (plane.axis < 0) continue;
        if (hint) *hint = plane;
        bool repeated = false;
        for (int i = 0; i < count; ++i)
            if (plane.axis == tried[i].axis && plane.cell == tried[i].cell) {
                repeated = true;
                break;
            }
        if (repeated) continue;
        tried[count++] = plane;
        if (coveredPlane(eye, box, plane, solid, budget, proof)) {
            return sr::Visibility::Hidden;
        }
    }
    // Samples alone cannot prove coverage across openings.
    return sr::Visibility::Unknown;
}
// Bound the work of a partial silhouette. Unknown always draws.
template <class Solid>
sr::Visibility checkActorBox(sr::Vec3d eye, sr::Box box, Solid solid, int &budget, double spacing, WallPlane &hint, WallCoverage *proof = nullptr) {
    int allowance = std::min(48, budget);
    int remaining = allowance;
    auto result = checkBox(eye, box, solid, remaining, spacing, &hint, proof);
    budget -= allowance - remaining;
    return result;
}
struct Camera {
    sr::Vec3d eye;
    RenderView matrices;
    bool inverseOnly = false;
    bool fastClip = false;
    ClipPlanes planes{};
    // Matrices are immutable for the lifetime of a captured render pass.
    void prepareClip(bool enabled) {
        fastClip = enabled && !inverseOnly && sane(eye) && planes.prepare(matrices);
    }
    bool valid() const {
        if (!sane(eye)) return false;
        if (!inverseOnly) return matrices.valid();
        auto const &v = matrices.view;
        for (float x : v) if (!std::isfinite(x)) return false;
        Vec3 r{v[0],v[1],v[2]}, u{v[4],v[5],v[6]}, b{v[8],v[9],v[10]};
        return std::abs(v[3])+std::abs(v[7])+std::abs(v[11])+std::abs(v[15]-1) < .001f &&
               std::abs(dot(r,r)-1) < .03f && std::abs(dot(u,u)-1) < .03f && std::abs(dot(b,b)-1) < .03f &&
               std::abs(dot(r,u)) < .02f && std::abs(dot(r,b)) < .02f && std::abs(dot(u,b)) < .02f &&
               dot(cross(r,u),b) > .98f;
    }
    bool excludes(sr::Box box) const {
        return valid() && excludesValidated(box);
    }
    bool excludesValidated(sr::Box box) const {
        if (!inverseOnly) {
            if (fastClip && sane(box)) {
                if (auto result = planes.classify(eye, box)) return *result;
            }
            return outside(matrices, eye, box);
        }
        // No projection: only reject boxes wholly behind the camera, with a margin.
        if (!sane(box)) return false;
        auto const &v = matrices.view;
        auto nearest = [](float n, double lo, double hi, double origin) {
            return n * ((n < 0 ? hi : lo) - origin);
        };
        return nearest(v[8],box.min.x,box.max.x,eye.x) + nearest(v[9],box.min.y,box.max.y,eye.y) +
               nearest(v[10],box.min.z,box.max.z,eye.z) > 2;
    }
};
enum class Decision {
    Draw,
    Distance,
    Outside,
    Hidden,
    NoWorld,
    BatchMismatch,
    CameraFailed,
    ShadowPass,
    Protected,
    InvalidBox,
    NoTick,
    Count
};
inline bool candidate(Decision d) {
    return d == Decision::Distance || d == Decision::Outside || d == Decision::Hidden;
}
inline bool maySuppress(bool real, Decision d) { return real && candidate(d); }
inline bool drawAtDistance(double d, const sr::ConfigData &c, const Camera &camera, sr::Box box, int budget) {
    auto &e = c.entityCulling;
    if (e.distanceCulling) return false;
    if (e.occlusion && budget > 0 && !sr::beyond(d, c.occlusion.maxDistance))
        return false;
    return !e.cullBehindCamera || !camera.excludesValidated(box);
}
inline bool drawWithoutType(const sr::ConfigData &c, const Camera &camera, sr::Box box, int budget) {
    return drawAtDistance(sr::distanceSq(camera.eye, box), c, camera, box, budget);
}
// The vehicle lookup only matters when the decision would suppress the actor.
template <class Riding> Decision protectRider(Decision d, Riding riding) {
    return (d == Decision::Hidden || d == Decision::Distance || d == Decision::Outside) && riding()
        ? Decision::Protected : d;
}
template <bool Captured = false, class Test>
Decision decideAtDistance(double d, sr::ConfigData const &c, Camera const &camera, sr::Box box, sr::ActorCategory type,
                bool protectedActor, unsigned pass, int &budget, Test test) {
    auto &e = c.entityCulling;
    if (!c.enabled || !e.enabled || protectedActor || pass != 3 || type == sr::ActorCategory::Never ||
        type == sr::ActorCategory::Player || (!Captured && !camera.valid()) || !sane(box))
        return Decision::Protected;
    if (d <= 16)
        return Decision::Protected;
    if (sr::beyond(d, sr::distanceLimit(e, type)))
        return Decision::Distance;
    double m = c.occlusion.actorMargin;
    auto &a = box.min;
    auto &b = box.max;
    a.x -= m;
    a.y -= m;
    a.z -= m;
    b.x += m;
    b.y += m;
    b.z += m;
    if (e.cullBehindCamera && camera.excludesValidated(box))
        return Decision::Outside;
    if (e.occlusion && budget > 0 && !sr::beyond(d, c.occlusion.maxDistance) && test(box, 0.9))
        return Decision::Hidden;
    return Decision::Draw;
}
template <bool Captured = false, class Test>
Decision decide(sr::ConfigData const &c, Camera const &camera, sr::Box box, sr::ActorCategory type,
                bool protectedActor, unsigned pass, int &budget, Test test) {
    return decideAtDistance<Captured>(sr::distanceSq(camera.eye, box), c, camera, box, type,
                                      protectedActor, pass, budget, test);
}
} // namespace mobile
