// Strontium - render hooks: entity, block entity and particle culling.
//
// Every hook decides only whether to call the original draw function. Nothing is drawn, moved or
// modified, and nothing is sent to the server, so the game state stays exactly as vanilla.

#include "core/Culling.hpp"
#include "core/Occlusion.hpp"
#include "mod/Runtime.hpp"
#include "mod/LLCompat.h"

#include <ll/api/memory/Hook.h>
#include <mc/client/particlesystem/particle/ParticleEmitterActual.h>
#include <mc/client/renderer/BaseActorRenderContext.h>
#include <mc/client/renderer/actor/ActorRenderDispatcher.h>
#include <mc/client/renderer/blockactor/BlockActorRenderDispatcher.h>
#include <mc/client/renderer/game/LevelRenderPreRenderUpdateParameters.h>
#include <mc/client/renderer/game/LevelRendererCamera.h>
#include <mc/client/renderer/game/LevelRendererPlayer.h>
#include <mc/deps/core/math/Color.h>
#include <mc/deps/minecraft_renderer/game/ShadowContext.h>
#include <mc/deps/core/math/Vec2.h>
#include <mc/deps/minecraft_renderer/framebuilder/dragon/RenderMetadata.h>
#include <mc/deps/minecraft_renderer/objects/NameTagRenderObject.h>
#include <mc/deps/core/math/Vec3.h>
#include <mc/world/actor/Actor.h>
#include <mc/world/actor/ActorType.h>
#include <mc/world/level/BlockPos.h>
#include <mc/world/level/BlockSource.h>
#include <mc/world/level/block/BrightnessPair.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/level/block/BlockType.h>
#include <mc/world/level/block/actor/BlockActorType.h>
#include <mc/world/level/block/actor/component/IVanillaRenderBlockActorComponent.h>

#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <unordered_set>

using llcompat::raw;


namespace sr {
namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t nanosSince(Clock::time_point start) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
}

// The context of the world view currently being drawn on this thread. Entity and block entity
// draws with any other context (inventory paper doll, trade screen, other passes) are left alone.
thread_local BaseActorRenderContext const* tWorldContext = nullptr;
thread_local bool tInsideActorDraw = false;

// Camera of the last world pass, for particle culling (particles may be extracted on other
// threads). Published as one snapshot; it expires when no world pass ran in the last two frames.
struct CameraSnapshot {
    Vec3d eye;
    CameraFrustum frustum{};
    std::uint64_t frame = 0;
    bool valid = false;
};
struct SharedCamera {
    std::mutex mutex;
    CameraSnapshot value;
    void publish(Vec3d const& eye, CameraFrustum const& frustum, std::uint64_t frame) {
        std::lock_guard lock(mutex);
        value = {eye, frustum, frame, true};
    }
    void invalidate() {
        std::lock_guard lock(mutex);
        value.valid = false;
    }
    std::optional<CameraSnapshot> currentSnapshot(std::uint64_t frame) {
        std::lock_guard lock(mutex);
        if (!value.valid || frame > value.frame + 2) return std::nullopt;
        return value;
    }
    std::optional<Vec3d> current(std::uint64_t frame) {
        if (auto snap = currentSnapshot(frame)) return snap->eye;
        return std::nullopt;
    }
} gCamera;

// Game thread only.
struct OcclusionState {
    OcclusionCache<Actor const*> actors;
    OcclusionCache<std::uint64_t> blocks;
    int budget = 0;
    std::uint64_t cameraCheckedFrame = 0;
    bool cameraInsideBlock = false;
    std::atomic<bool> resetRequested{false};
} gOcclusion;

// Game thread only. Updated from mWorldSpaceCamera in RenderQueueHook / WorldPassHook.
CameraFrustum gFrustum{};
Vec3d gFrustumEye{};
std::uint64_t gFrustumFrame = 0;
std::size_t gLastVisibleQueueCount = 0;
std::uint64_t gLastVisibleQueueFrame = 0;

