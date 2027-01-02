// Strontium - configuration model (no LeviLamina dependency).

#pragma once

#include <string>

namespace sr {

struct EntityCullingConfig {
    bool enabled = true;
    // Skip actors hidden behind opaque full blocks (ray tests against the client's own block data).
    bool occlusion = true;
    bool occludePlayers = true;
    // Skip actors completely behind the camera plane before running occlusion ray tests.
    bool cullBehindCamera = true;
    // Skip actors farther than the per-category distance. 0 disables the limit for that category.
    bool distanceCulling = true;
    int mobDistance = 128;
    int itemDistance = 64;
    int projectileDistance = 64;
    int playerDistance = 0;
    // Maximum number of visible entities drawn per frame (closest first). 0 = no limit (default).
    int maxVisibleEntities = 0;
    // Also skips the data-driven render preparation of culled entities (animation, Molang).
    // Uses an unexported game function, verified by version and bytes. Nothing visible changes:
    // only actors already culled are skipped, and only while no shadow maps are drawn.
    bool skipHiddenPreparation = true;
    // Vibrant Visuals: also skip culled entities in complete darkness (no sky or block light), which
    // cast no sun, moon or point-light shadow. On by default since 2026-12-01: in-game, shadows looked
    // the same off/on with a torch next to hidden mobs, and an unlit cave gained +10.4% FPS.
    bool skipUnlitInVibrantVisuals = true;
    // Off by default: reduces AnimationComponent update frequency (1/2..1/4) for distant or heavily
    // crowded visible mobs while keeping smooth per-frame position interpolation.
    bool animationThrottle = false;
    // Distance (blocks) beyond which animation updates step down to 1/2, 1/3, 1/4. 0 = start at 0 blocks.
    int animationThrottleDistance = 16;
};

struct BlockEntityCullingConfig {
    bool enabled = true;
    bool occlusion = true;
    // Off by default: Bedrock draws chests, signs and banners to the full render distance.
    bool distanceCulling = false;
    int maxDistance = 64;
};

struct ParticleCullingConfig {
    bool enabled = true;
    // Emitters farther than this are not drawn; they keep ticking so effects stay in sync.
    int maxDistance = 96;
    // Off by default: skips drawing all particle emitters.
    bool disableAll = false;
};

struct VisualsConfig {
    // Off by default: skips rain/snow splash particle updates in LevelRendererCamera::doRainUpdate.
    bool disableRainEffects = false;
    // Off by default: skips sky rendering in LevelRendererCamera::renderSky.
    bool disableSky = false;
    bool batchInventoryHud = false;
    bool batchHud = false;
    bool batchNeat = false;
    // Off by default: skips entity name tag text extraction in ActorRenderDispatcher::extractRenderTextObjects.
    bool disableNameTags = false;
    // Off by default: skips entity effects pass in LevelRendererPlayer::$renderEntityEffects.
    bool disableEntityEffects = false;
};

struct TerrainConfig {
    // Optional sub-chunk culling in LevelRendererCamera::queueChunk (0 = disabled by default).
    // maxVerticalDelta skips sub-chunks farther than N blocks above/below the camera (e.g. deep caves).
    int maxVerticalDelta = 0;
    // maxBelowDepth skips sub-chunks whose top is more than N blocks below the camera (underground only).
    int maxBelowDepth = 0;
    // maxDistance skips sub-chunks farther than N blocks from the camera without unloading chunks.
    int maxDistance = 0;
    // foliageDistance skips distant alpha-tested foliage/decoration layers (grass, flowers, etc.)
    // beyond N blocks while keeping opaque terrain, tree leaves (AlphaSeasons), and water intact.
    int foliageDistance = 0;
    bool prefetchChunk = false;
};

struct OcclusionConfig {
    // Actors and block entities beyond this distance are not ray tested (they are drawn).
    int maxDistance = 96;
    // Visible targets are re-tested every N frames. Hidden ones are re-tested every frame.
    int visibleRecheckFrames = 8;
    // Upper bound on block lookups per frame. Targets past the budget are drawn.
    int blockLookupBudget = 30000;
    // Extra blocks added around an actor's hitbox, for models that extend past it.
    double actorMargin = 1.0;
    bool reuseBlockers = false;
};

struct SystemConfig {
    // Opts the game process out of Windows EcoQoS / power throttling.
    bool disablePowerThrottling = true;
    // Off by default: replaces the O(M) linear scan + memmove in the GPU vertex buffer sub-allocator
    // with an O(log M) best-fit & coalescing index (no visual change, verified by version & bytes).
    bool fastGpuSubAllocator = false;
    bool prefetchBacking = false;
};

struct AdaptivePerformanceConfig {
    bool enabled = false;
    int targetFPS = 120;
    int maxLevel = 3;
    bool adjustFoliage = true;
    bool adjustParticles = true;
    bool adjustAnimations = true;
    bool adjustEntityDistance = false;
    bool adjustTerrainDistance = false;
};

struct ConfigData {
    int version = 1;
    bool enabled = true;
    bool showMessages = true;
    EntityCullingConfig entityCulling;
    BlockEntityCullingConfig blockEntityCulling;
    ParticleCullingConfig particleCulling;
    VisualsConfig visuals;
    TerrainConfig terrain;
    OcclusionConfig occlusion;
    SystemConfig system;
    AdaptivePerformanceConfig adaptivePerformance;
};

// Clamps every field to a supported range.
void sanitize(ConfigData& config);

} // namespace sr
