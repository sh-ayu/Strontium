#include "ExtraHooks.hpp"
namespace mobile {
void Outside::drain(Counts &c) {
    for (int i = 0; i < 5; ++i) {
        auto count = queue[i].exchange(0);
        c.passes[i] += count;
        c.queued += count;
        c.reasons[size_t(Decision::NoWorld)] += count;
    }
    c.accepted += accepted.exchange(0);
    c.individual += individual.exchange(0);
    c.batches += batches.exchange(0);
    c.queueNs += queueNs.exchange(0);
    c.batchNs += batchNs.exchange(0);
    auto &e = c.extra;
    e.terrainCalls += terrain.exchange(0);
    e.samples += terrainSamples.exchange(0);
    e.originalNs += terrainNs.exchange(0);
    e.checkNs += terrainCheckNs.exchange(0);
    e.validTerrain += terrainValid.exchange(0);
    e.changed += terrainChanged.exchange(0);
    e.at64 += terrainFar[0].exchange(0);
    e.at96 += terrainFar[1].exchange(0);
    e.at128 += terrainFar[2].exchange(0);
    auto b = blocks.exchange(0), p = particles.exchange(0);
    e.blocks.other += b;
    e.blocks.calls += b;
    e.blocks.ns += blockNs.exchange(0);
    e.particles.other += p;
    e.particles.calls += p;
    e.particles.ns += particleNs.exchange(0);
}
namespace {
// BlockType+0xd0 is the hashed full name. Decode only the two verified libc++ representations.
bool knownBlock(Ptr block) {
    uintptr_t type = 0;
    if (!plausible(uintptr_t(block)) || !read(uintptr_t(block) + 0x68, type) || !plausible(type))
        return false;
    struct Name {
        uintptr_t words[3];
        uint32_t kind;
    } name{};
    if (!read(type + 0xd8, name))
        return false;
    auto bytes = reinterpret_cast<const char *>(name.words);
    if (name.kind == 0 && !(name.words[0] & 1)) {
        auto size = (name.words[0] & 255) >> 1;
        return size <= 22 && smallBlock({bytes + 1, size});
    }
    if (name.kind > 1)
        return false;
    uintptr_t addr = name.kind ? name.words[0] : name.words[2];
    auto len = name.words[1];
    if (len < 15 || len > 23 || addr < 65536)
        return false;
    char buf[24]{};
    iovec l{buf, len}, r{reinterpret_cast<Ptr>(addr), len};
    return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == ssize_t(len) && smallBlock({buf, len});
}
void record(bool block, bool possible, bool skipped, int64_t ns) {
    if (!world) {
        if (block) {
            ++outsideWorld.blocks;
            outsideWorld.blockNs += ns;
        } else {
            ++outsideWorld.particles;
            outsideWorld.particleNs += ns;
        }
        return;
    }
    auto &extra = world->local.extra;
    auto &d = block ? extra.blocks : extra.particles;
    ++d.calls;
    d.potential += possible;
    d.skipped += skipped;
    d.ns += ns;
    d.other += !world->validPass();
}
} // namespace
Decision World::blockDecisionFor(bool nativeCall, Ptr component, Ptr source, Ptr block, Ptr context, Ptr pos, Ptr metadata) {
    // Cumulative gates, counted only during a diagnostic run.
    auto stage = [&](size_t i) { if (diag) ++local.extra.blockStages[i]; };
    stage(0);
    if (!validPass() || !config.blockEntityCulling.enabled) return Decision::Draw;
    stage(1);
    if (!plausible(uintptr_t(metadata))) return Decision::Draw;
    stage(2);
    if (!plausible(uintptr_t(source))) return Decision::Draw;
    stage(3);
    if (!capture()) return Decision::Draw;
    stage(4);
    const bool separate = uintptr_t(source) != tickInfo.source;
    if (separate) {
        if (!config.blockEntityCulling.occlusion || !threadReady()) return Decision::Draw;
        if (!blockCache) {
            static thread_local auto storage = std::make_unique<VisibilityCache>();
            blockCache = storage.get();
            blockCache->begin(uintptr_t(source), camera, options.cursor);
        }
        if (blockCache->source != uintptr_t(source)) return Decision::Draw;
        if (blockCache->visibleBlocks.draw(uintptr_t(component), uintptr_t(block), uintptr_t(pos),
                                           blockCache->frame, config.occlusion.visibleRecheckFrames)) {
            if (diag) ++local.extra.visibleHits;
            return Decision::Draw;
        }
    }
    unsigned char engaged = 1;
    sr::Cell cell{};
    uintptr_t state = 0;
    Vec3 eye{};
    // Use only arguments borrowed from the verified native caller, in this invocation.
    // A context change, another caller or any ABI mismatch takes the checked read path.
    bool haveEye = false;
    if (nativeCall && lastBlockState && field<uintptr_t>(uintptr_t(context)+0xa8) == lastBlockState) {
        engaged = field<unsigned char>(uintptr_t(metadata)+0x30);
        if (engaged) return Decision::Draw;
        cell = field<sr::Cell>(uintptr_t(pos));
        state = lastBlockState;
        eye = field<Vec3>(state+0x20);
        haveEye = true;
        if (diag) ++local.extra.nativeReads;
    } else {
        // Gather all four reads in one syscall. Re-read the origin if the context switched.
        // The previous address is only a hint for process_vm_readv, never dereferenced.
        iovec out[] = {{&engaged, sizeof engaged}, {&cell, sizeof cell}, {&state, sizeof state}, {&eye, sizeof eye}};
        iovec in[] = {{Ptr(uintptr_t(metadata)+0x30), sizeof engaged}, {pos, sizeof cell},
                      {Ptr(uintptr_t(context)+0xa8), sizeof state}, {Ptr(lastBlockState+0x20), sizeof eye}};
        auto n = lastBlockState ? 4u : 3u;
        auto bytes = process_vm_readv(getpid(), out, n, in, n, 0);
        constexpr ssize_t prefix = sizeof engaged + sizeof cell + sizeof state;
        if (!emptyMetadata(bytes >= prefix, engaged)) return Decision::Draw;
        haveEye = state == lastBlockState && bytes == prefix + ssize_t(sizeof eye);
    }
    stage(5);
    if (!blockKinds.known(uintptr_t(block), [&] { return knownBlock(block); })) return Decision::Draw;
    stage(6);
    if (!plausible(state)) return Decision::Draw;
    if (!haveEye) {
        if (!read(state + 0x20, eye)) return Decision::Draw;
        lastBlockState = state;
    }
    if (!sane(sr::Vec3d{eye.x, eye.y, eye.z}) ||
        sr::distanceSq(view->eye, sr::Vec3d{eye.x, eye.y, eye.z}) > .25)
        return Decision::Draw;
    verifiedContext = uintptr_t(context);
    stage(7);
    // A different render region cannot authorize distance or frustum culling.
    // Validate its dispatch slots and the drawn cell before any occlusion query.
    auto decision = blockDecision(config, *view, cell, [&](sr::Box box, double spacing) {
        stage(8);
        if (!budget || (!separate && !acceptSource(source))) return false;
        auto &memo = *(separate ? blockCache : cache);
        auto &liveRegion = separate ? blockRegion : region;
        if (separate) {
            stage(9);
            if (!blockProbed) {
                blockProbed = true;
                if (!blockRegion.init(source)) return false;
            }
            if (blockRegion.source != source || !blockRegion.bounds.contains(cell.y)) return false;
            stage(10);
            if (options.misses && !remainingMisses) { ++memo.denied; return false; }
            if (!memo.loaded(chunkAt(cell.x, cell.z), [&](ChunkPos chunk) {
                if (diag) ++local.extra.chunkChecks;
                return blockRegion.getChunk(source, chunk) != nullptr;
            })) return false;
            --budget;
            if (options.misses) --remainingMisses;
            if (blockRegion.getBlock(source, cell) != block) return false;
            stage(11);
            blockVerified = true;
            if (!budget) return false;
        }
        auto key = (uint64_t(uint32_t(cell.x) & 0x3ffffff) << 38) | (uint64_t(uint32_t(cell.z) & 0x3ffffff) << 12) |
                   (uint32_t(cell.y) & 4095);
        auto test = [&] {
            // A single partially covered double chest must not consume the entire frame budget.
            auto before = budget;
            auto denied = memo.denied;
            auto result = checkActorBox(
                view->eye, box, [&](int x, int y, int z) { return liveRegion.opaque(memo, x, y, z, missLimit()); }, budget,
                spacing, separate ? blockHint : wallHint, separate ? &blockProof : &actorProof);
            if (memo.denied != denied) result = sr::Visibility::Unknown;
            if (diag) {
                ++local.extra.blockTests;
                local.extra.blockSteps += size_t(before - budget);
                local.extra.blockUnknown += result == sr::Visibility::Unknown;
                local.extra.blockHidden += result == sr::Visibility::Hidden;
            }
            return result;
        };
        if (!separate)
            return !memo.blocks.visible(key, memo.frame, config.occlusion.visibleRecheckFrames, test);
        auto result = test();
        if (result == sr::Visibility::Visible)
            memo.visibleBlocks.slot(uintptr_t(component), uintptr_t(pos)) =
                {uintptr_t(component), uintptr_t(block), uintptr_t(pos), memo.frame};
        return result == sr::Visibility::Hidden;
    });
    return blockPassDecision(separate, decision);
}
void blockRender(Ptr self, Ptr context, Ptr source, Ptr component, Ptr block, Ptr renderPos, Ptr pos,
                 uint32_t alpha, Ptr material, Ptr texture, int32_t breaking, Ptr metadata) {
    bool diag = measuring, possible = false, skip = false;
    if (!diag && (!world || !world->real || !world->config.blockEntityCulling.enabled))
        return blockOriginal(self, context, source, component, block, renderPos, pos, alpha, material, texture, breaking,
                             metadata);
    auto decisionStart = diag && world ? cpuNow() : 0;
    if (world && (world->real || diag) && component && context && renderPos && pos && material)
        try {
            auto site = uintptr_t(__builtin_extract_return_addr(__builtin_return_address(0)));
            bool native = nativeBlockArgs(site, nativeBlockReturn, uintptr_t(renderPos), uintptr_t(metadata),
                                          uintptr_t(context), world->verifiedContext, uintptr_t(pos));
            auto d = world->blockDecisionFor(native, component, source, block, context, pos, metadata);
            possible = candidate(d);
            skip = world->allowSkip(d);
        } catch (...) {
        }
    auto start = diag ? cpuNow() : 0;
    if (decisionStart && start >= decisionStart) world->local.extra.blockDecisionNs += start - decisionStart;
    if (!skip)
        blockOriginal(self, context, source, component, block, renderPos, pos, alpha, material, texture, breaking,
                      metadata);
    if (diag)
        record(true, possible, skip, skip ? 0 : cpuNow() - start);
}
bool World::particleDecisionFor(Ptr emitter) {
    if (!validPass() || !config.particleCulling.enabled || !plausible(uintptr_t(emitter)) || !capture())
        return false;
    Vec3 p;
    struct Box {
        Vec3 a, b;
    } b;
    // A partial read cannot authorize culling.
    auto base = uintptr_t(emitter);
    if (base > UINTPTR_MAX - 0x3d8 - sizeof b) return false;
    iovec out[] = {{&p, sizeof p}, {&b, sizeof b}};
    iovec in[] = {{reinterpret_cast<Ptr>(base + 0x98), sizeof p},
                  {reinterpret_cast<Ptr>(base + 0x3d8), sizeof b}};
    if (process_vm_readv(getpid(), out, 2, in, 2, 0) != ssize_t(sizeof p + sizeof b))
        return false;
    return distantParticle(view->eye, {p.x, p.y, p.z}, {{b.a.x, b.a.y, b.a.z}, {b.b.x, b.b.y, b.b.z}},
                           config.particleCulling.maxDistance);
}
void particle(Ptr emitter, Ptr data, float alpha) {
    bool diag = measuring, possible = false, skip = false;
    if (data && world && (world->real || diag) && std::isfinite(alpha))
        try {
            possible = world->particleDecisionFor(emitter);
            skip = possible && world->allowSkip(Decision::Distance);
        } catch (...) {
        }
    auto start = diag ? cpuNow() : 0;
    if (!skip)
        particleOriginal(emitter, data, alpha);
    if (diag)
        record(false, possible, skip, skip ? 0 : cpuNow() - start);
}
void terrain(Ptr camera, Ptr collection, Ptr rci, Ptr base, Ptr fade, float far2, float time) {
    if (!terrainActive.load(std::memory_order_relaxed))
        return terrainOriginal(camera, collection, rci, base, fade, far2, time);
    const bool diag = measuring;
    const bool sample = diag && ((outsideWorld.terrain.fetch_add(1, std::memory_order_relaxed) & 127) == 0);
    auto start = sample ? cpuNow() : 0;
    // Only the main camera. Shadow and other cameras are different objects.
    if (rci && terrainGate.accepts(uintptr_t(camera), timerMillis())) {
        const int limit = terrainGate.foliage.load(std::memory_order_relaxed);
        auto distance = field<float>(uintptr_t(rci));
        if (std::isfinite(time) && std::isfinite(far2) && far2 > 0 && std::isfinite(distance) && distance >= 0) {
            if (diag) {
                outsideWorld.terrainValid.fetch_add(1, std::memory_order_relaxed);
                constexpr int steps[3]{64, 96, 128};
                for (int i = 0; i < 3; ++i)
                    if (turnsFar(distance, far2, steps[i])) outsideWorld.terrainFar[i].fetch_add(1, std::memory_order_relaxed);
                if (turnsFar(distance, far2, limit)) outsideWorld.terrainChanged.fetch_add(1, std::memory_order_relaxed);
            }
            far2 = capFar(far2, limit);
        }
    }
    auto before = sample ? cpuNow() : 0;
    terrainOriginal(camera, collection, rci, base, fade, far2, time);
    if (sample) {
        ++outsideWorld.terrainSamples;
        outsideWorld.terrainCheckNs += before - start;
        outsideWorld.terrainNs += cpuNow() - before;
    }
}
} // namespace mobile
