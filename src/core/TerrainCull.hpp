// Strontium - optional terrain sub-chunk culling (vertical & distance, no LeviLamina dependency).
//
// Both limits default to 0 (disabled). When enabled, LevelRendererCamera::queueChunk skips
// sub-chunks far above/below the camera (e.g. deep underground caves while on the surface) or
// beyond a configured distance, reducing both main-thread queueing and RenderDragon render-thread
// + GPU draw load.

#pragma once

#include "Config.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sr {

enum class TerrainCullReason : std::uint8_t {
    Keep,
    Vertical,
    Distance,
};

// `chunkPosY` is the sub-chunk's world-space min block Y (16 blocks tall -> center at +8.0, top at +16.0).
// Non-positive limits or non-finite inputs conservatively return Keep.
inline TerrainCullReason decideTerrainSubChunk(
    std::int32_t chunkPosY,
    double       eyeY,
    float        dist2,
    int          maxVerticalDelta,
    int          maxBelowDepth,
    int          maxDistance
) noexcept {
    if (std::isfinite(eyeY)) {
        if (maxVerticalDelta > 0) {
            double const centerY = static_cast<double>(chunkPosY) + 8.0;
            if (std::abs(centerY - eyeY) > static_cast<double>(maxVerticalDelta)) {
                return TerrainCullReason::Vertical;
            }
        }
        if (maxBelowDepth > 0) {
            // Clamp the reference height to sea level (Y=64) so looking down from mountains or
            // while flying never culls surface valleys, oceans (Y=62), or the End island.
            double const refY = std::min(eyeY, 64.0);
            double const topY = static_cast<double>(chunkPosY) + 16.0;
            if (topY < refY - static_cast<double>(maxBelowDepth)) {
                return TerrainCullReason::Vertical;
            }
        }
    }
    if (maxDistance > 0 && std::isfinite(dist2) && dist2 >= 0.0f) {
        float const limit = static_cast<float>(maxDistance);
        if (dist2 > limit * limit) {
            return TerrainCullReason::Distance;
        }
    }
    return TerrainCullReason::Keep;
}

struct TerrainLimits {
    int vertical, below, minAlwaysKeptY;
    float distance2, foliage2;
    bool prefetch, enabled;

    static float squared(int n) noexcept {
        float const d = static_cast<float>(std::max(n, 0));
        return d * d;
    }

    explicit TerrainLimits(TerrainConfig const& c = {}) noexcept
        : vertical(c.maxVerticalDelta), below(c.maxBelowDepth),
          minAlwaysKeptY(64 - 16 - std::max(0, below)),
          distance2(squared(c.maxDistance)), foliage2(squared(c.foliageDistance)),
          prefetch(c.prefetchChunk),
          enabled(prefetch || vertical > 0 || below > 0 || distance2 > 0 || foliage2 > 0) {}

    template<class ChunkY, class EyeY, class Distance>
    TerrainCullReason decide(ChunkY chunkY, EyeY eyeY, Distance distance) const {
        if (vertical > 0 || below > 0) {
            auto const y = chunkY();
            // The underground cutoff never rises above sea level minus below.
            if (vertical > 0 || y < minAlwaysKeptY) {
                auto reason = decideTerrainSubChunk(y, eyeY(), 0, vertical, below, 0);
                if (reason != TerrainCullReason::Keep) return reason;
            }
        }
        if (distance2 > 0) {
            float const d = distance();
            if (d > distance2 && std::isfinite(d)) return TerrainCullReason::Distance;
        }
        return TerrainCullReason::Keep;
    }

    float clampLod(float original) const noexcept {
        return foliage2 > 0 && foliage2 < original && std::isfinite(original) ? foliage2 : original;
    }
};

// Returns true when an alpha-tested foliage/decoration layer (grass, flowers, leaves) is farther
// than `foliageDistance` blocks from the camera. Opaque terrain and water layers are never culled.
inline bool shouldCullFoliageLayer(bool isFoliageLayer, float dist2, int foliageDistance) noexcept {
    if (!isFoliageLayer || foliageDistance <= 0 || !std::isfinite(dist2) || dist2 < 0.0f) return false;
    float const limit = static_cast<float>(foliageDistance);
    return dist2 > limit * limit;
}

} // namespace sr
