#pragma once
#include "CameraCapture.hpp"
#include "Runtime.hpp"
#include "ActorGroups.hpp"
#include "VisibilityCache.hpp"
namespace mobile {
using Ptr = void *;
using Getter = Ptr (*)(Ptr);
struct TickInfo {
    std::weak_ptr<Runtime> runtime;
    Clock::time_point time{}, sample{};
    uintptr_t local{}, vehicle{}, source{};
};
inline thread_local TickInfo tickInfo;
inline thread_local unsigned shadows = 0;
inline bool plausible(uintptr_t p) { return p > 65535 && p % 8 == 0; }
template <class T> bool read(uintptr_t p, T &value) {
    if (p < 65536)
        return false;
    iovec dest{&value, sizeof(T)}, src{reinterpret_cast<Ptr>(p), sizeof(T)};
    return process_vm_readv(getpid(), &dest, 1, &src, 1, 0) == sizeof(T);
}
// Only used on the current borrowed object after the ABI and its owner have been validated.
template <class T> T field(uintptr_t address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void *>(address), sizeof value);
    return value;
}
struct Region {
    Ptr source{};
    Bounds bounds{};
    Ptr (*getBlock)(Ptr, sr::Cell const &){};
    Ptr (*getChunk)(Ptr, ChunkPos const &){};
    bool init(Ptr live);
    bool opaque(VisibilityCache &, int, int, int, int *) const;
};
struct World {
    Runtime *runtime{};
    Counts local;
    bool diag = false;
    sr::ConfigData config{};
    uintptr_t camera{}, batch{};
    std::optional<Camera> view;
    RenderOptions options;
    int budget{}, remainingMisses{};
    int *missLimit() { return options.misses ? &remainingMisses : nullptr; }
    WallPlane wallHint{}, blockHint{};
    WallCoverage actorProof{}, blockProof{};
    ActorGroups actorGroups;
    uintptr_t verifiedContext{};
    bool attempted = false, queueObserved = false, mismatched = false, checked = false, probed = false,
         fresh = false, real = false, guarded = false;
    Region region, blockRegion;
    VisibilityCache *blockCache{};
    uintptr_t lastBlockState{};
    BlockKinds blockKinds;
    bool blockProbed = false, blockVerified = false;
    bool threadReady();
    VisibilityCache *cache{};
    void prepare(std::shared_ptr<Runtime> const &, Ptr renderer);
    bool verifySource(Ptr actor);
    bool acceptSource(Ptr live);
    bool capture();
    bool validPass() const { return runtime->on && runtime->shadowReady && !shadows && fresh && camera; }
    Decision blockDecisionFor(bool nativeCall, Ptr component, Ptr source, Ptr block, Ptr context, Ptr pos, Ptr metadata);
    bool particleDecisionFor(Ptr emitter);
    Decision evaluate(Ptr batchArg, Ptr actor, unsigned pass);
    bool allowSkip(Decision);
};
inline thread_local World *world = nullptr;
} // namespace mobile
