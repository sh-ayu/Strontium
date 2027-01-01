#pragma once
#include <array>
#include <cstdint>

namespace mobile {
// First collect only overlapping proofs on this exact slab. Then test horizontal
// strips whose active rectangles do not change. Inclusive cell coordinates are
// widened before advancing past an edge. No data survives the caller's pass.
template<class Rect, class Plane>
bool coveredByGroup(const std::array<Rect, 4>& proofs, Plane plane, int a, int b, int c, int d) {
    if (plane.axis < 0 || plane.axis > 2 || a > b || c > d) return false;
    std::array<const Rect*, 4> group{};
    unsigned count = 0;
    bool left = false, right = false, bottom = false, top = false;
    for (const auto& r : proofs) {
        if (r.plane.axis != plane.axis || r.plane.cell != plane.cell ||
            r.u0 > r.u1 || r.v0 > r.v1 || r.u1 < a || r.u0 > b || r.v1 < c || r.v0 > d)
            continue;
        left |= r.u0 <= a;
        right |= r.u1 >= b;
        bottom |= r.v0 <= c;
        top |= r.v1 >= d;
        // Insertion by left edge lets each strip use one forward scan.
        unsigned i = count++;
        while (i && group[i - 1]->u0 > r.u0) {
            group[i] = group[i - 1];
            --i;
        }
        group[i] = &r;
    }
    if (!(left && right && bottom && top)) return false;
    for (int64_t y = c; y <= d;) {
        int64_t x = a, end = d;
        for (unsigned i = 0; i < count; ++i) {
            const auto& r = *group[i];
            if (r.v0 > y || r.v1 < y || r.u1 < x) continue;
            if (r.u0 > x) return false;
            x = int64_t(r.u1) + 1;
            if (r.v1 < end) end = r.v1;
            if (x > b) break;
        }
        if (x <= b) return false;
        // All contributing intervals remain valid through end, even if a
        // further proof begins inside this strip.
        y = end + 1;
    }
    return true;
}
} // namespace mobile
