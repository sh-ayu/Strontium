// Strontium core tests (no LeviLamina dependency).

#include "core/AdaptivePerformance.hpp"
#include "core/AnimThrottle.hpp"
#include "core/Bench.hpp"
#include "core/Commands.hpp"
#include "core/ConfigJson.hpp"
#include "core/Culling.hpp"
#include "core/Occlusion.hpp"
#include "core/SubAllocIndex.hpp"
#include "core/TerrainCull.hpp"
#include "mod/Runtime.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace {
int failures = 0;
int checks = 0;

void check(bool ok, char const* what, int line) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL line %d: %s\n", line, what);
    }
}
#define CHECK(x) check((x), #x, __LINE__)

template <class F>
bool throws(F&& f) {
    try {
        f();
    } catch (...) {
        return true;
    }
    return false;
}

using namespace sr;

// Exact pre-optimization copies of CellCache, castRay, and testBox for equivalence & benchmark checks.
namespace reference {

class CellCache {
public:
    static constexpr std::size_t kSize = std::size_t{1} << 15;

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

template <class IsOccluder>
Visibility testBox(Vec3d const& eye, Box const& box, IsOccluder&& isOccluder, int& budget) {
    if (eye.x >= box.min.x && eye.x <= box.max.x && eye.y >= box.min.y && eye.y <= box.max.y &&
        eye.z >= box.min.z && eye.z <= box.max.z) {
        return Visibility::Visible;
    }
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
        switch (reference::castRay(eye, points[k], isOccluder, budget)) {
        case RayResult::Clear: return Visibility::Visible;
        case RayResult::OutOfBudget: return Visibility::Unknown;
        case RayResult::Blocked: break;
        }
    }
    if (count == 0) return Visibility::Visible;
    return Visibility::Hidden;
}

} // namespace reference

struct World {
    std::set<std::tuple<int, int, int>> solid;
    int lookups = 0;
    bool operator()(int x, int y, int z) {
        ++lookups;
        return solid.contains({x, y, z});
    }
};

void testRays() {
    World empty;
    int budget = 1000;
    CHECK(castRay({0.5, 0.5, 0.5}, {10.5, 0.5, 0.5}, empty, budget) == RayResult::Clear);
    CHECK(empty.lookups == 9); // cells 1..9; start and end cells are skipped

    World wall;
    for (int y = -5; y <= 5; ++y)
        for (int z = -5; z <= 5; ++z) wall.solid.insert({5, y, z});
    budget = 1000;
    CHECK(castRay({0.5, 0.5, 0.5}, {10.5, 0.5, 0.5}, wall, budget) == RayResult::Blocked);
    budget = 1000;
    CHECK(castRay({10.5, 0.5, 0.5}, {0.5, 0.5, 0.5}, wall, budget) == RayResult::Blocked);
    budget = 1000;
    CHECK(castRay({0.5, 0.5, 0.5}, {-9.5, 3.2, 2.7}, wall, budget) == RayResult::Clear);

    // Slightly diagonal ray through a one-block gap in a wall.
    World gap = wall;
    gap.solid.erase({5, 2, 2});
    budget = 1000;
    CHECK(castRay({2.5, 2.3, 2.4}, {8.5, 2.7, 2.6}, gap, budget) == RayResult::Clear);

    // Camera and target cells are never tested.
    World ends;
    ends.solid.insert({0, 0, 0});
    ends.solid.insert({3, 0, 0});
    budget = 1000;
    CHECK(castRay({0.5, 0.5, 0.5}, {3.5, 0.5, 0.5}, ends, budget) == RayResult::Clear);

    // Same cell: nothing to test.
    budget = 1000;
    World none;
    CHECK(castRay({0.2, 0.2, 0.2}, {0.8, 0.9, 0.1}, none, budget) == RayResult::Clear);
    CHECK(none.lookups == 0);

    // Negative coordinates.
    World negWall;
    for (int y = -5; y <= 5; ++y)
        for (int z = -5; z <= 5; ++z) negWall.solid.insert({-5, y, z});
    budget = 1000;
    CHECK(castRay({-0.5, 0.5, 0.5}, {-10.5, 0.5, 0.5}, negWall, budget) == RayResult::Blocked);

    // Review case: the ray crosses an X and a Y boundary at the same point; the cell it only
    // touches at a corner must not block it.
    World corner;
    corner.solid.insert({0, 1, 0});
    corner.solid.insert({1, 0, 0});
    budget = 1000;
    CHECK(castRay({0.5, 0.5, 0.5}, {2.5, 2.5, 0.5}, corner, budget) == RayResult::Clear);
    World diagonalWall;
    diagonalWall.solid.insert({1, 1, 0});
    budget = 1000;
    CHECK(castRay({0.5, 0.5, 0.5}, {2.5, 2.5, 0.5}, diagonalWall, budget) == RayResult::Blocked);

    // Budget.
    budget = 3;
    World far;
    CHECK(castRay({0.5, 0.5, 0.5}, {50.5, 0.5, 0.5}, far, budget) == RayResult::OutOfBudget);
    CHECK(budget == 0);

    // Large coordinates keep precision.
    World bigWall;
    for (int y = 60; y <= 70; ++y)
        for (int z = 29999990; z <= 30000000; ++z) bigWall.solid.insert({29999995, y, z});
    budget = 1000;
    CHECK(castRay({29999990.5, 64.5, 29999995.5}, {29999999.5, 64.5, 29999995.5}, bigWall, budget) ==
          RayResult::Blocked);
}

void testBoxes() {
    {
        // The first ray reaches the only projected wall cell on its last lookup.
        BlockerProof proof;
        int hits = 0, remaining = 4;
        auto wall = [&](int x, int, int) { if (x != 4) return false; ++hits; return true; };
        CHECK(proof.check({0.5,0.5,0.5}, {{8,0,0},{9,1,1}}, wall, remaining, 0.9) == Visibility::Hidden);
        CHECK(hits == 1 && remaining == 0);
        hits = 0;
        remaining = 100;
        CHECK(proof.check({0.5,0.5,0.5}, {{16,-1,-1},{18,2,2}}, wall, remaining, 0.9) == Visibility::Hidden);
        CHECK(hits == 1 && remaining == 96);
        auto air = [](int, int, int) { return false; };
        CHECK(proof.check({0.5,0.5,0.5}, {{16,-1,-1},{18,2,2}}, air, remaining, 0.9) == Visibility::Visible);
    }
    {
        BlockerProof proof;
        Vec3d eye{0.5, 0.5, 0.5};
        Box box{{8,0,0},{9,1,1}};
        bool solid = true;
        auto lookup = [&](int x, int, int) { return solid && x == 4; };
        int left = 500;
        CHECK(proof.check(eye, box, lookup, left, 0.9) == Visibility::Hidden);
        int first = left;
        CHECK(proof.check(eye, box, lookup, left, 0.9) == Visibility::Hidden);
        CHECK(first - left == 1);
        solid = false;
        CHECK(proof.check(eye, box, lookup, left, 0.9) == Visibility::Visible);
        solid = true;
        CHECK(proof.check(eye, box, lookup, left, 0.9) == Visibility::Hidden);
        CHECK(proof.check({6,0.5,0.5}, box, lookup, left, 0.9) == Visibility::Visible);
        left = 0;
        CHECK(proof.check(eye, box, lookup, left, 0.9) == Visibility::Unknown);
        // A failed check must not evict a usable proof for the next frame.
        left = 1;
        CHECK(proof.check(eye, box, lookup, left, 0.9) == Visibility::Hidden);
        CHECK(left == 0);
        CHECK(!parseConfig("{}").visuals.batchInventoryHud);
        CHECK(parseConfig(R"({"visuals":{"batchInventoryHud":true}})").visuals.batchInventoryHud);
        CHECK(!parseConfig("{}").occlusion.reuseBlockers);
        CHECK(parseConfig(R"({"occlusion":{"reuseBlockers":true}})").occlusion.reuseBlockers);
    }
    {
        BlockerBucket bucket;
        Vec3d const eye{0.5, 0.5, 0.5};
        Box const a{{8,0,0},{9,1,1}}, b{{10,0,0},{11,1,1}};
        auto wall = [](int x, int, int) { return x == 4; };
        auto air = [](int, int, int) { return false; };
        int left = 1000;
        CHECK(bucket.check(eye, a, wall, left, 0.9) == Visibility::Hidden);
        CHECK(bucket.check(eye, b, wall, left, 0.9) == Visibility::Hidden);
        left = 0;
        CHECK(bucket.check(eye, a, wall, left, 0.9) == Visibility::Unknown);
        left = 2;
        CHECK(bucket.check(eye, a, wall, left, 0.9) == Visibility::Hidden);
        CHECK(bucket.check(eye, b, wall, left, 0.9) == Visibility::Hidden);
        CHECK(left == 0);
        left = 1000;
        CHECK(bucket.check(eye, a, air, left, 0.9) == Visibility::Visible);
        CHECK(bucket.check({6,0.5,0.5}, b, wall, left, 0.9) == Visibility::Visible);
        // Force collisions while walls open, the camera moves and the budget varies.
        int mismatches = 0;
        for (int i = 0; i < 4096; ++i) {
            Vec3d const camera{0.5, 0.5, (i / 37) % 2 ? 0.5 : -1.25};
            Box const& target = i % 2 ? a : b;
            auto field = [i](int x, int, int z) { return x == 4 && (i % 7 != 0 || z != 0); };
            int full = 10000;
            int remaining = i % 11;
            auto expected = testBox<true>(camera, target, field, full);
            auto actual = bucket.check(camera, target, field, remaining, 0.9);
            if (remaining < 0 || (actual != Visibility::Unknown && actual != expected)) ++mismatches;
        }
        CHECK(mismatches == 0);
    }
    {
        // Moving camera, 224 expanded mob boxes behind an unbroken wall.
        BlockerBucket bucket;
        auto solid = [](int x, int, int) { return x == 6; };
        int unresolved = 0;
        for (int f = 0; f < 10; ++f) {
            int remaining = 30000;
            for (int n = 0; n < 224; ++n) {
                double x = 12 + n % 12, z = n % 17 - 8;
                Box b{{x,-1,z},{x+2.6,2.8,z+2.6}};
                auto v = bucket.check({0.5,1.5,0.5+f*0.001}, b, solid, remaining, 0.9);
                if (v != Visibility::Hidden) ++unresolved;
            }
        }
        CHECK(unresolved == 0);
    }
    {
        // Reuse the same proof across wall edits. Include negative coordinates,
        // all six viewing directions, and holes touching projected boundaries.
        int mismatches = 0, visible = 0, hidden = 0;
        for (int axis = 0; axis < 3; ++axis) {
            for (int sign : {-1, 1}) {
                BlockerProof proof;
                int const u = (axis + 1) % 3, v = (axis + 2) % 3;
                double lo[] = {-2, -2, -2}, hi[] = {2, 2, 2};
                lo[axis] = sign > 0 ? 10 : -13;
                hi[axis] = lo[axis] + 3;
                Box const b{{lo[0],lo[1],lo[2]}, {hi[0],hi[1],hi[2]}};
                for (double offset : {-0.5, 0.0, 0.000001, 0.5}) {
                    Vec3d const eye{offset, offset, offset};
                    for (int hole = 0; hole < 36; ++hole) {
                        auto wall = [&](int x, int y, int z) {
                            int const c[] = {x, y, z};
                            return c[axis] == (sign > 0 ? 5 : -6)
                                && (c[u] != hole / 6 - 3 || c[v] != hole % 6 - 3);
                        };
                        int full = 30000, left = full;
                        auto expected = testBox<true>(eye, b, wall, full);
                        auto actual = proof.check(eye, b, wall, left, 0.9);
                        if (actual != expected) ++mismatches;
                        visible += expected == Visibility::Visible;
                        hidden += expected == Visibility::Hidden;
                    }
                }
            }
        }
        CHECK(visible > 0 && hidden > 0);
        CHECK(mismatches == 0);
    }
    World wall;
    for (int y = -10; y <= 10; ++y)
        for (int z = -10; z <= 10; ++z) wall.solid.insert({5, y, z});
    Box const target{{8, 0, 0}, {9, 2, 1}};
    int budget = 10000;
    CHECK(testBox({0.5, 1.5, 0.5}, target, wall, budget) == Visibility::Hidden);
    for (auto eye : {Vec3d{0.5, -2, -2}, Vec3d{0.5, 4, 3}}) {
        int full = 10000, compact = 10000;
        CHECK(testBox(eye, target, wall, full) == Visibility::Hidden);
        CHECK(testBox<true>(eye, target, wall, compact) == Visibility::Hidden);
        CHECK(compact > full);
        for (int y = -3; y <= 4; ++y) {
            for (int z = -3; z <= 3; ++z) {
                auto gap = [&](int x, int cy, int cz) { return x == 5 && (cy != y || cz != z); };
                full = compact = 10000;
                CHECK(testBox(eye, target, gap, full) == testBox<true>(eye, target, gap, compact));
            }
        }
    }
    // Huge but finite boxes (inside the 1e9 guard) are too large to sample: drawn, no ray cast,
    // and the per-face sample count must not overflow (review finding).
    {
        int before = 77;
        Box const huge{{1.5, -966367641.1, 0.25}, {2.5, 966367641.1, 0.75}};
        CHECK(testBox({0.5, 0.5, 0.5}, huge, wall, before) == Visibility::Visible);
        CHECK(before == 77);
        Box const wider{{1.5, -999999999.0, 0.25}, {2.5, 999999999.0, 0.75}};
        CHECK(testBox({0.5, 0.5, 0.5}, wider, wall, before) == Visibility::Visible);
        CHECK(before == 77);
    }

    // One corner reachable through a hole -> visible.
    World holed = wall;
    holed.solid.erase({5, 1, 0});
    budget = 10000;
    CHECK(testBox({0.5, 1.5, 0.5}, target, holed, budget) == Visibility::Visible);

    // Eye inside the box.
    budget = 10000;
    CHECK(testBox({8.5, 1.0, 0.5}, target, wall, budget) == Visibility::Visible);

    // Budget exhaustion never hides.
    budget = 2;
    CHECK(testBox({0.5, 1.5, 0.5}, target, wall, budget) == Visibility::Unknown);

    // Review case: a wall with one hole; part of a large box is visible through it even though
    // the rays to its centre and corners are all blocked.
    World holeOnly;
    for (int y = -10; y <= 20; ++y)
        for (int z = -10; z <= 20; ++z)
            if (!(y == 1 && z == 1)) holeOnly.solid.insert({5, y, z});
    budget = 100000;
    CHECK(testBox({0.5, 0.5, 0.5}, Box{{10, 0, 0}, {11, 8, 8}}, holeOnly, budget) == Visibility::Visible);
    // ...and it is hidden when the hole is closed.
    holeOnly.solid.insert({5, 1, 1});
    budget = 100000;
    CHECK(testBox({0.5, 0.5, 0.5}, Box{{10, 0, 0}, {11, 8, 8}}, holeOnly, budget) == Visibility::Hidden);
    // Boxes too big to sample are drawn.
    budget = 100000;
    CHECK(testBox({0.5, 0.5, 0.5}, Box{{10, 0, 0}, {11, 30, 30}}, holeOnly, budget) == Visibility::Visible);

    CHECK(distanceSq({0, 0, 0}, Box{{3, 0, 0}, {4, 1, 1}}) == 9.0);
    CHECK(distanceSq({3.5, 0.5, 0.5}, Box{{3, 0, 0}, {4, 1, 1}}) == 0.0);
}

