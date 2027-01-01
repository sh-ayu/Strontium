#include "core/AdaptivePerformance.hpp"

#include <algorithm>
#include <cmath>

namespace sr {

namespace {
int limited(int current, int limit) {
    return current == 0 ? limit : std::min(current, limit);
}
} // namespace

ConfigData adaptiveSettings(ConfigData const& base, int level) {
    auto const& options = base.adaptivePerformance;
    auto out = base;
    level = std::clamp(level, 0, std::clamp(options.maxLevel, 0, 4));
    if (!options.enabled || level == 0) return out;

    int const detailDistance = 96 - 16 * level;
    if (options.adjustFoliage) {
        out.terrain.foliageDistance = limited(base.terrain.foliageDistance, detailDistance);
    }
    if (options.adjustParticles && out.particleCulling.enabled) {
        out.particleCulling.maxDistance = limited(base.particleCulling.maxDistance, detailDistance);
    }
    auto& entities = out.entityCulling;
    if (options.adjustAnimations && entities.enabled) {
        int const distance = 40 - 8 * level;
        // Zero here means throttle at every distance, unlike a zero draw limit.
        entities.animationThrottleDistance = entities.animationThrottle
            ? std::min(entities.animationThrottleDistance, distance) : distance;
        entities.animationThrottle = true;
    }
    if (options.adjustEntityDistance && entities.enabled && entities.distanceCulling) {
        entities.mobDistance = limited(entities.mobDistance, 128 - 16 * level);
        entities.itemDistance = limited(entities.itemDistance, 64 - 8 * level);
    }
    if (options.adjustTerrainDistance) {
        out.terrain.maxDistance = limited(base.terrain.maxDistance, 256 - 32 * level);
    }
    return out;
}

void AdaptivePerformance::pause() {
    mSlow = mFast = 0;
}

int AdaptivePerformance::update(AdaptivePerformanceConfig const& config, double seconds, double fps, double cap) {
    if (!config.enabled || config.maxLevel == 0) {
        *this = {};
        return 0;
    }
    // Long stalls consume wall-clock cooldown but cannot establish a sustained FPS drop.
    bool const elapsed = std::isfinite(seconds) && seconds > 0;
    if (mCooldown > 0 || !elapsed || seconds > 1.5 || !std::isfinite(fps) || fps <= 0) {
        if (elapsed) mCooldown = std::max(0.0, mCooldown - seconds);
        pause();
        return mLevel;
    }
    double target = config.targetFPS;
    double recovery = target * 1.10;
    if (std::isfinite(cap) && cap > 0) {
        target = std::min(target, cap);
        recovery = std::min(recovery, cap * 0.99);
    }
    mSlow = fps < target * 0.95 ? mSlow + seconds : 0;
    mFast = fps >= recovery ? mFast + seconds : 0;
    if (mSlow >= 2 && mLevel < config.maxLevel) {
        ++mLevel;
    } else if (mFast >= 5 && mLevel > 0) {
        --mLevel;
    } else {
        return mLevel;
    }
    pause();
    mCooldown = 3;
    return mLevel;
}

} // namespace sr