CameraFrustum buildCameraFrustum(LevelRendererCamera const& camera, Vec3d const& eye) {
    auto const& cam = raw(camera.mWorldSpaceCamera);
    auto const& f = raw(cam.mForward);
    auto const& r = raw(cam.mRight);
    auto const& u = raw(cam.mUp);
    Vec3d forward{f.x, f.y, f.z};
    Vec3d right{r.x, r.y, r.z};
    Vec3d up{u.x, u.y, u.z};
    // Fall back to inverse view matrix basis columns if mRight/mUp are unpopulated.
    auto lenSq = [](Vec3d const& v) noexcept { return v.x * v.x + v.y * v.y + v.z * v.z; };
    if (lenSq(right) < 0.5 || lenSq(up) < 0.5) {
        auto const& invV = raw(cam.mInverseViewMatrix);
        right = {invV[0].x, invV[0].y, invV[0].z};
        up = {invV[1].x, invV[1].y, invV[1].z};
    }

    auto const& cp = raw(camera.mCameraPos);
    double const dx = cp.x - eye.x, dy = cp.y - eye.y, dz = cp.z - eye.z;
    bool const posAligned = std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dz)
                            && (dx * dx + dy * dy + dz * dz) <= 4.0;
    CameraFrustum out{};
    if (!posAligned) {
        out = CameraFrustum::behindOnly(forward, 1);
    } else {
        // Prefer the active perspective projection matrix (P[0][0] = 1/tanH, P[1][1] = 1/tanV),
        // which stays accurate even when mFov/mAspectRatio are unset or during sprint FOV changes.
        bool builtFromProj = false;
        auto const& projStack = raw(raw(cam.projectionMatrixStack).stack);
        if (!projStack.empty()) {
            auto const& p = raw(projStack.back()._m);
            double const p00 = std::abs(static_cast<double>(p[0][0]));
            double const p11 = std::abs(static_cast<double>(p[1][1]));
            double const p33 = std::abs(static_cast<double>(p[3][3]));
            double const p23 = std::abs(static_cast<double>(p[2][3]));
            double const p32 = std::abs(static_cast<double>(p[3][2]));
            double const skew01 = std::abs(static_cast<double>(p[0][1]));
            double const skew10 = std::abs(static_cast<double>(p[1][0]));
            bool const isPerspective = std::isfinite(p33) && p33 < 1e-4
                                       && ((std::isfinite(p23) && std::abs(p23 - 1.0) < 1e-3)
                                           || (std::isfinite(p32) && std::abs(p32 - 1.0) < 1e-3));
            if (isPerspective && std::isfinite(p00) && std::isfinite(p11) && p00 >= 0.1 && p00 <= 10.0 && p11 >= 0.1
                && p11 <= 10.0 && skew01 < 1e-4 && skew10 < 1e-4) {
                out = CameraFrustum::buildFromTan(forward, right, up, 1.0 / p00, 1.0 / p11);
                builtFromProj = out.planeCount == 5;
            }
        }
        if (!builtFromProj) {
            out = CameraFrustum::build(forward, right, up, cam.mFov, cam.mAspectRatio);
        }
    }
    runtime().frustumPlanes.store(out.planeCount, std::memory_order_relaxed);
    runtime().frustumFailReason.store(out.failReason, std::memory_order_relaxed);
    return out;
}

Settings const* activeSettings() {
    auto& rt = runtime();
    if (rt.bypass.load(std::memory_order_relaxed)) return nullptr;
    auto const* settings = rt.settings.load(std::memory_order_acquire);
    return settings && settings->active ? settings : nullptr;
}

bool onGameThread() { return runtime().gameThread.load(std::memory_order_relaxed) == std::this_thread::get_id(); }

std::optional<Vec3d> cameraOf(BaseActorRenderContext const& context) {
    if (!context.mImpl) return std::nullopt;
    auto const& camera = raw(context.mImpl->mCameraPosition);
    if (!std::isfinite(camera.x) || !std::isfinite(camera.y) || !std::isfinite(camera.z)) return std::nullopt;
    return Vec3d{camera.x, camera.y, camera.z};
}

bool lookupOccluder(BlockSource const& region, int x, int y, int z) {
    return region.getBlock(BlockPos{x, y, z}).getBlockType().mIsOpaqueFullBlock;
}

// Game thread only. Reset every frame and whenever the queried region changes.
CellCache gCellCache;
BlockSource const* gCellCacheRegion = nullptr;

bool isOccluder(BlockSource const& region, int x, int y, int z) {
    if (gCellCacheRegion != &region) {
        gCellCache.reset();
        gCellCacheRegion = &region;
    }
    bool miss = false;
    bool const value =
        gCellCache.get(x, y, z, [&](int cx, int cy, int cz) { return lookupOccluder(region, cx, cy, cz); }, miss);
    if (miss) runtime().counters.worldLookups.add();
    return value;
}

// Shared per-frame checks for occlusion: budget and "is the camera itself inside a block".
bool occlusionUsable(BlockSource const& region, Vec3d const& eye, std::uint64_t frame) {
    if (gOcclusion.cameraCheckedFrame != frame) {
        gOcclusion.cameraCheckedFrame = frame;
        auto const cell = cellOf(eye);
        gOcclusion.cameraInsideBlock = isOccluder(region, cell.x, cell.y, cell.z);
    }
    return !gOcclusion.cameraInsideBlock;
}

template <class Key>
bool occlusionVisible(OcclusionCache<Key>& cache, Key key, BlockSource const& region, Vec3d const& eye,
                      Box const& box, double distSq, Settings const& settings, std::uint64_t frame) {
    auto& counters = runtime().counters;
    return cache.visible(key, frame, settings.config.occlusion.visibleRecheckFrames, [&] {
        int const before = gOcclusion.budget;
        auto const result = testBox(
            eye,
            box,
            [&](int x, int y, int z) { return isOccluder(region, x, y, z); },
            gOcclusion.budget,
            adaptiveBoxSpacing(distSq)
        );
        counters.rayLookups.add(static_cast<std::uint64_t>(before - gOcclusion.budget));
        if (result == Visibility::Unknown) counters.budgetExhausted.add();
        return result;
    });
}

// ---- Entities -------------------------------------------------------------------------------

bool isLocalOrMounted(Actor const& actor) {
    auto& rt = runtime();
    Actor const* local = rt.localPlayer.load(std::memory_order_relaxed);
    if (!local) return false;
    if (&actor == local || &actor == rt.localVehicle.load(std::memory_order_relaxed)) return true;
    return actor.getVehicle() == local;
}

enum class ActorDecision { Draw, Distance, BehindCamera, Occluded };

