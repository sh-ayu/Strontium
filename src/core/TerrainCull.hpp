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

// `chunkPosY` is the sub-chunk's world-space min block Y (16 blocks tall -> center at +8.0).
// Non-positive limits or non-finite inputs conservatively return Keep.
inline TerrainCullReason decideTerrainSubChunk(
    std::int32_t chunkPosY,
    double       eyeY,
    float        dist2,
    int          maxVerticalDelta,
    int          maxDistance
) noexcept {
    if (maxVerticalDelta > 0 && std::isfinite(eyeY)) {
        double const centerY = static_cast<double>(chunkPosY) + 8.0;
        if (std::abs(centerY - eyeY) > static_cast<double>(maxVerticalDelta)) {
            return TerrainCullReason::Vertical;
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

} // namespace sr
