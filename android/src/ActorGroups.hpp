#pragma once
#include "Decisions.hpp"

namespace mobile {
// Owned by a single World with a fixed eye and source. Round outward to
// whole blocks so neighboring actors can reuse a proof even after wall eviction.
struct ActorGroups {
    std::array<sr::Box, 8> groups{};
    unsigned count{}, next{};

    bool contains(sr::Box box, int budget) const {
        if (budget <= 0 || !sane(box)) return false;
        for (unsigned i = 0; i < count; ++i) {
            auto const &g = groups[i];
            if (g.min.x <= box.min.x && box.max.x <= g.max.x &&
                g.min.y <= box.min.y && box.max.y <= g.max.y &&
                g.min.z <= box.min.z && box.max.z <= g.max.z)
                return true;
        }
        return false;
    }

    void promote(sr::Vec3d eye, sr::Box box, WallPlane plane, WallCoverage &proof) {
        if (!sane(eye) || !sane(box)) return;
        auto a = box.min, b = box.max;
        sr::Box group{{std::floor(a.x), std::floor(a.y), std::floor(a.z)},
                      {std::ceil(b.x), std::ceil(b.y), std::ceil(b.z)}};
        WallRect r;
        if (!sane(group) || !projectWall(eye, group, plane, r) ||
            !proof.contains(plane, r.u0, r.u1, r.v0, r.v1)) return;
        groups[next] = group;
        next = (next + 1) % groups.size();
        if (count < groups.size()) ++count;
    }
};
} // namespace mobile
