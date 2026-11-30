// Strontium - render hooks: entity, block entity and particle culling.
//
// Every hook decides only whether to call the original draw function. Nothing is drawn, moved or
// modified, and nothing is sent to the server, so the game state stays exactly as vanilla.

#include "core/Culling.hpp"
#include "core/Occlusion.hpp"
#include "mod/Runtime.hpp"

#include <ll/api/memory/Hook.h>
#include <mc/client/particlesystem/particle/ParticleEmitterActual.h>
#include <mc/client/renderer/BaseActorRenderContext.h>
#include <mc/client/renderer/actor/ActorRenderDispatcher.h>
#include <mc/client/renderer/blockactor/BlockActorRenderDispatcher.h>
#include <mc/client/renderer/game/LevelRendererCamera.h>
#include <mc/deps/core/math/Vec2.h>
#include <mc/deps/core/math/Vec3.h>
#include <mc/world/actor/Actor.h>
#include <mc/world/actor/ActorType.h>
#include <mc/world/level/BlockPos.h>
#include <mc/world/level/BlockSource.h>
#include <mc/world/level/block/Block.h>
#include <mc/world/level/block/BlockType.h>
#include <mc/world/level/block/actor/BlockActorType.h>

#include <chrono>
#include <cmath>
#include <optional>

// The SDK only declares dragon::RenderMetadata. A size-matched definition lets the hook name the
// exact BlockActorRenderDispatcher::render overload (mangled names depend on the type name only).
// The value is never constructed, copied or read through this type; see RenderMetadataSlot.
namespace dragon {
struct RenderMetadata {
    alignas(8) unsigned char opaque[56];
};
} // namespace dragon
static_assert(sizeof(std::optional<dragon::RenderMetadata>) == 64);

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

