// Strontium - fast LevelRendererCamera::queueChunk replacement.
//
// In Minecraft.Windows.exe 1.26.60.05, LevelRendererCamera::queueChunk (RVA 0x537dde0) calls
// _addToRenderChunkQueue (RVA 0x537dad0) 10 times for far chunks and 17 times for near chunks,
// even though most terrain layers in a chunk are empty. Each call builds a stack frame with a
// security cookie, calls RenderChunkSorter::getRangeIndices (RVA 0x6b0d1d0, indirect jump table),
// and for non-empty layers does a std::map red-black tree lookup in
// TerrainMaterialVariationManager::getMaterial (RVA 0x5ac9680) followed by a second
// getRangeIndices() inside RenderChunkInstanced::createLayerRenderObject (RVA 0x792adc0).
//
// This hook inlines the empty-layer checks, caches getMaterial() in a 2-slot thread-local LUT
// keyed on (varMgr, mapHead, mapRoot, mapSize), and writes the exact same 40-byte
// ChunkLayerRenderObject entries into ChunkRenderObjectCollection (delegating vector reallocation
// to the game's own helper at RVA 0x38392c0).
//
// Guarded by game version (1.26.60) and exact byte verification at every referenced RVA.

#include "core/TerrainQueue.hpp"
#include "mod/Runtime.hpp"

#include <ll/api/Versions.h>
#include <ll/api/memory/Hook.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace sr {
namespace {

// Minecraft.Windows.exe 1.26.60.05 RVAs.
constexpr std::uintptr_t kQueueChunkRva = 0x537dde0;
constexpr std::uintptr_t kQueueChunkAddCallRva = 0x537dfbf;
constexpr std::uintptr_t kAddQueueCheckRva = 0x537db5c;
constexpr std::uintptr_t kAddQueueMaterialCallRva = 0x537dba6;
constexpr std::uintptr_t kAddQueueCreateCallRva = 0x537dbd5;
constexpr std::uintptr_t kAddQueueReallocCallRva = 0x537dc20;
constexpr std::uintptr_t kGetRangeRva = 0x6b0d1d0;
constexpr std::uintptr_t kGetMaterialRva = 0x5ac9680;
constexpr std::uintptr_t kAddToChunkQueueRva = 0x56733b0;
constexpr std::uintptr_t kCheckVBuf1Rva = 0x4def0e0;
constexpr std::uintptr_t kEmplaceReallocRva = 0x38392c0;

// TerrainLayer global constant RVAs indexed by layer ID 0..16.
constexpr std::array<std::uintptr_t, kTerrainLayerCount> kLayerRvas = {
    0xf0a3a40, // 0: terrain_opaque
    0xf0a3b20, // 1: portal_base
    0xf0a3b80, // 2: barrier
    0xf0a3ba0, // 3: light
    0xf0a3bc0, // 4: structure_void
    0xf0a3a60, // 5: terrain_opaque_seasons
    0xf0a3be0, // 6: terrain_doubleside
    0xf0a3c00, // 7: terrain_alpha
    0xf0a3aa0, // 8: terrain_alpha_single_side
    0xf0a3a80, // 9: terrain_alpha_seasons
    0xf0a3b00, // 10: terrain_blend (sorted)
    0xf0a3b60, // 11: terrain_deferred_water (sorted)
    0xf0a3b40, // 12: terrain_ray_traced_water
    0xf0a3c20, // 13: light_source
    0xf0a3ac0, // 14: terrain_opaque_shifts
    0xf0a3c40, // 15: terrain_alpha_shifts
    0xf0a3ae0, // 16: terrain_alpha_single_side_shifts
};

// Exact verification bytes extracted from Minecraft.Windows.exe 1.26.60.05.
constexpr unsigned char kQueueChunkPrologue[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x80,
    0x00, 0x00, 0x00, 0x0F, 0x29, 0x7C, 0x24, 0x70, 0x0F, 0x29, 0x74, 0x24, 0x60, 0x48,
    0x8B, 0x05, 0xBE, 0xA2, 0xF8, 0x0C, 0x48, 0x31, 0xE0, 0x48, 0x89, 0x44, 0x24, 0x58};
constexpr unsigned char kQueueChunkAddCall[] = {
    0x49, 0x89, 0xF8, 0xE8, 0xE9, 0x53, 0x2F, 0x00, 0x48, 0x89, 0xC7,
    0xF3, 0x41, 0x0F, 0x10, 0x04, 0x24, 0x0F, 0x2E, 0xC7, 0x0F};
constexpr unsigned char kAddQueueCheck[] = {
    0xE8, 0x6F, 0xF6, 0x78, 0x01, 0x49, 0x89, 0xC4, 0x48, 0xC1,
    0xE8, 0x20, 0x0F, 0x84, 0xBC, 0x00, 0x00, 0x00, 0x48, 0x8B};
constexpr unsigned char kAddQueueMaterialCall[] = {0xE8, 0xD5, 0xBA, 0x74, 0x00};
constexpr unsigned char kAddQueueCreateCall[] = {0xE8, 0xE6, 0xD1, 0x5A, 0x02};
constexpr unsigned char kAddQueueReallocCall[] = {0x4C, 0x8D, 0x44, 0x24, 0x48, 0xE8, 0x96, 0xB6, 0x4B, 0xFE};
constexpr unsigned char kGetRangePrologue[] = {
    0x4C, 0x8B, 0x11, 0x48, 0x8B, 0x02, 0x45, 0x84, 0xC0, 0x74, 0x3A,
    0x31, 0xC9, 0x48, 0x83, 0xF8, 0x10, 0x0F, 0x87, 0x96, 0x00};
constexpr unsigned char kGetMaterialPrologue[] = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x12, 0x4C, 0x8B,
    0x49, 0x78, 0x49, 0x8B, 0x49, 0x08, 0x44, 0x0F, 0xB6, 0x51, 0x19};

