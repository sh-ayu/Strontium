#pragma once
#include "Decisions.hpp"
#include "Hierarchy.hpp"
#include <climits>

namespace mobile {
inline bool hierarchyTests() {
    constexpr WallPlane p{2, -7};
    std::array<WallRect, 4> r{{{p, -2, 2, -2, -1}, {p, -2, 2, 1, 2},
                               {p, -2, -1, 0, 0}, {p, 1, 2, 0, 0}}};
    if (coveredByGroup(r, p, -2, 2, -2, 2)) return false; // one-cell hole
    r[3].u0 = 0;
    if (!coveredByGroup(r, p, -2, 2, -2, 2)) return false;
    r[3].plane.cell++;
    if (coveredByGroup(r, p, -2, 2, -2, 2)) return false;
    r[3].plane = {1, -7};
    if (coveredByGroup(r, p, -2, 2, -2, 2)) return false;
    r = {{{p, INT_MIN, -1, INT_MIN, INT_MAX}, {p, 0, INT_MAX, INT_MIN, INT_MAX}}};
    if (!coveredByGroup(r, p, INT_MIN, INT_MAX, INT_MIN, INT_MAX)) return false;
    if (coveredByGroup(r, p, 2, 1, 0, 1)) return false;
    // Exhaustive cell oracle over all placements of two overlapping rectangles
    // on a small grid, with two fixed partial strips.
    r[2] = {p, -1, 1, -1, -1};
    r[3] = {p, 1, 1, 0, 1};
    for (int code = 0; code < 6561; ++code) {
        int digits = code;
        auto take = [&] { int n = digits % 3; digits /= 3; return n - 1; };
        for (int i = 0; i < 2; ++i) r[i] = {p, take(), take(), take(), take()};
        bool complete = true;
        for (int x = -1; x <= 1; ++x)
            for (int y = -1; y <= 1; ++y) {
                bool found = false;
                for (const auto& rect : r)
                    found |= rect.u0 <= x && x <= rect.u1 && rect.v0 <= y && y <= rect.v1;
                complete &= found;
            }
        if (coveredByGroup(r, p, -1, 1, -1, 1) != complete) return false;
    }
    return true;
}
} // namespace mobile
