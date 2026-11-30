// Strontium - voxel ray tests used for occlusion culling (no LeviLamina dependency).

#pragma once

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

    // A ray never needs more steps than the Manhattan distance between its end cells.
    long long remaining = std::llabs(static_cast<long long>(end.x) - cell.x) +
                          std::llabs(static_cast<long long>(end.y) - cell.y) +
                          std::llabs(static_cast<long long>(end.z) - cell.z);
    while (remaining-- > 0) {
        if (tx < ty) {
            if (tx < tz) cell.x += sx, tx += ddx;
            else cell.z += sz, tz += ddz;
        } else {
            if (ty < tz) cell.y += sy, ty += ddy;
            else cell.z += sz, tz += ddz;
        }
        if (cell == end) return RayResult::Clear;
        if (budget <= 0) return RayResult::OutOfBudget;
        --budget;
        if (isOccluder(cell.x, cell.y, cell.z)) return RayResult::Blocked;
    }
    return RayResult::Clear;
}

enum class Visibility { Visible, Hidden, Unknown };

// A box is hidden only when the rays to its centre and to all eight (slightly inset) corners are
// blocked. Any clear ray, or running out of budget, keeps it visible.
template <class IsOccluder>
Visibility testBox(Vec3d const& eye, Box const& box, IsOccluder&& isOccluder, int& budget) {
    if (eye.x >= box.min.x && eye.x <= box.max.x && eye.y >= box.min.y && eye.y <= box.max.y &&
        eye.z >= box.min.z && eye.z <= box.max.z) {
        return Visibility::Visible;
    }
    constexpr double inset = 0.05;
    double const x0 = box.min.x + inset, x1 = box.max.x - inset;
    double const y0 = box.min.y + inset, y1 = box.max.y - inset;
    double const z0 = box.min.z + inset, z1 = box.max.z - inset;
    std::array<Vec3d, 9> const points{{
        {(box.min.x + box.max.x) * 0.5, (box.min.y + box.max.y) * 0.5, (box.min.z + box.max.z) * 0.5},
        {x0, y0, z0},
        {x1, y1, z1},
        {x0, y1, z0},
        {x1, y0, z1},
        {x1, y0, z0},
        {x0, y1, z1},
        {x1, y1, z0},
        {x0, y0, z1},
    }};
    for (auto const& point : points) {
        switch (castRay(eye, point, isOccluder, budget)) {
        case RayResult::Clear: return Visibility::Visible;
        case RayResult::OutOfBudget: return Visibility::Unknown;
        case RayResult::Blocked: break;
        }
    }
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
