// Strontium - voxel ray tests used for occlusion culling (no LeviLamina dependency).

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace sr {

struct Vec3d {
    double x = 0, y = 0, z = 0;
};

struct Box {
    Vec3d min, max;
};

struct Cell {
    int x = 0, y = 0, z = 0;
    friend bool operator==(Cell const&, Cell const&) = default;
};

inline Cell cellOf(Vec3d const& p) {
    return {static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z))};
}

enum class RayResult { Clear, Blocked, OutOfBudget };

// Per-frame memo of "is this cell an occluder". Rays from one eye to nearby targets cross the
// same cells many times; a direct-mapped table avoids repeating the world lookup for them.
// Collisions simply overwrite (the value is looked up again), so results never change.
class CellCache {
public:
    static constexpr std::size_t kSize = std::size_t{1} << 15;

    // Starts a new frame: every slot becomes stale without touching the table.
    void reset() {
        if (++mStamp == 0) {
            for (auto& slot : mSlots) slot.stamp = 0;
            mStamp = 1;
        }
    }

    template <class Lookup>
    bool get(int x, int y, int z, Lookup&& lookup, bool& miss) {
        auto const h = (static_cast<std::uint32_t>(x) * 73856093u) ^ (static_cast<std::uint32_t>(y) * 19349663u) ^
                       (static_cast<std::uint32_t>(z) * 83492791u);
        auto& slot = mSlots[h & (kSize - 1)];
        if (slot.stamp == mStamp && slot.x == x && slot.y == y && slot.z == z) {
            miss = false;
            return slot.value;
        }
        miss = true;
        bool const value = lookup(x, y, z);
        slot = {x, y, z, mStamp, value};
        return value;
    }

private:
    struct Slot {
        int x = 0, y = 0, z = 0;
        std::uint32_t stamp = 0;
        bool value = false;
    };
    std::array<Slot, kSize> mSlots{};
    std::uint32_t mStamp = 1;
};

// Walks the grid cells between `from` and `to` (Amanatides & Woo). The cells holding the two end
// points are not tested: the camera may sit inside a block in third person, and the target's own
// cell is the thing we are looking at. `budget` is decremented once per tested cell.
template <class IsOccluder>
RayResult castRay(Vec3d const& from, Vec3d const& to, IsOccluder&& isOccluder, int& budget) {
    Cell cell = cellOf(from);
    Cell const end = cellOf(to);
    double const dx = to.x - from.x, dy = to.y - from.y, dz = to.z - from.z;

    auto axis = [](double origin, double delta, int& step, double& tMax, double& tDelta) {
        if (delta > 0) {
            step = 1;
            tDelta = 1.0 / delta;
            tMax = (std::floor(origin) + 1.0 - origin) * tDelta;
        } else if (delta < 0) {
            step = -1;
            tDelta = -1.0 / delta;
            tMax = (origin - std::floor(origin)) * tDelta;
        } else {
            step = 0;
            tDelta = INFINITY;
            tMax = INFINITY;
        }
    };
    int sx, sy, sz;
    double tx, ty, tz, ddx, ddy, ddz;
    axis(from.x, dx, sx, tx, ddx);
    axis(from.y, dy, sy, ty, ddy);
    axis(from.z, dz, sz, tz, ddz);

    // Each axis stops at the end cell. When the ray crosses two or three cell boundaries at the
    // same point it only touches the cells in between at an edge or corner, so all of those axes
    // advance together and the touched cells are not tested (biased towards "visible").
    auto settle = [](int c, int e, double& t) {
        if (c == e) t = INFINITY;
    };
    settle(cell.x, end.x, tx);
    settle(cell.y, end.y, ty);
    settle(cell.z, end.z, tz);
    constexpr double tie = 1e-9;
    while (!(cell == end)) {
        double const t = std::min(tx, std::min(ty, tz));
        if (!std::isfinite(t)) break;
        if (tx <= t + tie) cell.x += sx, tx += ddx, settle(cell.x, end.x, tx);
        if (ty <= t + tie) cell.y += sy, ty += ddy, settle(cell.y, end.y, ty);
        if (tz <= t + tie) cell.z += sz, tz += ddz, settle(cell.z, end.z, tz);
        if (cell == end) return RayResult::Clear;
        if (budget <= 0) return RayResult::OutOfBudget;
        --budget;
        if (isOccluder(cell.x, cell.y, cell.z)) return RayResult::Blocked;
    }
    return RayResult::Clear;
}