struct BlockPosRaw {
    std::int32_t x;
    std::int32_t y;
    std::int32_t z;
};
static_assert(sizeof(BlockPosRaw) == 12);

struct RawLayerVector {
    ChunkLayerRenderObject* begin;
    ChunkLayerRenderObject* end;
    ChunkLayerRenderObject* cap;
};
static_assert(sizeof(RawLayerVector) == 24);

using QueueChunkFn = void (*)(void* camera, void* collection, void const* rci, float farDistance2, float currentTime,
                              void const* baseVariation, void const* fadeVariation);
using AddToChunkQueueFn = std::uint64_t (*)(void* collection, void const* indexBufSlot, void const* vertexBufSlot,
                                            BlockPosRaw const* pos, double fadeParam);
using CheckVBuf1Fn = bool (*)(void const* vbuf);
using GetMaterialFn = void const* (*)(void const* varMgr, void const* layer, std::uint8_t lod);
using EmplaceReallocFn = void (*)(RawLayerVector* vec, ChunkLayerRenderObject* end, ChunkLayerRenderObject const* val);

void* gOriginal = nullptr;
void* gTarget = nullptr;
AddToChunkQueueFn gAddToChunkQueue = nullptr;
CheckVBuf1Fn gCheckVBuf1 = nullptr;
GetMaterialFn gGetMaterial = nullptr;
EmplaceReallocFn gEmplaceRealloc = nullptr;
std::array<void const*, kTerrainLayerCount> gLayerPtrs{};

std::mutex gMutex;
bool gAttempted = false;
bool gClosed = true;
std::atomic<bool> gInstalled{false};
std::string gStatus = "not requested";

thread_local MaterialLutCache tMaterialCache;

template <std::size_t N>
void emitLayers(
    std::array<std::uint8_t, N> const& layers,
    void* collection,
    std::uint64_t chunkIdx,
    void const* varMgr,
    MaterialLutCache::Key const& matKey,
    IndexRange const* unsortedRanges,
    IndexRange const* sortedRanges,
    bool lowLod,
    bool flag40,
    bool hasSortedIndices,
    std::uint32_t visibleCameraMask,
    std::size_t sortedBucket,
    std::uint64_t& emittedCount
) {
    auto* collBytes = static_cast<std::uint8_t*>(collection);
    for (std::uint8_t const layerByte : layers) {
        std::size_t const layerId = layerByte;
        bool const sortedLayer = isSortedTerrainLayer(layerId);
        IndexRange const* primaryRanges = (hasSortedIndices && !sortedLayer) ? unsortedRanges : sortedRanges;
        if (!primaryRanges) continue;
        IndexRange const primary = computeRangeIndices(primaryRanges, layerId, lowLod, flag40);
        if (primary.count == 0) continue;

        void const* mat = tMaterialCache.get(matKey, layerId, lowLod, [&](std::size_t id, bool lod) {
            return gGetMaterial(varMgr, gLayerPtrs[id], lod ? 1 : 0);
        });
        auto obj = buildLayerRenderObject(chunkIdx, mat, primary, unsortedRanges, layerId, lowLod, flag40,
                                          hasSortedIndices, visibleCameraMask);
        std::size_t const bucket = sortedLayer ? sortedBucket : 0;
        auto* vec = reinterpret_cast<RawLayerVector*>(collBytes + 0x30 + bucket * 0x198 + layerId * 0x18);
        if (vec->end != vec->cap) {
            *vec->end = obj;
            ++vec->end;
        } else {
            gEmplaceRealloc(vec, vec->end, &obj);
        }
        ++emittedCount;
    }
}

