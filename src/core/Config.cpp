#include "core/Config.hpp"

#include <algorithm>
#include <cmath>

namespace sr {
namespace {

void clampDistance(int& value) {
    // 0 means "no limit"; anything else is kept within the furthest Bedrock render distance.
    value = std::clamp(value, 0, 1024);
}

} // namespace

void sanitize(ConfigData& config) {
    config.version = 1;
    config.adaptivePerformance.targetFPS = std::clamp(config.adaptivePerformance.targetFPS, 15, 500);
    config.adaptivePerformance.maxLevel = std::clamp(config.adaptivePerformance.maxLevel, 0, 4);
    clampDistance(config.entityCulling.mobDistance);
    clampDistance(config.entityCulling.itemDistance);
    clampDistance(config.entityCulling.projectileDistance);
    clampDistance(config.entityCulling.playerDistance);
    config.entityCulling.maxVisibleEntities = std::clamp(config.entityCulling.maxVisibleEntities, 0, 512);
    config.entityCulling.animationThrottleDistance =
        std::clamp(config.entityCulling.animationThrottleDistance, 0, 128);
    config.blockEntityCulling.maxDistance = std::clamp(config.blockEntityCulling.maxDistance, 8, 1024);
    clampDistance(config.particleCulling.maxDistance);
    config.occlusion.maxDistance = std::clamp(config.occlusion.maxDistance, 8, 256);
    config.occlusion.visibleRecheckFrames = std::clamp(config.occlusion.visibleRecheckFrames, 1, 60);
    config.occlusion.blockLookupBudget = std::clamp(config.occlusion.blockLookupBudget, 1000, 500000);
    if (!std::isfinite(config.occlusion.actorMargin)) config.occlusion.actorMargin = 1.0;
    config.occlusion.actorMargin = std::clamp(config.occlusion.actorMargin, 0.0, 8.0);
    if (config.terrain.maxVerticalDelta != 0) {
        config.terrain.maxVerticalDelta = std::clamp(config.terrain.maxVerticalDelta, 32, 256);
    }
    if (config.terrain.maxBelowDepth != 0) {
        config.terrain.maxBelowDepth = std::clamp(config.terrain.maxBelowDepth, 16, 256);
    }
    if (config.terrain.maxDistance != 0) {
        config.terrain.maxDistance = std::clamp(config.terrain.maxDistance, 48, 512);
    }
    if (config.terrain.foliageDistance != 0) {
        config.terrain.foliageDistance = std::clamp(config.terrain.foliageDistance, 32, 256);
    }
}

} // namespace sr