enum class Visibility { Visible, Hidden, Unknown };

// Upper bound on sample points per box; bigger boxes are reported visible without testing.
inline constexpr int kMaxBoxSamples = 128;

// A box is hidden only when the rays to every sample point are blocked. The points cover the box
// faces that face the eye in a grid finer than one block: the view through a one-block gap
// widens with distance, so it cannot fall between two points on a face behind the gap. Any clear
// ray, running out of budget, or a box too large to sample keeps it visible.
template <class IsOccluder>
Visibility testBox(Vec3d const& eye, Box const& box, IsOccluder&& isOccluder, int& budget) {
    if (eye.x >= box.min.x && eye.x <= box.max.x && eye.y >= box.min.y && eye.y <= box.max.y &&
        eye.z >= box.min.z && eye.z <= box.max.z) {
        return Visibility::Visible;
    }
    // Cell coordinates are ints; anything near that range (broken positions) is simply drawn.
    constexpr double limit = 1e9;
    for (double v : {eye.x, eye.y, eye.z, box.min.x, box.min.y, box.min.z, box.max.x, box.max.y, box.max.z}) {
        if (!(std::abs(v) < limit)) return Visibility::Visible;
    }
    constexpr double inset = 0.05;
    constexpr double spacing = 0.9;
    double const lo[3] = {box.min.x + inset, box.min.y + inset, box.min.z + inset};
    double const hi[3] = {box.max.x - inset, box.max.y - inset, box.max.z - inset};
    double const e[3] = {eye.x, eye.y, eye.z};
    double const bmin[3] = {box.min.x, box.min.y, box.min.z};
    double const bmax[3] = {box.max.x, box.max.y, box.max.z};
    auto steps = [&](int a) { return std::max(1, static_cast<int>(std::ceil((hi[a] - lo[a]) / spacing))); };
    int const n[3] = {steps(0), steps(1), steps(2)};

    std::array<Vec3d, kMaxBoxSamples> points;
    int count = 0;
    for (int axis = 0; axis < 3; ++axis) {
        double face;
        if (e[axis] < bmin[axis]) face = lo[axis];
        else if (e[axis] > bmax[axis]) face = hi[axis];
        else continue;
        int const u = (axis + 1) % 3, v = (axis + 2) % 3;
        for (int i = 0; i <= n[u]; ++i) {
            for (int j = 0; j <= n[v]; ++j) {
                if (count == kMaxBoxSamples) return Visibility::Visible;
                double c[3];
                c[axis] = face;
                c[u] = lo[u] + (hi[u] - lo[u]) * i / n[u];
                c[v] = lo[v] + (hi[v] - lo[v]) * j / n[v];
                points[count++] = {c[0], c[1], c[2]};
            }
        }
    }
    // Test the point nearest the box centre first: it is the most likely to be clear.
    Vec3d const centre{(box.min.x + box.max.x) * 0.5, (box.min.y + box.max.y) * 0.5, (box.min.z + box.max.z) * 0.5};
    auto nearest = std::min_element(points.begin(), points.begin() + count, [&](Vec3d const& a, Vec3d const& b) {
        auto d = [&](Vec3d const& p) {
            return (p.x - centre.x) * (p.x - centre.x) + (p.y - centre.y) * (p.y - centre.y) +
                   (p.z - centre.z) * (p.z - centre.z);
        };
        return d(a) < d(b);
    });
    if (count > 0) std::iter_swap(points.begin(), nearest);
    for (int k = 0; k < count; ++k) {
        switch (castRay(eye, points[k], isOccluder, budget)) {
        case RayResult::Clear: return Visibility::Visible;
        case RayResult::OutOfBudget: return Visibility::Unknown;
        case RayResult::Blocked: break;
        }
    }
    if (count == 0) return Visibility::Visible;
    return Visibility::Hidden;
}

inline double distanceSq(Vec3d const& a, Vec3d const& b) {
    double const x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

// Squared distance from a point to the nearest point of a box (0 when inside).
inline double distanceSq(Vec3d const& p, Box const& box) {
    auto axis = [](double v, double lo, double hi) { return v < lo ? lo - v : (v > hi ? v - hi : 0.0); };
    double const x = axis(p.x, box.min.x, box.max.x);
    double const y = axis(p.y, box.min.y, box.max.y);
    double const z = axis(p.z, box.min.z, box.max.z);
    return x * x + y * y + z * z;
}

} // namespace sr
