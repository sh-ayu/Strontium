// Strontium - voxel ray tests used for occlusion culling (no LeviLamina dependency).

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

#if defined(_MSC_VER)
#define SR_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define SR_NOINLINE __attribute__((noinline))
#else
#define SR_NOINLINE
#endif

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

namespace detail {

// Exact std::floor(v) -> int without a CRT floor() call when |v| fits in 32-bit int.
inline int floorToInt(double v) {
    if (std::abs(v) < 2147483647.0) {
        int const i = static_cast<int>(v);
        return i - static_cast<int>(v < static_cast<double>(i));
    }
    return static_cast<int>(std::floor(v));
}

// Fast variant when |v| < 1e9 is already validated.
inline int floorToIntUnchecked(double v) {
    int const i = static_cast<int>(v);
    return i - static_cast<int>(v < static_cast<double>(i));
}

// Capped at 2^20: any count above kMaxBoxSamples makes the box "too large to sample" anyway, and
// the cap keeps n + 1 and the per-face products far from int overflow (huge or broken boxes).
inline int ceilSteps(double span, double spacing) {
    constexpr int kCap = 1 << 20;
    double const q = span / spacing;
    if (q <= 1.0) return 1;
    if (!(q < static_cast<double>(kCap))) return kCap; // also catches NaN
    int const i = static_cast<int>(q);
    return i + static_cast<int>(q > static_cast<double>(i));
}

struct PreparedOrigin {
    double x, y, z;
    int cx, cy, cz;
    double fracPosX, fracNegX;
    double fracPosY, fracNegY;
    double fracPosZ, fracNegZ;
};

inline PreparedOrigin prepareOrigin(Vec3d const& from) {
    int const cx = floorToInt(from.x);
    int const cy = floorToInt(from.y);
    int const cz = floorToInt(from.z);
    double const fx = (std::abs(from.x) < 2147483647.0) ? static_cast<double>(cx) : std::floor(from.x);
    double const fy = (std::abs(from.y) < 2147483647.0) ? static_cast<double>(cy) : std::floor(from.y);
    double const fz = (std::abs(from.z) < 2147483647.0) ? static_cast<double>(cz) : std::floor(from.z);
    return {
        from.x,
        from.y,
        from.z,
        cx,
        cy,
        cz,
        fx + 1.0 - from.x,
        from.x - fx,
        fy + 1.0 - from.y,
        from.y - fy,
        fz + 1.0 - from.z,
        from.z - fz,
    };
}

inline PreparedOrigin prepareOriginUnchecked(Vec3d const& from) {
    int const cx = floorToIntUnchecked(from.x);
    int const cy = floorToIntUnchecked(from.y);
    int const cz = floorToIntUnchecked(from.z);
    double const fx = static_cast<double>(cx);
    double const fy = static_cast<double>(cy);
    double const fz = static_cast<double>(cz);
    return {
        from.x,
        from.y,
        from.z,
        cx,
        cy,
        cz,
        fx + 1.0 - from.x,
        from.x - fx,
        fy + 1.0 - from.y,
        from.y - fy,
        fz + 1.0 - from.z,
        from.z - fz,
    };
}

} // namespace detail

inline Cell cellOf(Vec3d const& p) {
    return {detail::floorToInt(p.x), detail::floorToInt(p.y), detail::floorToInt(p.z)};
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
        mStamp += 2u;
        if (mStamp == 0u) {
            for (auto& slot : mSlots) slot.stampVal = 0u;
            mStamp = 2u;
        }
    }

    template <class Lookup>
    bool get(int x, int y, int z, Lookup&& lookup, bool& miss) {
        auto const h = (static_cast<std::uint32_t>(x) * 73856093u) ^
                       (static_cast<std::uint32_t>(y) * 19349663u) ^
                       (static_cast<std::uint32_t>(z) * 83492791u);
        auto& slot = mSlots[h & (kSize - 1u)];
        std::uint32_t const sv = slot.stampVal ^ mStamp;
        if (sv <= 1u && slot.x == x && slot.y == y && slot.z == z) [[likely]] {
            miss = false;
            return sv != 0u;
        }
        miss = true;
        return fill(slot, x, y, z, lookup);
    }