void testCellCache() {
    static CellCache cache; // large table; keep it off the stack
    cache.reset();
    World wall;
    for (int y = -10; y <= 10; ++y)
        for (int z = -10; z <= 10; ++z) wall.solid.insert({5, y, z});
    auto cached = [&](int x, int y, int z) {
        bool miss = false;
        return cache.get(x, y, z, wall, miss);
    };
    // Same answers as the direct lookup, with far fewer world lookups on repeated rays.
    Box const target{{8, 0, 0}, {9, 2, 1}};
    int budget = 100000;
    CHECK(testBox({0.5, 1.5, 0.5}, target, cached, budget) == Visibility::Hidden);
    int const first = wall.lookups;
    budget = 100000;
    CHECK(testBox({0.5, 1.5, 0.5}, target, cached, budget) == Visibility::Hidden);
    CHECK(wall.lookups == first); // second pass fully served from the cache
    cache.reset();
    budget = 100000;
    CHECK(testBox({0.5, 1.5, 0.5}, target, cached, budget) == Visibility::Hidden);
    CHECK(wall.lookups > first); // a new frame looks the world up again
    // Colliding keys never return the other cell's value.
    bool miss = false;
    auto truthy = [](int, int, int) { return true; };
    auto falsy = [](int, int, int) { return false; };
    cache.reset();
    CHECK(cache.get(1, 2, 3, truthy, miss) && miss);
    CHECK(cache.get(1, 2, 3, falsy, miss) && !miss);
    CHECK(!cache.get(100000, -7, 42, falsy, miss) && miss);
}

void testCache() {
    OcclusionCache<int> cache;
    int calls = 0;
    auto visible = [&] { return ++calls, Visibility::Visible; };
    auto hidden = [&] { return ++calls, Visibility::Hidden; };
    CHECK(cache.visible(1, 10, 4, visible));
    CHECK(calls == 1);
    CHECK(cache.visible(1, 11, 4, hidden)); // not due yet: stays visible, no test
    CHECK(calls == 1);
    CHECK(!cache.visible(1, 14, 4, hidden)); // due
    CHECK(calls == 2);
    CHECK(!cache.visible(1, 14, 4, hidden)); // hidden, same frame (second pass): no retest
    CHECK(calls == 2);
    CHECK(cache.visible(1, 15, 4, visible)); // hidden targets are re-tested every frame
    CHECK(calls == 3);
    CHECK(cache.visible(2, 15, 4, [&] { return ++calls, Visibility::Unknown; }));
    CHECK(cache.visible(2, 16, 4, hidden) == false); // unknown is re-tested next frame
    {
        int unknownCalls = 0;
        auto unknown = [&] { return ++unknownCalls, Visibility::Unknown; };
        CHECK(cache.visible(3, 20, 4, unknown));
        CHECK(cache.visible(3, 20, 4, unknown)); // same frame: not retried
        CHECK(unknownCalls == 1);
        CHECK(cache.visible(3, 21, 4, unknown)); // next frame: retried
        CHECK(unknownCalls == 2);
    }
    cache.prune(1000, 100);
    CHECK(cache.size() == 0);
}

void testCategories() {
    CHECK(categorize(319, true) == ActorCategory::Player);
    CHECK(categorize(64, false) == ActorCategory::Item);
    CHECK(categorize(69, false) == ActorCategory::Item);
    CHECK(categorize(12582992, false) == ActorCategory::Projectile); // arrow
    CHECK(categorize(4194445, false) == ActorCategory::Projectile);  // breeze wind charge
    CHECK(categorize(72, false) == ActorCategory::Projectile);       // fireworks
    CHECK(categorize(256 | 0x35, false) == ActorCategory::Never);    // ender dragon (id 53)
    CHECK(categorize(307, false) == ActorCategory::Mob);             // npc
    EntityCullingConfig config;
    CHECK(distanceLimit(config, ActorCategory::Item) == 64);
    CHECK(distanceLimit(config, ActorCategory::Player) == 0);
    CHECK(distanceLimit(config, ActorCategory::Never) == 0);
    config.distanceCulling = false;
    CHECK(distanceLimit(config, ActorCategory::Mob) == 0);
    CHECK(beyond(65.0 * 65, 64));
    CHECK(!beyond(64.0 * 64, 64));
    CHECK(!beyond(1e12, 0));
}

