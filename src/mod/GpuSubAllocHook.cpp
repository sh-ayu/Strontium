// Strontium - O(log M) GPU vertex buffer sub-allocator hook.
//
// Hooks the game's vertex sub-allocator alloc (RVA 0x8b9b7e0) and SubAllocHandle scalar deleting
// destructor (RVA 0x8b9e900) in Minecraft.Windows.exe 1.26.60.05.
//
// Vanilla stores free blocks in a sorted std::vector<FreeBlock> (80 bytes/element) at pool+0x10
// and performs O(M) linear best-fit scans + O(M) memmove erase/insert on every alloc/free (~10.7%
// of main thread time on surface). This hook drains pool+0x10 into an external O(log M)
// SubAllocIndex protected by a per-pool outer mutex, stages only the single best-fit block into
// pool+0x10 before calling vanilla alloc, and handles non-reclaiming frees directly in O(log M).
// All 4 MB backing buffer allocations, GPU uploads, and full-buffer reclaims remain 100% vanilla.

#include "core/SubAllocIndex.hpp"
#include "mod/GameBuild.hpp"
#include "mod/Runtime.hpp"

#include <ll/api/memory/Hook.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xmmintrin.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace sr {
namespace {

struct Build {
    int patch; // 1.26.<patch>
    std::uintptr_t allocRva;
    std::uintptr_t freeRva;
    std::uintptr_t allocSizeCalcRva;
    std::uintptr_t freeUsedBytesRva;
    std::uintptr_t freeDeleteCallRva;
    std::uintptr_t handleVtableRva;
    std::uintptr_t operatorDeleteRva;
    std::array<unsigned char, 48> freePrologue;
    std::array<unsigned char, 13> freeDeleteCallBytes; // mov edx, 0x60; mov rcx, rsi; call operator delete
};

constexpr std::array kBuilds{
    // 1.26.60.5
    Build{
        .patch = 60,
        .allocRva = 0x8b9b7e0,
        .freeRva = 0x8b9e900,
        .allocSizeCalcRva = 0x8b9b99e,
        .freeUsedBytesRva = 0x8b9ecca,
        .freeDeleteCallRva = 0x8b9edca,
        .handleVtableRva = 0xf375c10,
        .operatorDeleteRva = 0xe934b00,
        .freePrologue = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81,
                         0xEC, 0xA8, 0x00, 0x00, 0x00, 0x48, 0x8D, 0xAC, 0x24, 0x80, 0x00, 0x00, 0x00, 0x48,
                         0xC7, 0x45, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x89, 0xD3, 0x48, 0x89, 0xCE, 0x48, 0x8D,
                         0x05, 0xE1, 0x72, 0x7D, 0x06, 0x48},
        .freeDeleteCallBytes = {0xBA, 0x60, 0x00, 0x00, 0x00, 0x48, 0x89, 0xF1, 0xE8, 0x29, 0x5D, 0xD9, 0x05},
    },
    // 1.26.70.3
    Build{
        .patch = 70,
        .allocRva = 0x4b86a50,
        .freeRva = 0x4b8a680,
        .allocSizeCalcRva = 0x4b86c0e,
        .freeUsedBytesRva = 0x4b8aa4a,
        .freeDeleteCallRva = 0x4b8ab4a,
        .handleVtableRva = 0x104a5750,
        .operatorDeleteRva = 0x100bae10,
        .freePrologue = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81,
                         0xEC, 0xA8, 0x00, 0x00, 0x00, 0x48, 0x8D, 0xAC, 0x24, 0x80, 0x00, 0x00, 0x00, 0x48,
                         0xC7, 0x45, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x89, 0xD3, 0x48, 0x89, 0xCE, 0x48, 0x8D,
                         0x05, 0xA1, 0xB0, 0x91, 0x0B, 0x48},
        .freeDeleteCallBytes = {0xBA, 0x60, 0x00, 0x00, 0x00, 0x48, 0x89, 0xF1, 0xE8, 0xB9, 0x02, 0x53, 0x0B},
    },
};

// The same bytes in every supported build.
constexpr std::array<unsigned char, 48> kAllocPrologue{
    0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53,
    0x48, 0x81, 0xEC, 0x38, 0x02, 0x00, 0x00, 0x48, 0x8D, 0xAC, 0x24, 0x80,
    0x00, 0x00, 0x00, 0x0F, 0x29, 0xB5, 0xA0, 0x01, 0x00, 0x00, 0x48, 0xC7,
    0x85, 0x98, 0x01, 0x00, 0x00, 0xFE, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0xD6};