private:
    // 16-byte slot (4 slots per 64B cache line, zero cache-line straddling, 512 KB total).
    // stampVal packs even frame stamp in bits 1..31 and occluder bit in bit 0.
    struct Slot {
        int x = 0, y = 0, z = 0;
        std::uint32_t stampVal = 0;
    };

    template <class Lookup>
    SR_NOINLINE bool fill(Slot& slot, int x, int y, int z, Lookup&& lookup) {
        bool const value = lookup(x, y, z);
        slot = {x, y, z, mStamp | static_cast<std::uint32_t>(value)};
        return value;
    }

    std::uint32_t mStamp = 2u;
    alignas(64) std::array<Slot, kSize> mSlots{};
};

namespace detail {

// Degenerate/subnormal fallback preserving exact IEEE-754 non-finite semantics.
template <class IsOccluder>
SR_NOINLINE RayResult castRayFallback(
    int cx,
    int cy,
    int cz,
    int ex,
    int ey,
    int ez,
    int sx,
    int sy,
    int sz,
    double tx,
    double ty,
    double tz,
    double ddx,
    double ddy,
    double ddz,
    IsOccluder&& isOccluder,
    int& budget
) {
    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr double kTie = 1e-9;
    int rem = budget;
    while (cx != ex || cy != ey || cz != ez) {
        double const t = std::min(tx, std::min(ty, tz));
        if (!std::isfinite(t)) break;
        double const thresh = t + kTie;
        if (tx <= thresh) {
            cx += sx;
            tx += ddx;
            if (cx == ex) tx = kInf;
        }
        if (ty <= thresh) {
            cy += sy;
            ty += ddy;
            if (cy == ey) ty = kInf;
        }
        if (tz <= thresh) {
            cz += sz;
            tz += ddz;
            if (cz == ez) tz = kInf;
        }
        if (cx == ex && cy == ey && cz == ez) {
            budget = rem;
            return RayResult::Clear;
        }
        if (rem <= 0) {
            budget = rem;
            return RayResult::OutOfBudget;
        }
        --rem;
        if (isOccluder(cx, cy, cz)) {
            budget = rem;
            return RayResult::Blocked;
        }
    }
    budget = rem;
    return RayResult::Clear;
}

template <class IsOccluder>
RayResult castRayCore(
    PreparedOrigin const& o,
    Vec3d const& to,
    int ex,
    int ey,
    int ez,
    IsOccluder&& isOccluder,
    int& budget
) {
    int cx = o.cx, cy = o.cy, cz = o.cz;
    if (cx == ex && cy == ey && cz == ez) return RayResult::Clear;

    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr double kTie = 1e-9;

    int sx = 0, sy = 0, sz = 0;
    double tx = kInf, ty = kInf, tz = kInf;
    double ddx = kInf, ddy = kInf, ddz = kInf;
    bool fast = true;

    if (cx != ex) {
        double const dx = to.x - o.x;
        if (dx > 0.0) {
            sx = 1;
            ddx = 1.0 / dx;
            tx = o.fracPosX * ddx;
        } else if (dx < 0.0) {
            sx = -1;
            ddx = -1.0 / dx;
            tx = o.fracNegX * ddx;
        }
        if (!(tx < 1e150 && ddx < 1e150)) fast = false;
    }
    if (cy != ey) {
        double const dy = to.y - o.y;
        if (dy > 0.0) {
            sy = 1;
            ddy = 1.0 / dy;
            ty = o.fracPosY * ddy;
        } else if (dy < 0.0) {
            sy = -1;
            ddy = -1.0 / dy;
            ty = o.fracNegY * ddy;
        }
        if (!(ty < 1e150 && ddy < 1e150)) fast = false;
    }
    if (cz != ez) {
        double const dz = to.z - o.z;
        if (dz > 0.0) {
            sz = 1;
            ddz = 1.0 / dz;
            tz = o.fracPosZ * ddz;
        } else if (dz < 0.0) {
            sz = -1;
            ddz = -1.0 / dz;
            tz = o.fracNegZ * ddz;
        }
        if (!(tz < 1e150 && ddz < 1e150)) fast = false;
    }

    if (!fast) [[unlikely]] {
        return castRayFallback(cx, cy, cz, ex, ey, ez, sx, sy, sz, tx, ty, tz, ddx, ddy, ddz, isOccluder, budget);
    }

    int rem = budget;
    for (;;) {
        double const minYZ = (ty < tz) ? ty : tz;
        if (tx + kTie < minYZ) {
            cx += sx;
            tx += ddx;
            if (cx == ex) [[unlikely]] {
                tx = kInf;
                if (cy == ey && cz == ez) {
                    budget = rem;
                    return RayResult::Clear;
                }
            }
        } else if (tz + kTie < ((tx < ty) ? tx : ty)) {
            cz += sz;
            tz += ddz;
            if (cz == ez) [[unlikely]] {
                tz = kInf;
                if (cx == ex && cy == ey) {
                    budget = rem;
                    return RayResult::Clear;
                }
            }
        } else if (ty + kTie < ((tx < tz) ? tx : tz)) {
            cy += sy;
            ty += ddy;
            if (cy == ey) [[unlikely]] {
                ty = kInf;
                if (cx == ex && cz == ez) {
                    budget = rem;
                    return RayResult::Clear;
                }
            }
        } else [[unlikely]] {
            double const thresh = ((tx < minYZ) ? tx : minYZ) + kTie;
            if (tx <= thresh) {
                cx += sx;
                tx += ddx;
                if (cx == ex) tx = kInf;
            }
            if (ty <= thresh) {
                cy += sy;
                ty += ddy;
                if (cy == ey) ty = kInf;
            }
            if (tz <= thresh) {
                cz += sz;
                tz += ddz;
                if (cz == ez) tz = kInf;
            }
            if (cx == ex && cy == ey && cz == ez) {
                budget = rem;
                return RayResult::Clear;
            }
        }

        if (rem <= 0) [[unlikely]] {
            budget = rem;
            return RayResult::OutOfBudget;
        }
        --rem;
        if (isOccluder(cx, cy, cz)) {
            budget = rem;
            return RayResult::Blocked;
        }
    }
}

} // namespace detail