void testAdaptivePerformance() {
    using namespace sr;
    auto migrated = addMissingKeys(R"({"terrain":{"foliageDistance":96},"other":42})");
    CHECK(migrated.find("adaptivePerformance") != std::string::npos);
    CHECK(migrated.find("other") != std::string::npos);
    auto base = parseConfig(migrated);
    auto& options = base.adaptivePerformance;
    CHECK(!options.enabled && options.targetFPS == 120 && options.maxLevel == 3);
    CHECK(dumpConfig(adaptiveSettings(base, 4)) == dumpConfig(base));
    auto bounds = parseConfig(R"({"adaptivePerformance":{"targetFPS":0,"maxLevel":99}})");
    CHECK(bounds.adaptivePerformance.targetFPS == 15 && bounds.adaptivePerformance.maxLevel == 4);
    options.enabled = true;
    CHECK(parseConfig(dumpConfig(base)).adaptivePerformance.enabled);
    AdaptivePerformance control;
    auto tick = [&](double fps, double cap = 0) { return control.update(options, 1, fps, cap); };
    CHECK(tick(90) == 0);
    control.pause();
    CHECK(tick(90) == 0);
    CHECK(tick(114) == 0);
    CHECK(tick(80) == 0);
    CHECK(tick(80) == 1);
    for (int i = 0; i < 3; ++i) CHECK(tick(80) == 1);
    CHECK(tick(80) == 1);
    CHECK(tick(80) == 2);
    for (int i = 0; i < 20; ++i) tick(70);
    CHECK(control.level() == 3);
    auto reduced = adaptiveSettings(base, control.level());
    CHECK(reduced.terrain.foliageDistance == 48 && reduced.particleCulling.maxDistance == 48);
    CHECK(reduced.entityCulling.animationThrottle && reduced.entityCulling.animationThrottleDistance == 16);
    CHECK(reduced.terrain.maxDistance == 0 && reduced.entityCulling.mobDistance == 128);
    for (int i = 0; i < 4; ++i) CHECK(tick(140) == 3);
    CHECK(tick(140) == 2);
    for (int i = 0; i < 16; ++i) tick(60, 60);
    CHECK(control.level() == 0);
    CHECK(dumpConfig(adaptiveSettings(base, control.level())) == dumpConfig(base));
    CHECK(tick(55, 60) == 0);
    CHECK(control.update(options, 3, 10, 60) == 0);
    CHECK(tick(55, 60) == 0);
    CHECK(tick(55, 60) == 1);
    options.enabled = false;
    CHECK(tick(50) == 0);
    options.enabled = true;
    options.adjustEntityDistance = options.adjustTerrainDistance = true;
    options.adjustFoliage = options.adjustParticles = options.adjustAnimations = false;
    reduced = adaptiveSettings(base, 4);
    CHECK(reduced.terrain.foliageDistance == 96 && reduced.particleCulling.maxDistance == 96);
    CHECK(!reduced.entityCulling.animationThrottle && reduced.terrain.maxDistance == 160);
    CHECK(reduced.entityCulling.mobDistance == 80 && reduced.entityCulling.itemDistance == 40);
    CHECK(reduced.entityCulling.playerDistance == 0 && reduced.entityCulling.projectileDistance == 64);
    base.entityCulling.animationThrottle = true;
    base.entityCulling.animationThrottleDistance = 0;
    base.terrain.maxDistance = 64;
    options.adjustAnimations = true;
    reduced = adaptiveSettings(base, 1);
    CHECK(reduced.entityCulling.animationThrottleDistance == 0 && reduced.terrain.maxDistance == 64);
}

void testConfig() {
    auto defaults = parseConfig("{}");
    CHECK(defaults.enabled);
    CHECK(defaults.entityCulling.occlusion);
    CHECK(!defaults.blockEntityCulling.distanceCulling);
    CHECK(defaults.particleCulling.maxDistance == 96);

    // Partial objects keep defaults for missing keys.
    auto partial = parseConfig(R"({"entityCulling": {"mobDistance": 48}, "unknown": 1})");
    CHECK(partial.entityCulling.mobDistance == 48);
    CHECK(partial.entityCulling.itemDistance == 64);
    CHECK(partial.entityCulling.occlusion);
    CHECK(partial.entityCulling.skipHiddenPreparation); // on by default, also for old files
    CHECK(!parseConfig(R"({"entityCulling": {"skipHiddenPreparation": false}})").entityCulling.skipHiddenPreparation);

    // Clamping.
    auto clamped = parseConfig(R"({"occlusion": {"maxDistance": 5000, "actorMargin": -3, "visibleRecheckFrames": 0}})");
    CHECK(clamped.occlusion.maxDistance == 256);
    CHECK(clamped.occlusion.actorMargin == 0.0);
    CHECK(clamped.occlusion.visibleRecheckFrames == 1);
    auto margin = parseConfig(R"({"occlusion": {"actorMargin": 2}})"); // integer accepted for a float
    CHECK(margin.occlusion.actorMargin == 2.0);

    // Wrong types are rejected.
    CHECK(throws([] { parseConfig(R"({"enabled": "yes"})"); }));
    CHECK(throws([] { parseConfig(R"({"entityCulling": 3})"); }));
    CHECK(throws([] { parseConfig(R"({"entityCulling": {"mobDistance": 1.5}})"); }));
    CHECK(throws([] { parseConfig(R"({"entityCulling": {"mobDistance": 9999999999}})"); }));
    CHECK(throws([] { parseConfig(R"({"enabled": null})"); }));
    CHECK(throws([] { parseConfig("{"); }));

    // Missing keys are filled without touching user values.
    auto filled = addMissingKeys(R"({"enabled": false, "entityCulling": {"mobDistance": 32}})");
    CHECK(!filled.empty());
    auto reparsed = parseConfig(filled);
    CHECK(!reparsed.enabled);
    CHECK(reparsed.entityCulling.mobDistance == 32);
    CHECK(reparsed.entityCulling.itemDistance == 64);
    CHECK(filled.find("skipHiddenPreparation") != std::string::npos);
    CHECK(reparsed.entityCulling.skipHiddenPreparation);
    CHECK(reparsed.entityCulling.skipUnlitInVibrantVisuals); // on by default (user decision 2026-12-01)
    CHECK(!parseConfig(R"({"entityCulling": {"skipUnlitInVibrantVisuals": false}})").entityCulling.skipUnlitInVibrantVisuals);
    CHECK(filled.find("particleCulling") != std::string::npos);
    CHECK(addMissingKeys(dumpConfig(ConfigData{})).empty());
    CHECK(throws([] { addMissingKeys(R"({"enabled": "yes"})"); })); // invalid files are not rewritten
    CHECK(parseConfig(dumpConfig(ConfigData{})).occlusion.blockLookupBudget == 30000);
}

void testCommands() {
    CHECK(parseCommand("hello").kind == CommandKind::NotOurs);
    CHECK(parseCommand("/dfps").kind == CommandKind::NotOurs);
    CHECK(parseCommand("/strontium").kind == CommandKind::Status);
    CHECK(parseCommand(".stro off").kind == CommandKind::Off);
    CHECK(parseCommand("/STRO Toggle").kind == CommandKind::Toggle);
    CHECK(parseCommand("/stro stats").kind == CommandKind::Stats);
    CHECK(parseCommand(".stro uiprofile").kind == CommandKind::UiProfile);
    CHECK(parseCommand(".stro sample").kind == CommandKind::Sample);
    CHECK(parseCommand(".stro sample 20").seconds == 20);
    CHECK(parseCommand(".stro sample 99").kind == CommandKind::Invalid);
    CHECK(parseCommand(".stro diagnose").kind == CommandKind::Diagnose);
    CHECK(parseCommand(".stro diagnose").seconds == 10);
    CHECK(parseCommand(".stro diagnose 15").seconds == 15);
    CHECK(parseCommand(".stro diagnose 2").kind == CommandKind::Invalid);
    CHECK(parseCommand("/stro bench").kind == CommandKind::Bench);
    CHECK(parseCommand("/stro bench").seconds == 10);
    CHECK(parseCommand("/stro bench 20").seconds == 20);
    CHECK(parseCommand("/stro bench stop").kind == CommandKind::BenchStop);
    CHECK(parseCommand("/stro bench 2").kind == CommandKind::Invalid);
    CHECK(parseCommand("/stro bench 10x").kind == CommandKind::Invalid);
    CHECK(parseCommand("/stro nope").kind == CommandKind::Invalid);
    CHECK(parseCommand("/stro on now").kind == CommandKind::Invalid);
}

void testTickBench() {
    using namespace sr;
    using namespace std::chrono;
    using Phase = Bench::Phase;
    TickBench ticks;
    auto t = Bench::Clock::time_point{};
    CHECK(ticks.report().find("unavailable") != std::string::npos);
    ticks.transition(Phase::WarmOff, t);
    ticks.completed(500);
    ticks.transition(Phase::MeasureOff, t + seconds(1));
    for (int i = 0; i < 15; ++i) ticks.completed(60);
    ticks.transition(Phase::WarmOn, t + seconds(2));
    ticks.completed(500);
    ticks.transition(Phase::MeasureOn, t + seconds(3));
    for (int i = 0; i < 40; ++i) ticks.completed(25);
    ticks.transition(Phase::WarmOn, t + seconds(5));
    ticks.transition(Phase::MeasureOn, t + seconds(6));
    for (int i = 0; i < 20; ++i) ticks.completed(10);
    ticks.transition(Phase::WarmOff, t + seconds(7));
    ticks.transition(Phase::MeasureOff, t + seconds(8));
    for (int i = 0; i < 15; ++i) ticks.completed(62);
    ticks.transition(Phase::Idle, t + seconds(9));
    CHECK(ticks.report().find("OFF 15.00 TPS (61.00 ms/level tick, 30 ticks)") != std::string::npos);
    CHECK(ticks.report().find("ON 20.00 TPS (20.00 ms/level tick, 60 ticks)") != std::string::npos);
    ticks.transition(Phase::MeasureOn, t + seconds(10));
    ticks.transition(Phase::Idle, t + seconds(11));
    CHECK(ticks.report().find("unavailable") != std::string::npos);
}

void testBench() {
    using namespace std::chrono;
    Bench bench;
    auto t = Bench::Clock::time_point{} + seconds(100);
    bench.start(t, 5, 1);
    CHECK(bench.bypass());
    std::optional<std::string> report;
    // OFF: 50 FPS, ON: 100 FPS.
    for (int i = 0; i < 2000 && !report; ++i) {
        t += bench.bypass() ? milliseconds(20) : milliseconds(10);
        report = bench.frame(t);
    }
    CHECK(report.has_value());
    CHECK(!bench.running());
    CHECK(!bench.bypass());
    if (report) {
        CHECK(report->find("OFF 50.0 FPS") != std::string::npos);
        CHECK(report->find("ON 100.0 FPS") != std::string::npos);
        CHECK(report->find("+100.0%") != std::string::npos);
    }

    // Every frame interval of a measured phase is counted: 5 s at exactly 20 ms = 250 frames.
    {
        Bench exact;
        auto t2 = Bench::Clock::time_point{} + seconds(10);
        exact.start(t2, 5, 1);
        std::optional<std::string> r;
        for (int i = 0; i < 2000 && !r; ++i) {
            t2 += milliseconds(20);
            r = exact.frame(t2);
        }
        CHECK(r.has_value());
        if (r) CHECK(r->find("OFF 50.0 FPS") != std::string::npos);
    }

    // Interleaved rounds: OFF ON, ON OFF, ... A scene that slows down steadily during the run
    // must not show up as a difference when both sides run at the same speed.
    {
        Bench rounds;
        auto t3 = Bench::Clock::time_point{} + seconds(10);
        rounds.start(t3, 8, 0.5, 4);
        CHECK(rounds.rounds() == 4);
        std::vector<bool> order;
        bool last = !rounds.bypass();
        std::optional<std::string> r;
        double frameMs = 10;
        for (int i = 0; i < 20000 && !r; ++i) {
            if (rounds.bypass() != last) order.push_back(last = rounds.bypass());
            frameMs += 0.001; // drift
            t3 += microseconds(static_cast<long long>(frameMs * 1000));
            r = rounds.frame(t3);
        }
        CHECK(r.has_value());
        CHECK(!rounds.running());
        // Starts OFF, then ON, ON, OFF, OFF, ON, ON, OFF.
        CHECK(order.size() >= 5);
        if (order.size() >= 5) CHECK(order[0] && !order[1] && order[2] && !order[3] && order[4]);
        if (r) {
            CHECK(r->find(" | rounds ") != std::string::npos);
            auto const at = r->find("| ") ;
            CHECK(at != std::string::npos);
            // Drift cancels: the overall difference stays within 1%.
            auto const pct = r->find('%', r->find("ms) | ", r->find("ON ")));
            if (pct != std::string::npos) {
                auto const begin = r->rfind(' ', pct);
                double const gain = std::stod(r->substr(begin + 1, pct - begin - 1));
                CHECK(gain > -1.0 && gain < 1.0);
            }
        }
    }

    auto summary = summarize({10, 10, 10, 10, 10, 10, 10, 10, 10, 100});
    CHECK(summary.frames == 10);
    CHECK(summary.onePercentLowFps == 10.0);
    CHECK(summarize({}).frames == 0);
}

