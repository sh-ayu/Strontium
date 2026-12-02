// Strontium - optional terrain sub-chunk culling (vertical & distance, no LeviLamina dependency).
//
// Both limits default to 0 (disabled). When enabled, LevelRendererCamera::queueChunk skips
// sub-chunks far above/below the camera (e.g. deep underground caves while on the surface) or
// beyond a configured distance, reducing both main-thread queueing and RenderDragon render-thread
// + GPU draw load.

#pragma once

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
            double const topY = static_cast<double>(chunkPosY) + 16.0;
            if (topY < eyeY - static_cast<double>(maxBelowDepth)) {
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

// Returns true when an alpha-tested foliage/decoration layer (grass, flowers, leaves) is farther
// than `foliageDistance` blocks from the camera. Opaque terrain and water layers are never culled.
inline bool shouldCullFoliageLayer(bool isFoliageLayer, float dist2, int foliageDistance) noexcept {
    if (!isFoliageLayer || foliageDistance <= 0 || !std::isfinite(dist2) || dist2 < 0.0f) return false;
    float const limit = static_cast<float>(foliageDistance);
    return dist2 > limit * limit;
}

} // namespace sr
