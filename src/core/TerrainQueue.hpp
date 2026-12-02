// Strontium - Vibrant Visuals terrain shadow distance limiting (no LeviLamina dependency).
//
// In Vibrant Visuals / Deferred rendering, LevelBuilder merges visible sub-chunks from the player
// camera (bit 0) and shadow cameras (bits 1..2) into one list and queues every sub-chunk through
// LevelRendererCamera::queueChunk. Each queued chunk's RenderChunkShared::mVisibleCameraSet (+0x3f)
// is copied into ChunkLayerRenderObject::mVisibleCameraMask, telling RenderDragon which passes
// (main view vs shadow cascades / cloud shadow) draw that chunk.
//
// Beyond `maxDistance` blocks:
//  - Shadow-only chunks (bit 0 clear, only bits 1..2 set) are skipped entirely.
//  - Player-visible chunks that also have shadow bits set (bit 0 + bits 1..2) have bits 1..2
//    stripped during queueChunk (and restored immediately after), keeping all terrain visible
//    while removing distant chunks from the shadow passes.

#pragma once

#include <cmath>
#include <cstdint>

namespace sr {

inline constexpr std::uint8_t kPlayerCameraBit = 0x01u;
inline constexpr std::uint8_t kShadowCameraBits = 0x06u; // bit 1 (sun/moon shadow) | bit 2 (cloud shadow)
inline constexpr std::uint8_t kKnownCameraBits = kPlayerCameraBit | kShadowCameraBits;

enum class ShadowChunkAction : std::uint8_t {
    Keep,            // Leave mask untouched and queue normally.
    StripShadowBits, // Keep player view (bit 0), clear shadow bits (0x06) during queueChunk.
    Skip,            // Shadow-only chunk beyond limit: skip queueChunk entirely.
};

inline ShadowChunkAction classifyShadowChunk(std::uint8_t visibleCameraMask, float dist2, int maxDistance) noexcept {
    if (visibleCameraMask == 0 || (visibleCameraMask & ~kKnownCameraBits) != 0) return ShadowChunkAction::Keep;
    if ((visibleCameraMask & kShadowCameraBits) == 0) return ShadowChunkAction::Keep;
    if (maxDistance <= 0 || !std::isfinite(dist2) || dist2 < 0.0f) return ShadowChunkAction::Keep;
    float const limit = static_cast<float>(maxDistance);
    if (dist2 <= limit * limit) return ShadowChunkAction::Keep;
    if ((visibleCameraMask & kPlayerCameraBit) == 0) return ShadowChunkAction::Skip;
    return ShadowChunkAction::StripShadowBits;
}

} // namespace sr