// Game thread only. Shared by the render queue filter and the per-draw hook.
// `allowOcclusionFn` is invoked lazily right before ray tests so distance/behind-camera culls
// never pay for extra checks (such as Vibrant Visuals darkness lookups).
template <class AllowOcclusionFn>
ActorDecision decideActor(Vec3d const& eye, CameraFrustum const* frustum, Actor& actor, Settings const& settings,
                          AllowOcclusionFn&& allowOcclusionFn) {
    if (isLocalOrMounted(actor)) return ActorDecision::Draw;
    auto const& config = settings.config.entityCulling;
    auto const category = categorize(static_cast<std::uint32_t>(actor.getEntityTypeId()), actor.isPlayer());
    if (category == ActorCategory::Never) return ActorDecision::Draw;

    auto const& aabb = actor.getAABB();
    auto const& pos = actor.getPosition();
    Box box{{aabb.min.x, aabb.min.y, aabb.min.z}, {aabb.max.x, aabb.max.y, aabb.max.z}};
    bool const finiteBox = std::isfinite(box.min.x) && std::isfinite(box.min.y) && std::isfinite(box.min.z) &&
                           std::isfinite(box.max.x) && std::isfinite(box.max.y) && std::isfinite(box.max.z);
    double const volume = finiteBox ? (box.max.x - box.min.x) * (box.max.y - box.min.y) * (box.max.z - box.min.z) : 0;
    bool const usableBox = finiteBox && volume > 1e-4;
    if (!usableBox) {
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return ActorDecision::Draw;
        box = {{pos.x - 0.5, pos.y, pos.z - 0.5}, {pos.x + 0.5, pos.y + 1.0, pos.z + 0.5}};
    }
    double const distSq = distanceSq(eye, box);
    if (beyond(distSq, distanceLimit(config, category))) return ActorDecision::Distance;

    // Actors with no hitbox are usually server-side displays whose model is unrelated to their
    // position box, so they are never behind-camera or occlusion culled.
    if (!usableBox || (category == ActorCategory::Player && !config.occludePlayers)) {
        return ActorDecision::Draw;
    }
    auto const& occlusion = settings.config.occlusion;
    double const m = occlusion.actorMargin;
    Box const expanded{{box.min.x - m, box.min.y - m, box.min.z - m}, {box.max.x + m, box.max.y + m, box.max.z + m}};

    // Fast frustum check: completely behind or outside the camera FOV -> off-screen without ray tests.
    if (config.cullBehindCamera && frustum && isBoxOutsideFrustum(eye, *frustum, expanded)) {
        return ActorDecision::BehindCamera;
    }

    if (!config.occlusion || distSq > static_cast<double>(occlusion.maxDistance) * occlusion.maxDistance) {
        return ActorDecision::Draw;
    }
    if (!allowOcclusionFn()) return ActorDecision::Draw;

    auto const& region = actor.getDimensionBlockSourceConst();
    auto const frame = runtime().frame.load(std::memory_order_relaxed);
    if (!occlusionUsable(region, eye, frame)) return ActorDecision::Draw;
    if (!occlusionVisible(gOcclusion.actors, static_cast<Actor const*>(&actor), region, eye, expanded, distSq, settings, frame)) {
        return ActorDecision::Occluded;
    }
    return ActorDecision::Draw;
}

bool shouldSkipActor(BaseActorRenderContext const& context, Actor& actor) {
    auto const* settings = activeSettings();
    if (!settings || !settings->config.entityCulling.enabled) return false;
    auto& counters = runtime().counters;
    if (tWorldContext != &context || !onGameThread()) {
        counters.actorsOtherPass.add();
        return false;
    }
    counters.actorsSeen.add();
    struct Charge {
        Clock::time_point start = Clock::now();
        ~Charge() { runtime().counters.checkNs.add(nanosSince(start)); }
    } charge;
    auto const eye = cameraOf(context);
    if (!eye) return false;
    switch (decideActor(*eye, nullptr, actor, *settings, [] { return true; })) {
    case ActorDecision::Distance: counters.actorsDistance.add(); return true;
    case ActorDecision::BehindCamera:
    case ActorDecision::Occluded: counters.actorsOccluded.add(); return true;
    case ActorDecision::Draw: return false;
    }
    return false;
}

template <class Origin>
void drawActor(BaseActorRenderContext& context, Actor& actor, Origin&& origin) {
    InFlight guard;
    if (tInsideActorDraw) {
        origin();
        return;
    }
    if (shouldSkipActor(context, actor)) return;
    tInsideActorDraw = true;
    struct Reset {
        ~Reset() { tInsideActorDraw = false; }
    } reset;
    auto const started = Clock::now();
    origin();
    auto& counters = runtime().counters;
    counters.actorDrawNs.add(nanosSince(started));
    counters.actorDrawCount.add();
}

LL_TYPE_INSTANCE_HOOK(
    ActorDrawHook,
    ll::memory::HookPriority::Normal,
    ActorRenderDispatcher,
    static_cast<void (ActorRenderDispatcher::*)(BaseActorRenderContext&, Actor&, Vec3 const&, Vec3 const&, Vec2 const&, bool)>(
        &ActorRenderDispatcher::render
    ),
    void,
    BaseActorRenderContext& context,
    Actor&                  actor,
    Vec3 const&             cameraTargetPos,
    Vec3 const&             pos,
    Vec2 const&             rot,
    bool                    ignoreLighting
) {
    drawActor(context, actor, [&] { origin(context, actor, cameraTargetPos, pos, rot, ignoreLighting); });
}

LL_TYPE_INSTANCE_HOOK(
    ActorDrawShortHook,
    ll::memory::HookPriority::Normal,
    ActorRenderDispatcher,
    static_cast<void (ActorRenderDispatcher::*)(BaseActorRenderContext&, Actor&, bool)>(&ActorRenderDispatcher::render),
    void,
    BaseActorRenderContext& context,
    Actor&                  actor,
    bool                    ignoreLighting
) {
    drawActor(context, actor, [&] { origin(context, actor, ignoreLighting); });
}

