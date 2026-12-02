// Strontium - Vibrant Visuals terrain shadow distance limiting hook.
//
// Hooks LevelRendererCamera::queueChunk (RVA 0x537dde0 in Minecraft.Windows.exe 1.26.60.05) on the
// game thread. Beyond terrain.shadowChunkDistance blocks:
//  - Shadow-only sub-chunks (only bits 1..2 set in RenderChunkShared::mVisibleCameraSet) return
//    early without queueing.
//  - Player-visible sub-chunks that also have shadow bits set temporarily clear bits 1..2 on
//    RenderChunkShared::mVisibleCameraSet across the call to original queueChunk and restore the
//    original byte via RAII immediately on return.

#include "core/TerrainQueue.hpp"
#include "mod/Runtime.hpp"

#include <ll/api/Versions.h>
#include <ll/api/memory/Hook.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace sr {
namespace {

// Minecraft.Windows.exe 1.26.60.05 RVAs.
constexpr std::uintptr_t kQueueChunkRva = 0x537dde0;
constexpr std::uintptr_t kReadSharedRva = 0x537de0a;
constexpr std::uintptr_t kReadDist2Rva = 0x537dfca;
constexpr std::uintptr_t kReadCamMaskRva = 0x537db90;

constexpr unsigned char kQueueChunkPrologue[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x80,
    0x00, 0x00, 0x00, 0x0F, 0x29, 0x7C, 0x24, 0x70, 0x0F, 0x29, 0x74, 0x24, 0x60, 0x48,
    0x8B, 0x05, 0xBE, 0xA2, 0xF8, 0x0C, 0x48, 0x31, 0xE0, 0x48, 0x89, 0x44, 0x24, 0x58};
// mov rbx, [r8+0x10]; test rbx, rbx (RenderChunkInstanced::mRenderChunkShared)
constexpr unsigned char kReadSharedBytes[] = {0x49, 0x8B, 0x58, 0x10, 0x48, 0x85, 0xDB};
// movss xmm0, [r12] (RenderChunkInstanced::mDistanceFromCamera2)
constexpr unsigned char kReadDist2Bytes[] = {0xF3, 0x41, 0x0F, 0x10, 0x04, 0x24};
// mov rax, [rbx+0x10]; movzx r13d, byte ptr [rax+0x3f] (RenderChunkShared::mVisibleCameraSet)
constexpr unsigned char kReadCamMaskBytes[] = {0x48, 0x8B, 0x43, 0x10, 0x44, 0x0F, 0xB6, 0x68, 0x3F};

using QueueChunkFn = void (*)(void* camera, void* collection, void const* rci, float farDistance2, float currentTime,
                              void const* baseVariation, void const* fadeVariation);

void* gOriginal = nullptr;
void* gTarget = nullptr;
std::mutex gMutex;
bool gAttempted = false;
bool gClosed = true;
std::atomic<bool> gInstalled{false};
std::string gStatus = "not requested";

struct ScopedMaskRestore {
    std::uint8_t* slot;
    std::uint8_t original;
    ScopedMaskRestore(std::uint8_t* p, std::uint8_t orig, std::uint8_t masked) noexcept : slot(p), original(orig) {
        *slot = masked;
    }
    ~ScopedMaskRestore() noexcept { *slot = original; }
    ScopedMaskRestore(ScopedMaskRestore const&) = delete;
    ScopedMaskRestore& operator=(ScopedMaskRestore const&) = delete;
};

void detour(void* camera, void* collection, void const* rci, float farDistance2, float currentTime,
            void const* baseVariation, void const* fadeVariation) {
    InFlight guard;
    auto& rt = runtime();
    auto const* settings = rt.settings.load(std::memory_order_acquire);
    if (settings && settings->active && !rt.bypass.load(std::memory_order_relaxed)
        && settings->config.terrain.limitShadowChunks && rci
        && rt.gameThread.load(std::memory_order_relaxed) == std::this_thread::get_id()) {
        auto const* rciBytes = static_cast<std::uint8_t const*>(rci);
        auto* shared = *reinterpret_cast<std::uint8_t* const*>(rciBytes + 0x10);
        if (shared) {
            std::uint8_t const mask = shared[0x3f];
            float const dist2 = *reinterpret_cast<float const*>(rciBytes);
            rt.counters.terrainChunksTotal.add(1);
            if ((mask & kPlayerCameraBit) != 0) {
                rt.counters.terrainChunksPlayer.add(1);
            } else if (mask != 0 && (mask & ~kShadowCameraBits) == 0) {
                rt.counters.terrainChunksShadowOnly.add(1);
            }
            auto const action = classifyShadowChunk(mask, dist2, settings->config.terrain.shadowChunkDistance);
            if (action == ShadowChunkAction::Skip) {
                rt.counters.terrainChunksSkipped.add(1);
                return;
            }
            if (action == ShadowChunkAction::StripShadowBits) {
                rt.counters.terrainShadowStripped.add(1);
                ScopedMaskRestore restore(shared + 0x3f, mask, static_cast<std::uint8_t>(mask & ~kShadowCameraBits));
                reinterpret_cast<QueueChunkFn>(gOriginal)(camera, collection, rci, farDistance2, currentTime,
                                                          baseVariation, fadeVariation);
                return;
            }
        }
    }
    reinterpret_cast<QueueChunkFn>(gOriginal)(camera, collection, rci, farDistance2, currentTime, baseVariation,
                                              fadeVariation);
}

bool readable(std::uintptr_t address, std::size_t size) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void const*>(address), &info, sizeof info)) return false;
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    return address + size <= reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
}

