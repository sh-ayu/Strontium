// Strontium - shadow-only terrain chunk distance culling (no LeviLamina dependency).
//
// In Vibrant Visuals / Deferred rendering, LevelBuilder merges visible sub-chunks from the player
// camera (camera bit 0) and shadow cameras (bits 1..2) into one list and queues every sub-chunk
// through LevelRendererCamera::queueChunk. Sub-chunks with (visibleCameraMask & 1) == 0 are not
// visible to the player camera; they are queued solely to cast shadows. Limiting those shadow-only
// chunks to a configurable distance around the player reduces both main-thread queueing and
// RenderDragon render-thread command submission while keeping all player-visible terrain intact.

#pragma once

#include <cmath>
#include <cstdint>

namespace sr {

// Returns true when a sub-chunk is shadow-only (only confirmed shadow camera bits 0x02/0x04 set,
// player bit 0 clear, no unknown bits) and farther than `maxDistance` blocks from the camera.
// Player-visible chunks, unmarked/unknown masks, non-positive limits, and non-finite dist2 are kept.
inline bool shouldSkipShadowOnlyChunk(std::uint8_t visibleCameraMask, float dist2, int maxDistance) noexcept {
    if (visibleCameraMask == 0 || (visibleCameraMask & ~0x06u) != 0) return false;
    if (maxDistance <= 0) return false;
    if (!std::isfinite(dist2)) return false;
    float const limit = static_cast<float>(maxDistance);
    return dist2 > limit * limit;
}

} // namespace sr