// movzwl %r14w, %ecx; movl 0x188(%r15), %eax; cmpw %cx, %ax; movl $1, %r12d; cmovnel %eax, %r12d
constexpr std::array<unsigned char, 24> kAllocSizeCalcBytes{
    0x41, 0x0F, 0xB7, 0xCE, 0x41, 0x8B, 0x87, 0x88, 0x01, 0x00, 0x00, 0x66,
    0x39, 0xC8, 0x41, 0xBC, 0x01, 0x00, 0x00, 0x00, 0x44, 0x0F, 0x45, 0xE0};

// movl 0x50(%rsi), %eax; negq %rax; lock addq %rax, 0x78(%r13)
constexpr std::array<unsigned char, 11> kFreeUsedBytes{
    0x8B, 0x46, 0x50, 0x48, 0xF7, 0xD8, 0xF0, 0x49, 0x01, 0x45, 0x78};

using AllocFn = void* (*)(void* req, void* out, void* dst, void* mgr);
using FreeFn = void* (*)(void* self, std::uint32_t flags);
using OperatorDeleteFn = void (*)(void* ptr, std::size_t size);

struct VanillaVec {
    FreeBlockRaw* first;
    FreeBlockRaw* last;
    FreeBlockRaw* end;
};
static_assert(sizeof(VanillaVec) == 24);

struct PoolShadow {
    // Recursive so that if vanilla alloc/free ever destroys another handle on the same pool
    // reentrantly on the same thread, it cannot self-deadlock. Across threads, only 0x8b9b7e0
    // and 0x8b9e900 touch pool+0x28, so lock order is strictly outerMutex -> pool+0x28.
    std::recursive_mutex outerMutex;
    SubAllocIndex        index;
};

void* gAllocOriginal = nullptr;
void* gAllocTarget = nullptr;
void* gFreeOriginal = nullptr;
void* gFreeTarget = nullptr;
void* gHandleVtable = nullptr;
OperatorDeleteFn gOperatorDelete = nullptr;

Build const* gBuild = nullptr;
std::mutex gLifecycleMutex;
bool gAttempted = false;
bool gClosed = true;
std::atomic<bool> gInstalled{false};
std::string gStatus = "not requested";

std::mutex gPoolMapMutex;
std::unordered_map<void*, std::unique_ptr<PoolShadow>> gPoolShadows;

PoolShadow& resolvePoolShadow(void* pool) {
    std::lock_guard lock(gPoolMapMutex);
    auto& ptr = gPoolShadows[pool];
    if (!ptr) ptr = std::make_unique<PoolShadow>();
    return *ptr;
}

PoolShadow& getPoolShadow(void* pool) {
    // gPoolShadows owns separate allocations and never erases entries. A reused
    // pool address still goes through resetShadowIfPoolReused under outerMutex.
    static thread_local PoolLookup<PoolShadow> cache;
    return cache.get(pool, resolvePoolShadow);
}

VanillaVec& poolFreeVec(std::uint8_t* poolBytes) noexcept {
    return *reinterpret_cast<VanillaVec*>(poolBytes + 0x10);
}

void resetShadowIfPoolReused(std::uint8_t const* poolBytes, PoolShadow& shadow) {
    auto const listSize = *reinterpret_cast<std::uint64_t const*>(poolBytes + 0x08);
    auto const totalBytes = *reinterpret_cast<std::uint64_t const*>(poolBytes + 0x80);
    if (listSize == 0 && totalBytes == 0 && !shadow.index.empty()) {
        shadow.index.clear();
    }
}

bool vecSane(VanillaVec const& vec) noexcept {
    if (!vec.first) return vec.last == nullptr && vec.end == nullptr;
    auto const a = reinterpret_cast<std::uintptr_t>(vec.first);
    auto const b = reinterpret_cast<std::uintptr_t>(vec.last);
    auto const c = reinterpret_cast<std::uintptr_t>(vec.end);
    return a <= b && b <= c && ((b - a) % sizeof(FreeBlockRaw) == 0) && ((c - a) % sizeof(FreeBlockRaw) == 0);
}