template <std::size_t N>
bool matches(std::uintptr_t exe, std::uintptr_t imageSize, std::uintptr_t rva, unsigned char const (&bytes)[N]) {
    if (rva + N > imageSize || !readable(exe + rva, N)) return false;
    return std::memcmp(reinterpret_cast<void const*>(exe + rva), bytes, N) == 0;
}

std::string validate(std::uintptr_t exe) {
    auto const version = ll::getGameVersion();
    if (version.major != 1 || version.minor != 26 || version.patch != 60)
        return "disabled: game version " + version.to_string() + " is not 1.26.60";
    auto const* dos = reinterpret_cast<IMAGE_DOS_HEADER const*>(exe);
    auto const* nt = reinterpret_cast<IMAGE_NT_HEADERS64 const*>(exe + dos->e_lfanew);
    std::uintptr_t const size = nt->OptionalHeader.SizeOfImage;
    if (!matches(exe, size, kQueueChunkRva, kQueueChunkPrologue)) {
        if (kQueueChunkRva + sizeof kQueueChunkPrologue > size
            || !readable(exe + kQueueChunkRva, sizeof kQueueChunkPrologue)) {
            return "disabled: queueChunk address unreadable";
        }
        auto const* code = reinterpret_cast<unsigned char const*>(exe + kQueueChunkRva);
        if (code[0] == 0xE9) {
            return "disabled: another mod already hooks queueChunk";
        }
        char first[8];
        std::snprintf(first, sizeof first, "%02X %02X", code[0], code[1]);
        return std::string("disabled: queueChunk prologue differs (starts ") + first + ")";
    }
    if (!matches(exe, size, kReadSharedRva, kReadSharedBytes)) return "disabled: shared pointer offset differs";
    if (!matches(exe, size, kReadDist2Rva, kReadDist2Bytes)) return "disabled: distance offset differs";
    if (!matches(exe, size, kReadCamMaskRva, kReadCamMaskBytes)) return "disabled: camera mask offset differs";
    return {};
}

} // namespace

void ensureTerrainQueueHook() {
    std::lock_guard lock(gMutex);
    if (gAttempted || gClosed) return;
    gAttempted = true;
    auto const exe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (auto problem = validate(exe); !problem.empty()) {
        gStatus = std::move(problem);
        return;
    }
    gTarget = reinterpret_cast<void*>(exe + kQueueChunkRva);
    if (ll::memory::hook(gTarget, reinterpret_cast<void*>(&detour), &gOriginal, ll::memory::HookPriority::Normal) != 0) {
        gStatus = "disabled: hook failed";
        gTarget = nullptr;
        return;
    }
    gInstalled.store(true, std::memory_order_release);
    gStatus = "active (bytes and version verified)";
}

void allowTerrainQueueHook() {
    std::lock_guard lock(gMutex);
    gClosed = false;
    if (!gInstalled.load()) {
        gAttempted = false;
        gStatus = "not requested";
    }
}

bool uninstallTerrainQueueHook() {
    std::lock_guard lock(gMutex);
    gClosed = true;
    if (!gInstalled.load()) return true;
    if (!ll::memory::unhook(gTarget, reinterpret_cast<void*>(&detour))) {
        gStatus = "unhook failed";
        return false;
    }
    gInstalled.store(false);
    gTarget = nullptr;
    gStatus = "not requested";
    return true;
}

bool terrainQueueHookInstalled() { return gInstalled.load(std::memory_order_acquire); }

std::string terrainQueueHookStatus() {
    std::lock_guard lock(gMutex);
    return gStatus;
}

} // namespace sr