// ---- Block entities ---------------------------------------------------------------------------

bool neverOcclude(BlockActorType type) {
    switch (type) {
    case BlockActorType::Beacon:      // beam reaches far above the block
    case BlockActorType::EndPortal:
    case BlockActorType::EndGateway:  // beam
    case BlockActorType::MovingBlock: // pistons move it between cells
    case BlockActorType::PistonArm:
    case BlockActorType::StructureBlock: // draws a large outline
        return true;
    default: return false;
    }
}

std::uint64_t blockKey(BlockPos const& pos) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x) & 0x3FFFFFFu) << 38) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z) & 0x3FFFFFFu) << 12) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.y) & 0xFFFu));
}

bool shouldSkipBlockActor(BaseActorRenderContext const& context, BlockSource const& region,
                          IVanillaRenderBlockActorComponent const& component, Block const& block,
                          BlockPos const& worldPos) {
    auto const* settings = activeSettings();
    if (!settings || !settings->config.blockEntityCulling.enabled) return false;
    auto& counters = runtime().counters;
    if (tWorldContext != &context || !onGameThread()) {
        counters.blocksOtherPass.add();
        return false;
    }
    counters.blocksSeen.add();
    struct Charge {
        Clock::time_point start = Clock::now();
        ~Charge() { runtime().counters.checkNs.add(nanosSince(start)); }
    } charge;

    auto const eye = cameraOf(context);
    if (!eye) return false;
    auto const type = block.getBlockType().mBlockEntityType;
    if (neverOcclude(type) || component.isPermanentlyRendered()) return false;

    auto const& config = settings->config.blockEntityCulling;
    // Signs, banners and beds draw outside their own cell, so the test box covers the neighbours
    // and is widened to the block entity's own bounds when those are larger.
    double const x = worldPos.x, y = worldPos.y, z = worldPos.z;
    Box box{{x - 0.75, y - 0.75, z - 0.75}, {x + 1.75, y + 2.25, z + 1.75}};
    auto const& bounds = component.getAABB();
    if (std::isfinite(bounds.min.x) && std::isfinite(bounds.min.y) && std::isfinite(bounds.min.z) &&
        std::isfinite(bounds.max.x) && std::isfinite(bounds.max.y) && std::isfinite(bounds.max.z) &&
        bounds.max.x >= bounds.min.x && bounds.max.y >= bounds.min.y && bounds.max.z >= bounds.min.z &&
        !(bounds.max.x == 0 && bounds.max.y == 0 && bounds.max.z == 0 && bounds.min.x == 0 && bounds.min.y == 0 &&
          bounds.min.z == 0)) {
        // Very large bounds (beams, outlines) are never culled.
        if (bounds.max.x - bounds.min.x > 64 || bounds.max.y - bounds.min.y > 64 || bounds.max.z - bounds.min.z > 64)
            return false;
        box.min = {std::min(box.min.x, bounds.min.x - 0.5), std::min(box.min.y, bounds.min.y - 0.5),
                   std::min(box.min.z, bounds.min.z - 0.5)};
        box.max = {std::max(box.max.x, bounds.max.x + 0.5), std::max(box.max.y, bounds.max.y + 0.5),
                   std::max(box.max.z, bounds.max.z + 0.5)};
    }
    double const distSq = distanceSq(*eye, box);
    if (config.distanceCulling && beyond(distSq, config.maxDistance)) {
        counters.blocksDistance.add();
        return true;
    }
    auto const frame = runtime().frame.load(std::memory_order_relaxed);
    if (settings->config.entityCulling.cullBehindCamera && gFrustum.planeCount > 0 && frame == gFrustumFrame) {
        double const edx = eye->x - gFrustumEye.x, edy = eye->y - gFrustumEye.y, edz = eye->z - gFrustumEye.z;
        if ((edx * edx + edy * edy + edz * edz) <= 1.0 && isBoxOutsideFrustum(*eye, gFrustum, box, 0.5)) {
            counters.blocksOccluded.add();
            return true;
        }
    }
    if (!config.occlusion) return false;
    auto const& occlusion = settings->config.occlusion;
    if (distSq > static_cast<double>(occlusion.maxDistance) * occlusion.maxDistance) return false;
    if (!occlusionUsable(region, *eye, frame)) return false;
    if (!occlusionVisible(gOcclusion.blocks, blockKey(worldPos), region, *eye, box, distSq, *settings, frame)) {
        counters.blocksOccluded.add();
        return true;
    }
    return false;
}

using BlockActorRenderFn = void (BlockActorRenderDispatcher::*)(
    BaseActorRenderContext&,
    BlockSource&,
    IVanillaRenderBlockActorComponent&,
    Block const&,
    Vec3 const&,
    BlockPos const&,
    bool,
    mce::MaterialPtr const&,
    mce::ClientTexture const*,
    int,
    std::optional<dragon::RenderMetadata>
);

// The render metadata is taken by value (its copy constructor and destructor are exported), so
// when the draw is skipped this function's own parameter is destroyed as usual on return.
LL_TYPE_INSTANCE_HOOK(
    BlockActorDrawHook,
    ll::memory::HookPriority::Normal,
    BlockActorRenderDispatcher,
    static_cast<BlockActorRenderFn>(&BlockActorRenderDispatcher::render),
    void,
    BaseActorRenderContext&               context,
    BlockSource&                          region,
    IVanillaRenderBlockActorComponent&    component,
    Block const&                          block,
    Vec3 const&                           renderPos,
    BlockPos const&                       worldPos,
    bool                                  alphaLayer,
    mce::MaterialPtr const&               forcedMaterial,
    mce::ClientTexture const*             forcedTexture,
    int                                   breakingAmount,
    std::optional<dragon::RenderMetadata> renderMetadata
) {
    InFlight guard;
    bool skip = false;
    try {
        skip = shouldSkipBlockActor(context, region, component, block, worldPos);
    } catch (...) {
        skip = false;
    }
    if (skip) return;
    origin(context, region, component, block, renderPos, worldPos, alphaLayer, forcedMaterial, forcedTexture,
           breakingAmount, std::move(renderMetadata));
}