void drainVanillaVec(std::uint8_t* poolBytes, PoolShadow& shadow) {
    auto& vec = poolFreeVec(poolBytes);
    if (!vecSane(vec) || !vec.first || vec.last <= vec.first) return;
    for (FreeBlockRaw* p = vec.first; p < vec.last; ++p) {
        shadow.index.insertAndCoalesce(*p);
    }
    vec.last = vec.first;
}

void* allocDetour(void* req, void* out, void* dst, void* mgr) {
    InFlight guard;
    auto* const orig = reinterpret_cast<AllocFn>(gAllocOriginal);
    if (!req || !dst || !mgr) return orig(req, out, dst, mgr);

    auto const* dstTargetWrap = *reinterpret_cast<std::uint8_t const* const*>(dst);
    if (!dstTargetWrap || !*reinterpret_cast<void const* const*>(dstTargetWrap + 0x18)) {
        return orig(req, out, dst, mgr);
    }

    auto* const pool = *reinterpret_cast<void* const*>(static_cast<std::uint8_t const*>(mgr) + 0x08);
    if (!pool) return orig(req, out, dst, mgr);

    auto const* reqBytes = static_cast<std::uint8_t const*>(req);
    auto const* dataFirst = *reinterpret_cast<std::uint8_t const* const*>(reqBytes + 0x00);
    auto const* dataLast = *reinterpret_cast<std::uint8_t const* const*>(reqBytes + 0x08);
    std::uint16_t const stride = *reinterpret_cast<std::uint16_t const*>(reqBytes + 0xC0);
    auto const firstAddr = reinterpret_cast<std::uintptr_t>(dataFirst);
    auto const lastAddr = reinterpret_cast<std::uintptr_t>(dataLast);
    if (lastAddr <= firstAddr || stride == 0 || (lastAddr - firstAddr) > 0x7fffffffULL) {
        return orig(req, out, dst, mgr);
    }

    auto* const poolBytes = static_cast<std::uint8_t*>(pool);
    auto& shadow = getPoolShadow(pool);
    std::lock_guard lock(shadow.outerMutex);

    resetShadowIfPoolReused(poolBytes, shadow);
    auto& vec = poolFreeVec(poolBytes);
    if (!vecSane(vec)) {
        return orig(req, out, dst, mgr);
    }
    drainVanillaVec(poolBytes, shadow);

    std::size_t const capacity = (vec.first && vec.end > vec.first) ? static_cast<std::size_t>(vec.end - vec.first) : 0;
    if (capacity == 0) {
        // First allocation on this pool: let vanilla allocate the vector's backing storage.
        void* res = orig(req, out, dst, mgr);
        drainVanillaVec(poolBytes, shadow);
        runtime().counters.gpuAllocMisses.add(1);
        return res;
    }

    // Compute allocSize identically to vanilla (0x148b9b99b..0x148b9ba0d), guarded against overflow.
    std::uint64_t const dataSize = static_cast<std::uint64_t>(lastAddr - firstAddr);
    std::uint32_t const poolStride = *reinterpret_cast<std::uint32_t const*>(poolBytes + 0x188);
    std::uint16_t const extra =
        (static_cast<std::uint16_t>(poolStride) == stride) ? 1 : static_cast<std::uint16_t>(poolStride);
    std::uint64_t const vertexCount = dataSize / static_cast<std::uint64_t>(stride);
    std::uint64_t const allocSize64 = (vertexCount + static_cast<std::uint64_t>(extra)) * static_cast<std::uint64_t>(stride);
    if (allocSize64 == 0 || allocSize64 > 0xffffffffULL) {
        void* res = orig(req, out, dst, mgr);
        drainVanillaVec(poolBytes, shadow);
        return res;
    }
    std::uint32_t const allocSize = static_cast<std::uint32_t>(allocSize64);

    FreeBlockRaw chosen{};
    bool const hit = shadow.index.tryPopBestFit(allocSize, chosen);
    if (hit) {
        vec.first[0] = chosen;
        vec.last = vec.first + 1;
        runtime().counters.gpuAllocHits.add(1);
    } else {
        runtime().counters.gpuAllocMisses.add(1);
    }

    void* res = orig(req, out, dst, mgr);
    drainVanillaVec(poolBytes, shadow);
    return res;
}

