// Strontium - optional terrain sub-chunk culling (vertical & distance) in queueChunk.
//
// Hooks LevelRendererCamera::queueChunk (RVA 0x537dde0 in Minecraft.Windows.exe 1.26.60.05) on
// first use when terrain.maxVerticalDelta > 0 or terrain.maxDistance > 0. Returning early from
// queueChunk matches how the game skips unready sub-chunks (void return, no caller state).

#include "core/TerrainCull.hpp"
#include "mod/GameBuild.hpp"
#include "mod/Runtime.hpp"
#include "mod/LLCompat.h"

#include <ll/api/memory/Hook.h>
#include <mc/client/renderer/game/LevelRendererCamera.h>
#include <mc/deps/minecraft_renderer/game/TerrainLayer.h>
#include <mc/deps/minecraft_renderer/game/TerrainLayerLOD.h>
#include <mc/deps/minecraft_renderer/game/TerrainLayers.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

using llcompat::raw;

namespace sr {
namespace {

struct Build {
    int patch; // 1.26.<patch>
    std::uintptr_t queueChunkRva;
    std::array<unsigned char, 42> queueChunkPrologue;
    std::uintptr_t addToQueueRva;
    std::array<unsigned char, 32> addToQueuePrologue; // _addToRenderChunkQueue, verifies 6th arg rci at [rsp+0xE8]
    std::uintptr_t readSharedRva;
    std::uintptr_t readDist2Rva;
    std::uintptr_t readPosRva;
};

constexpr std::array kBuilds{
    // 1.26.60.5
    Build{
        .patch = 60,
        .queueChunkRva = 0x537dde0,
        .queueChunkPrologue = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x80,
                               0x00, 0x00, 0x00, 0x0F, 0x29, 0x7C, 0x24, 0x70, 0x0F, 0x29, 0x74, 0x24, 0x60, 0x48,
                               0x8B, 0x05, 0xBE, 0xA2, 0xF8, 0x0C, 0x48, 0x31, 0xE0, 0x48, 0x89, 0x44, 0x24, 0x58},
        .addToQueueRva = 0x537dad0,
        .addToQueuePrologue = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83,
                               0xEC, 0x78, 0x48, 0x8B, 0x9C, 0x24, 0xE8, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, 0xD1,
                               0xA5, 0xF8, 0x0C, 0x48},
        .readSharedRva = 0x537de0a,
        .readDist2Rva = 0x537dfca,
        .readPosRva = 0x537df9b,
    },
    // 1.26.70.3
    Build{
        .patch = 70,
        .queueChunkRva = 0x5d147d0,
        .queueChunkPrologue = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x80,
                               0x00, 0x00, 0x00, 0x0F, 0x29, 0x7C, 0x24, 0x70, 0x0F, 0x29, 0x74, 0x24, 0x60, 0x48,
                               0x8B, 0x05, 0x8E, 0x0A, 0xBB, 0x0D, 0x48, 0x31, 0xE0, 0x48, 0x89, 0x44, 0x24, 0x58},
        .addToQueueRva = 0x5d143c0,
        .addToQueuePrologue = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83,
                               0xEC, 0x78, 0x48, 0x8B, 0xB4, 0x24, 0xE8, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, 0xA1,
                               0x0E, 0xBB, 0x0D, 0x48},
        .readSharedRva = 0x5d147fa,
        .readDist2Rva = 0x5d149bd,
        .readPosRva = 0x5d1498b,
    },
};

// Field offsets the detour relies on; the same instructions in every supported build.
// mov rbx, [r8+0x10]; test rbx, rbx (RenderChunkInstanced::mRenderChunkShared)
constexpr std::array<unsigned char, 7> kReadSharedBytes{0x49, 0x8B, 0x58, 0x10, 0x48, 0x85, 0xDB};
// movss xmm0, [r12] (RenderChunkInstanced::mDistanceFromCamera2)
constexpr std::array<unsigned char, 6> kReadDist2Bytes{0xF3, 0x41, 0x0F, 0x10, 0x04, 0x24};
// mov ecx, [rbx+0x1c]; mov r8, [rbx+0x14]; mov [rsp+0x48], r8 (RenderChunkShared BlockPos at +0x14)
constexpr std::array<unsigned char, 11> kReadPosBytes{0x8B, 0x4B, 0x1C, 0x4C, 0x8B, 0x43, 0x14, 0x4C, 0x89, 0x44, 0x24};

using QueueChunkFn = void (*)(void* camera, void* collection, void const* rci, float farDistance2, float currentTime,
                              void const* baseVariation, void const* fadeVariation);
using AddToQueueFn = void (*)(void* camera, void* collection, void const* terrainVariationMgr,
                              TerrainLayer const* layer, TerrainLayerLOD layerLOD, void const* rci,
                              std::uint64_t chunkIdx, BlockPos const* chunkPos);

void* gOriginal = nullptr;
void* gTarget = nullptr;
void* gAddOriginal = nullptr;
void* gAddTarget = nullptr;
std::uint64_t gAlphaId = 0;
std::uint64_t gAlphaSeasonsId = 0;
std::uint64_t gAlphaSingleSideId = 0;
Build const* gBuild = nullptr;
std::mutex gMutex;
bool gAttempted = false;
bool gClosed = true;
std::atomic<bool> gInstalled{false};
std::string gStatus = "not requested";

