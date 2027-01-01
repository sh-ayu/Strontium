#include "World.hpp"
namespace mobile {
namespace {
thread_local std::unique_ptr<VisibilityCache> storage;
thread_local std::weak_ptr<Runtime> owner;
thread_local unsigned verifiedBoxes = 0;
struct Aabb {
    Vec3 a, b;
};
bool boxFor(uintptr_t p, sr::Box &box) {
    uintptr_t shape;
    Aabb raw;
    if (verifiedBoxes < 8) {
        if (!read(p + 0x238, shape) || !plausible(shape) || !read(shape, raw))
            return false;
    } else {
        shape = field<uintptr_t>(p + 0x238);
        if (!plausible(shape))
            return false;
        raw = field<Aabb>(shape);
    }
    box = {{raw.a.x, raw.a.y, raw.a.z}, {raw.b.x, raw.b.y, raw.b.z}};
    if (!sane(box))
        return false;
    if (verifiedBoxes < 8)
        ++verifiedBoxes;
    return true;
}
} // namespace
bool Region::init(Ptr live) {
    uintptr_t table = 0;
    if (!live || !read(uintptr_t(live), table) || !plausible(table) || !read(table + 0x10, getBlock) ||
        uintptr_t(getBlock) != address[Block] || !read(table + 0x150, getChunk) ||
        uintptr_t(getChunk) != address[Chunk] || !read(uintptr_t(live) + 0x40, bounds) ||
        bounds.minY >= bounds.maxY)
        return false;
    source = live;
    return true;
}
bool Region::opaque(VisibilityCache &memo, int x, int y, int z, int *remaining) const {
    if (!source || !bounds.contains(y))
        return false;
    return memo.cell(x, y, z, [&](int a, int b, int c) {
        if (!memo.loaded(chunkAt(a, c), [&](ChunkPos pos) { return getChunk(source, pos) != nullptr; }))
            return false;
        auto block = uintptr_t(getBlock(source, {a, b, c}));
        if (!plausible(block))
            return false;
        auto type = field<uintptr_t>(block + 0x68);
        return plausible(type) && (field<unsigned char>(type + 0x144) & 8) != 0;
    }, remaining);
}
void World::prepare(std::shared_ptr<Runtime> const &r, Ptr renderer) {
    runtime = r.get();
    real = config.enabled;
    remainingMisses = options.misses;
    actorProof.hierarchy = blockProof.hierarchy = options.hierarchy;
    diag = r->diagnosing;
    if (!real && !r->diagnosing)
        return;
    if (!real) {
        config.enabled = config.entityCulling.enabled = true;
        config.blockEntityCulling.enabled = config.particleCulling.enabled = true;
        config.blockEntityCulling.distanceCulling = true;
        config.blockEntityCulling.occlusion = r->opaqueReady && !r->blocked;
        config.entityCulling.occlusion = r->opaqueReady && !r->blocked;
    }
    if (owner.lock() != r) {
        owner = r;
        storage.reset();
        verifiedBoxes = 0;
    }
    fresh = tickInfo.runtime.lock() == r && Clock::now() - tickInfo.time < 250ms;
    if (!read(uintptr_t(renderer) + 0x440, camera) || !plausible(camera))
        return;
    uintptr_t base = 0;
    if (config.entityCulling.enabled && read(camera + 0x208, base) && plausible(base))
        batch = base + 0x18;
    if (fresh && needsSourceProbe(diag, r->opaqueReady, r->blocked, config.entityCulling.occlusion,
                                  config.blockEntityCulling.occlusion) &&
        plausible(tickInfo.source)) {
        budget = config.occlusion.blockLookupBudget;
        if (storage) {
            cache = storage.get();
            cache->begin(tickInfo.source, camera, options.cursor);
        }
    }
}
bool World::verifySource(Ptr actor) {
    if (!budget || runtime->blocked)
        return false;
    if (!probed) {
        std::lock_guard lock(runtime->mutex);
        if (!runtime->tids.verified()) {
            budget = 0;
            return false;
        }
    }
    return acceptSource(game<Getter>(Source)(actor));
}
bool World::threadReady() {
    if (!budget || runtime->blocked)
        return false;
    if (!probed) {
        probed = true;
        std::lock_guard lock(runtime->mutex);

        if (runtime->tids.mismatch() || !runtime->tids.update || !runtime->tids.tick || !runtime->tids.render ||
            Clock::now() - runtime->lastUpdate >= 250ms) {
            budget = 0;
            return false;
        }
    }
    return true;
}
bool World::acceptSource(Ptr live) {
    if (!threadReady()) return false;
    if (uintptr_t(live) != tickInfo.source) {
        budget = 0;
        std::lock_guard lock(runtime->mutex);
        mismatched = true;
        ++runtime->sourceMismatches;
        if (runtime->sourceMismatch.observe(true, Clock::now()) &&
            mismatchDisables(config.enabled, config.entityCulling.occlusion, config.blockEntityCulling.occlusion))
            runtime->block("BlockSource mismatch");
        return false;
    }
    if (!region.source) {
        if (!storage) {
            storage = std::make_unique<VisibilityCache>();
            cache = storage.get();
            cache->begin(uintptr_t(live), camera, options.cursor);
        }
        if (!region.init(live)) {
            budget = 0;
            return false;
        }
    }
    return true;
}
bool World::capture() {
    if (!checked) {
        checked = true;
        Vec3 pos{};
        if (!runtime->cameraReady)
            return false;
        if (!read(camera + 0x61c, pos)) return false;
        Camera current{{pos.x, pos.y, pos.z}, {}};
        if (auto matrices = captureView(camera)) {
            current.matrices = *matrices;
        } else {
            current.inverseOnly = true;
            if (!read(camera + 0x708 + 0xd8, current.matrices.view)) return false;
        }
        if (current.valid()) { current.prepareClip(options.clip); view = current; }
        static thread_local bool reported = false;
        if (diag && !reported) {
            LOG("Camera inverseOnly=%d valid=%d", current.inverseOnly, int(view.has_value()));
            reported = true;
        }
    }
    if (!runtime->cameraReady || !view)
        return false;
    return true;
}
Decision World::evaluate(Ptr batchArg, Ptr actor, unsigned pass) {
    auto p = uintptr_t(actor);
    if (!batch)
        return Decision::CameraFailed;
    if (uintptr_t(batchArg) != batch)
        return Decision::BatchMismatch;
    if (shadows || pass != 3 || !runtime->queueReady)
        return Decision::ShadowPass;
    if (!fresh)
        return Decision::NoTick;
    if (!plausible(p) || p == tickInfo.local || p == tickInfo.vehicle)
        return Decision::Protected;
    if (runtime->diagnosing && !probed && budget)
        verifySource(actor);
    if (!capture())
        return Decision::CameraFailed;
    if (game<bool (*)(Ptr)>(Player)(actor))
        return Decision::Protected;
    sr::Box box;
    if (!boxFor(p, box))
        return Decision::InvalidBox;
    auto &e = config.entityCulling;
    const double distanceSq = sr::distanceSq(view->eye, box);
    if (drawAtDistance(distanceSq, config, *view, box, budget)) {
        if (diag) ++local.extra.actorFastDraws;
        return Decision::Draw;
    }
    auto actorKey = [&] { return ActorKey{p, field<uintptr_t>(p + 0x10), field<uint32_t>(p + 0x18)}; };
    const int interval = config.occlusion.visibleRecheckFrames;
    if (!e.distanceCulling && e.occlusion && cache &&
        cache->actors.recentlyVisible(actorKey(), cache->frame, interval, options.spreadVisible) &&
        (!e.cullBehindCamera || !view->excludesValidated(box))) {
        if (diag) ++local.extra.actorFastDraws;
        return Decision::Draw;
    }
    if (distanceSq <= 16) return Decision::Protected;
    auto type = sr::categorize(game<uint32_t (*)(Ptr)>(Type)(actor), false);
    // capture() already validated this immutable snapshot for the current render pass.
    auto decision = decideAtDistance<true>(distanceSq, config, *view, box, type, false, pass, budget, [&](sr::Box expanded, double spacing) {
        // A cached visible result can only make us draw. Never reuse hidden across frames.
        bool verified = !cache;
        if (verified && (!verifySource(actor) || !cache)) return false;
        // Actor::isPlayer reads the ECS registry and the full (generation + index) entity token.
        return !cache->actors.visible(actorKey(), cache->frame, interval, [&] {
            if (!verified && !verifySource(actor)) return sr::Visibility::Unknown;
            int before = budget;
            auto denied = cache->denied;
            bool shared = options.groupOcclusion && actorGroups.contains(expanded, budget);
            auto result = shared ? sr::Visibility::Hidden : checkActorBox(
                view->eye, expanded, [&](int x, int y, int z) { return region.opaque(*cache, x, y, z, missLimit()); },
                budget, spacing, wallHint, &actorProof);
            if (cache->denied != denied) result = sr::Visibility::Unknown;
            if (options.groupOcclusion && !shared && result == sr::Visibility::Hidden && budget > 0)
                actorGroups.promote(view->eye, expanded, wallHint, actorProof);
            if (diag) {
                local.actorSteps += before - budget;
                local.actorUnknown += result == sr::Visibility::Unknown;
                local.actorExhausted += budget == 0;
                ++local.actorTests;
                local.groupChecks += options.groupOcclusion && before > 0;
                local.groupHits += shared;
            }
            return result;
        }, options.spreadVisible);
    });
    return protectRider(decision, [&] { return uintptr_t(game<Getter>(Vehicle)(actor)) == tickInfo.local; });
}
bool World::allowSkip(Decision decision) {
    if (!maySuppress(real, decision) || !runtime->on || !runtime->culling)
        return false;
    if (!guarded) {
        if (attempted)
            return false;
        attempted = true;
        if (!runtime->on || !runtime->guard.skip())
            return false;
        guarded = true;
    }
    return true;
}
} // namespace mobile