void* freeDetour(void* self, std::uint32_t flags) {
    InFlight guard;
    auto* const orig = reinterpret_cast<FreeFn>(gFreeOriginal);
    if (!self) return orig(self, flags);

    auto* const selfBytes = static_cast<std::uint8_t*>(self);
    std::uint64_t const backingAddr = *reinterpret_cast<std::uint64_t const*>(selfBytes + 0x08);
    void* const pool = *reinterpret_cast<void* const*>(selfBytes + 0x58);
    if (backingAddr == 0 || !pool) return orig(self, flags);

    // Overlap fetching the backing size with pool lookup and locking. Do not
    // read or modify any resource before taking its normal lock.
    auto& rt = runtime();
    auto const* settings = rt.settings.load(std::memory_order_acquire);
    if (settings && settings->active && settings->config.system.prefetchBacking
        && settings->config.system.fastGpuSubAllocator && !rt.bypass.load(std::memory_order_relaxed)) {
        _mm_prefetch(reinterpret_cast<char const*>(backingAddr + 0x38), _MM_HINT_T0);
    }

    auto* const poolBytes = static_cast<std::uint8_t*>(pool);
    auto& shadow = getPoolShadow(pool);

    {
        std::lock_guard lock(shadow.outerMutex);
        resetShadowIfPoolReused(poolBytes, shadow);
        auto& vec = poolFreeVec(poolBytes);
        if (!vecSane(vec)) {
            return orig(self, flags);
        }
        drainVanillaVec(poolBytes, shadow);

        FreeBlockRaw freed{};
        std::memcpy(&freed, selfBytes + 0x08, sizeof freed);
        auto const* backingBytes = reinterpret_cast<std::uint8_t const*>(backingAddr);
        std::uint64_t const totalSize = *reinterpret_cast<std::uint64_t const*>(backingBytes + 0x38);

        std::size_t const capacity =
            (vec.first && vec.end > vec.first) ? static_cast<std::size_t>(vec.end - vec.first) : 0;

        FreeBlockRaw neighbors[2]{};
        std::size_t neighborCount = 0;
        if (shadow.index.releaseOrStage(freed, totalSize, neighbors, neighborCount, capacity)) {
            // Stage the 0..2 adjacent blocks into pool+0x10 so vanilla performs the full buffer
            // destruction / recycle pool return and std::list unlink.
            for (std::size_t i = 0; i < neighborCount; ++i) {
                vec.first[i] = neighbors[i];
            }
            vec.last = vec.first + neighborCount;
            runtime().counters.gpuFreeReclaim.add(1);
            void* res = orig(self, flags);
            drainVanillaVec(poolBytes, shadow);
            return res;
        }

        // Fast path (~99.9% of frees): O(log M) insert + coalesce without any memmove.
        std::uint32_t const allocSize = *reinterpret_cast<std::uint32_t const*>(selfBytes + 0x50);
        InterlockedExchangeAdd64(
            reinterpret_cast<volatile LONG64*>(poolBytes + 0x78),
            -static_cast<LONG64>(allocSize)
        );
        *reinterpret_cast<void**>(selfBytes) = gHandleVtable;
        runtime().counters.gpuFreeFast.add(1);
    }

    if ((flags & 1u) != 0) {
        gOperatorDelete(self, 0x60);
    }
    return self;
}

bool readable(std::uintptr_t address, std::size_t size) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void const*>(address), &info, sizeof info)) return false;
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    auto const base = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
    if (address < base) return false;
    std::size_t const offset = static_cast<std::size_t>(address - base);
    return offset <= info.RegionSize && size <= info.RegionSize - offset;
}

template <std::size_t N>
bool matches(std::uintptr_t exe, std::uintptr_t imageSize, std::uintptr_t rva, std::array<unsigned char, N> const& bytes) {
    if (rva > imageSize || N > imageSize - rva || !readable(exe + rva, N)) return false;
    return std::memcmp(reinterpret_cast<void const*>(exe + rva), bytes.data(), N) == 0;
}