// Walks the grid cells between `from` and `to` (Amanatides & Woo). The cells holding the two end
// points are not tested: the camera may sit inside a block in third person, and the target's own
// cell is the thing we are looking at. `budget` is decremented once per tested cell.
// Note: the budget is kept in a local and written back on return, so an isOccluder callback that
// reads `budget` sees the value from before the call. Strontium's callbacks never read it.
template <class IsOccluder>
RayResult castRay(Vec3d const& from, Vec3d const& to, IsOccluder&& isOccluder, int& budget) {
    auto const origin = detail::prepareOrigin(from);
    int const ex = detail::floorToInt(to.x);
    int const ey = detail::floorToInt(to.y);
    int const ez = detail::floorToInt(to.z);
    return detail::castRayCore(origin, to, ex, ey, ez, isOccluder, budget);
}

enum class Visibility { Visible, Hidden, Unknown };

// Upper bound on sample points per box; bigger boxes are reported visible without testing.
inline constexpr int kMaxBoxSamples = 128;

// Distance-adaptive grid spacing for box occlusion sampling: keeps full 0.9-block precision up
// close and coarsens slightly at mid/far distances (corners and midpoints are still sampled) so
// distant hidden mobs do not exhaust the per-frame lookup budget.
inline double adaptiveBoxSpacing(double distSq) noexcept {
    if (!std::isfinite(distSq) || distSq < 24.0 * 24.0) return 0.9;
    if (distSq < 48.0 * 48.0) return 1.4;
    return 2.2;
}