void testOcclusionEquivalence() {
    std::mt19937_64 rng(0x57A0C0DE12345678ULL);

    auto randDouble = [&](double lo, double hi) {
        std::uniform_real_distribution<double> dist(lo, hi);
        return dist(rng);
    };
    auto randInt = [&](int lo, int hi) {
        std::uniform_int_distribution<int> dist(lo, hi);
        return dist(rng);
    };

    // Fast deterministic spatial occluder predicate parameterized by seed & density threshold.
    auto makeField = [](std::uint64_t seed, std::uint32_t threshold) {
        return [seed, threshold](int x, int y, int z) -> bool {
            std::uint64_t h = seed;
            h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) * 0x9E3779B97F4A7C15ULL;
            h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(y)) * 0xBF58476D1CE4E5B9ULL;
            h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(z)) * 0x94D049BB133111EBULL;
            h ^= h >> 30;
            h *= 0xBF58476D1CE4E5B9ULL;
            h ^= h >> 27;
            return static_cast<std::uint32_t>(h) < threshold;
        };
    };

    std::vector<Cell> refVisited;
    std::vector<Cell> newVisited;
    refVisited.reserve(256);
    newVisited.reserve(256);

    int rayMismatches = 0;
    auto checkRayEq = [&](Vec3d const& from, Vec3d const& to, auto const& field, int initBudget) {
        refVisited.clear();
        newVisited.clear();
        int refBudget = initBudget;
        int newBudget = initBudget;
        auto const refRes = reference::castRay(
            from,
            to,
            [&](int x, int y, int z) {
                refVisited.push_back({x, y, z});
                return field(x, y, z);
            },
            refBudget
        );
        auto const newRes = sr::castRay(
            from,
            to,
            [&](int x, int y, int z) {
                newVisited.push_back({x, y, z});
                return field(x, y, z);
            },
            newBudget
        );
        if (refRes != newRes || refBudget != newBudget || refVisited != newVisited) {
            if (rayMismatches < 5) {
                std::printf(
                    "RAY MISMATCH: from=(%.17g,%.17g,%.17g) to=(%.17g,%.17g,%.17g) budget=%d "
                    "res=(%d vs %d) rem=(%d vs %d) cells=(%zu vs %zu)\n",
                    from.x, from.y, from.z, to.x, to.y, to.z, initBudget, static_cast<int>(refRes),
                    static_cast<int>(newRes), refBudget, newBudget, refVisited.size(), newVisited.size()
                );
            }
            ++rayMismatches;
        }
    };

    // 250,000 rays covering general 3D, integer-aligned, exact corner/edge ties, axis-parallel,
    // negative/large coordinates, and budget exhaustion.
    constexpr int kRayCount = 250000;
    std::uint32_t const densities[4] = {0u, 0x0C000000u, 0x30000000u, 0x80000000u};
    for (int i = 0; i < kRayCount; ++i) {
        auto const field = makeField(0x1000ULL + static_cast<std::uint64_t>(i >> 4), densities[i & 3]);
        int const mode = i % 10;
        Vec3d from{}, to{};
        int budget = (i % 7 == 0) ? randInt(0, 12) : 500;

        if (mode < 3) {
            // General random 3D rays (positive & negative).
            from = {randDouble(-30.0, 30.0), randDouble(-30.0, 30.0), randDouble(-30.0, 30.0)};
            to = {from.x + randDouble(-35.0, 35.0), from.y + randDouble(-35.0, 35.0), from.z + randDouble(-35.0, 35.0)};
        } else if (mode == 3) {
            // Integer-aligned and half-integer coordinates (including -0.0 and tiny epsilons).
            auto pickCoord = [&]() {
                int const base = randInt(-20, 20);
                int const kind = randInt(0, 6);
                if (kind == 0) return static_cast<double>(base);
                if (kind == 1) return static_cast<double>(base) + 0.5;
                if (kind == 2) return static_cast<double>(base) + 1e-12;
                if (kind == 3) return static_cast<double>(base) - 1e-12;
                if (kind == 4) return static_cast<double>(base) + 1e-9;
                if (kind == 5) return -0.0;
                return static_cast<double>(base) + 0.25 * randInt(0, 3);
            };
            from = {pickCoord(), pickCoord(), pickCoord()};
            to = {pickCoord(), pickCoord(), pickCoord()};
        } else if (mode == 4 || mode == 5) {
            // Exact corner and edge ties (2-axis and 3-axis diagonals, plus near-ties around 1e-9).
            double const ox = randInt(-10, 10) + (mode == 4 ? 0.5 : 0.0);
            double const oy = randInt(-10, 10) + (mode == 4 ? 0.5 : 0.0);
            double const oz = randInt(-10, 10) + (mode == 4 ? 0.5 : 0.0);
            from = {ox, oy, oz};
            int const step = randInt(1, 15);
            int const sx = (randInt(0, 1) ? 1 : -1) * step;
            int const sy = (randInt(0, 1) ? 1 : -1) * step;
            int const sz = (randInt(0, 1) ? 1 : -1) * step;
            double const jitter = (i % 3 == 0) ? 0.0 : ((i % 3 == 1) ? 5e-10 : 2e-9);
            int const tieKind = randInt(0, 3);
            if (tieKind == 0) {
                // 3-way corner tie
                to = {ox + sx, oy + sy + jitter, oz + sz - jitter};
            } else if (tieKind == 1) {
                // XY edge tie
                to = {ox + sx, oy + sy + jitter, oz + randDouble(-8.0, 8.0)};
            } else if (tieKind == 2) {
                // XZ edge tie
                to = {ox + sx, oy + randDouble(-8.0, 8.0), oz + sz + jitter};
            } else {
                // YZ edge tie
                to = {ox + randDouble(-8.0, 8.0), oy + sy, oz + sz + jitter};
            }
        } else if (mode == 6) {
            // Axis-parallel (1D, 2D) and same-cell rays.
            from = {randDouble(-15.0, 15.0), randDouble(-15.0, 15.0), randDouble(-15.0, 15.0)};
            to = from;
            int const mask = randInt(0, 6); // 0 = same point, 1..6 = 1 or 2 axes move
            if (mask & 1) to.x += randDouble(-25.0, 25.0);
            if (mask & 2) to.y += randDouble(-25.0, 25.0);
            if (mask & 4) to.z += randDouble(-25.0, 25.0);
        } else if (mode == 7) {
            // Same-cell distinct points.
            int const bx = randInt(-100, 100), by = randInt(-100, 100), bz = randInt(-100, 100);
            from = {bx + randDouble(0.0, 0.9999), by + randDouble(0.0, 0.9999), bz + randDouble(0.0, 0.9999)};
            to = {bx + randDouble(0.0, 0.9999), by + randDouble(0.0, 0.9999), bz + randDouble(0.0, 0.9999)};
        } else if (mode == 8) {
            // Large coordinates (far lands / world border scale).
            double const base = (i & 8) ? -29999995.0 : 29999995.0;
            from = {base + randDouble(-5.0, 5.0), randDouble(-64.0, 320.0), base + randDouble(-5.0, 5.0)};
            to = {from.x + randDouble(-20.0, 20.0), from.y + randDouble(-20.0, 20.0), from.z + randDouble(-20.0, 20.0)};
        } else {
            // Subnormal / tiny delta crossing a cell boundary + tight budget.
            int const bx = randInt(-10, 10);
            from = {static_cast<double>(bx), randDouble(-5.0, 5.0), randDouble(-5.0, 5.0)};
            to = {static_cast<double>(bx) - 1e-310, from.y + randDouble(-5.0, 5.0), from.z + randDouble(-5.0, 5.0)};
            budget = randInt(0, 5);
        }

        checkRayEq(from, to, field, budget);
    }
    CHECK(rayMismatches == 0);

    // 25,000 boxes covering general, integer-aligned, eye-inside, axis-aligned, oversized,
    // tiny/degenerate, out-of-limit, large coordinates, and budget exhaustion.
    int boxMismatches = 0;
    auto checkBoxEq = [&](Vec3d const& eye, Box const& box, auto const& field, int initBudget) {
        refVisited.clear();
        newVisited.clear();
        int refBudget = initBudget;
        int newBudget = initBudget;
        auto const refVis = reference::testBox(
            eye,
            box,
            [&](int x, int y, int z) {
                refVisited.push_back({x, y, z});
                return field(x, y, z);
            },
            refBudget
        );
        auto const newVis = sr::testBox(
            eye,
            box,
            [&](int x, int y, int z) {
                newVisited.push_back({x, y, z});
                return field(x, y, z);
            },
            newBudget
        );
        if (refVis != newVis || refBudget != newBudget || refVisited != newVisited) {
            if (boxMismatches < 5) {
                std::printf(
                    "BOX MISMATCH: eye=(%.17g,%.17g,%.17g) min=(%.17g,%.17g,%.17g) max=(%.17g,%.17g,%.17g) "
                    "budget=%d vis=(%d vs %d) rem=(%d vs %d) cells=(%zu vs %zu)\n",
                    eye.x, eye.y, eye.z, box.min.x, box.min.y, box.min.z, box.max.x, box.max.y, box.max.z, initBudget,
                    static_cast<int>(refVis), static_cast<int>(newVis), refBudget, newBudget, refVisited.size(),
                    newVisited.size()
                );
            }
            ++boxMismatches;
        }
    };

    constexpr int kBoxCount = 25000;
    for (int i = 0; i < kBoxCount; ++i) {
        auto const field = makeField(0x9000ULL + static_cast<std::uint64_t>(i >> 3), densities[i & 3]);
        int const mode = i % 10;
        Vec3d eye{};
        Box box{};
        int budget = (i % 5 == 0) ? randInt(0, 40) : 10000;

        if (mode < 4) {
            // Typical entity/block-entity boxes around eye.
            eye = {randDouble(-20.0, 20.0), randDouble(-20.0, 20.0), randDouble(-20.0, 20.0)};
            double const cx = eye.x + randDouble(-30.0, 30.0);
            double const cy = eye.y + randDouble(-15.0, 15.0);
            double const cz = eye.z + randDouble(-30.0, 30.0);
            double const sx = randDouble(0.2, 3.5);
            double const sy = randDouble(0.2, 3.5);
            double const sz = randDouble(0.2, 3.5);
            box = {{cx, cy, cz}, {cx + sx, cy + sy, cz + sz}};
        } else if (mode == 4) {
            // Eye inside or on boundary of box.
            double const bx = randDouble(-10.0, 10.0);
            double const by = randDouble(-10.0, 10.0);
            double const bz = randDouble(-10.0, 10.0);
            box = {{bx, by, bz}, {bx + randDouble(0.5, 4.0), by + randDouble(0.5, 4.0), bz + randDouble(0.5, 4.0)}};
            int const posKind = randInt(0, 3);
            if (posKind == 0) {
                eye = {randDouble(box.min.x, box.max.x), randDouble(box.min.y, box.max.y), randDouble(box.min.z, box.max.z)};
            } else if (posKind == 1) {
                eye = box.min; // exact corner
            } else if (posKind == 2) {
                eye = {box.max.x, (box.min.y + box.max.y) * 0.5, box.min.z}; // exact edge
            } else {
                eye = {box.min.x - 1e-12, (box.min.y + box.max.y) * 0.5, (box.min.z + box.max.z) * 0.5}; // just outside
            }
        } else if (mode == 5) {
            // Integer-aligned eye and box (induces exact corner ties & centre distance ties).
            eye = {static_cast<double>(randInt(-10, 10)), static_cast<double>(randInt(-10, 10)),
                   static_cast<double>(randInt(-10, 10))};
            int const bx = randInt(-15, 15), by = randInt(-15, 15), bz = randInt(-15, 15);
            box = {{static_cast<double>(bx), static_cast<double>(by), static_cast<double>(bz)},
                   {static_cast<double>(bx + randInt(1, 5)), static_cast<double>(by + randInt(1, 5)),
                    static_cast<double>(bz + randInt(1, 5))}};
        } else if (mode == 6) {
            // Axis-aligned (only 1 or 2 faces visible).
            box = {{static_cast<double>(randInt(-10, 10)), static_cast<double>(randInt(-10, 10)),
                    static_cast<double>(randInt(-10, 10))},
                   {0, 0, 0}};
            box.max = {box.min.x + randDouble(0.5, 4.0), box.min.y + randDouble(0.5, 4.0), box.min.z + randDouble(0.5, 4.0)};
            eye = {(box.min.x + box.max.x) * 0.5, (box.min.y + box.max.y) * 0.5, (box.min.z + box.max.z) * 0.5};
            int const axis = randInt(0, 2);
            double const offset = (randInt(0, 1) ? 1.0 : -1.0) * randDouble(5.0, 25.0);
            if (axis == 0) eye.x += offset;
            else if (axis == 1) eye.y += offset;
            else eye.z += offset;
        } else if (mode == 7) {
            // Very small / thin boxes (lo > hi) and oversized boxes (> kMaxBoxSamples).
            eye = {randDouble(-5.0, 5.0), randDouble(-5.0, 5.0), randDouble(-5.0, 5.0)};
            double const cx = eye.x + randDouble(6.0, 18.0);
            double const cy = eye.y + randDouble(-4.0, 4.0);
            double const cz = eye.z + randDouble(-6.0, 6.0);
            if (i & 1) {
                box = {{cx, cy, cz}, {cx + randDouble(0.01, 0.09), cy + randDouble(0.01, 0.09), cz + randDouble(0.01, 0.09)}};
            } else {
                box = {{cx, cy, cz}, {cx + randDouble(6.0, 20.0), cy + randDouble(6.0, 20.0), cz + randDouble(6.0, 20.0)}};
            }
        } else if (mode == 8) {
            // Large coordinates near world border.
            double const base = (i & 8) ? -29999990.0 : 29999990.0;
            eye = {base, 64.5, base};
            double const cx = base + randDouble(-20.0, 20.0);
            double const cy = 64.5 + randDouble(-10.0, 10.0);
            double const cz = base + randDouble(-20.0, 20.0);
            box = {{cx, cy, cz}, {cx + randDouble(0.5, 2.5), cy + randDouble(0.5, 2.5), cz + randDouble(0.5, 2.5)}};
        } else {
            // Near/beyond limit (1e9), NaN, Inf.
            double const big = (i % 3 == 0) ? 1e9 : ((i % 3 == 1) ? std::numeric_limits<double>::quiet_NaN() : 9.99e8);
            eye = {0.5, 0.5, 0.5};
            box = {{big, 0.0, 0.0}, {big + 1.0, 1.0, 1.0}};
            budget = 10;
        }

        checkBoxEq(eye, box, field, budget);
        if (i % 17 == 0) {
            BlockerProof proof;
            int full = 1000000, first = full, repeated = full, changed = full;
            auto expected = sr::testBox<true>(eye, box, field, full);
            if (proof.check(eye, box, field, first, 0.9) != expected) ++boxMismatches;
            if (proof.check(eye, box, field, repeated, 0.9) != expected) ++boxMismatches;
            auto air = [](int, int, int) { return false; };
            if (proof.check(eye, box, air, changed, 0.9) == Visibility::Hidden) ++boxMismatches;
        }
    }
    CHECK(boxMismatches == 0);

    // CellCache randomized equivalence against reference::CellCache across frames & collisions.
    static reference::CellCache refCache;
    static sr::CellCache newCache;
    int cacheMismatches = 0;
    for (int frame = 0; frame < 5; ++frame) {
        refCache.reset();
        newCache.reset();
        auto const field = makeField(0xCAFE0000ULL + static_cast<std::uint64_t>(frame), 0x40000000u);
        int const baseX = (frame == 4) ? 29999990 : (frame - 2) * 1000;
        int const baseY = (frame == 4) ? 64 : 0;
        int const baseZ = (frame == 4) ? -29999990 : (frame - 2) * 1000;
        for (int q = 0; q < 20000; ++q) {
            int x, y, z;
            if (q % 500 == 0) {
                // Far outlier in the same frame.
                x = randInt(-1000000, 1000000);
                y = randInt(-1000, 1000);
                z = randInt(-1000000, 1000000);
            } else {
                x = baseX + randInt(-40, 40);
                y = baseY + randInt(-16, 16);
                z = baseZ + randInt(-40, 40);
            }
            bool const truth = field(x, y, z);
            bool refInvoked = false, newInvoked = false;
            bool refMiss = false, newMiss = false;
            bool const refGot = refCache.get(
                x,
                y,
                z,
                [&](int lx, int ly, int lz) {
                    refInvoked = true;
                    return field(lx, ly, lz);
                },
                refMiss
            );
            bool const newGot = newCache.get(
                x,
                y,
                z,
                [&](int lx, int ly, int lz) {
                    newInvoked = true;
                    return field(lx, ly, lz);
                },
                newMiss
            );
            if (newGot != truth || newGot != refGot || newMiss != newInvoked || newMiss != refMiss) {
                ++cacheMismatches;
            }
        }
    }
    CHECK(cacheMismatches == 0);
}