// ---- Particles --------------------------------------------------------------------------------

LL_TYPE_INSTANCE_HOOK(
    ParticleExtractHook,
    ll::memory::HookPriority::Normal,
    ParticleSystem::ParticleEmitterActual,
    &ParticleSystem::ParticleEmitterActual::$extractForRendering,
    void,
    ParticleRenderData& renderData,
    float               alpha
) {
    InFlight guard;
    if (auto const* settings = activeSettings(); settings && settings->config.particleCulling.enabled) {
        if (settings->config.particleCulling.disableAll) {
            auto& counters = runtime().counters;
            counters.particlesSeen.add();
            counters.particlesCulled.add();
            return;
        }
        bool const wantDist = settings->config.particleCulling.maxDistance > 0;
        bool const wantFrustum = settings->config.entityCulling.cullBehindCamera;
        if (wantDist || wantFrustum) {
            if (auto const snap = gCamera.currentSnapshot(runtime().frame.load(std::memory_order_relaxed))) {
                auto& counters = runtime().counters;
                counters.particlesSeen.add();
                // The emitter's AABB covers its live particles; the origin is the fallback.
                auto const& bounds = raw(mAABB);
                auto const& p = raw(mEmitterWorldPosition);
                auto finite = [](Vec3 const& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
                bool const knownOrigin = finite(p) && !(p.x == 0 && p.y == 0 && p.z == 0);
                bool const knownBounds = finite(bounds.min) && finite(bounds.max) && bounds.max.x >= bounds.min.x &&
                                         bounds.max.y >= bounds.min.y && bounds.max.z >= bounds.min.z &&
                                         !(bounds.min.x == 0 && bounds.min.y == 0 && bounds.min.z == 0 &&
                                           bounds.max.x == 0 && bounds.max.y == 0 && bounds.max.z == 0);
                std::optional<double> distSq;
                if (knownBounds) {
                    Box const box{{bounds.min.x, bounds.min.y, bounds.min.z}, {bounds.max.x, bounds.max.y, bounds.max.z}};
                    if (wantFrustum && snap->frustum.planeCount > 0
                        && isBoxOutsideFrustum(snap->eye, snap->frustum, box, 1.5)) {
                        counters.particlesCulled.add();
                        return;
                    }
                    distSq = distanceSq(snap->eye, box);
                    if (knownOrigin) distSq = std::min(*distSq, distanceSq(snap->eye, Vec3d{p.x, p.y, p.z}));
                } else if (knownOrigin) {
                    distSq = distanceSq(snap->eye, Vec3d{p.x, p.y, p.z});
                }
                if (wantDist && distSq && beyond(*distSq, settings->config.particleCulling.maxDistance)) {
                    counters.particlesCulled.add();
                    return;
                }
            }
        }
    }
    origin(renderData, alpha);
}

// ---- Entity render queue ----------------------------------------------------------------------
//
// Most mobs are drawn by the data-driven renderer, which reads LevelRendererCamera's queue of
// actors instead of going through ActorRenderDispatcher::render. Each entry says what to draw for
// the actor; culled actors are switched from FullDraw to ShadowOnly, so nothing is added to or
// removed from the queue and their shadows are kept.

std::unordered_set<Actor const*> gQueueSwitched; // game thread only
// Culled actors in complete darkness (no sky light and no block light, e.g. unlit caves where
// hostile mobs spawn): they cast no sun, moon or point-light shadow, so under Vibrant Visuals
// they can still be dropped from the batch. Game thread only.
std::unordered_set<Actor const*> gQueueSkyDark;

// True when no cell overlapped by the actor's box receives sky or block light. Large boxes answer false.
bool skyDark(Actor const& actor) {
    auto const& aabb = actor.getAABB();
    int const x0 = static_cast<int>(std::floor(aabb.min.x)), x1 = static_cast<int>(std::floor(aabb.max.x));
    int const y0 = static_cast<int>(std::floor(aabb.min.y)), y1 = static_cast<int>(std::floor(aabb.max.y));
    int const z0 = static_cast<int>(std::floor(aabb.min.z)), z1 = static_cast<int>(std::floor(aabb.max.z));
    if (x1 < x0 || y1 < y0 || z1 < z0) return false;
    if (static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) > 48) return false;
    auto const& region = actor.getDimensionBlockSourceConst();
    for (int x = x0; x <= x1; ++x)
        for (int y = y0; y <= y1; ++y)
            for (int z = z0; z <= z1; ++z)
            {
                // Sky light: sun and moon shadows. Block light: Vibrant Visuals point lights
                // (torches, lanterns) also cast entity shadows, so a lit actor must stay.
                auto const light = region.getBrightnessPair(BlockPos{x, y, z});
                if (raw(light.sky).mValue != 0 || raw(light.block).mValue != 0) return false;
            }
    return true;
}
std::atomic<bool> gQueueLayoutBad{false};
std::atomic<std::size_t> gQueueLayoutBadSize{0};
// Last frame in which the game itself queued a shadow-only entry (0: never). While shadow maps
// are in use, culled actors still cast visible shadows, so the batch skip stays off.
std::uint64_t gNativeShadowFrame = 0; // game thread only
constexpr std::uint64_t kNativeShadowHoldFrames = 600;

