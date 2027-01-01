#pragma once
#include "Decisions.hpp"
#include "core/AdaptivePerformance.hpp"
#include <string_view>
namespace mobile {
// Block palette entries are immutable. Keep only confirmed entries for this pass.
struct BlockKinds {
    std::array<uintptr_t, 8> confirmed{};
    template<class Check> bool known(uintptr_t block, Check check) {
        if (!block) return false;
        auto &slot = confirmed[(block >> 4) % confirmed.size()];
        if (slot == block) return true;
        if (!check()) return false;
        slot = block;
        return true;
    }
};
inline bool smallBlock(std::string_view name) {
    return name == "minecraft:chest" || name == "minecraft:trapped_chest" || name == "minecraft:ender_chest";
}
inline bool nativeBlockArgs(uintptr_t site, uintptr_t expected, uintptr_t renderPos, uintptr_t metadata,
                            uintptr_t context, uintptr_t verified, uintptr_t pos) {
    return expected && site == expected && renderPos > 65535 && metadata > renderPos &&
           metadata - renderPos == 16 && context && context == verified && pos > 65535 && !(pos & 3);
}
inline bool emptyMetadata(bool readable, unsigned char engaged) { return readable && engaged == 0; }
inline Decision blockPassDecision(bool separate, Decision decision) {
    return separate && decision != Decision::Hidden ? Decision::Draw : decision;
}
inline sr::Box blockBox(sr::Cell pos) {
    double x = pos.x, y = pos.y, z = pos.z;
    return {{x - 1.25, y - .75, z - 1.25}, {x + 2.25, y + 2.25, z + 2.25}};
}
template <class Test>
Decision blockDecision(sr::ConfigData const &c, Camera const &camera, sr::Cell pos, Test hidden) {
    auto &b = c.blockEntityCulling;
    auto box = blockBox(pos);
    if (!b.enabled || !sane(box) || !camera.valid())
        return Decision::Draw;
    double d = sr::distanceSq(camera.eye, box);
    if (b.distanceCulling && sr::beyond(d, b.maxDistance))
        return Decision::Distance;
    if (c.entityCulling.cullBehindCamera && camera.excludes(box))
        return Decision::Outside;
    if (b.occlusion && !sr::beyond(d, c.occlusion.maxDistance) && hidden(box, 0.9))
        return Decision::Hidden;
    return Decision::Draw;
}
inline bool distantParticle(sr::Vec3d eye, sr::Vec3d origin, sr::Box bounds, int distance) {
    if (!sane(eye) || !sane(origin) || !sane(bounds) || distance <= 0)
        return false;
    // A travelling plume can be separated from the emitter. Keep it in that case.
    return sr::distanceSq(origin, bounds) <= 0.25 && sr::beyond(sr::distanceSq(eye, bounds), distance) &&
           sr::beyond(sr::distanceSq(eye, origin), distance);
}
inline float capFar(float original, int limit) {
    if (limit <= 0 || !std::isfinite(original) || original <= 0)
        return original;
    return std::min(original, float(limit) * float(limit));
}
inline bool turnsFar(float distance2, float original, int limit) {
    return std::isfinite(original) && std::isfinite(distance2) && distance2 <= original &&
           distance2 > capFar(original, limit);
}
struct AutoDetail {
    sr::AdaptivePerformance controller;
    double cap = 0;
    int level() const { return controller.level(); }
    void window(sr::AdaptivePerformanceConfig c, double elapsed, double fps, double cpu, bool frozen) {
        if (frozen) {
            controller.pause();
            return;
        }
        if (!c.enabled || !c.maxLevel) {
            controller = {};
            cap = 0;
            return;
        }
        cap = 0;
        for (double hz : {20., 24., 25., 30., 36.,  40.,  45.,  48.,  50.,  60., 72.,
                          75., 80., 90., 96., 100., 120., 144., 165., 180., 240.})
            if (std::abs(fps - hz) <= hz * .025) {
                cap = hz;
                break;
            }
        // A low FPS plateau or a mostly idle update thread is not proof of overload.
        if (!std::isfinite(fps) || fps <= 0 || elapsed < .85 || elapsed > 1.5 ||
            (fps < c.targetFPS * .95 && (cap > 0 || !(cpu >= 85 && cpu <= 105)))) {
            controller.pause();
            return;
        }
        controller.update(c, elapsed, fps, cap);
    }
    sr::ConfigData apply(sr::ConfigData c) const {
        c.adaptivePerformance.adjustAnimations = false;
        c.adaptivePerformance.adjustTerrainDistance = false;
        if (!c.terrain.foliageDistance)
            c.adaptivePerformance.adjustFoliage = false;
        return sr::adaptiveSettings(c, level());
    }
};
} // namespace mobile