void detour(void* camera, void* collection, void const* rci, float farDistance2, float currentTime,
            void const* baseVariation, void const* fadeVariation) {
    InFlight guard;
    auto& rt = runtime();
    auto const* settings = rt.settings.load(std::memory_order_acquire);
    if (!settings || !settings->active || rt.bypass.load(std::memory_order_relaxed)
        || !settings->config.terrain.fastChunkQueue) {
        reinterpret_cast<QueueChunkFn>(gOriginal)(camera, collection, rci, farDistance2, currentTime, baseVariation,
                                                  fadeVariation);
        return;
    }

    auto const* rciBytes = static_cast<std::uint8_t const*>(rci);
    auto const* shared = *reinterpret_cast<std::uint8_t const* const*>(rciBytes + 0x10);
    if (!shared) return;
    auto const* geom = *reinterpret_cast<std::uint8_t const* const*>(rciBytes + 0x20);
    if (!geom) return;

    float const dist2 = *reinterpret_cast<float const*>(rciBytes);
    float const fadeElapsed = currentTime - *reinterpret_cast<float const*>(geom + 0x2c);
    bool const nearFade = (1024.0f >= dist2);
    bool const inFadeWindow = (2.0f > fadeElapsed);
    void const* varMgr = (fadeVariation && inFadeWindow && !nearFade) ? fadeVariation : baseVariation;
    if (!varMgr) {
        reinterpret_cast<QueueChunkFn>(gOriginal)(camera, collection, rci, farDistance2, currentTime, baseVariation,
                                                  fadeVariation);
        return;
    }

    // Vertex buffer validity check (0x537de6a..0x537df15).
    std::uint8_t const vbufTag = geom[0x20];
    auto const* vbuf = *reinterpret_cast<std::uint8_t const* const*>(geom + 0x10);
    switch (vbufTag) {
        case 0: return;
        case 1:
            if (!vbuf || !gCheckVBuf1(vbuf)) return;
            break;
        case 2:
            if (!vbuf || vbuf[0x58] != 1) return;
            if (vbuf[0x40] == 1 && vbuf[0x70] == 0) return;
            break;
        case 3: {
            if (!vbuf) return;
            bool const ok = (*reinterpret_cast<void const* const*>(vbuf + 0x38) != nullptr
                             && *reinterpret_cast<std::uint32_t const*>(vbuf + 0x48) != 0)
                            || (*reinterpret_cast<void const* const*>(vbuf + 0x88) != nullptr
                                && *reinterpret_cast<std::uint32_t const*>(vbuf + 0x98) != 0);
            if (!ok) return;
            break;
        }
        default:
            reinterpret_cast<QueueChunkFn>(gOriginal)(camera, collection, rci, farDistance2, currentTime, baseVariation,
                                                      fadeVariation);
            return;
    }

    // Index buffer validity check (0x537df15..0x537df64).
    std::uint8_t const ibufTag = rciBytes[0x40];
    auto const* ibuf = *reinterpret_cast<std::uint8_t const* const*>(rciBytes + 0x30);
    switch (ibufTag) {
        case 0: return;
        case 1:
            if (!ibuf || ibuf[0x50] == 0) return;
            break;
        case 2:
            if (!ibuf || (ibuf[0x10] == 0 && ibuf[0x28] == 0)) return;
            break;
        default:
            reinterpret_cast<QueueChunkFn>(gOriginal)(camera, collection, rci, farDistance2, currentTime, baseVariation,
                                                      fadeVariation);
            return;
    }

    double const fadeParam = (inFadeWindow && nearFade) ? 2.0 : static_cast<double>(fadeElapsed);
    BlockPosRaw posCopy{};
    std::memcpy(&posCopy, shared + 0x14, sizeof posCopy);
    std::uint64_t const chunkIdx = gAddToChunkQueue(collection, rciBytes + 0x30, geom + 0x10, &posCopy, fadeParam);

    bool const lowLod = (dist2 > farDistance2);
    auto const* unsortedRanges = reinterpret_cast<IndexRange const*>(geom + 0xf0);
    auto const* sortedRanges = *reinterpret_cast<IndexRange const* const*>(rciBytes + 0x48);
    bool const hasSortedIndices = (rciBytes[0x8] & 4) != 0;
    bool const flag40 = ((*reinterpret_cast<std::uint32_t const*>(geom + 0x28)) & 0x40) != 0;
    std::uint32_t const visibleCameraMask = static_cast<std::uint32_t>(shared[0x3f]);
    auto const* camBytes = static_cast<std::uint8_t const*>(camera);
    std::int32_t const cloudHeight = static_cast<std::int32_t>(*reinterpret_cast<std::int16_t const*>(camBytes + 0x990));
    std::size_t const sortedBucket = (posCopy.y >= cloudHeight) ? 2 : 1;

    auto const* varBytes = static_cast<std::uint8_t const*>(varMgr);
    void const* mapHead = *reinterpret_cast<void const* const*>(varBytes + 0x78);
    void const* mapRoot = mapHead ? *reinterpret_cast<void const* const*>(static_cast<std::uint8_t const*>(mapHead) + 0x08)
                                  : nullptr;
    std::size_t const mapSize = *reinterpret_cast<std::size_t const*>(varBytes + 0x80);
    std::uint64_t const frame = rt.frame.load(std::memory_order_relaxed);
    MaterialLutCache::Key const matKey{frame, varMgr, mapHead, mapRoot, mapSize};

    std::uint64_t emitted = 0;
    if (lowLod) {
        emitLayers(kLowLodLayers, collection, chunkIdx, varMgr, matKey, unsortedRanges, sortedRanges, true,
                   flag40, hasSortedIndices, visibleCameraMask, sortedBucket, emitted);
    } else {
        emitLayers(kHighLodLayers, collection, chunkIdx, varMgr, matKey, unsortedRanges, sortedRanges, false,
                   flag40, hasSortedIndices, visibleCameraMask, sortedBucket, emitted);
    }
    rt.counters.terrainChunksQueued.add(1);
    rt.counters.terrainLayersEmitted.add(emitted);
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
    if (!matches(exe, size, kQueueChunkAddCallRva, kQueueChunkAddCall)) return "disabled: queueChunk add call differs";
    if (!matches(exe, size, kAddQueueCheckRva, kAddQueueCheck)) return "disabled: _addToRenderChunkQueue differs";
    if (!matches(exe, size, kAddQueueMaterialCallRva, kAddQueueMaterialCall)) return "disabled: getMaterial call differs";
    if (!matches(exe, size, kAddQueueCreateCallRva, kAddQueueCreateCall)) return "disabled: createLayerRenderObject call differs";
    if (!matches(exe, size, kAddQueueReallocCallRva, kAddQueueReallocCall)) return "disabled: vector realloc call differs";
    if (!matches(exe, size, kGetRangeRva, kGetRangePrologue)) return "disabled: getRangeIndices prologue differs";
    if (!matches(exe, size, kGetMaterialRva, kGetMaterialPrologue)) return "disabled: getMaterial prologue differs";
    for (std::size_t i = 0; i < kTerrainLayerCount; ++i) {
        if (kLayerRvas[i] + 32 > size || !readable(exe + kLayerRvas[i], 32))
            return "disabled: TerrainLayer constant unreadable";
        auto const id = *reinterpret_cast<std::uint64_t const*>(exe + kLayerRvas[i]);
        auto const flag18 = *reinterpret_cast<std::uint8_t const*>(exe + kLayerRvas[i] + 0x18);
        if (id != i || (flag18 != 0) != isSortedTerrainLayer(i))
            return "disabled: TerrainLayer table mismatch";
    }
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
    gAddToChunkQueue = reinterpret_cast<AddToChunkQueueFn>(exe + kAddToChunkQueueRva);
    gCheckVBuf1 = reinterpret_cast<CheckVBuf1Fn>(exe + kCheckVBuf1Rva);
    gGetMaterial = reinterpret_cast<GetMaterialFn>(exe + kGetMaterialRva);
    gEmplaceRealloc = reinterpret_cast<EmplaceReallocFn>(exe + kEmplaceReallocRva);
    for (std::size_t i = 0; i < kTerrainLayerCount; ++i) {
        gLayerPtrs[i] = reinterpret_cast<void const*>(exe + kLayerRvas[i]);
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