LL_TYPE_INSTANCE_HOOK(
    RenderQueueHook,
    ll::memory::HookPriority::Normal,
    LevelRendererCamera,
    &LevelRendererCamera::$queueRenderEntities,
    void,
    LevelRenderPreRenderUpdateParameters const& parameters
) {
    InFlight guard;
    {
        auto const started = Clock::now();
        origin(parameters);
        runtime().counters.queueBuildNs.add(nanosSince(started));
    }
    auto const* settings = activeSettings();
    if (!onGameThread()) return;
    // Switching an entry to ShadowOnly saves nothing by itself: the data-driven renderer still
    // prepares the actor (measured: -3.4% from the check cost alone). It pays off only when the
    // batch skip hook drops those actors, or while the game draws shadow maps (then the main draw
    // of a hidden actor is skipped and its shadow kept). Otherwise the queue is left alone.
    // With Vibrant Visuals the switch keeps the shadow and drops the main draw of a hidden actor.
    bool const vibrant = runtime().vibrantVisuals.load(std::memory_order_relaxed);
    bool const checkDark = vibrant && settings && settings->config.entityCulling.skipHiddenPreparation
                        && settings->config.entityCulling.skipUnlitInVibrantVisuals;
    bool const batchActive = batchSkipHookInstalled() && !arkeShadersActive();
    bool const useful = (batchActive && (!vibrant || checkDark)) || nativeShadowsRecent();
    auto const eye = settings && settings->config.entityCulling.enabled && useful
                         ? gCamera.current(runtime().frame.load(std::memory_order_relaxed))
                         : std::nullopt;
    if (!eye) {
        // Off (or no camera yet): put back anything this hook switched, in case the queue is
        // carried over between frames, and keep watching for the game's own shadow-only entries.
        if (!gQueueLayoutBad.load(std::memory_order_relaxed)) {
            auto& pending = raw(mActorRenderQueue);
            if (pending.keys().size() == pending.values().size()) {
                gLastVisibleQueueCount = pending.keys().size();
                gLastVisibleQueueFrame = runtime().frame.load(std::memory_order_relaxed);
                for (auto&& [actor, context] : pending) {
                    bool const ours = context == ShadowContext::ShadowOnly && gQueueSwitched.contains(actor.get());
                    if (ours) context = ShadowContext::FullDraw;
                    else if (context == ShadowContext::ShadowOnly || context == ShadowContext::PlayerShadowMapOnly) {
                        runtime().counters.nativeShadowEntries.add();
                        gNativeShadowFrame = runtime().frame.load(std::memory_order_relaxed);
                    }
                }
            }
        }
        gQueueSwitched.clear();
        gQueueSkyDark.clear();
        return;
    }
    auto& counters = runtime().counters;
    struct Charge {
        Clock::time_point start = Clock::now();
        ~Charge() { runtime().counters.checkNs.add(nanosSince(start)); }
    } charge;
    auto& queue = raw(mActorRenderQueue);
    // Layout check: keys and values are parallel vectors. If they ever disagree, the SDK layout
    // does not match this game build, so queue filtering stops for the rest of the session.
    auto const& keys = queue.keys();
    auto const& values = queue.values();
    if (keys.size() != values.size() || keys.size() > 100000) {
        if (!gQueueLayoutBad.exchange(true)) gQueueLayoutBadSize.store(keys.size());
        return;
    }
    if (gQueueLayoutBad.load(std::memory_order_relaxed)) return;
    // Entries this hook switched last frame are re-evaluated (and restored when visible) in case
    // the queue is carried over between frames instead of rebuilt.
    auto& switched = gQueueSwitched;
    std::unordered_set<Actor const*> next;
    std::unordered_set<Actor const*> nextDark;
    CameraFrustum const frustum = buildCameraFrustum(*this, *eye);
    gFrustum = frustum;
    gFrustumEye = *eye;
    gFrustumFrame = runtime().frame.load(std::memory_order_relaxed);
    int const entityCap = settings->config.entityCulling.maxVisibleEntities;
    struct CapTarget {
        Actor* actor;
        ShadowContext* context;
        std::optional<bool> dark;
    };
    thread_local std::vector<DistanceCandidate> capDist;
    thread_local std::vector<CapTarget> capTargets;
    capDist.clear();
    capTargets.clear();

    for (auto&& [actor, context] : queue) {
        Actor* target = actor.get();
        if (!target) continue;
        bool const ours = context == ShadowContext::ShadowOnly && switched.contains(target);
        if (ours) counters.queueCarried.add(); // the queue kept last frame's entry
        if (context != ShadowContext::FullDraw && !ours) {
            if (context == ShadowContext::ShadowOnly || context == ShadowContext::PlayerShadowMapOnly) {
                counters.nativeShadowEntries.add();
                gNativeShadowFrame = runtime().frame.load(std::memory_order_relaxed);
            }
            continue;
        }
        counters.queueSeen.add();
        // Lazy darkness check: evaluated at most once per actor, only when occlusion ray tests are
        // about to run or after the actor is already culled by distance/behind-camera/cap in VV.
        std::optional<bool> darkCached;
        auto isDark = [&]() -> bool {
            if (!darkCached) {
                bool d = false;
                try {
                    d = skyDark(*target);
                } catch (...) {
                    d = false;
                }
                darkCached = d;
            }
            return *darkCached;
        };
        ActorDecision decision = ActorDecision::Draw;
        try {
            decision = decideActor(*eye, frustum.planeCount > 0 ? &frustum : nullptr, *target, *settings, [&] {
                return !vibrant || (checkDark && isDark());
            });
        } catch (...) {
            decision = ActorDecision::Draw;
        }
        switch (decision) {
        case ActorDecision::Distance: counters.queueDistance.add(); break;
        case ActorDecision::BehindCamera: counters.queueBehindCamera.add(); break;
        case ActorDecision::Occluded: counters.queueOccluded.add(); break;
        case ActorDecision::Draw: break;
        }
        if (decision == ActorDecision::Draw) {
            context = ShadowContext::FullDraw;
            if (entityCap > 0 && std::isfinite(eye->x) && std::isfinite(eye->y) && std::isfinite(eye->z)
                && !isLocalOrMounted(*target)) {
                auto const cat = categorize(static_cast<std::uint32_t>(target->getEntityTypeId()), target->isPlayer());
                bool const cappable = cat != ActorCategory::Never
                                      && (cat != ActorCategory::Player || settings->config.entityCulling.occludePlayers);
                if (cappable) {
                    auto const& p = target->getPosition();
                    if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) {
                        double const dx = p.x - eye->x, dy = p.y - eye->y, dz = p.z - eye->z;
                        double const distSq = dx * dx + dy * dy + dz * dz;
                        if (std::isfinite(distSq)) {
                            capDist.push_back({distSq, capTargets.size()});
                            capTargets.push_back({target, &context, darkCached});
                        }
                    }
                }
            }
        } else {
            context = ShadowContext::ShadowOnly;
            next.insert(target);
            if (checkDark && isDark()) {
                nextDark.insert(target);
                counters.queueSkyDark.add();
            }
        }
    }
    if (entityCap > 0 && capDist.size() > static_cast<std::size_t>(entityCap)) {
        std::size_t const keep = partitionClosestCap(capDist, static_cast<std::size_t>(entityCap));
        for (std::size_t i = keep; i < capDist.size(); ++i) {
            auto& entry = capTargets[capDist[i].index];
            *entry.context = ShadowContext::ShadowOnly;
            next.insert(entry.actor);
            counters.queueCapped.add();
            if (checkDark) {
                bool dark = false;
                if (entry.dark) {
                    dark = *entry.dark;
                } else {
                    try {
                        dark = skyDark(*entry.actor);
                    } catch (...) {
                    }
                }
                if (dark) {
                    nextDark.insert(entry.actor);
                    counters.queueSkyDark.add();
                }
            }
        }
    }
    gLastVisibleQueueCount = keys.size() >= next.size() ? (keys.size() - next.size()) : 0;
    gLastVisibleQueueFrame = runtime().frame.load(std::memory_order_relaxed);
    switched.swap(next);
    gQueueSkyDark.swap(nextDark);
}

