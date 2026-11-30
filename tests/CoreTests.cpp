// Strontium core tests (no LeviLamina dependency).

#include "core/Bench.hpp"
#include "core/Commands.hpp"
#include "core/ConfigJson.hpp"
#include "core/Culling.hpp"
#include "core/Occlusion.hpp"

#include <cstdio>
#include <set>
#include <string>
#include <tuple>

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
    World wall;
    for (int y = -10; y <= 10; ++y)
        for (int z = -10; z <= 10; ++z) wall.solid.insert({5, y, z});
    Box const target{{8, 0, 0}, {9, 2, 1}};
    int budget = 10000;
    CHECK(testBox({0.5, 1.5, 0.5}, target, wall, budget) == Visibility::Hidden);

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

    CHECK(distanceSq({0, 0, 0}, Box{{3, 0, 0}, {4, 1, 1}}) == 9.0);
    CHECK(distanceSq({3.5, 0.5, 0.5}, Box{{3, 0, 0}, {4, 1, 1}}) == 0.0);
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
    CHECK(filled.find("particleCulling") != std::string::npos);
    CHECK(addMissingKeys(dumpConfig(ConfigData{})).empty());
    CHECK(parseConfig(dumpConfig(ConfigData{})).occlusion.blockLookupBudget == 30000);
}

void testCommands() {
    CHECK(parseCommand("hello").kind == CommandKind::NotOurs);
    CHECK(parseCommand("/dfps").kind == CommandKind::NotOurs);
    CHECK(parseCommand("/strontium").kind == CommandKind::Status);
    CHECK(parseCommand(".stro off").kind == CommandKind::Off);
    CHECK(parseCommand("/STRO Toggle").kind == CommandKind::Toggle);
    CHECK(parseCommand("/stro stats").kind == CommandKind::Stats);
    CHECK(parseCommand("/stro bench").kind == CommandKind::Bench);
    CHECK(parseCommand("/stro bench").seconds == 10);
    CHECK(parseCommand("/stro bench 20").seconds == 20);
    CHECK(parseCommand("/stro bench stop").kind == CommandKind::BenchStop);
    CHECK(parseCommand("/stro bench 2").kind == CommandKind::Invalid);
    CHECK(parseCommand("/stro bench 10x").kind == CommandKind::Invalid);
    CHECK(parseCommand("/stro nope").kind == CommandKind::Invalid);
    CHECK(parseCommand("/stro on now").kind == CommandKind::Invalid);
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

    auto summary = summarize({10, 10, 10, 10, 10, 10, 10, 10, 10, 100});
    CHECK(summary.frames == 10);
    CHECK(summary.onePercentLowFps == 10.0);
    CHECK(summarize({}).frames == 0);
}

} // namespace

int main() {
    testRays();
    testBoxes();
    testCache();
    testCategories();
    testConfig();
    testCommands();
    testBench();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
