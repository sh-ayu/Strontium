#pragma once
#include "ActorGroups.hpp"

inline void groupTests() {
    using namespace mobile;
    ActorGroups groups;
    WallCoverage proof;
    WallPlane wall{0, 3};
    sr::Vec3d eye{0, 0, 0};
    sr::Box actor{{10.2, -1.7, .2}, {11.8, 1.7, 1.8}};
    sr::Box neighbor{{10, -2, 0}, {12, 2, 2}};
    int budget = 32;
    auto opaque = [](int, int, int) { return true; };
    CHECK(coveredPlane(eye, neighbor, wall, opaque, budget, &proof));
    groups.promote(eye, actor, wall, proof);
    proof = {};
    CHECK(groups.contains(neighbor, 1));
    CHECK(!groups.contains(actor, 0));
    CHECK(!ActorGroups{}.contains(actor, 1));
    neighbor.min.y -= .001;
    CHECK(!groups.contains(neighbor, 1));
    groups = {};
    auto gap = [](int, int y, int z) { return y != 0 || z != 0; };
    CHECK(!coveredPlane(eye, actor, wall, gap, budget, &proof));
    groups.promote(eye, actor, wall, proof);
    CHECK(!groups.contains(actor, 1));
    proof.remember({wall, -10, 10, -10, 10});
    groups.promote(eye, actor, {0, 4}, proof);
    CHECK(!groups.contains(actor, 1));
    actor.min.x = 3.6;
    groups.promote(eye, actor, wall, proof);
    CHECK(!groups.contains(actor, 1));
}