void runOcclusionBenchmark() {
    // Realistic scene: eye near origin, 40 boxes 10-40 blocks away behind a wall of occluders.
    // Flat 3D world grid [-64, 63]^3 for realistic fast miss lookup.
    constexpr int kMin = -64;
    constexpr int kDim = 128;
    std::vector<std::uint8_t> grid(static_cast<std::size_t>(kDim) * kDim * kDim, 0);
    auto setSolid = [&](int x, int y, int z) {
        if (x >= kMin && x < kMin + kDim && y >= kMin && y < kMin + kDim && z >= kMin && z < kMin + kDim) {
            grid[(static_cast<std::size_t>(x - kMin) << 14) | (static_cast<std::size_t>(y - kMin) << 7) |
                 static_cast<std::size_t>(z - kMin)] = 1;
        }
    };
    auto worldLookup = [&](int x, int y, int z) -> bool {
        if (x < kMin || x >= kMin + kDim || y < kMin || y >= kMin + kDim || z < kMin || z >= kMin + kDim) {
            return false;
        }
        return grid[(static_cast<std::size_t>(x - kMin) << 14) | (static_cast<std::size_t>(y - kMin) << 7) |
                    static_cast<std::size_t>(z - kMin)] != 0;
    };

    // Wall of occluders at x = 11 covering y in [-30, 34], z in [-55, 55] so rays traverse
    // realistic distances (~18k cell steps/frame across 40 boxes behind the wall).
    for (int y = -30; y <= 34; ++y) {
        for (int z = -55; z <= 55; ++z) {
            setSolid(11, y, z);
        }
    }

    Vec3d const eye{0.37, 1.62, -0.21};
    std::mt19937_64 rng(0xB31C4A01ULL);
    std::vector<Box> boxes;
    boxes.reserve(40);
    for (int i = 0; i < 40; ++i) {
        // Place boxes 13-40 blocks away in +X hemisphere behind the wall at x = 11.
        double const dist = std::uniform_real_distribution<double>(13.0, 40.0)(rng);
        double const angle = std::uniform_real_distribution<double>(-1.05, 1.05)(rng);
        double const x = std::max(13.0, dist * std::cos(angle));
        double const z = dist * std::sin(angle);
        double const y = std::uniform_real_distribution<double>(-10.0, 14.0)(rng);
        double const w = std::uniform_real_distribution<double>(0.6, 2.0)(rng);
        double const h = std::uniform_real_distribution<double>(0.9, 2.4)(rng);
        boxes.push_back({{x, y, z}, {x + w, y + h, z + w}});
    }

    static reference::CellCache refCache;
    static sr::CellCache newCache;

    struct BenchResult {
        double nsPerStep = 0;
        std::uint64_t totalSteps = 0;
        std::uint64_t totalMisses = 0;
        std::uint64_t hiddenCount = 0;
    };

    auto runCached = [&](auto& cache, auto testBoxFn, int frames) -> BenchResult {
        std::uint64_t totalSteps = 0;
        std::uint64_t totalMisses = 0;
        std::uint64_t hiddenCount = 0;
        auto const t0 = std::chrono::steady_clock::now();
        for (int f = 0; f < frames; ++f) {
            cache.reset();
            int budget = 1000000;
            int const before = budget;
            for (auto const& box : boxes) {
                auto const vis = testBoxFn(
                    eye,
                    box,
                    [&](int x, int y, int z) {
                        bool miss = false;
                        bool const v = cache.get(x, y, z, worldLookup, miss);
                        if (miss) ++totalMisses;
                        return v;
                    },
                    budget
                );
                if (vis == Visibility::Hidden) ++hiddenCount;
            }
            totalSteps += static_cast<std::uint64_t>(before - budget);
        }
        auto const t1 = std::chrono::steady_clock::now();
        double const ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
        return {ns / static_cast<double>(totalSteps), totalSteps, totalMisses, hiddenCount};
    };

    auto runDirect = [&](auto testBoxFn, int frames) -> BenchResult {
        std::uint64_t totalSteps = 0;
        std::uint64_t hiddenCount = 0;
        auto const t0 = std::chrono::steady_clock::now();
        for (int f = 0; f < frames; ++f) {
            int budget = 1000000;
            int const before = budget;
            for (auto const& box : boxes) {
                auto const vis = testBoxFn(eye, box, worldLookup, budget);
                if (vis == Visibility::Hidden) ++hiddenCount;
            }
            totalSteps += static_cast<std::uint64_t>(before - budget);
        }
        auto const t1 = std::chrono::steady_clock::now();
        double const ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
        return {ns / static_cast<double>(totalSteps), totalSteps, 0, hiddenCount};
    };

    auto refBoxCaller = [](Vec3d const& e, Box const& b, auto&& occ, int& budget) {
        return reference::testBox(e, b, occ, budget);
    };
    auto newBoxCaller = [](Vec3d const& e, Box const& b, auto&& occ, int& budget) {
        return sr::testBox(e, b, occ, budget);
    };

    // Warmup
    (void)runCached(refCache, refBoxCaller, 100);
    (void)runCached(newCache, newBoxCaller, 100);

    // Interleaved ABBA rounds cancel thermal / boost clock drift between ref and new.
    constexpr int kRounds = 4;
    constexpr int kFramesPerRound = 500;
    constexpr int kFrames = kRounds * kFramesPerRound;
    auto merge = [](BenchResult& acc, BenchResult const& r) {
        double const prevNs = acc.nsPerStep * static_cast<double>(acc.totalSteps);
        double const addNs = r.nsPerStep * static_cast<double>(r.totalSteps);
        acc.totalSteps += r.totalSteps;
        acc.totalMisses += r.totalMisses;
        acc.hiddenCount += r.hiddenCount;
        acc.nsPerStep = (prevNs + addNs) / static_cast<double>(acc.totalSteps);
    };

    BenchResult refCached{}, newCached{}, refDirect{}, newDirect{};
    for (int r = 0; r < kRounds; ++r) {
        if ((r & 1) == 0) {
            merge(refCached, runCached(refCache, refBoxCaller, kFramesPerRound));
            merge(newCached, runCached(newCache, newBoxCaller, kFramesPerRound));
            merge(refDirect, runDirect(refBoxCaller, kFramesPerRound));
            merge(newDirect, runDirect(newBoxCaller, kFramesPerRound));
        } else {
            merge(newCached, runCached(newCache, newBoxCaller, kFramesPerRound));
            merge(refCached, runCached(refCache, refBoxCaller, kFramesPerRound));
            merge(newDirect, runDirect(newBoxCaller, kFramesPerRound));
            merge(refDirect, runDirect(refBoxCaller, kFramesPerRound));
        }
    }

    auto compactBox = [](Vec3d const& e, Box const& b, auto&& occ, int& budget) {
        return sr::testBox<true>(e, b, occ, budget);
    };
    BenchResult compact{}, baseline{};
    for (int i = 0; i < kRounds; ++i) {
        if (i % 2 == 0) merge(baseline, runCached(newCache, newBoxCaller, kFramesPerRound));
        merge(compact, runCached(newCache, compactBox, kFramesPerRound));
        if (i % 2 != 0) merge(baseline, runCached(newCache, newBoxCaller, kFramesPerRound));
    }
    CHECK(compact.hiddenCount == baseline.hiddenCount);
    CHECK(compact.totalSteps < baseline.totalSteps);
    std::printf("Shared edges: %.0f -> %.0f steps/frame, %.2f -> %.2f us/frame\n",
                double(baseline.totalSteps) / kFrames, double(compact.totalSteps) / kFrames,
                baseline.nsPerStep * double(baseline.totalSteps) / kFrames / 1000,
                compact.nsPerStep * double(compact.totalSteps) / kFrames / 1000);
    CHECK(refCached.totalSteps == newCached.totalSteps);
    CHECK(refCached.totalMisses == newCached.totalMisses);
    CHECK(refCached.hiddenCount == newCached.hiddenCount);
    CHECK(refDirect.totalSteps == newDirect.totalSteps);
    CHECK(refDirect.hiddenCount == newDirect.hiddenCount);

    std::printf(
        "BENCH (40 boxes, %llu steps/frame, %d frames):\n"
        "  cached: ref = %.2f ns/step (misses/frame=%llu), new = %.2f ns/step (misses/frame=%llu), speedup = %.2fx\n"
        "  direct: ref = %.2f ns/step, new = %.2f ns/step, speedup = %.2fx\n",
        static_cast<unsigned long long>(refCached.totalSteps / kFrames),
        kFrames,
        refCached.nsPerStep,
        static_cast<unsigned long long>(refCached.totalMisses / kFrames),
        newCached.nsPerStep,
        static_cast<unsigned long long>(newCached.totalMisses / kFrames),
        refCached.nsPerStep / newCached.nsPerStep,
        refDirect.nsPerStep,
        newDirect.nsPerStep,
        refDirect.nsPerStep / newDirect.nsPerStep
    );
}

