#pragma once

#include "core/Config.hpp"

namespace sr {

ConfigData adaptiveSettings(ConfigData const& base, int level);

// Consumes consecutive, complete gameplay windows of roughly one second each.
class AdaptivePerformance {
public:
    int update(AdaptivePerformanceConfig const& config, double seconds, double fps, double cap);
    void pause();
    int level() const { return mLevel; }

private:
    int mLevel = 0;
    double mSlow = 0;
    double mFast = 0;
    double mCooldown = 0;
};

} // namespace sr