// ---- World pass scope -------------------------------------------------------------------------

LL_TYPE_INSTANCE_HOOK(
    WorldPassHook,
    ll::memory::HookPriority::Normal,
    LevelRendererCamera,
    &LevelRendererCamera::$render,
    void,
    BaseActorRenderContext& context,
    ViewRenderObject const& renderObj,
    IClientInstance&        client
) {
    InFlight guard;
    auto const* previous = tWorldContext;
    tWorldContext = &context;
    struct Restore {
        BaseActorRenderContext const* previous;
        ~Restore() { tWorldContext = previous; }
    } restore{previous};
    if (auto const eye = cameraOf(context)) {
        auto const frame = runtime().frame.load(std::memory_order_relaxed);
        if (onGameThread()) {
            CameraFrustum const frustum = buildCameraFrustum(*this, *eye);
            gFrustum = frustum;
            gFrustumEye = *eye;
            gFrustumFrame = frame;
            gCamera.publish(*eye, frustum, frame);
        }
    }
    auto const started = Clock::now();
    origin(context, renderObj, client);
    runtime().counters.worldPassNs.add(nanosSince(started));
}

template <class Hook>
bool install(bool& ok) {
    if (!ok) return false;
    ok = Hook::hook() == 0;
    return ok;
}

// ---- Optional visual toggles (Sodium Extra style, off by default) -----------------------------

LL_TYPE_INSTANCE_HOOK(
    RainUpdateHook,
    ll::memory::HookPriority::Normal,
    LevelRendererCamera,
    &LevelRendererCamera::doRainUpdate,
    LevelRendererCamera::RainState
) {
    InFlight guard;
    if (auto const* settings = activeSettings(); settings && settings->config.visuals.disableRainEffects) {
        return {};
    }
    return origin();
}

LL_TYPE_INSTANCE_HOOK(
    SkyRenderHook,
    ll::memory::HookPriority::Normal,
    LevelRendererCamera,
    &LevelRendererCamera::renderSky,
    void,
    ScreenContext&                             screenContext,
    ViewRenderObject const&                    renderObj,
    BaseSceneDirectionalLightRenderData const& sceneDirectionalLightRenderData
) {
    InFlight guard;
    if (auto const* settings = activeSettings(); settings && settings->config.visuals.disableSky) {
        return;
    }
    origin(screenContext, renderObj, sceneDirectionalLightRenderData);
}