void detour(void* camera, void* collection, void const* rci, float farDistance2, float currentTime,
            void const* baseVariation, void const* fadeVariation) {
    InFlight guard;
    auto& rt = runtime();
    auto const* settings = rt.settings.load(std::memory_order_acquire);
    if (settings && settings->active && !rt.bypass.load(std::memory_order_relaxed) && rci && camera) {
        int const maxVert = settings->config.terrain.maxVerticalDelta;
        int const maxBelow = settings->config.terrain.maxBelowDepth;
        int const maxDist = settings->config.terrain.maxDistance;
        if (maxVert > 0 || maxBelow > 0 || maxDist > 0) {
            auto const* rciBytes = static_cast<std::uint8_t const*>(rci);
            auto const* shared = *reinterpret_cast<std::uint8_t const* const*>(rciBytes + 0x10);
            if (shared) {
                rt.counters.terrainChunksTotal.add(1);
                std::int32_t chunkPosY = 0;
                std::memcpy(&chunkPosY, shared + 0x18, sizeof chunkPosY); // BlockPos.y at shared + 0x14 + 4
                float const dist2 = *reinterpret_cast<float const*>(rciBytes);
                double const eyeY = static_cast<double>(
                    raw(static_cast<LevelRendererCamera const*>(camera)->mCameraPos).y
                );
                auto const reason = decideTerrainSubChunk(chunkPosY, eyeY, dist2, maxVert, maxBelow, maxDist);
                if (reason == TerrainCullReason::Vertical) {
                    rt.counters.terrainSkippedVertical.add(1);
                    return;
                }
                if (reason == TerrainCullReason::Distance) {
                    rt.counters.terrainSkippedDistance.add(1);
                    return;
                }
            }
        }
    }
    reinterpret_cast<QueueChunkFn>(gOriginal)(camera, collection, rci, farDistance2, currentTime, baseVariation,
                                              fadeVariation);
}

void addToQueueDetour(void* camera, void* collection, void const* terrainVariationMgr, TerrainLayer const* layer,
                      TerrainLayerLOD layerLOD, void const* rci, std::uint64_t chunkIdx, BlockPos const* chunkPos) {
    InFlight guard;
    auto& rt = runtime();
    auto const* settings = rt.settings.load(std::memory_order_acquire);
    if (settings && settings->active && !rt.bypass.load(std::memory_order_relaxed) && layer && rci) {
        int const foliageDist = settings->config.terrain.foliageDistance;
        if (foliageDist > 0) {
            std::uint64_t const id = layer->id;
            bool const isFoliage = (id == gAlphaId || id == gAlphaSeasonsId || id == gAlphaSingleSideId);
            if (isFoliage) {
                float const dist2 = *reinterpret_cast<float const*>(rci);
                if (shouldCullFoliageLayer(true, dist2, foliageDist)) {
                    rt.counters.terrainSkippedFoliage.add(1);
                    return;
                }
            }
        }
    }
    reinterpret_cast<AddToQueueFn>(gAddOriginal)(camera, collection, terrainVariationMgr, layer, layerLOD, rci,
                                                 chunkIdx, chunkPos);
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
    if (!matches(exe, size, b.queueChunkRva, b.queueChunkPrologue)) {
        if (b.queueChunkRva + b.queueChunkPrologue.size() > size
            || !readable(exe + b.queueChunkRva, b.queueChunkPrologue.size())) {
            return "disabled: queueChunk address unreadable";
        }
        auto const* code = reinterpret_cast<unsigned char const*>(exe + b.queueChunkRva);
        if (code[0] == 0xE9) {
            return "disabled: another mod already hooks queueChunk";
        }
        char first[8];
        std::snprintf(first, sizeof first, "%02X %02X", code[0], code[1]);
        return std::string("disabled: queueChunk prologue differs (starts ") + first + ")";
    }
    if (!matches(exe, size, b.addToQueueRva, b.addToQueuePrologue)) {
        return "disabled: _addToRenderChunkQueue prologue differs";
    }
    if (!matches(exe, size, b.readSharedRva, kReadSharedBytes)) return "disabled: shared pointer offset differs";
    if (!matches(exe, size, b.readDist2Rva, kReadDist2Bytes)) return "disabled: distance offset differs";
    if (!matches(exe, size, b.readPosRva, kReadPosBytes)) return "disabled: chunk position offset differs";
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
    gAlphaId = TerrainLayers::Alpha().id;
    gAlphaSeasonsId = TerrainLayers::AlphaSeasons().id;
    gAlphaSingleSideId = TerrainLayers::AlphaSingleSide().id;
    gTarget = reinterpret_cast<void*>(exe + gBuild->queueChunkRva);
    if (ll::memory::hook(gTarget, reinterpret_cast<void*>(&detour), &gOriginal, ll::memory::HookPriority::Normal) != 0) {
        gStatus = "disabled: hook failed";
        gTarget = nullptr;
        return;
    }
    gAddTarget = reinterpret_cast<void*>(exe + gBuild->addToQueueRva);
    if (ll::memory::hook(gAddTarget, reinterpret_cast<void*>(&addToQueueDetour), &gAddOriginal,
                         ll::memory::HookPriority::Normal) != 0) {
        ll::memory::unhook(gTarget, reinterpret_cast<void*>(&detour));
        gTarget = nullptr;
        gAddTarget = nullptr;
        gStatus = "disabled: foliage hook failed";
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
    bool ok = ll::memory::unhook(gAddTarget, reinterpret_cast<void*>(&addToQueueDetour));
    ok = ll::memory::unhook(gTarget, reinterpret_cast<void*>(&detour)) && ok;
    if (!ok) {
        gStatus = "unhook failed";
        return false;
    }
    gInstalled.store(false);
    gTarget = nullptr;
    gAddTarget = nullptr;
    gStatus = "not requested";
    return true;
}

bool terrainQueueHookInstalled() { return gInstalled.load(std::memory_order_acquire); }

std::string terrainQueueHookStatus() {
    std::lock_guard lock(gMutex);
    return gStatus;
}

} // namespace sr