// A box is hidden only when the rays to every sample point are blocked. At the default 0.9-block
// spacing the grid is finer than one block; larger spacing trades sub-block gap sensitivity at
// long range for fewer ray lookups. Any clear ray, running out of budget, or a box too large to
// sample keeps it visible.
template <class IsOccluder>
Visibility testBox(Vec3d const& eye, Box const& box, IsOccluder&& isOccluder, int& budget, double spacing = 0.9) {
    if (eye.x >= box.min.x && eye.x <= box.max.x && eye.y >= box.min.y && eye.y <= box.max.y &&
        eye.z >= box.min.z && eye.z <= box.max.z) {
        return Visibility::Visible;
    }
    // Cell coordinates are ints; anything near that range (broken positions) is simply drawn.
    constexpr double limit = 1e9;
    if (!(std::abs(eye.x) < limit && std::abs(eye.y) < limit && std::abs(eye.z) < limit &&
          std::abs(box.min.x) < limit && std::abs(box.min.y) < limit && std::abs(box.min.z) < limit &&
          std::abs(box.max.x) < limit && std::abs(box.max.y) < limit && std::abs(box.max.z) < limit)) {
        return Visibility::Visible;
    }

    constexpr double inset = 0.05;
    if (!std::isfinite(spacing) || spacing < 0.25) spacing = 0.9;
    double const lo[3] = {box.min.x + inset, box.min.y + inset, box.min.z + inset};
    double const hi[3] = {box.max.x - inset, box.max.y - inset, box.max.z - inset};
    double const span[3] = {hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
    double const e[3] = {eye.x, eye.y, eye.z};
    double const bmin[3] = {box.min.x, box.min.y, box.min.z};
    double const bmax[3] = {box.max.x, box.max.y, box.max.z};
    int const n[3] = {
        detail::ceilSteps(span[0], spacing),
        detail::ceilSteps(span[1], spacing),
        detail::ceilSteps(span[2], spacing),
    };

    bool active[3];
    double faces[3];
    std::int64_t total = 0;
    for (int axis = 0; axis < 3; ++axis) {
        if (e[axis] < bmin[axis]) {
            active[axis] = true;
            faces[axis] = lo[axis];
        } else if (e[axis] > bmax[axis]) {
            active[axis] = true;
            faces[axis] = hi[axis];
        } else {
            active[axis] = false;
            faces[axis] = 0.0;
            continue;
        }
        int const u = (axis + 1) % 3;
        int const v = (axis + 2) % 3;
        total += static_cast<std::int64_t>(n[u] + 1) * static_cast<std::int64_t>(n[v] + 1);
        if (total > kMaxBoxSamples) return Visibility::Visible;
    }
    if (total == 0) return Visibility::Visible;

    // Uninitialized POD buffer (< 4 KB stack frame, avoids zero-init and __chkstk).
    struct RawVec3 {
        double x, y, z;
    };
    RawVec3 points[kMaxBoxSamples];

    double const centre[3] = {
        (box.min.x + box.max.x) * 0.5,
        (box.min.y + box.max.y) * 0.5,
        (box.min.z + box.max.z) * 0.5,
    };

    int count = 0;
    int bestIdx = 0;
    double bestDistSq = std::numeric_limits<double>::infinity();

    for (int axis = 0; axis < 3; ++axis) {
        if (!active[axis]) continue;
        int const u = (axis + 1) % 3;
        int const v = (axis + 2) % 3;

        double const face = faces[axis];
        double const df = face - centre[axis];
        double const dfSq = df * df;

        int const nu = n[u];
        int const nv = n[v];
        double const loU = lo[u], spanU = span[u], cU = centre[u];
        double const loV = lo[v], spanV = span[v], cV = centre[v];

        for (int i = 0; i <= nu; ++i) {
            double const cu = loU + spanU * i / nu;
            double const du = cu - cU;
            double const duSq = du * du;
            for (int j = 0; j <= nv; ++j) {
                double const cv = loV + spanV * j / nv;
                double const dv = cv - cV;
                double const dvSq = dv * dv;
                double distSq;
                if (axis == 0) {
                    points[count] = {face, cu, cv};
                    distSq = (dfSq + duSq) + dvSq;
                } else if (axis == 1) {
                    points[count] = {cv, face, cu};
                    distSq = (dvSq + dfSq) + duSq;
                } else {
                    points[count] = {cu, cv, face};
                    distSq = (duSq + dvSq) + dfSq;
                }
                if (count == 0 || distSq < bestDistSq) {
                    bestDistSq = distSq;
                    bestIdx = count;
                }
                ++count;
            }
        }
    }

    if (bestIdx != 0) std::swap(points[0], points[bestIdx]);

    auto const origin = detail::prepareOriginUnchecked(eye);
    for (int k = 0; k < count; ++k) {
        auto const& p = points[k];
        int const ex = detail::floorToIntUnchecked(p.x);
        int const ey = detail::floorToIntUnchecked(p.y);
        int const ez = detail::floorToIntUnchecked(p.z);
        switch (detail::castRayCore(origin, Vec3d{p.x, p.y, p.z}, ex, ey, ez, isOccluder, budget)) {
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

#undef SR_NOINLINE