std::string validate(std::uintptr_t exe) {
    gBuild = findGameBuild(kBuilds);
    if (!gBuild) return unsupportedGameBuild();
    auto const& b = *gBuild;
    if (!exe || !readable(exe, sizeof(IMAGE_DOS_HEADER))) return "disabled: exe header unreadable";
    auto const* dos = reinterpret_cast<IMAGE_DOS_HEADER const*>(exe);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) return "disabled: invalid DOS header";
    auto const ntAddr = exe + static_cast<std::uintptr_t>(dos->e_lfanew);
    if (!readable(ntAddr, sizeof(IMAGE_NT_HEADERS64))) return "disabled: NT header unreadable";
    auto const* nt = reinterpret_cast<IMAGE_NT_HEADERS64 const*>(ntAddr);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return "disabled: invalid NT header";
    std::uintptr_t const size = nt->OptionalHeader.SizeOfImage;
    if (!matches(exe, size, b.allocRva, kAllocPrologue)) {
        return "disabled: suballoc alloc prologue differs";
    }
    if (!matches(exe, size, b.freeRva, b.freePrologue)) {
        return "disabled: suballoc free prologue differs";
    }
    if (!matches(exe, size, b.allocSizeCalcRva, kAllocSizeCalcBytes)) {
        return "disabled: suballoc size calculation differs";
    }
    if (!matches(exe, size, b.freeUsedBytesRva, kFreeUsedBytes)) {
        return "disabled: suballoc usedBytes offset differs";
    }
    if (!matches(exe, size, b.freeDeleteCallRva, b.freeDeleteCallBytes)) {
        return "disabled: suballoc delete call differs";
    }
    if (b.handleVtableRva >= size || b.operatorDeleteRva >= size) {
        return "disabled: suballoc helper RVA out of range";
    }
    return {};
}

} // namespace

void ensureGpuSubAllocHook() {
    std::lock_guard lock(gLifecycleMutex);
    if (gAttempted || gClosed) return;
    gAttempted = true;
    auto const exe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (auto problem = validate(exe); !problem.empty()) {
        gStatus = std::move(problem);
        return;
    }
    gHandleVtable = reinterpret_cast<void*>(exe + gBuild->handleVtableRva);
    gOperatorDelete = reinterpret_cast<OperatorDeleteFn>(exe + gBuild->operatorDeleteRva);
    gAllocTarget = reinterpret_cast<void*>(exe + gBuild->allocRva);
    gFreeTarget = reinterpret_cast<void*>(exe + gBuild->freeRva);

    if (ll::memory::hook(gAllocTarget, reinterpret_cast<void*>(&allocDetour), &gAllocOriginal,
                         ll::memory::HookPriority::Normal) != 0) {
        gStatus = "disabled: alloc hook failed";
        gAllocTarget = nullptr;
        gFreeTarget = nullptr;
        return;
    }
    if (ll::memory::hook(gFreeTarget, reinterpret_cast<void*>(&freeDetour), &gFreeOriginal,
                         ll::memory::HookPriority::Normal) != 0) {
        ll::memory::unhook(gAllocTarget, reinterpret_cast<void*>(&allocDetour));
        gAllocTarget = nullptr;
        gFreeTarget = nullptr;
        gStatus = "disabled: free hook failed";
        return;
    }
    gInstalled.store(true, std::memory_order_release);
    gStatus = "active (O(log M) vertex pool, bytes and version verified)";
}

void allowGpuSubAllocHook() {
    std::lock_guard lock(gLifecycleMutex);
    gClosed = false;
    if (!gInstalled.load()) {
        gAttempted = false;
        gStatus = "not requested";
    }
}

bool uninstallGpuSubAllocHook() {
    std::lock_guard lock(gLifecycleMutex);
    gClosed = true;
    if (!gInstalled.load()) return true;
    // Keep hooks installed if any shadow index still owns free blocks so vanilla never loses
    // visibility of them on live reload; on process shutdown this is harmless.
    {
        std::lock_guard mapLock(gPoolMapMutex);
        for (auto const& [pool, shadow] : gPoolShadows) {
            std::lock_guard poolLock(shadow->outerMutex);
            if (!shadow->index.empty()) {
                gStatus = "kept active (shadow index non-empty)";
                return false;
            }
        }
    }
    bool ok = ll::memory::unhook(gFreeTarget, reinterpret_cast<void*>(&freeDetour));
    ok = ll::memory::unhook(gAllocTarget, reinterpret_cast<void*>(&allocDetour)) && ok;
    if (!ok) {
        gStatus = "unhook failed";
        return false;
    }
    gInstalled.store(false);
    gAllocTarget = nullptr;
    gFreeTarget = nullptr;
    gStatus = "not requested";
    return true;
}

bool gpuSubAllocHookInstalled() { return gInstalled.load(std::memory_order_acquire); }

std::string gpuSubAllocHookStatus() {
    std::lock_guard lock(gLifecycleMutex);
    return gStatus;
}

} // namespace sr
