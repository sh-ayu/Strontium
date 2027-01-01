#include "MenuSchema.hpp"
#include "PresentStats.hpp"
#include "GpuSync.hpp"
#include "TerrainOrder.hpp"
#include "GuardWorker.hpp"
#include "VisibilityCache.hpp"
#include "Diagnostics.hpp"
#include "Decisions.hpp"
#include "Settings.hpp"
#include "Stats.hpp"
#include "Targets.hpp"
#include <cstdio>
using namespace mobile;
using namespace std::chrono_literals;
int checks = 0, failures = 0;
#define CHECK(expr)                                                                                                \
    do {                                                                                                           \
        ++checks;                                                                                                  \
        if (!(expr)) {                                                                                             \
            ++failures;                                                                                            \
            std::printf("FAIL %d: %s\n", __LINE__, #expr);                                                         \
        }                                                                                                          \
    } while (0)
#include "TileTests.hpp"
#include "HierarchyTests.hpp"
#include "ClipTests.hpp"
#include "GlStallTests.hpp"
#include "TimerExtraTests.hpp"
#include "ViewportTests.hpp"
#include "TerrainGateTests.hpp"
#include "RenderScaleTests.hpp"
#include "GroupTests.hpp"
#include "CullingTrialTests.hpp"
int main() {
    glStallTests();
    timerExtraTests();
    viewportTests();
    terrainGateTests();
    renderScaleTests();
    groupTests();
    cullingTrialTests();
    {
        using B = BatchTiming;
        CHECK(B::classify(false, 0, 0) == B::Unknown);
        CHECK(B::classify(true, 0, 0) == B::Empty);
        CHECK(B::classify(true, 65536, 65536) == B::Empty);
        CHECK(B::classify(true, 65536, 65544) == B::Nonempty);
        CHECK(B::classify(true, 65544, 65536) == B::Unknown);
        CHECK(B::classify(true, 0, 65536) == B::Unknown);
        Profile sum{}, window{};
        window.worldBatch.add(B::Nonempty, {1, 1000000, 2000000, 2000000});
        sum.add(window);
        sum.add(window);
        CHECK(sum.worldBatch.describe().find("nonempty=2/2.000/4.000/2.000") != std::string::npos);
        CHECK(sum.batches == 0 && sum.batchNs == 0);
    }
    // Only the two known questions, and only while a world frame renewed the lease.
    CHECK(avoidableSync(0x8fbb, 0x135f9938, 10, 50) && avoidableSync(0x8fbb, 0x135f9970, 49, 50));
    CHECK(!avoidableSync(0x8fbb, 0x135f9938, 50, 50) && !avoidableSync(0x8fbb, 0x135f9938, 10, 0));
    CHECK(!avoidableSync(0x8fbb, 0x135ec5d4, 10, 50) && !avoidableSync(0x8ca6, 0x135f9938, 10, 50));
    CHECK(shortResult("OFF 97.8 FPS (1% low 51.5, 10.23 ms) | ON 107.6 FPS (1% low 50.0, 9.30 ms) | +10.0%") ==
          "結果 / Result: 97.8 → 107.6 FPS (+10.0%), 1% low 51.5 → 50.0\n");
    CHECK(shortResult("").empty() && shortResult("OFF 0.0 FPS (1% low 0.0, 0.00 ms) | ON 1.0 FPS (1% low 1.0, 1 ms)").empty());
    CHECK(needsSourceProbe(true, true, false, false, false));
    CHECK(!needsSourceProbe(false, true, false, false, false));
    CHECK(!needsSourceProbe(true, false, false, true, true));
    CHECK(!needsSourceProbe(true, true, true, true, true));
    CHECK(needsSourceProbe(false, true, false, true, false));
    CHECK(std::string(occlusionStatus(false, false, false, false)) == "off");
    CHECK(std::string(occlusionStatus(false, true, false, false)) == "unverified");
    CHECK(std::string(occlusionStatus(true, false, false, true)) == "dry run");
    CHECK(std::string(occlusionStatus(false, false, true, true)) == "enabled");
    runTileTests();
    CHECK(mobile::hierarchyTests());
    CHECK(mobile::clipTests());
    Settings oldConfig;
    CHECK(oldConfig.parse(Json::object()) && !oldConfig.options.cursor && !oldConfig.options.clip &&
          !oldConfig.options.spreadVisible && !oldConfig.options.hierarchy && !oldConfig.options.misses);
    CHECK(edit(oldConfig,"spreadVisible","true"));
    CHECK(edit(oldConfig,"fastClip","true") && edit(oldConfig,"tileCursor","true"));
    CHECK(edit(oldConfig,"wallGroup","true") && edit(oldConfig,"missLimit","300"));
    CHECK(!edit(oldConfig,"missLimit","-1") && !edit(oldConfig,"missLimit","8193"));
    Settings reloaded;
    CHECK(reloaded.parse(oldConfig.encode()) && reloaded.options.clip && reloaded.options.cursor &&
          reloaded.options.spreadVisible && reloaded.options.hierarchy && reloaded.options.misses == 300);
    CHECK(!needLevelCpu(false, false));
    CHECK(needLevelCpu(true, false));
    CHECK(needLevelCpu(false, true));
    CHECK(needLevelCpu(true, true));
    CHECK(cpuSampleDue(true, 0ms));
    CHECK(!cpuSampleDue(false, 999ms));
    CHECK(cpuSampleDue(false, 1s));
    for (int n : {0,1,99,100,199,200,512,1001}) {
        std::vector<double> values;
        for (int i=0; i<n; ++i) values.push_back((i*37)%31 + .125);
        auto ref = sr::summarize(values);
        auto got = consumeWindow(values);
        CHECK(ref.averageFps == got.averageFps && ref.onePercentLowFps == got.onePercentLowFps);
    }
    WallCoverage history;
    history.remember({{2,4},0,2,0,2});
    history.remember({{2,4},4,6,0,2});
    CHECK(!history.contains({2,4},1,5,0,2));
    CHECK(history.contains({2,4},0,1,0,1));
    CHECK(!history.contains({1,4},0,1,0,1));
    CHECK(!history.contains({2,5},0,1,0,1));
    PresentStats timings{};
    CHECK(timings.percentile(99) == 0);
    for (unsigned i = 1; i <= 100; ++i) timings.add(i, i+1, 9);
    CHECK(timings.percentile(95) == 95 && timings.percentile(99) == 99 && timings.offCpu == 0);
    timings.add(1000, 50, 12);
    CHECK(timings.tid == -1 && timings.offCpu == 950);
    for (int i=0; i<512; ++i) timings.add(17, 10, 12);
    CHECK(timings.percentile(100) == 17);
    std::array<terrain_probe::Candidate,24> ordered{};
    for (size_t n=0;n<=24;++n)
        CHECK(terrain_probe::alreadyOrdered(ordered.data(),n) == (n==1 || n==2 || (n>=6 && n<=23)));
    ordered[5].priority = -1;
    CHECK(!terrain_probe::alreadyOrdered(ordered.data(),6));
    CHECK(!terrain_probe::alreadyOrdered(nullptr,1));
    Settings s;
    CHECK(!s.value.enabled && !s.value.entityCulling.occlusion);
    CHECK(s.value.occlusion.blockLookupBudget == 2000);
    CHECK(s.parse(Json::parse(
        R"({"enabled":true,"system":{"future":true},"entityCulling":{"mobDistance":70,"animationThrottle":true},"occlusion":{"maxDistance":24}})")));
    CHECK(!s.orderedTerrain);
    CHECK(!s.parse({{"terrain", {{"skipOrderedSort", 1}}}}));
    CHECK(s.value.entityCulling.mobDistance == 70);
    CHECK(s.value.occlusion.maxDistance == 24);
    CHECK(s.encode()["system"]["future"] == true);
    CHECK(s.encode()["entityCulling"]["animationThrottle"] == true);
    CHECK(!s.parse({{"enabled", 1}}));
    CHECK(!s.parse({{"entityCulling", nullptr}}));
    CHECK(!s.parse({{"entityCulling", {{"mobDistance", 3.5}}}}));
    CHECK(!s.parse({{"entityCulling", {{"mobDistance", 1ull << 40}}}}));
    CHECK(s.value.enabled && s.value.entityCulling.mobDistance == 70);
    auto dir = fs::temp_directory_path() / ("strontium-" + std::to_string(Clock::now().time_since_epoch().count()));
    fs::create_directory(dir);
    auto path = dir / "config.json";
    s.save(path);
    Settings other;
    CHECK(other.load(path) && other.encode() == s.encode());
    std::ofstream(path) << "{";
    CHECK(!other.load(path) && other.encode() == s.encode());
    fs::remove(path);
    auto now = Clock::now();
    Guard first, next;
    first.begin(dir / "guard");
    CHECK(!first.recovery && !fs::exists(first.marker));
    first.idle(now + 1h);
    CHECK(!fs::exists(first.marker));
    CHECK(first.skip(now + 1h) && fs::exists(first.marker));
    next.begin(first.marker);
    CHECK(next.recovery && !next.skip(now + 1h));
    CHECK(!fs::exists(first.marker));
    Guard clean;
    clean.begin(first.marker);
    CHECK(!clean.recovery);
    CHECK(clean.skip(now));
    clean.idle(now + 2s);
    CHECK(!fs::exists(first.marker) && !clean.passed);
    for (int i = 0; i <= 29; i++)
        CHECK(clean.skip(now + 3s + i * 1s));
    CHECK(fs::exists(first.marker) && !clean.passed);
    CHECK(clean.skip(now + 33s) && clean.passed && !fs::exists(first.marker));
    CHECK(clean.skip(now + 34s) && !fs::exists(first.marker));
    Guard stop;
    stop.begin(first.marker);
    CHECK(stop.skip(now));
    stop.finish();
    CHECK(!fs::exists(first.marker));
    PersistentMismatch mismatch;
    CHECK(!mismatch.observe(true, now));
    CHECK(!mismatch.observe(true, now + 1s));
    CHECK(!mismatch.observe(false, now + 2s));
    CHECK(!mismatch.observe(true, now + 3s));
    CHECK(!mismatch.observe(true, now + 6s));
    CHECK(!mismatch.observe(true, now + 7s));
    CHECK(!mismatch.observe(true, now + 8s));
    CHECK(mismatch.observe(true, now + 9s));
    unsigned depth = 0;
    try {
        ScopedValue scope(depth, 1u);
        CHECK(depth == 1);
        throw 42;
    } catch (int v) {
        CHECK(v == 42 && depth == 0);
    }
    auto cache = std::make_unique<VisibilityCache>();
    cache->begin(1, 2);
    auto &visibleBlocks = cache->visibleBlocks;
    visibleBlocks.slot(16,32) = {16,24,32,1};
    CHECK(visibleBlocks.draw(16,24,32,8,8));
    CHECK(!visibleBlocks.draw(16,24,32,9,8));
    CHECK(!visibleBlocks.draw(16,24,32,2,1));
    CHECK(!visibleBlocks.draw(16,25,32,2,8));
    CHECK(!visibleBlocks.draw(17,24,32,2,8));
    CHECK(!visibleBlocks.draw(16,24,33,2,8));
    cache->begin(2, 2);
    CHECK(!visibleBlocks.draw(16,24,32,2,8));
    cache->begin(1, 2);
    int lookups = 0;
    auto cell = [&](int, int, int) {
        ++lookups;
        return true;
    };
    CHECK(cache->cell(1, 2, 3, cell) && cache->cell(1, 2, 3, cell) && lookups == 1);
    auto loaded = [&](ChunkPos) {
        ++lookups;
        return false;
    };
    CHECK(!cache->loaded({-1, 2}, loaded) && !cache->loaded({-1, 2}, loaded) && lookups == 2);
    cache->begin(1, 2);
    CHECK(cache->cell(1, 2, 3, cell) && !cache->loaded({-1, 2}, loaded) && lookups == 4);
    CHECK(cache->loaded({63,2}, [](ChunkPos){ return true; }));
    CHECK(!cache->loaded({-1,2}, [](ChunkPos){ return false; }));
    cache->begin(1, 2);
    auto pattern = [](int x, int y, int z) { return ((x ^ y ^ z) & 1) != 0; };
    bool exact = true;
    for (int repeat = 0; repeat < 2; ++repeat)
        for (int x = -4; x < 0; ++x)
            for (int y = -4; y < 0; ++y)
                for (int z = -4; z < 0; ++z)
                    exact &= cache->cell(x,y,z,pattern) == pattern(x,y,z);
    CHECK(exact && cache->queries == 128 && cache->misses == 64);
    CHECK(!cache->cell(4095,-1,-1,[](int,int,int){return false;}));
    CHECK(cache->cell(-1,-1,-1,pattern) && cache->misses == 66);
    cache->stamp = UINT32_MAX;
    cache->begin(1, 2);
    CHECK(!cache->cell(-1,-1,-1,[](int,int,int){return false;}));
    int calls = 0;
    auto visible = [&](uint32_t token, bool hidden = false) {
        return cache->actors.visible({10, 11, token}, cache->frame, 3, [&] {
            ++calls;
            return hidden ? sr::Visibility::Hidden : sr::Visibility::Visible;
        });
    };
    CHECK(visible(1) && calls == 1);
    cache->begin(1, 2);
    CHECK(visible(1) && calls == 1);
    CHECK(!visible(1 + (1u << 18), true) && calls == 2);
    cache->begin(1, 2);
    CHECK(visible(1 + (1u << 18)) && calls == 3);
    cache->begin(1, 2);
    CHECK(visible(1) && calls == 4);
    cache->begin(3, 2);
    CHECK(visible(1) && calls == 5);
    auto &table = cache->actors;
    {
        std::array<int, 16> due{};
        for (uint32_t id = 1; id <= 256; ++id) {
            int n = ActorVisibility::intervalFor(id, 8, true);
            CHECK(n >= 8 && n <= 15);
            ++due.at(n);
        }
        CHECK(*std::max_element(due.begin(), due.end()) <= 40);
        CHECK(ActorVisibility::intervalFor(42, 8, false) == 8);
        CHECK(ActorVisibility::intervalFor(42, 1, true) == 1);
        CHECK(ActorVisibility::intervalFor(42, 59, true) <= 60);
    }
    {
        auto simulate = [&](int policy) {
            table.clear();
            int total = 0, peak = 0;
            for (uint64_t frame = 1; frame <= 6001; ++frame) {
                int tests = 0;
                for (uint32_t id = 1; id <= 256; ++id) {
                    ActorKey k{uintptr_t(id)*128, 11, id};
                    int interval = ActorVisibility::intervalFor(id, 8, policy == 1);
                    if (!table.recentlyVisible(k, frame, interval, policy == 2))
                        table.visible(k, frame, interval, [&] { ++tests; return sr::Visibility::Visible; }, policy == 2);
                }
                if (frame > 1) { total += tests; peak = std::max(peak, tests); }
            }
            std::printf("visible policy=%d total=%d peak=%d\n", policy, total, peak);
            return std::pair{total, peak};
        };
        auto fixed = simulate(0), byId = simulate(1), mixed = simulate(2);
        CHECK(mixed.second < byId.second && mixed.first < fixed.first);
        table.clear();
        ActorKey k{1,2,3};
        table.visible(k, 10, 8, [] { return sr::Visibility::Visible; }, true);
        auto expiry = ActorVisibility::intervalFor(3, 8, true, 10);
        CHECK(table.recentlyVisible(k, 9 + expiry, 8, true));
        CHECK(!table.recentlyVisible(k, 10 + expiry, 8, true));
        CHECK(!table.recentlyVisible(k, 18, 8, false));
        CHECK(!table.visible(k, 30, 8, [] { return sr::Visibility::Hidden; }, true));
        CHECK(table.visible(k, 31, 8, [] { return sr::Visibility::Visible; }, true));
        table.clear();
    }
    ActorKey token{120, 160, 5};
    table.visible(token, 50, 4, [] { return sr::Visibility::Visible; });
    CHECK(table.recentlyVisible(token, 53, 4));
    CHECK(!table.recentlyVisible(token, 54, 4));
    CHECK(!table.recentlyVisible({120,160,6}, 53, 4));
    table.visible(token, 54, 4, [] { return sr::Visibility::Hidden; });
    CHECK(!table.recentlyVisible(token, 54, 4));
    ActorKey aKey{0x4000, 11, 1}, collision{0x14000, 11, 1};
    CHECK(!table.visible(aKey, 100, 8, [] { return sr::Visibility::Hidden; }));
    CHECK(table.visible(collision, 100, 8, [] { return sr::Visibility::Visible; }));
    CHECK(table.recentlyVisible(collision, 101, 8));
    CHECK(!table.visible(aKey, 100, 8, [] { return sr::Visibility::Visible; }));
    CHECK(table.visible(aKey, 101, 8, [] { return sr::Visibility::Unknown; }));
    CHECK(!table.visible(aKey, 102, 8, [] { return sr::Visibility::Hidden; }));
    CHECK(table.visible(aKey, 103, 8, [] { return sr::Visibility::Visible; }));
    {
        GuardWorker worker;
        worker.begin(first.marker);
        CHECK(!worker.skip()); // no heartbeat while on the title screen
        worker.heartbeat();
        bool permitted = false;
        for (int i = 0; i < 100 && !permitted; ++i) {
            permitted = worker.skip();
            std::this_thread::sleep_for(5ms);
        }
        CHECK(permitted && fs::exists(first.marker));
        worker.pause();
        worker.finish();
        CHECK(!fs::exists(first.marker));
    }
    fs::remove(dir);
    Camera camera{
        {0, 0, 0},
        {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, -1, 0, 0, -0.1f, 0}}};
    sr::Box front{{-1, -1, -11}, {1, 1, -10}}, back{{-1, -1, 10}, {1, 1, 11}}, side{{14, -1, -11}, {15, 1, -10}},
        edge{{9, -1, -11}, {15, 1, -10}};
    CHECK(camera.matrices.valid());
    auto inverse = camera;
    inverse.inverseOnly = true;
    inverse.matrices.projection = {};
    CHECK(inverse.valid());
    CHECK(inverse.excludes(back));
    CHECK(!inverse.excludes(front));
    CHECK(!inverse.excludes(side));
    inverse.matrices.view[0] = -1;
    CHECK(!inverse.valid());
    CHECK(!inverse.excludes(back));
    auto quick = defaults();
    quick.entityCulling.distanceCulling = false;
    CHECK(drawWithoutType(quick,camera,front,10));
    CHECK(!drawWithoutType(quick,camera,back,10));
    quick.entityCulling.distanceCulling = true;
    CHECK(!drawWithoutType(quick,camera,front,10));
    CHECK(!outside(camera.matrices, camera.eye, front));
    CHECK(outside(camera.matrices, camera.eye, side));
    CHECK(outside(camera.matrices, camera.eye, back));
    CHECK(!outside(camera.matrices, camera.eye, edge));
    sr::Vec3d eye{0.5, 66.5, 0.5};
    sr::Box windowTarget{{-.8, 64.6, 30.45}, {1.8, 68.4, 33.05}};
    auto window = [](int, int y, int z) { return z == 27 && y != 66; };
    int rays = 10000;
    CHECK(sr::testBox(eye, windowTarget, window, rays, 1.4) == sr::Visibility::Hidden);
    rays = 10000;
    CHECK(checkBox(eye, windowTarget, window, rays) == sr::Visibility::Visible);
    rays = 3;
    CHECK(checkBox(eye, windowTarget, window, rays) == sr::Visibility::Unknown);
    rays = 10000;
    CHECK(checkBox(eye, windowTarget, [](int, int, int z) { return z == 27; }, rays) == sr::Visibility::Hidden);
    CHECK(rays > 9900);
    auto slab = [](int x, int, int) { return x == -5; };
    int cells = 32;
    CHECK(coveredPlane({0,0,0}, {{-12,-1,-1},{-9,1,1}}, {0,-5}, slab, cells));
    CHECK(cells == 28);
    CHECK(!coveredPlane(eye, windowTarget, {2,27}, window, cells));
    CHECK(!coveredPlane(eye, windowTarget, {2,33}, window, cells));
    cells = 1;
    CHECK(!coveredPlane({0,0,0}, {{-12,-1,-1},{-9,1,1}}, {0,-5}, slab, cells));
    CHECK(cells == 1);
    CHECK(entryPlane({.5,65.62,.5}, {-14,65,11}, {-8,65,6}).axis == 2);
    for (int sign : {-1,1}) {
        WallPlane hint;
        int remaining = 2000, hidden = 0, wrong = 0;
        for (int z = 11; z <= 26; ++z) {
            for (int x = -14; x <= 14; x += 2) {
                if (!x) continue;
                int a = sign*x;
                int before = remaining;
                auto result = checkActorBox({.5,65.62,.5},
                    {{a-.95,63,z-.95},{a+1.95,66.4,z+1.95}},
                    [](int i,int j,int k){return k==6 && i>=-12 && i<0 && j>=64 && j<70;},
                    remaining,.9,hint);
                if (before-remaining > 48 || remaining < 0) ++wrong;
                if (result == sr::Visibility::Hidden) {
                    ++hidden;
                    if (a > 0) ++wrong;
                }
            }
        }
        CHECK(hidden >= 32 && wrong == 0);
    }
    WallPlane priorWall{2,27};
    rays = 2000;
    CHECK(checkActorBox(eye,windowTarget,window,rays,.9,priorWall) != sr::Visibility::Hidden);
    CHECK(checkActorBox(eye,windowTarget,[](int,int,int){return false;},rays,.9,priorWall) == sr::Visibility::Visible);
    CHECK(smallBlock("minecraft:chest") && smallBlock("minecraft:ender_chest"));
    CHECK(!smallBlock("minecraft:beacon") && !smallBlock("minecraft:moving_block") && !smallBlock("custom:chest"));
    CHECK(!emptyMetadata(false, 0) && !emptyMetadata(true, 1) && emptyMetadata(true, 0));
    auto base = defaults();
    CHECK(!base.blockEntityCulling.enabled && !base.particleCulling.enabled && !base.terrain.foliageDistance);
    CHECK(!base.adaptivePerformance.enabled && base.adaptivePerformance.targetFPS == 60 &&
          base.adaptivePerformance.maxLevel == 3);
    auto blocked = [](sr::Box, double) { return true; };
    CHECK(blockDecision(base, camera, {0, 0, 10}, blocked) == Decision::Draw);
    base.blockEntityCulling.enabled = true;
    CHECK(blockDecision(base, camera, {0, 0, 10}, blocked) == Decision::Outside);
    base.blockEntityCulling.distanceCulling = true;
    CHECK(blockDecision(base, camera, {0, 0, -100}, blocked) == Decision::Distance);
    base.blockEntityCulling.occlusion = true;
    CHECK(blockDecision(base, camera, {0, 0, -10}, blocked) == Decision::Hidden);
    CHECK(distantParticle(camera.eye, {0, 0, -10}, front, 8));
    CHECK(!distantParticle(camera.eye, {0, 0, -20}, front, 8));
    CHECK(!distantParticle(camera.eye, {0, 0, -10}, front, 10));
    CHECK(!distantParticle(camera.eye, {0, 0, -10}, {}, 8));
    CHECK(!distantParticle(camera.eye, {NAN, 0, -10}, front, 8));
    CHECK(capFar(40000, 64) == 4096 && capFar(2000, 64) == 2000 && capFar(40000, 0) == 40000);
    CHECK(std::isnan(capFar(NAN, 64)) && std::isinf(capFar(INFINITY, 64)) && capFar(-1, 64) == -1);
    CHECK(!turnsFar(4096, 40000, 64) && turnsFar(4097, 40000, 64) && !turnsFar(40001, 40000, 64));
    CHECK(blockPassDecision(true, Decision::Distance) == Decision::Draw);
    CHECK(blockPassDecision(true, Decision::Outside) == Decision::Draw);
    CHECK(blockPassDecision(true, Decision::Hidden) == Decision::Hidden);
    CHECK(blockPassDecision(false, Decision::Distance) == Decision::Distance);
    int rideChecks = 0;
    auto riding = [&] { ++rideChecks; return true; };
    CHECK(protectRider(Decision::Draw, riding) == Decision::Draw && rideChecks == 0);
    for (auto d : {Decision::Hidden, Decision::Outside, Decision::Distance}) {
        CHECK(protectRider(d, riding) == Decision::Protected);
        CHECK(protectRider(d, [] { return false; }) == d);
    }
    CHECK(rideChecks == 3);
    CHECK(nativeBlockArgs(8,8,70000,70016,777,777,80000));
    CHECK(!nativeBlockArgs(8,9,70000,70016,777,777,80000));
    CHECK(!nativeBlockArgs(8,8,70000,70016,778,777,80000));
    CHECK(!nativeBlockArgs(8,8,70000,70024,777,777,80000));
    CHECK(!nativeBlockArgs(8,8,70000,70016,777,777,1));
    WallCoverage proof;
    int proofBudget = 32;
    int visits = 0;
    auto stone = [&](int, int, int){ ++visits; return true; };
    sr::Box big{{-2,-2,9},{2,2,12}}, small{{-1,-1,9},{1,1,12}};
    CHECK(coveredPlane({0,0,0}, big, {2,4}, stone, proofBudget, &proof));
    int work = visits;
    CHECK(coveredPlane({0,0,0}, small, {2,4}, stone, proofBudget, &proof) && visits == work && proof.hits == 1);
    auto opening = [](int,int,int){return false;};
    CHECK(!coveredPlane({0,0,0}, small, {2,5}, opening, proofBudget, &proof));
    CHECK(!coveredPlane({0,0,0}, {{8,0,9},{10,1,12}}, {2,4}, opening, proofBudget, &proof));
    WallCoverage nextPass;
    CHECK(!coveredPlane({0,0,0}, small, {2,4}, opening, proofBudget, &nextPass));
    BlockKinds kinds;
    int checkedKinds = 0;
    auto yes = [&] { ++checkedKinds; return true; };
    CHECK(!kinds.known(0, yes));
    CHECK(kinds.known(16, yes) && kinds.known(16, yes) && checkedKinds == 1);
    CHECK(!kinds.known(144, [] { return false; }));
    CHECK(kinds.known(144, yes) && kinds.known(16, yes) && checkedKinds == 3);
    CHECK(BlockKinds{}.known(16, yes) && checkedKinds == 4);
    ExtraStats stats;
    // The hook adds these up across threads and passes them on through ExtraStats.
    stats.at64 = turnsFar(10000, 40000, 64);
    stats.at96 = turnsFar(10000, 40000, 96);
    stats.at128 = turnsFar(10000, 40000, 128);
    stats.changed = turnsFar(10000, 40000, 0);
    CHECK(stats.at64 == 1 && stats.at96 == 1 && stats.at128 == 0 && !stats.changed);
    Counts local, combined;
    local.groupChecks = 5;
    local.groupHits = 2;
    local.queue(3, true, false, 99);
    stats.blockStages = {112,112,112,100,90,80,70,60,50};
    local.extra = stats;
    combined.merge(local);
    CHECK(combined.groupChecks == 5 && combined.groupHits == 2);
    CHECK(combined.extra.describe().find("blockStages/112/112/112/100/90/80/70/60/50") != std::string::npos);
    CHECK(combined.queued == 1 && combined.queueActors.count(99) == 1 && combined.extra.at96 == 1);
    AutoDetail autoLevel;
    auto &options = base.adaptivePerformance;
    options.enabled = true;
    options.adjustEntityDistance = true;
    base.particleCulling.enabled = true;
    base.terrain.foliageDistance = 128;
    base.entityCulling.mobDistance = 160;
    for (int i = 0; i < 10; i++)
        autoLevel.window(options, 1, 30, 99, false);
    CHECK(!autoLevel.level());
    for (int i = 0; i < 10; i++)
        autoLevel.window(options, 1, 53, 40, false);
    CHECK(!autoLevel.level());
    for (int i = 0; i < 2; i++)
        autoLevel.window(options, 1, 53, 96, false);
    CHECK(autoLevel.level() == 1);
    auto scaled = autoLevel.apply(base);
    CHECK(scaled.terrain.foliageDistance == 80 && scaled.particleCulling.maxDistance == 80 &&
          scaled.entityCulling.mobDistance == 112);
    CHECK(base.terrain.foliageDistance == 128 && !scaled.entityCulling.animationThrottle);
    for (int i = 0; i < 10; i++)
        autoLevel.window(options, 1, 53, 97, true);
    CHECK(autoLevel.level() == 1);
    base.terrain.foliageDistance = 0;
    CHECK(autoLevel.apply(base).terrain.foliageDistance == 0);
    struct State {
        Settings settings;
        Guard guard, scaleGuard;
        bool scaleReady = true, syncReady = true;
        std::string stats, benchmark;
        bool shadowReady = true, cameraReady = true, queueReady = true, blocked = false, opaqueReady = true,
             blockReady = true, particleReady = true, terrainReady = true, sortReady = true, timerReady = true, sampleReady = true;
        std::string reason;
        bool busy() const { return true; }
    } state;
    auto page = schema(state);
    CHECK(page["categories"].size() == 6);
    bool busy = false;
    for (auto &n : page["nodes"]) {
        if (n["key"] == "busy")
            busy = true;
        if (n.contains("current_value"))
            CHECK(edit(state.settings, n.at("key").get<std::string>(), n.at("current_value").get<std::string>()));
    }
    CHECK(busy);
    {
        std::vector<std::string> keys;
        size_t basic = 0;
        for (auto &n : page["nodes"]) {
            keys.push_back(n["key"]);
            basic += n["category"] == "main";
        }
        auto sorted = keys;
        std::sort(sorted.begin(), sorted.end());
        CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end());
        CHECK(basic <= 10);
        for (const char *key : {"recommended", "enabled", "bench", "renderScale", "defaults", "diagnose", "sampleTimer",
                                "orderedTerrain", "foliageDistance", "reload"})
            CHECK(std::binary_search(sorted.begin(), sorted.end(), key));
        Settings s;
        CHECK(s.parse(Json::parse(R"({"futureKey":1,"androidRender":{"renderScale":60,"sampleTimer":true}})")));
        CHECK(edit(s, "recommended", "") && s.value.enabled && s.value.entityCulling.cullBehindCamera &&
              s.options.skipSync && !s.options.deferTimer && !s.options.sampleTimer && s.options.renderScale == 100 &&
              !s.value.entityCulling.occlusion);
        Settings again;
        CHECK(again.parse(s.encode()) && again.value.enabled && again.options.skipSync && s.encode()["futureKey"] == 1);
        CHECK(edit(s, "defaults", "") && !s.value.enabled && !s.options.skipSync && s.encode()["futureKey"] == 1);
    }
    CHECK(edit(state.settings, "orderedTerrain", "true") && state.settings.orderedTerrain);
    Settings restored;
    CHECK(restored.parse(state.settings.encode()) && restored.orderedTerrain);
    CHECK(edit(state.settings, "orderedTerrain", "false") && !state.settings.orderedTerrain);
    CHECK(edit(state.settings, "blockEnabled", "true") && state.settings.value.blockEntityCulling.enabled);
    CHECK(edit(state.settings, "foliageDistance", "64") && state.settings.value.terrain.foliageDistance == 64);
    CHECK(!edit(state.settings, "targetFPS", "bad") && state.settings.value.adaptivePerformance.targetFPS == 60);
    auto c = defaults();
    int budget = 2000;
    using Cat = sr::ActorCategory;
    auto test = [&](sr::Box b, Cat type = Cat::Mob, bool protect = false, unsigned pass = 3, bool wall = false) {
        return candidate(decide(c, camera, b, type, protect, pass, budget, [&](sr::Box expanded, double spacing) {
            return sr::testBox(
                       camera.eye, expanded, [&](int, int, int z) { return wall && z == -5; }, budget, spacing) ==
                   sr::Visibility::Hidden;
        }));
    };
    CHECK(!test(back));
    c.enabled = true;
    CHECK(test(back));
    CHECK(!test(front));
    CHECK(!test(back, Cat::Player));
    CHECK(!test(back, Cat::Never));
    CHECK(!test(back, Cat::Mob, true));
    for (unsigned i : {0u, 1u, 2u, 4u})
        CHECK(!test(back, Cat::Mob, false, i));
    c.entityCulling.mobDistance = 8;
    CHECK(test(front));
    camera.matrices.view[0] = -1;
    CHECK(!test(front));
    camera.matrices.view[0] = 1;
    c.entityCulling.distanceCulling = false;
    c.entityCulling.occlusion = true;
    CHECK(test(front, Cat::Mob, false, 3, true));
    CHECK(!test(front));
    budget = 0;
    CHECK(!test(front, Cat::Mob, false, 3, true));
    auto scannerStorage = std::make_unique<Scanner>();
    auto &scanner = *scannerStorage;
    auto data = targets[Level].bytes;
    scanner.scan(data.data(), data.size(), targets[Level].rva);
    CHECK(scanner.valid(Level));
    scanner.scan(data.data(), data.size(), targets[Level].rva);
    CHECK(!scanner.valid(Level));
    data[1] ^= 1;
    scanner.scan(data.data(), data.size(), targets[Level].rva);
    CHECK(scanner.hits[Level] == 2);
    std::array<unsigned char, 208> split{};
    auto &type = targets[Type];
    std::copy_n(type.bytes.begin(), 48, split.begin());
    scanner.scan(split.data(), split.size(), type.rva);
    CHECK(!scanner.valid(Type));
    std::copy_n(type.bytes.begin() + 48, 16, split.begin() + type.tail);
    scanner.scan(split.data(), split.size(), type.rva);
    CHECK(scanner.valid(Type));
    scanner.scan(targets[Queue].bytes.data(), 64, targets[Queue].rva + 4);
    CHECK(!scanner.valid(Queue));
    CHECK(targets[Queue].kind == Optional && targets[Level].kind == Required);
    {
        // A detour written by another mod replaces up to 20 bytes; anything past that must still match.
        auto &level = targets[Level];
        auto hooked = level.bytes;
        std::fill_n(hooked.begin(), Scanner::DetourBytes, static_cast<unsigned char>(0xAA));
        auto chainedStorage = std::make_unique<Scanner>();
        auto &chained = *chainedStorage;
        chained.scan(hooked.data(), hooked.size(), level.rva);
        CHECK(!chained.valid(Level));
        chained.acceptDetoured(hooked.data(), hooked.size(), level.rva);
        CHECK(chained.valid(Level) && chained.detoured == 1u << Level);
        auto movedStorage = std::make_unique<Scanner>();
        auto &moved = *movedStorage;
        moved.acceptDetoured(hooked.data(), hooked.size(), level.rva + 4);
        moved.acceptDetoured(hooked.data(), hooked.size() - 4, level.rva);
        CHECK(!moved.valid(Level));
        auto elsewhereStorage = std::make_unique<Scanner>();
        auto &elsewhere = *elsewhereStorage;
        elsewhere.scan(level.bytes.data(), level.bytes.size(), level.rva + 64);
        elsewhere.acceptDetoured(hooked.data(), hooked.size(), level.rva);
        CHECK(!elsewhere.valid(Level));
        for (size_t at : {Scanner::DetourBytes, size_t(47), size_t(48), size_t(63)}) {
            auto broken = hooked;
            broken[at] ^= 1;
            auto changedStorage = std::make_unique<Scanner>();
            auto &changed = *changedStorage;
            changed.acceptDetoured(broken.data(), broken.size(), level.rva);
            CHECK(!changed.valid(Level));
        }
    }
    ThreadCheck tids;
    CHECK(!tids.verified() && !tids.mismatch());
    tids = {7, 7, 7, 7};
    CHECK(tids.verified());
    tids.tick = 9;
    CHECK(tids.mismatch() && !tids.verified());
    tids = {9, 7, 7, 7};
    CHECK(tids.mismatch());
    tids = {7, 7, 7, 9};
    CHECK(tids.mismatch());
    Bounds bounds{320, -64};
    CHECK(bounds.contains(-64) && bounds.contains(319) && !bounds.contains(-65) && !bounds.contains(320));
    CHECK(chunkAt(-1, -17).x == -1 && chunkAt(-1, -17).z == -2 && chunkAt(16, 31).x == 1);
    CpuComparison cpu;
    using Phase = sr::Bench::Phase;
    cpu.add(Phase::WarmOff, 9000000);
    cpu.add(Phase::WarmOn, 9000000);
    CHECK(cpu.off.frames == 0 && cpu.on.frames == 0);
    CHECK(cpu.result().find("n/a") != std::string::npos);
    cpu.add(Phase::MeasureOff, 2000000);
    cpu.add(Phase::MeasureOff, 4000000);
    cpu.add(Phase::MeasureOn, 1500000);
    cpu.interval(Phase::WarmOff, 30, 1000000);
    cpu.interval(Phase::MeasureOn, 10, 1000000);
    cpu.interval(Phase::MeasureOn, 22, 1500000);
    CHECK(!cpu.off.slow && cpu.on.slow == 1 && cpu.on.slowCpuMs == 1.5);
    cpu.interval(Phase::MeasureOff, 23, 3000000, 8000000);
    cpu.interval(Phase::MeasureOff, 25, 3000000, 26000000);
    CHECK(cpu.off.samples == 1 && cpu.off.threadMs == 8 && cpu.off.offCpuMs == 15 && cpu.off.worstMs == 25);
    CHECK(cpu.result().find("1/8.00/15.00/25.00") != std::string::npos);
    CHECK(cpu.off.average() == 3 && cpu.on.average() == 1.5);
    CHECK(cpu.result().find("-50.0%") != std::string::npos);
    CHECK(cpu.result().find("GPU time unavailable") != std::string::npos);
    for (auto d : {Decision::Distance, Decision::Outside, Decision::Hidden}) {
        CHECK(!maySuppress(false, d));
        CHECK(maySuppress(true, d));
    }
    CHECK(!maySuppress(true, Decision::Protected));
    CHECK(!maySuppress(true, Decision::NoWorld));
    Profile profile;
    profile.reasons[size_t(Decision::Distance)] = 3;
    profile.reasons[size_t(Decision::Outside)] = 2;
    profile.reasons[size_t(Decision::Hidden)] = 1;
    profile.reasons[size_t(Decision::NoWorld)] = 9;
    profile.updateNs = 8000000;
    profile.tickNs = 2000000;
    profile.nestedNs = 2000000;
    CHECK(profile.accounted(4000000) == 12);
    CHECK(profile.potential() == 6);
    auto report = profile.describe(2, 4000000, 0, 20);
    CHECK(report.find("noWorld=9") != std::string::npos);
    CHECK(report.find("residual=4.000 (40.0%)") != std::string::npos);
    Profile total;
    total.add(profile);
    total.add(profile);
    CHECK(total.potential() == 12 && total.updateNs == 16000000);
    CHECK(s.encode()["occlusion"]["visibleRecheckFrames"] == 8);
    Counts counts;
    counts.queue(3, true, false, 1);
    counts.queue(1, false, false, 1);
    counts.queue(3, true, true, 2);
    CHECK(counts.queued == 3 && counts.queueActors.size() == 2 && counts.accepted == 1 && counts.individual == 1 &&
          counts.skipped == 1);
    CHECK(counts.passes[1] == 1 && counts.passes[3] == 2);
    counts.actors.insert(1);
    counts.actors.insert(1);
    auto summary = counts.format({10, 10, 40}, 75, 8);
    CHECK(summary.find("gap=") == std::string::npos);
    CHECK(summary.find("unique=1 nearbyMob128=8") != std::string::npos);
    CHECK(summary.find("50.0 FPS") != std::string::npos);
    CHECK(summary.find("1% low 25.0") != std::string::npos);
    CHECK(summary.find("accepted=1 (50.0%)") != std::string::npos);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
