#include "ExtraHooks.hpp"
#include "TerrainProbe.hpp"
#include "PresentProbe.hpp"
#include "GlStallProbe.hpp"
#include "GpuSync.hpp"
#include <pl/memory/Hook.hpp>
namespace mobile {
namespace {
// Optional drains return false when no more results are available. Never intercept
// forced drains (capacity / per-view limits), other call sites or the GL driver.
bool (*drainOriginal)(Ptr){};
uintptr_t timerBase{};
uint32_t (*issueOriginal)(Ptr, uint32_t, uint32_t, uint32_t){};
uintptr_t issueBase{};
uint32_t issueTimer(Ptr object, uint32_t view, uint32_t frame, uint32_t forced) {
    auto lease = sampleUntil.load(std::memory_order_relaxed);
    if (lease) {
        thread_local TimerSampler sampler;
        auto lr = uintptr_t(__builtin_return_address(0)) - issueBase;
        if (sampler.skip(uintptr_t(object), lr, view, forced, timerMillis(), lease / 2, lease % 2 != 0)) {
            timerSkipped.fetch_add(1, std::memory_order_relaxed);
            return UINT32_MAX;
        }
    }
    if (view == 256 && !forced && benchSide.load(std::memory_order_relaxed))
        timerIssued.fetch_add(1, std::memory_order_relaxed);
    return issueOriginal(object, view, frame, forced);
}
bool issueLayout(uintptr_t base) {
    std::array<unsigned char, 48> entry{};
    if (!address[TimerIssue] || !read(address[TimerIssue], entry) ||
        std::memcmp(entry.data(), targets[TimerIssue].bytes.data(), entry.size())) return false;
    // Check the BL/store, native disabled path and -1 branch at submit end.
    auto check = [base](uintptr_t site, std::array<uint32_t,3> expected) {
        decltype(expected) code{};
        return read(base + site, code) && code == expected;
    };
    return check(0x135f1a6c, {0x91290100,0x9400122f,0xb90047e0}) &&
           check(0x135f1f74, {0x12800008,0xf94187f5,0xb90047e8}) &&
           check(0x135f5a98, {0x3100055f,0xf9000a88,0x54000560});
}
bool drainTimer(Ptr object) {
    auto until = timerUntil.load(std::memory_order_relaxed);
    if (until && optionalPoll(uintptr_t(__builtin_return_address(0)) - timerBase)) {
        auto now = timerMillis();
        auto p = uintptr_t(object);
        if (now < until && plausible(p) && p < UINTPTR_MAX - 0xb828) {
            thread_local TimerDelay delay;
            if (delay.defer(p, field<TimerRing>(p + 0xb818), now)) {
                timerDeferrals.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            bool consumed = drainOriginal(object);
            delay.result(p, consumed);
            return consumed;
        }
    }
    return drainOriginal(object);
}
// Import slot of the game, so other mods keep the real function.
std::atomic<void *> integerNext{};
uintptr_t integerBase{};
void getInteger(uint32_t name, int32_t *out) {
    auto until = syncUntil.load(std::memory_order_relaxed);
    if (until && out && avoidableSync(name, uintptr_t(__builtin_return_address(0)) - integerBase, timerMillis(), until)) {
        *out = 0; // not disturbed
        syncSkipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    reinterpret_cast<void (*)(uint32_t, int32_t *)>(integerNext.load(std::memory_order_acquire))(name, out);
}
bool timerLayout(uintptr_t base) {
    std::array<unsigned char, 48> entry{};
    if (!address[TimerDrain] || !read(address[TimerDrain], entry) ||
        std::memcmp(entry.data(), targets[TimerDrain].bytes.data(), entry.size())) return false;
    for (auto [site, opcode] : std::array<std::pair<uintptr_t,uint32_t>,3>{{
        {0x135f23d0,0x94001d22}, {0x135f59ac,0x94000fab}, {0x135f5adc,0x94000f5f}}}) {
        std::array<uint32_t,2> code{};
        if (!read(base + site, code) || code[0] != opcode || code[1] != 0x3707ffc0) return false;
    }
    return true;
}
uint32_t (*batchOriginal)(Ptr, Ptr){};
using ActorFn = void (*)(Ptr, Ptr, Ptr, Ptr, Ptr, Ptr, unsigned);
ActorFn dispatchOriginal{};
bool (*updateOriginal)(Ptr, bool, bool){};
void (*tickOriginal)(Ptr){};
void (*levelOriginal)(Ptr, Ptr, Ptr){};
void (*shadowOriginal)(Ptr, Ptr){};
bool (*queueOriginal)(Ptr, Ptr, Ptr, unsigned){};
void (*releaseGame)(Ptr){};
struct NearbyList {
    Ptr begin, end, capacity;
};
static_assert(sizeof(NearbyList) == 24);

thread_local unsigned cpuDepth = 0;
struct Measure {
    ScopedValue<unsigned> depth;
    int64_t start;
    explicit Measure(bool enabled) : depth(cpuDepth, cpuDepth + unsigned(enabled)), start(enabled ? cpuNow() : 0) {}
    int64_t elapsed() const { return start ? cpuNow() - start : 0; }
    bool nested() const { return depth.old != 0; }
};
void sampleNearby(Runtime &r, Ptr player, Clock::time_point now) {
    auto list = game<NearbyList (*)(Ptr, Vec3 const &, int)>(Nearby)(player, {128, 128, 128}, 0x100);
    auto first = uintptr_t(list.begin), end = uintptr_t(list.end);
    if (first && !plausible(first))
        return;
    struct Release {
        Ptr p;
        ~Release() {
            if (p)
                releaseGame(p);
        }
    } release{list.begin};
    if (end < first || end > uintptr_t(list.capacity) || (end - first) % 16 || (end - first) / 16 > 65536)
        return;
    std::lock_guard lock(r.mutex);
    r.nearby = int((end - first) / 16);
    r.lastNearby = now;
}
void tick(Ptr player) {
    Measure timer(measuring);
    tickOriginal(player);
    try {
        auto ns = timer.elapsed();
        auto r = running();
        if (!r || !plausible(uintptr_t(player)) || (!r->culling && !r->diagnosing))
            return;
        auto now = Clock::now();
        r->guard.heartbeat();
        tickInfo.runtime = r;
        tickInfo.time = now;
        tickInfo.local = uintptr_t(player);
        tickInfo.vehicle = tickInfo.source = 0;
        bool probe;
        {
            std::lock_guard lock(r->mutex);
            r->tids.tick = gettid();
            r->lastTick = now;
            if (r->diagnosing) {
                r->counts.tickNs += ns;
                if (timer.nested())
                    r->counts.nestedNs += ns;
            }
            probe = r->opaqueReady && !r->blocked &&
                    (r->diagnosing || r->settings.value.entityCulling.occlusion ||
                     r->settings.value.blockEntityCulling.enabled);
        }
        tickInfo.vehicle = uintptr_t(game<Getter>(Vehicle)(player));
        if (probe)
            tickInfo.source = uintptr_t(game<Getter>(Source)(player));
        if (r->diagnosing && now - tickInfo.sample >= 500ms) {
            tickInfo.sample = now;
            sampleNearby(*r, player, now);
        }
    } catch (...) {
        tickInfo = {};
    }
}
bool update(Ptr p, bool a, bool b) {
    Measure timer(measuring);
    auto result = updateOriginal(p, a, b);
    try {
        auto ns = timer.elapsed();
        if (auto r = running()) {
            r->update();
            if (ns && r->diagnosing) {
                std::lock_guard lock(r->mutex);
                r->counts.updateNs += ns;
                if (timer.nested())
                    r->counts.nestedNs += ns;
            }
        }
    } catch (...) {
    }
    return result;
}
void shadow(Ptr p, Ptr params) {
    ScopedValue scope(shadows, shadows + 1);
    shadowOriginal(p, params);
}
void level(Ptr renderer, Ptr context, Ptr view) {
    World w;
    ScopedValue<World *> scope(world, nullptr);
    auto r = running();
    bool measureLevel = false;
    if (r && !scope.old && !shadows)
        try {
            w.config = r->frame(w.options, measureLevel);
            measuring = r->on && r->diagnosing;
            w.prepare(r, renderer);
            const auto &t = w.config.terrain;
            // Covered by the same crash guard as the entity culling.
            const bool change = r->terrainReady && w.real && t.foliageDistance > 0 &&
                                w.validPass() && w.allowSkip(Decision::Distance);
            terrainGate.publish(w.validPass() && (w.diag || change) ? w.camera : 0, timerMillis(),
                                change ? t.foliageDistance : 0);
            terrainActive = r->terrainReady && (w.diag || change);
            world = &w;
        } catch (...) {
            world = nullptr;
        }
    Measure timer(world && measureLevel);
    levelOriginal(renderer, context, view);
    if (world)
        try {
            auto ns = timer.elapsed();
            if ((w.region.source || w.blockVerified) && !w.mismatched) {
                std::lock_guard lock(r->mutex);
                ++r->sourceMatches;
                r->sourceMismatch.observe(false, Clock::now());
            }
            if (w.diag && w.cache) {
                w.local.cellQueries = w.cache->queries;
                w.local.cellMisses = w.cache->misses;
            }
            if (w.diag && w.blockCache) {
                w.local.cellQueries += w.blockCache->queries;
                w.local.cellMisses += w.blockCache->misses;
            }
            if (w.diag) {
                for (auto *memo : {w.cache, w.blockCache}) if (memo) {
                    w.local.extra.cursorHits += memo->cursorHits;
                    w.local.extra.denied += memo->denied;
                }
            }
            if (w.diag) w.local.extra.wallHits = w.actorProof.hits + w.blockProof.hits;
            r->end(ns, timer.nested(), w.local);
            measuring = r->on && r->diagnosing;
        } catch (...) {
        }
}
bool queue(Ptr batch, Ptr actor, Ptr renderer, unsigned pass) {
    bool diag = measuring;
    bool culled = false;
    Decision decision = Decision::NoWorld;
    auto start = diag ? cpuNow() : 0;
    try {
        if (world && (world->real || diag) && world->runtime->on) {
            if (!world->queueObserved) {
                world->queueObserved = true;
                std::lock_guard lock(world->runtime->mutex);
                world->runtime->tids.queue = gettid();
                world->runtime->checkThreads();
            }
            if (world->config.entityCulling.enabled)
                decision = world->evaluate(batch, actor, pass);
            else
                decision = Decision::Protected;
            culled = world->allowSkip(decision);
        }
    } catch (...) {
        decision = Decision::InvalidBox;
    }
    auto before = diag ? cpuNow() : 0;
    bool result = culled || queueOriginal(batch, actor, renderer, pass);
    if (diag)
        try {
            auto ns = cpuNow() - before;
            if (!world) {
                ++outsideWorld.queue[pass < 4 ? pass : 4];
                if (result)
                    ++outsideWorld.accepted;
                else
                    ++outsideWorld.individual;
                outsideWorld.queueNs += ns;
                outsideWorld.queueThread = gettid();
            } else {
                auto &c = world->local;
                c.queue(pass, result, culled, uintptr_t(actor));
                if (candidate(decision) || decision == Decision::Draw)
                    ++c.eligible;
                ++c.reasons[size_t(decision)];
                c.decisionNs += before - start;
                if (!culled)
                    c.queueNs += ns;
            }
        } catch (...) {
        }
    return result;
}
// 0xadb6824..30 supplies x0,x1 and consumes w0. No hidden result pointer.
uint32_t batchProcess(Ptr batch, Ptr work) {
    if (!measuring) return batchOriginal(batch, work);
    auto kind = BatchTiming::Unknown;
    if (world) {
        // 0xa0b7290: ldp x20,x21,[x0,#0x18]. Snapshot before the original consumes the list.
        uintptr_t range[2]{};
        auto p = uintptr_t(batch);
        bool ok = plausible(p) && p <= UINTPTR_MAX - 0x28 && read(p + 0x18, range);
        kind = BatchTiming::classify(ok, range[0], range[1]);
    }
    auto start = Clock::now();
    auto before = cpuNow();
    uint32_t result = batchOriginal(batch, work);
    if (before)
        try {
            auto ns = cpuNow() - before;
            if (world) {
                auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
                world->local.worldBatch.add(kind, {1, ns, elapsed, elapsed});
                ++world->local.batches;
                world->local.batchNs += ns;
            } else {
                ++outsideWorld.batches;
                outsideWorld.batchNs += ns;
            }
        } catch (...) {
        }
    return result;
}
void dispatch(Ptr a, Ptr b, Ptr actor, Ptr d, Ptr e, Ptr f, unsigned flag) {
    auto before = measuring && world ? cpuNow() : 0;
    dispatchOriginal(a, b, actor, d, e, f, flag);
    if (before)
        try {
            auto elapsed = cpuNow() - before;
            ++world->local.dispatch;
            world->local.dispatchNs += elapsed;
            world->local.actors.insert(uintptr_t(actor));
        } catch (...) {
        }
}
template <class T, class F> bool bind(Target id, F callback, T &original) {
    static_assert(std::is_convertible_v<F, T>);
    if (original)
        return true;
    if (!address[id])
        return false;
    if (pl::memory::hook(reinterpret_cast<Ptr>(address[id]), reinterpret_cast<Ptr>(callback),
                         reinterpret_cast<Ptr *>(&original), pl::memory::HookPriority::Normal) != 0) {
        ERROR_LOG("Hook failed: %s", targets[id].name);
        return false;
    }
    return true;
}
} // namespace
bool install(Runtime &r) {
    static bool resolved = false;
    if (!resolved) {
        if (!resolve())
            return false;
        if (auto lib = dlopen("libminecraftpe.so", RTLD_NOW | RTLD_NOLOAD)) {
            releaseGame = reinterpret_cast<void (*)(Ptr)>(dlsym(lib, "_ZdlPv"));
            dlclose(lib);
        }
        if (!releaseGame) {
            ERROR_LOG("No game allocator");
            return false;
        }
        resolved = true;
    }
    auto base = address[Level] - targets[Level].rva;
    bool terrainProbe = installTerrainProbe(base);
    r.sortReady = terrainProbe;
    bool presentProbe = installPresentProbe(base);
    r.scaleReady = presentProbe && installRenderScale(base);
    LOG("Render scale ready=%d", int(r.scaleReady));
    LOG("Diagnostic probes terrain=%d present=%d", int(terrainProbe), int(presentProbe));
    r.cameraReady = cameraLayoutMatches(address[Level]);
    r.opaqueReady = address[Source] && address[Block] && address[Opaque] && address[Chunk];
    if (!bind(Update, +update, updateOriginal) || !bind(Tick, +tick, tickOriginal) ||
        !bind(Level, +level, levelOriginal) || !bind(Dispatch, +dispatch, dispatchOriginal))
        return false;
    if (!drainOriginal && timerLayout(base)) {
        timerBase = base;
        bind(TimerDrain, +drainTimer, drainOriginal);
    }
    if (!issueOriginal && issueLayout(base)) {
        issueBase = base;
        bind(TimerIssue, +issueTimer, issueOriginal);
    }
    r.sampleReady = issueOriginal != nullptr;
    LOG("timerIssue ready=%d", int(r.sampleReady));
    r.timerReady = drainOriginal != nullptr;
    integerBase = base;
    // The collector was compared with the known code above, which fixes both return addresses.
    r.syncReady = r.timerReady && replaceImport(base, 0x14096600, reinterpret_cast<void *>(&getInteger), integerNext);
    LOG("gpuSync ready=%d", int(r.syncReady));
    LOG("timerDrain ready=%d", int(r.timerReady));
    r.batchReady = address[Batch] && bind(Batch, +batchProcess, batchOriginal);
    r.queueHook = address[Queue] && bind(Queue, +queue, queueOriginal);
    r.shadowReady = address[Shadow] && bind(Shadow, +shadow, shadowOriginal);
    r.queueReady = r.queueHook && r.shadowReady;
    // Original caller passes renderPos at sp+0x30, metadata at sp+0x40 and a live Cell in x6.
    constexpr std::array<uint32_t,13> caller{0x910103e9,0x9100c3e5,0x12000347,0xaa1903e1,0xaa1803e2,
        0xaa1503e3,0xaa1603e4,0xaa1b03e6,0xb90013e8,0xf9000fe9,0xa9005ff4,0x97ffc998,0x3941c3e8};
    auto actual = caller;
    if (!blockOriginal && address[BlockRender] && read(base + 0x9fab3f8, actual) && actual == caller)
        nativeBlockReturn = base + 0x9fab428;
    r.blockReady = address[BlockRender] && bind(BlockRender, +blockRender, blockOriginal);
    r.particleReady = address[Particle] && bind(Particle, +particle, particleOriginal);
    r.terrainReady = address[Terrain] && bind(Terrain, +terrain, terrainOriginal);
    return true;
}
} // namespace mobile