// Camera of the last world pass, for particle culling (particles may be extracted on other threads).
struct SharedCamera {
    std::atomic<float> x{0}, y{0}, z{0};
    std::atomic<bool> valid{false};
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

Settings const* activeSettings() {
    auto& rt = runtime();
    if (rt.bypass.load(std::memory_order_relaxed)) return nullptr;
    auto const* settings = rt.settings.load(std::memory_order_acquire);
    return settings && settings->active ? settings : nullptr;
}

bool onGameThread() { return runtime().gameThread.load(std::memory_order_relaxed) == std::this_thread::get_id(); }

std::optional<Vec3d> cameraOf(BaseActorRenderContext const& context) {
    if (!context.mImpl) return std::nullopt;
    auto const& camera = context.mImpl->mCameraPosition.get();
    if (!std::isfinite(camera.x) || !std::isfinite(camera.y) || !std::isfinite(camera.z)) return std::nullopt;
    return Vec3d{camera.x, camera.y, camera.z};
}

bool isOccluder(BlockSource const& region, int x, int y, int z) {
    return region.getBlock(BlockPos{x, y, z}).getBlockType().mIsOpaqueFullBlock;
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
                      Box const& box, Settings const& settings, std::uint64_t frame) {
    auto& counters = runtime().counters;
    return cache.visible(key, frame, settings.config.occlusion.visibleRecheckFrames, [&] {
        int const before = gOcclusion.budget;
        auto const result = testBox(
            eye,
            box,
            [&](int x, int y, int z) { return isOccluder(region, x, y, z); },
            gOcclusion.budget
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

bool shouldSkipActor(BaseActorRenderContext const& context, Actor& actor) {
    auto const* settings = activeSettings();
    if (!settings || !settings->config.entityCulling.enabled) return false;
    auto& counters = runtime().counters;
    if (tWorldContext != &context) {
        counters.actorsOtherPass.add();
        return false;
    }
    counters.actorsSeen.add();
    auto const started = Clock::now();
    struct Charge {
        Clock::time_point start;
        ~Charge() { runtime().counters.checkNs.add(nanosSince(start)); }
    } charge{started};

    if (isLocalOrMounted(actor)) return false;
    auto const eye = cameraOf(context);
    if (!eye) return false;

    auto const& config = settings->config.entityCulling;
    auto const category =
        categorize(static_cast<std::uint32_t>(actor.getEntityTypeId()), actor.isPlayer());
    if (category == ActorCategory::Never) return false;

    auto const& aabb = actor.getAABB();
    auto const& pos = actor.getPosition();
    Box box{{aabb.min.x, aabb.min.y, aabb.min.z}, {aabb.max.x, aabb.max.y, aabb.max.z}};
    bool const finiteBox = std::isfinite(box.min.x) && std::isfinite(box.min.y) && std::isfinite(box.min.z) &&
                           std::isfinite(box.max.x) && std::isfinite(box.max.y) && std::isfinite(box.max.z);
    double const volume = finiteBox ? (box.max.x - box.min.x) * (box.max.y - box.min.y) * (box.max.z - box.min.z) : 0;
    bool const usableBox = finiteBox && volume > 1e-4;
    if (!usableBox) {
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;
        box = {{pos.x - 0.5, pos.y, pos.z - 0.5}, {pos.x + 0.5, pos.y + 1.0, pos.z + 0.5}};
    }
    double const distSq = distanceSq(*eye, box);
    if (beyond(distSq, distanceLimit(config, category))) {
        counters.actorsDistance.add();
        return true;
    }

    // Actors with no hitbox are usually server-side displays whose model is unrelated to their
    // position box, so they are never occlusion culled.
    if (!config.occlusion || !usableBox || (category == ActorCategory::Player && !config.occludePlayers)) {
        return false;
    }
    auto const& occlusion = settings->config.occlusion;
    if (distSq > static_cast<double>(occlusion.maxDistance) * occlusion.maxDistance || !onGameThread()) return false;

    auto const& region = actor.getDimensionBlockSourceConst();
    auto const frame = runtime().frame.load(std::memory_order_relaxed);
    if (!occlusionUsable(region, *eye, frame)) return false;
    double const m = occlusion.actorMargin;
    Box const expanded{{box.min.x - m, box.min.y - m, box.min.z - m}, {box.max.x + m, box.max.y + m, box.max.z + m}};
    if (!occlusionVisible(gOcclusion.actors, static_cast<Actor const*>(&actor), region, *eye, expanded, *settings, frame)) {
        counters.actorsOccluded.add();
        return true;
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

bool shouldSkipBlockActor(BaseActorRenderContext const& context, BlockSource const& region, Block const& block,
                          BlockPos const& worldPos) {
    auto const* settings = activeSettings();
    if (!settings || !settings->config.blockEntityCulling.enabled) return false;
    auto& counters = runtime().counters;
    if (tWorldContext != &context) {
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
    if (neverOcclude(type)) return false;

    auto const& config = settings->config.blockEntityCulling;
    // Signs, banners and beds draw outside their own cell, so the test box covers the neighbours.
    double const x = worldPos.x, y = worldPos.y, z = worldPos.z;
    Box const box{{x - 0.75, y - 0.75, z - 0.75}, {x + 1.75, y + 2.25, z + 1.75}};
    double const distSq = distanceSq(*eye, box);
    if (config.distanceCulling && beyond(distSq, config.maxDistance)) {
        counters.blocksDistance.add();
        return true;
    }
    if (!config.occlusion || !onGameThread()) return false;
    auto const& occlusion = settings->config.occlusion;
    if (distSq > static_cast<double>(occlusion.maxDistance) * occlusion.maxDistance) return false;
    auto const frame = runtime().frame.load(std::memory_order_relaxed);
    if (!occlusionUsable(region, *eye, frame)) return false;
    if (!occlusionVisible(gOcclusion.blocks, blockKey(worldPos), region, *eye, box, *settings, frame)) {
        counters.blocksOccluded.add();
        return true;
    }
    return false;
}

// `std::optional<dragon::RenderMetadata>` is an incomplete type in the SDK. It is 64 bytes (see
// RenderChunkDirectVertexData), so on the MSVC x64 ABI it is passed as a pointer to a temporary
// that the callee destroys. The slot is forwarded untouched to the original.
using RenderMetadataSlot = std::uintptr_t;
constexpr std::size_t kRenderMetadataSize = 56; // TypedStorage<8, 56, dragon::RenderMetadata>

// MSVC's std::optional<T> stores T first and its engaged flag right after it.
bool renderMetadataEngaged(RenderMetadataSlot slot) {
    return reinterpret_cast<unsigned char const*>(slot)[kRenderMetadataSize] != 0;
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

LL_TYPE_INSTANCE_HOOK(
    BlockActorDrawHook,
    ll::memory::HookPriority::Normal,
    BlockActorRenderDispatcher,
    ll::memory::unchecked(static_cast<BlockActorRenderFn>(&BlockActorRenderDispatcher::render)),
    void,
    BaseActorRenderContext&            context,
    BlockSource&                       region,
    IVanillaRenderBlockActorComponent& component,
    Block const&                       block,
    Vec3 const&                        renderPos,
    BlockPos const&                    worldPos,
    bool                               alphaLayer,
    mce::MaterialPtr const&            forcedMaterial,
    mce::ClientTexture const*          forcedTexture,
    int                                breakingAmount,
    RenderMetadataSlot                 renderMetadata
) {
    InFlight guard;
    // The callee owns the temporary and destroys it. Skipping the call is only safe when the
    // optional is empty, since there is then nothing to destroy; engaged ones are always drawn.
    if (renderMetadata != 0 && shouldSkipBlockActor(context, region, block, worldPos)) {
        if (!renderMetadataEngaged(renderMetadata)) return;
        runtime().counters.blocksKeptForMetadata.add();
    }
    origin(context, region, component, block, renderPos, worldPos, alphaLayer, forcedMaterial, forcedTexture,
           breakingAmount, renderMetadata);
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
    if (auto const* settings = activeSettings(); settings && settings->config.particleCulling.enabled &&
                                                 settings->config.particleCulling.maxDistance > 0 &&
                                                 gCamera.valid.load(std::memory_order_relaxed)) {
        auto& counters = runtime().counters;
        counters.particlesSeen.add();
        auto const& p = mEmitterWorldPosition.get();
        bool const known = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                           !(p.x == 0 && p.y == 0 && p.z == 0);
        if (known) {
            Vec3d const eye{gCamera.x.load(std::memory_order_relaxed), gCamera.y.load(std::memory_order_relaxed),
                            gCamera.z.load(std::memory_order_relaxed)};
            if (beyond(distanceSq(eye, Vec3d{p.x, p.y, p.z}), settings->config.particleCulling.maxDistance)) {
                counters.particlesCulled.add();
                return;
            }
        }
    }
    origin(renderData, alpha);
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
        gCamera.x.store(static_cast<float>(eye->x), std::memory_order_relaxed);
        gCamera.y.store(static_cast<float>(eye->y), std::memory_order_relaxed);
        gCamera.z.store(static_cast<float>(eye->z), std::memory_order_relaxed);
        gCamera.valid.store(true, std::memory_order_relaxed);
    }
    origin(context, renderObj, client);
}

template <class Hook>
bool install(bool& ok) {
    if (!ok) return false;
    ok = Hook::hook() == 0;
    return ok;
}

} // namespace

bool installRenderHooks() {
    bool ok = true;
    bool const world = install<WorldPassHook>(ok);
    bool const actor = install<ActorDrawHook>(ok);
    bool const actorShort = install<ActorDrawShortHook>(ok);
    bool const blocks = install<BlockActorDrawHook>(ok);
    bool const particles = install<ParticleExtractHook>(ok);
    if (ok) return true;
    if (particles) ParticleExtractHook::unhook();
    if (blocks) BlockActorDrawHook::unhook();
    if (actorShort) ActorDrawShortHook::unhook();
    if (actor) ActorDrawHook::unhook();
    if (world) WorldPassHook::unhook();
    return false;
}

void uninstallRenderHooks() {
    ParticleExtractHook::unhook();
    BlockActorDrawHook::unhook();
    ActorDrawShortHook::unhook();
    ActorDrawHook::unhook();
    WorldPassHook::unhook();
    gCamera.valid.store(false, std::memory_order_relaxed);
}

void requestCacheReset() { gOcclusion.resetRequested.store(true, std::memory_order_relaxed); }

void onFrameEnd(std::uint64_t frame) {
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