void testBehindCameraAndVisualsConfig() {
    using namespace sr;
    Vec3d const eye{0, 64, 0};
    Vec3d const forward{0, 0, 1}; // looking toward +Z
    // Box in front: not behind
    CHECK(!isBoxBehindCamera(eye, forward, {{-1, 63, 2}, {1, 65, 4}}));
    // Box straddling camera plane: not behind
    CHECK(!isBoxBehindCamera(eye, forward, {{-1, 63, -2}, {1, 65, 0.2}}));
    // Box just behind within 0.5 margin: conservatively kept
    CHECK(!isBoxBehindCamera(eye, forward, {{-1, 63, -2}, {1, 65, -0.3}}));
    // Box fully behind beyond 0.5 margin: behind
    CHECK(isBoxBehindCamera(eye, forward, {{-1, 63, -4}, {1, 65, -0.6}}));
    // Diagonal forward vector (normalized)
    double const inv = 1.0 / std::sqrt(2.0);
    Vec3d const diag{inv, 0, inv};
    CHECK(isBoxBehindCamera(eye, diag, {{-5, 63, -5}, {-2, 65, -2}}));
    CHECK(!isBoxBehindCamera(eye, diag, {{2, 63, 2}, {5, 65, 5}}));
    // Invalid / non-unit forward vectors: conservatively false
    CHECK(!isBoxBehindCamera(eye, {0, 0, 0}, {{-4, 63, -4}, {-2, 65, -2}}));
    CHECK(!isBoxBehindCamera(eye, {0, 0, 2}, {{-4, 63, -4}, {-2, 65, -2}}));
    CHECK(!isBoxBehindCamera(eye, {std::numeric_limits<double>::quiet_NaN(), 0, 1}, {{-4, 63, -4}, {-2, 65, -2}}));

    // Old config loads cleanly with new defaults
    auto const oldCfg = parseConfig(R"({"version":1,"enabled":true})");
    CHECK(oldCfg.entityCulling.cullBehindCamera);
    CHECK(oldCfg.entityCulling.maxVisibleEntities == 0);
    CHECK(!oldCfg.particleCulling.disableAll);
    CHECK(!oldCfg.visuals.disableRainEffects);
    CHECK(!oldCfg.visuals.disableSky);
    CHECK(!oldCfg.visuals.disableNameTags);
    CHECK(!oldCfg.visuals.disableEntityEffects);
    CHECK(oldCfg.terrain.maxVerticalDelta == 0);
    CHECK(oldCfg.terrain.maxBelowDepth == 0);
    CHECK(oldCfg.terrain.maxDistance == 0);
    CHECK(oldCfg.terrain.foliageDistance == 0);
    CHECK(!oldCfg.entityCulling.animationThrottle);
    CHECK(oldCfg.entityCulling.animationThrottleDistance == 16);
    CHECK(!oldCfg.system.fastGpuSubAllocator);
    CHECK(!oldCfg.system.prefetchBacking && !oldCfg.terrain.prefetchChunk);
    CHECK(!oldCfg.visuals.batchHud && !oldCfg.visuals.batchNeat);
    auto opt = parseConfig(R"({"terrain":{"prefetchChunk":true},"system":{"prefetchBacking":true},"visuals":{"batchHud":true,"batchNeat":true}})");
    CHECK(opt.terrain.prefetchChunk && opt.system.prefetchBacking);
    CHECK(opt.visuals.batchHud && opt.visuals.batchNeat && !opt.visuals.batchInventoryHud);

    // Clamping for entity cap and terrain limits
    auto const clamped = parseConfig(
        R"({"version":1,"entityCulling":{"maxVisibleEntities":9999,"animationThrottleDistance":999},"terrain":{"maxVerticalDelta":10,"maxBelowDepth":4,"maxDistance":10,"foliageDistance":10}})"
    );
    CHECK(clamped.entityCulling.maxVisibleEntities == 512);
    CHECK(clamped.entityCulling.animationThrottleDistance == 128);
    CHECK(clamped.terrain.maxVerticalDelta == 32);
    CHECK(clamped.terrain.maxBelowDepth == 16);
    CHECK(clamped.terrain.maxDistance == 48);
    CHECK(clamped.terrain.foliageDistance == 32);

    // partitionClosestCap keeps the closest N candidates
    std::vector<DistanceCandidate> cands{{50.0, 0}, {10.0, 1}, {30.0, 2}, {20.0, 3}, {40.0, 4}};
    std::size_t const keep = partitionClosestCap(cands, 2);
    CHECK(keep == 2);
    double maxKept = 0.0, minDropped = 1e9;
    for (std::size_t i = 0; i < keep; ++i) maxKept = std::max(maxKept, cands[i].distSq);
    for (std::size_t i = keep; i < cands.size(); ++i) minDropped = std::min(minDropped, cands[i].distSq);
    CHECK(maxKept <= minDropped);
    CHECK(maxKept == 20.0);

    {
        TerrainConfig cfg{};
        CHECK(!TerrainLimits(cfg).enabled);
        cfg.prefetchChunk = true;
        CHECK(TerrainLimits(cfg).enabled);
        cfg.prefetchChunk = false;
        cfg.maxBelowDepth = 48;
        cfg.foliageDistance = 96;
        TerrainLimits limits(cfg);
        int eyes = 0, distances = 0;
        auto eye = [&] { ++eyes; return 80.0; };
        auto dist = [&] { ++distances; return 100.f; };
        CHECK(limits.decide([] { return 0; }, eye, dist) == TerrainCullReason::Keep);
        CHECK(eyes == 0 && distances == 0);
        CHECK(limits.decide([] { return -1; }, eye, dist) == TerrainCullReason::Vertical);
        CHECK(eyes == 1 && distances == 0);
        CHECK(limits.clampLod(20000.f) == 9216.f);
        CHECK(limits.clampLod(4096.f) == 4096.f);
        CHECK(std::isinf(limits.clampLod(std::numeric_limits<float>::infinity())));
        CHECK(std::isnan(limits.clampLod(std::numeric_limits<float>::quiet_NaN())));
        int mismatches = 0;
        for (int vertical : {0, 64}) for (int below : {0, 32, 48, 96}) for (int range : {0, 128}) {
            cfg.maxVerticalDelta = vertical;
            cfg.maxBelowDepth = below;
            cfg.maxDistance = range;
            TerrainLimits plan(cfg);
            for (int y = -128; y <= 320; ++y)
                for (double h : {-64., 0., 63.5, 64., 130., std::numeric_limits<double>::quiet_NaN()})
                    for (float d : {-1.f, 16384.f, 16385.f, std::numeric_limits<float>::infinity(),
                                    std::numeric_limits<float>::quiet_NaN()}) {
                        auto actual = plan.decide([&] { return y; }, [&] { return h; }, [&] { return d; });
                        if (actual != decideTerrainSubChunk(y, h, d, vertical, below, range)) ++mismatches;
                    }
        }
        CHECK(mismatches == 0);
    }

    // decideTerrainSubChunk: vertical, underground-only, & distance limits
    CHECK(decideTerrainSubChunk(64, 70.0, 100.0f, 0, 0, 0) == TerrainCullReason::Keep);
    CHECK(decideTerrainSubChunk(64, 70.0, 100.0f, 64, 0, 0) == TerrainCullReason::Keep);     // center 72, delta 2
    CHECK(decideTerrainSubChunk(-48, 70.0, 100.0f, 64, 0, 0) == TerrainCullReason::Vertical); // center -40, delta 110
    CHECK(decideTerrainSubChunk(64, 70.0, 200.0f * 200.0f, 64, 0, 128) == TerrainCullReason::Distance);
    CHECK(decideTerrainSubChunk(64, 70.0, 100.0f * 100.0f, 64, 0, 128) == TerrainCullReason::Keep);
    CHECK(decideTerrainSubChunk(-48, std::numeric_limits<double>::quiet_NaN(), -1.0f, 64, 32, 128) == TerrainCullReason::Keep);
    // maxBelowDepth: skips deep underground sub-chunks while keeping tall terrain & surface valleys
    CHECK(decideTerrainSubChunk(160, 70.0, 100.0f, 0, 32, 0) == TerrainCullReason::Keep);     // high mountain kept
    CHECK(decideTerrainSubChunk(48, 130.0, 100.0f, 0, 48, 0) == TerrainCullReason::Keep);     // valley from mountain top kept (refY=64)
    CHECK(decideTerrainSubChunk(16, 130.0, 100.0f, 0, 48, 0) == TerrainCullReason::Keep);     // top 32 >= 16 kept
    CHECK(decideTerrainSubChunk(-16, 130.0, 100.0f, 0, 48, 0) == TerrainCullReason::Vertical);// top 0 < 16 skipped
    CHECK(decideTerrainSubChunk(-48, 0.0, 100.0f, 0, 24, 0) == TerrainCullReason::Vertical);  // underground uses eyeY=0: top -32 < -24

    // shouldCullFoliageLayer: only foliage layers beyond distance
    CHECK(!shouldCullFoliageLayer(false, 200.0f * 200.0f, 64));
    CHECK(!shouldCullFoliageLayer(true, 60.0f * 60.0f, 64));
    CHECK(shouldCullFoliageLayer(true, 80.0f * 80.0f, 64));
    CHECK(!shouldCullFoliageLayer(true, 80.0f * 80.0f, 0));
    CHECK(!shouldCullFoliageLayer(true, std::numeric_limits<float>::quiet_NaN(), 64));

    // CameraFrustum: 5-plane culling (behind + left/right/top/bottom) with conservative margin
    auto const frustum = CameraFrustum::build({0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 70.0, 16.0 / 9.0);
    CHECK(frustum.planeCount == 5);
    CHECK(!isBoxOutsideFrustum(eye, frustum, {{-1, 63, 10}, {1, 65, 12}}));     // center front
    CHECK(isBoxOutsideFrustum(eye, frustum, {{-1, 63, -4}, {1, 65, -1}}));      // behind
    CHECK(isBoxOutsideFrustum(eye, frustum, {{40, 63, 10}, {42, 65, 12}}));     // far right off-screen
    CHECK(isBoxOutsideFrustum(eye, frustum, {{-42, 63, 10}, {-40, 65, 12}}));   // far left off-screen
    CHECK(isBoxOutsideFrustum(eye, frustum, {{-1, 90, 10}, {1, 92, 12}}));      // far above off-screen
    CHECK(isBoxOutsideFrustum(eye, frustum, {{-1, 35, 10}, {1, 37, 12}}));      // far below off-screen
    CHECK(!isBoxOutsideFrustum(eye, frustum, {{10, 63, 10}, {12, 65, 12}}));    // within horizontal FOV
    // Radians and degrees produce equivalent culling
    auto const frustumRad = CameraFrustum::build({0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 70.0 * 3.14159265358979323846 / 180.0, 16.0 / 9.0);
    CHECK(frustumRad.planeCount == 5);
    CHECK(isBoxOutsideFrustum(eye, frustumRad, {{40, 63, 10}, {42, 65, 12}}));
    CHECK(!isBoxOutsideFrustum(eye, frustumRad, {{10, 63, 10}, {12, 65, 12}}));
    // Flipped right/up sign still produces the same symmetric frustum
    auto const frustumFlip = CameraFrustum::build({0, 0, 1}, {-1, 0, 0}, {0, -1, 0}, 70.0, 16.0 / 9.0);
    CHECK(frustumFlip.planeCount == 5);
    CHECK(isBoxOutsideFrustum(eye, frustumFlip, {{40, 63, 10}, {42, 65, 12}}));
    CHECK(isBoxOutsideFrustum(eye, frustumFlip, {{-42, 63, 10}, {-40, 65, 12}}));
    // Non-orthogonal or extreme FOV falls back to behind-camera plane only
    auto const fallback = CameraFrustum::build({0, 0, 1}, {0, 0, 1}, {0, 1, 0}, 70.0, 16.0 / 9.0);
    CHECK(fallback.planeCount == 1);
    CHECK(!isBoxOutsideFrustum(eye, fallback, {{40, 63, 10}, {42, 65, 12}}));
    CHECK(isBoxOutsideFrustum(eye, fallback, {{-1, 63, -4}, {1, 65, -1}}));
    auto const wideFallback = CameraFrustum::build({0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 170.0, 16.0 / 9.0);
    CHECK(wideFallback.planeCount == 1);
    CHECK(wideFallback.failReason == 5);
    auto const tooWideFov = CameraFrustum::build({0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 155.0, 16.0 / 9.0);
    CHECK(tooWideFov.planeCount == 1);
    CHECK(tooWideFov.failReason == 6);
    // buildFromTan (projection matrix path): 1/tanH, 1/tanV for 70 deg 16:9
    double const tanV70 = std::tan(35.0 * 3.14159265358979323846 / 180.0);
    auto const projFrustum = CameraFrustum::buildFromTan({0, 0, 1}, {1, 0, 0}, {0, 1, 0}, tanV70 * (16.0 / 9.0), tanV70);
    CHECK(projFrustum.planeCount == 5);
    CHECK(projFrustum.failReason == 0);
    CHECK(isBoxOutsideFrustum(eye, projFrustum, {{40, 63, 10}, {42, 65, 12}}));
    CHECK(!isBoxOutsideFrustum(eye, projFrustum, {{10, 63, 10}, {12, 65, 12}}));

    // adaptiveBoxSpacing: full precision close up, fewer rays for distant hidden boxes
    CHECK(adaptiveBoxSpacing(10.0 * 10.0) == 0.9);
    CHECK(adaptiveBoxSpacing(30.0 * 30.0) == 1.4);
    CHECK(adaptiveBoxSpacing(60.0 * 60.0) == 2.2);
    CHECK(adaptiveBoxSpacing(std::numeric_limits<double>::quiet_NaN()) == 0.9);
    Box const farBox{{-1.3, 62.0, 60.0}, {1.3, 65.8, 62.6}};
    auto const wall = [](int, int, int z) { return z == 30; };
    int bFine = 100000, bCoarse = 100000;
    CHECK(testBox(eye, farBox, wall, bFine, 0.9) == Visibility::Hidden);
    CHECK(testBox(eye, farBox, wall, bCoarse, adaptiveBoxSpacing(60.0 * 60.0)) == Visibility::Hidden);
    int const usedFine = 100000 - bFine;
    int const usedCoarse = 100000 - bCoarse;
    CHECK(usedCoarse * 2 <= usedFine);

    // AnimThrottle: distance tiers, crowd tiers, NaN safety, and staggered phase distribution
    CHECK(animationUpdateInterval(5.0 * 5.0, 16, 10) == 1);
    CHECK(animationUpdateInterval(5.0 * 5.0, 16, 60) == 2);
    CHECK(animationUpdateInterval(5.0 * 5.0, 16, 150) == 3);
    CHECK(animationUpdateInterval(20.0 * 20.0, 16, 10) == 2);
    CHECK(animationUpdateInterval(36.0 * 36.0, 16, 10) == 3);
    CHECK(animationUpdateInterval(52.0 * 52.0, 16, 10) == 4);
    CHECK(animationUpdateInterval(5.0 * 5.0, 0, 10) == 2);
    CHECK(animationUpdateInterval(std::numeric_limits<double>::quiet_NaN(), 16, 150) == 1);
    int updatedFrames = 0;
    for (std::uint64_t f = 0; f < 12; ++f) {
        if (!shouldSkipAnimationUpdate(52.0 * 52.0, 16, 10, f, 0x12345678ULL)) ++updatedFrames;
    }
    CHECK(updatedFrames == 3); // 12 frames / interval 4 = exactly 3 updates
}

void testPoolLookup() {
    int pools[3]{1, 2, 3};
    std::mutex mutex;
    std::unordered_map<void*, int*> table;
    for (auto& p : pools) table.emplace(&p, &p);
    std::atomic<int> misses{0};
    auto resolve = [&](void* key) -> int& {
        std::lock_guard lock(mutex);
        ++misses;
        return *table.at(key);
    };
    auto worker = [&](int& result) {
        thread_local PoolLookup<int> cache;
        for (int i = 0; i < 10000; ++i) result += cache.get(&pools[i%2], resolve);
        result += cache.get(&pools[2], resolve);
        result += cache.get(&pools[0], resolve);
    };
    int a = 0, b = 0;
    std::thread first(worker, std::ref(a)), second(worker, std::ref(b));
    first.join();
    second.join();
    CHECK(a == 15004 && b == 15004);
    CHECK(misses == 8);

    PoolLookup<int> cache;
    auto benchmark = [&](bool cached) {
        auto start = std::chrono::steady_clock::now();
        int sum = 0;
        auto lookup = [&](void* key) -> int& {
            std::lock_guard lock(mutex);
            return *table.at(key);
        };
        for (int i = 0; i < 1000000; ++i) {
            auto* key = &pools[i%2];
            sum += cached ? cache.get(key, lookup) : lookup(key);
        }
        auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now()-start).count();
        CHECK(sum == 1500000);
        return ns / 1000000;
    };
    double baseline = benchmark(false);
    double cached = benchmark(true);
    std::printf("Pool lookup (alternating two pools): %.2f -> %.2f ns/lookup\n", baseline, cached);
}

void testSubAllocIndex() {
    {
        SubAllocIndex index;
        FreeBlockRaw chosen{};
        for (int round = 0; round < 4; ++round) {
            for (unsigned i = 256; i > 0; --i) index.insertAndCoalesce({i, 0, 64});
            bool ordered = true;
            for (unsigned i = 1; i <= 128; ++i) {
                ordered &= index.tryPopBestFit(64, chosen) && chosen.backing == i;
            }
            CHECK(ordered && index.size() == 128);
            index.clear();
            CHECK(!index.tryPopBestFit(1, chosen));
        }
    }
    for (std::size_t capacity : {1u, 2u}) {
        SubAllocIndex ranges;
        FreeBlockRaw left{7, 10, 20}, right{7, 30, 40}, adjacent{8, 40, 50};
        left.tail[0] = 42;
        ranges.insertAndCoalesce(left);
        ranges.insertAndCoalesce(right);
        ranges.insertAndCoalesce(adjacent);
        FreeBlockRaw staged[2]{}, popped{};
        std::size_t count = 0;
        CHECK(ranges.releaseOrStage({7,20,30}, 30, staged, count, capacity) == (capacity == 2));
        if (capacity == 2) {
            CHECK(count == 2 && staged[0].start == 10 && staged[1].start == 30);
            CHECK(!ranges.tryPopBestFit(30, popped));
        } else {
            CHECK(count == 0 && ranges.tryPopBestFit(30, popped));
            CHECK(popped.start == 10 && popped.end == 40 && popped.tail[0] == 42);
        }
        CHECK(ranges.tryPopBestFit(10, popped) && popped.backing == 8);
        CHECK(ranges.empty());
    }
    // Compare O(log M) SubAllocIndex against a vanilla O(M) sorted-vector reference over random
    // alloc / free / coalesce / full-reclaim sequences.
    constexpr std::uint64_t kPoolSize = 4ULL * 1024ULL * 1024ULL;
    std::vector<FreeBlockRaw> refVec;
    SubAllocIndex idx;

    auto refInsert = [&](FreeBlockRaw b) {
        auto it = std::lower_bound(refVec.begin(), refVec.end(), b, [](FreeBlockRaw const& a, FreeBlockRaw const& c) {
            if (a.backing != c.backing) return a.backing < c.backing;
            if (a.start != c.start) return a.start < c.start;
            return a.end < c.end;
        });
        it = refVec.insert(it, b);
        auto first = it;
        if (first != refVec.begin()) {
            auto prev = std::prev(first);
            if (prev->backing == first->backing && prev->end == first->start) first = prev;
        }
        auto last = it;
        auto next = std::next(last);
        if (next != refVec.end() && next->backing == last->backing && last->end == next->start) last = next;
        first->end = last->end;
        if (first != last) refVec.erase(std::next(first), std::next(last));
    };

    auto refPopBest = [&](std::uint64_t req, FreeBlockRaw& out) -> bool {
        std::uint64_t bestWaste = 0xffffffffULL;
        auto bestIt = refVec.end();
        for (auto it = refVec.begin(); it != refVec.end(); ++it) {
            std::uint64_t const sz = it->size();
            if (sz >= req && (sz - req) < bestWaste) {
                bestWaste = sz - req;
                bestIt = it;
            }
        }
        if (bestIt == refVec.end()) return false;
        out = *bestIt;
        refVec.erase(bestIt);
        return true;
    };

    struct LiveAlloc {
        std::uint64_t backing;
        std::uint64_t start;
        std::uint64_t end;
    };
    std::vector<LiveAlloc> live;
    std::mt19937_64 rng(0x5EED1234ULL);
    std::uint64_t nextBacking = 0x10000ULL;
    bool allMatched = true;
    int reclaimHits = 0;

    for (int step = 0; step < 3000; ++step) {
        bool const doAlloc = live.empty() || (rng() % 100 < 55);
        if (doAlloc) {
            std::uint64_t const req = ((rng() % 512) + 1) * 64ULL;
            FreeBlockRaw refOut{}, idxOut{};
            bool const rOk = refPopBest(req, refOut);
            bool const iOk = idx.tryPopBestFit(req, idxOut);
            if (rOk != iOk) { allMatched = false; break; }
            if (rOk) {
                if (refOut.backing != idxOut.backing || refOut.start != idxOut.start || refOut.end != idxOut.end) {
                    allMatched = false;
                    break;
                }
                live.push_back({refOut.backing, refOut.start, refOut.start + req});
                if (refOut.start + req < refOut.end) {
                    FreeBlockRaw rem = refOut;
                    rem.start += req;
                    refInsert(rem);
                    idx.insertAndCoalesce(rem);
                }
            } else {
                std::uint64_t const b = nextBacking;
                nextBacking += 0x1000ULL;
                live.push_back({b, 0, req});
                if (req < kPoolSize) {
                    FreeBlockRaw rem{};
                    rem.backing = b;
                    rem.start = req;
                    rem.end = kPoolSize;
                    refInsert(rem);
                    idx.insertAndCoalesce(rem);
                }
            }
        } else {
            std::size_t const pick = static_cast<std::size_t>(rng() % live.size());
            auto const a = live[pick];
            live[pick] = live.back();
            live.pop_back();
            FreeBlockRaw freed{};
            freed.backing = a.backing;
            freed.start = a.start;
            freed.end = a.end;

            FreeBlockRaw neighbors[2]{};
            std::size_t nCount = 0;
            bool const fullReclaim = idx.releaseOrStage(freed, kPoolSize, neighbors, nCount, 2);
            refInsert(freed);
            // Check if reference also merged to full pool size
            auto refIt = std::find_if(refVec.begin(), refVec.end(), [&](FreeBlockRaw const& x) {
                return x.backing == a.backing && x.size() == kPoolSize;
            });
            bool const refFull = (refIt != refVec.end());
            if (fullReclaim != refFull) { allMatched = false; break; }
            if (fullReclaim) {
                ++reclaimHits;
                refVec.erase(refIt);
            }
        }
        if (idx.size() != refVec.size()) { allMatched = false; break; }
    }
    CHECK(allMatched);
    CHECK(idx.size() == refVec.size());

    // Drain every remaining live allocation and verify full reclaim clears both structures to 0
    while (!live.empty()) {
        auto const a = live.back();
        live.pop_back();
        FreeBlockRaw freed{};
        freed.backing = a.backing;
        freed.start = a.start;
        freed.end = a.end;
        FreeBlockRaw neighbors[2]{};
        std::size_t nCount = 0;
        if (idx.releaseOrStage(freed, kPoolSize, neighbors, nCount, 2)) {
            ++reclaimHits;
        }
    }
    CHECK(idx.empty());
    CHECK(reclaimHits > 0);
}

void testAutoBench() {
    using namespace std::chrono_literals;
    sr::AutoBench request;
    auto now = sr::AutoBench::Clock::time_point{};
    CHECK(!request.ready(now, true));
    request.armed = true;
    CHECK(!request.ready(now, true));
    CHECK(!request.ready(now + 9999ms, true));
    CHECK(!request.ready(now + 10s, false));
    CHECK(!request.ready(now + 11s, true));
    CHECK(!request.ready(now + 20s, true));
    CHECK(request.ready(now + 21s, true));
    CHECK(!request.ready(now + 32s, true));
    sr::BenchFocus focus;
    for (bool active : {true, false, false, true, false}) focus.observe(active);
    CHECK(focus.frames == 5 && focus.foreground == 2 && focus.losses == 2);
}

void testStatsRequest() {
    using namespace std::chrono_literals;
    sr::StatsRequest request;
    sr::Counter calls;
    auto const now = sr::StatsRequest::Clock::time_point{} + 10s;
    CHECK(!sr::statsEnabled());
    calls.add();
    CHECK(calls.take() == 0);
    request.start(now, 3s);
    calls.add(5);
    CHECK(calls.take() == 5);
    CHECK(!request.finishIfReady(now + 2s, now + 1s));
    CHECK(!request.finishIfReady(now + 3s, now - 1s));
    CHECK(request.finishIfReady(now + 4s, now + 3s));
    CHECK(!sr::statsEnabled());
    request.start(now, 2s);
    request.start(now + 1s, 3s);
    CHECK(!request.finishIfReady(now + 2s, now + 1s));
    request.cancel();
    CHECK(!request.finishIfReady(now + 4s, now + 2s));
    CHECK(!sr::statsEnabled());
}

} // namespace

int main() {
    testAutoBench();
    testStatsRequest();
    testRays();
    testBoxes();
    testCellCache();
    testCache();
    testCategories();
    testConfig();
    testAdaptivePerformance();
    testCommands();
    testBench();
    testTickBench();
    testOcclusionEquivalence();
    runOcclusionBenchmark();
    testBehindCameraAndVisualsConfig();
    testPoolLookup();
    testSubAllocIndex();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