LL_TYPE_INSTANCE_HOOK(
    NameTagExtractHook,
    ll::memory::HookPriority::Normal,
    ActorRenderDispatcher,
    &ActorRenderDispatcher::extractRenderTextObjects,
    std::vector<NameTagRenderObject>,
    Font&              font,
    Tessellator&       tessellator,
    Actor&             actor,
    std::string const& str,
    Vec3               camTargetPos,
    float              a,
    mce::Color         color
) {
    InFlight guard;
    if (auto const* settings = activeSettings()) {
        if (settings->config.visuals.disableNameTags) {
            runtime().counters.nameTagsCulled.add();
            return {};
        }
        if (settings->config.entityCulling.enabled && onGameThread() && gQueueSwitched.contains(&actor)) {
            runtime().counters.nameTagsCulled.add();
            return {};
        }
    }
    return origin(font, tessellator, actor, str, camTargetPos, a, color);
}

LL_TYPE_INSTANCE_HOOK(
    EntityEffectsHook,
    ll::memory::HookPriority::Normal,
    LevelRendererPlayer,
    &LevelRendererPlayer::$renderEntityEffects,
    void,
    BaseActorRenderContext& renderContext
) {
    InFlight guard;
    if (auto const* settings = activeSettings(); settings && settings->config.visuals.disableEntityEffects) {
        return;
    }
    origin(renderContext);
}

} // namespace

bool installRenderHooks() {
    bool ok = true;
    bool const world = install<WorldPassHook>(ok);
    bool const queue = install<RenderQueueHook>(ok);
    bool const actor = install<ActorDrawHook>(ok);
    bool const actorShort = install<ActorDrawShortHook>(ok);
    bool const blocks = install<BlockActorDrawHook>(ok);
    bool const particles = install<ParticleExtractHook>(ok);
    bool const rain = install<RainUpdateHook>(ok);
    bool const sky = install<SkyRenderHook>(ok);
    bool const nameTags = install<NameTagExtractHook>(ok);
    bool const entityEffects = install<EntityEffectsHook>(ok);
    if (ok) return true;
    if (entityEffects) EntityEffectsHook::unhook();
    if (nameTags) NameTagExtractHook::unhook();
    if (sky) SkyRenderHook::unhook();
    if (rain) RainUpdateHook::unhook();
    if (particles) ParticleExtractHook::unhook();
    if (blocks) BlockActorDrawHook::unhook();
    if (actorShort) ActorDrawShortHook::unhook();
    if (actor) ActorDrawHook::unhook();
    if (queue) RenderQueueHook::unhook();
    if (world) WorldPassHook::unhook();
    return false;
}

bool uninstallRenderHooks() {
    bool ok = EntityEffectsHook::unhook();
    ok = NameTagExtractHook::unhook() && ok;
    ok = SkyRenderHook::unhook() && ok;
    ok = RainUpdateHook::unhook() && ok;
    ok = ParticleExtractHook::unhook() && ok;
    ok = BlockActorDrawHook::unhook() && ok;
    ok = ActorDrawShortHook::unhook() && ok;
    ok = ActorDrawHook::unhook() && ok;
    ok = RenderQueueHook::unhook() && ok;
    ok = WorldPassHook::unhook() && ok;
    gCamera.invalidate();
    gFrustum = {};
    gFrustumFrame = 0;
    runtime().frustumPlanes.store(0, std::memory_order_relaxed);
    return ok;
}

std::optional<std::size_t> renderQueueLayoutProblem() {
    if (!gQueueLayoutBad.load()) return std::nullopt;
    return gQueueLayoutBadSize.load();
}

bool nativeShadowsRecent() {
    auto const frame = runtime().frame.load(std::memory_order_relaxed);
    return gNativeShadowFrame != 0 && frame <= gNativeShadowFrame + kNativeShadowHoldFrames;
}

bool shouldSkipBatchAdd(Actor const* actor) {
    auto const* settings = activeSettings();
    if (!settings || !settings->config.entityCulling.enabled || !settings->config.entityCulling.skipHiddenPreparation)
        return false;
    if (!tWorldContext || !onGameThread() || gQueueLayoutBad.load(std::memory_order_relaxed)) return false;
    if (nativeShadowsRecent() || arkeShadersActive()) return false;
    // Vibrant Visuals draws shadow maps from the same entries: only actors without sky light
    // (no sun or moon shadow) may be dropped.
    if (runtime().vibrantVisuals.load(std::memory_order_relaxed))
        return settings->config.entityCulling.skipUnlitInVibrantVisuals && gQueueSkyDark.contains(actor)
            && gQueueSwitched.contains(actor);
    return gQueueSwitched.contains(actor);
}

WorldPassInfo currentWorldPassInfo() {
    if (!tWorldContext || !onGameThread()) return {};
    auto const frame = runtime().frame.load(std::memory_order_relaxed);
    std::size_t const visible = (frame <= gLastVisibleQueueFrame + 1) ? gLastVisibleQueueCount : 0;
    return {true, gFrustumEye.x, gFrustumEye.y, gFrustumEye.z, visible};
}

void requestCacheReset() { gOcclusion.resetRequested.store(true, std::memory_order_relaxed); }

void onFrameEnd(std::uint64_t frame) {
    gCellCache.reset(); // blocks may change between frames
    gCellCacheRegion = nullptr;
    gOcclusion.budget = 30000;
    if (auto const* settings = runtime().settings.load(std::memory_order_acquire)) {
        gOcclusion.budget = settings->config.occlusion.blockLookupBudget;
    }
    if (gOcclusion.resetRequested.exchange(false, std::memory_order_relaxed)) {
        gOcclusion.actors.clear();
        gOcclusion.blocks.clear();
    } else if (frame % 600 == 0) {
        gOcclusion.actors.prune(frame, 600);
        gOcclusion.blocks.prune(frame, 600);
    }
}

} // namespace sr
