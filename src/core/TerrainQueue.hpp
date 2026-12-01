// Strontium - pure logic for fast terrain chunk queueing (no LeviLamina dependency).
//
// Mirrors LevelRendererCamera::queueChunk (0x537dde0), _addToRenderChunkQueue (0x537dad0),
// RenderChunkSorter::getRangeIndices (0x6b0d1d0), and RenderChunkInstanced::createLayerRenderObject
// (0x792adc0) in Minecraft.Windows.exe 1.26.60.05, eliminating per-layer function calls, indirect
// jump tables, duplicate range lookups, and red-black tree lookups in getMaterial().

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace sr {

struct IndexRange {
    std::uint32_t start = 0;
    std::uint32_t count = 0;
};
static_assert(sizeof(IndexRange) == 8);

inline constexpr std::size_t kTerrainLayerCount = 17;
inline constexpr std::size_t kRangeSlotCount = 22; // 22 * 8 = 0xb0 bytes

// Exact layer order used by LevelRendererCamera::queueChunk in 1.26.60.05.
inline constexpr std::array<std::uint8_t, 10> kLowLodLayers = {0, 5, 9, 8, 14, 16, 10, 1, 12, 11};
inline constexpr std::array<std::uint8_t, 17> kHighLodLayers = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

// Layers with TerrainLayer::+0x18 == 1 (sorted / transparent water & blend).
constexpr bool isSortedTerrainLayer(std::size_t layerId) noexcept {
    return layerId == 10 || layerId == 11;
}

// Layers with (layerId - 14) < 3 (terrain_*_shifts).
constexpr bool isShiftTerrainLayer(std::size_t layerId) noexcept {
    return layerId >= 14 && layerId <= 16;
}

// Exact equivalent of RenderChunkSorter::getRangeIndices (RVA 0x6b0d1d0 in 1.26.60.05).
// `r` points to 22 IndexRange entries (0xb0 bytes).
inline IndexRange computeRangeIndices(IndexRange const* r, std::size_t layerId, bool lowLod, bool flag40) noexcept {
    if (lowLod) {
        switch (layerId) {
            case 0:
                if (flag40) {
                    return {r[3].start, r[3].count + r[4].count + r[5].count + r[6].count + r[7].count};
                }
                return {r[4].start, r[4].count + r[5].count + r[6].count + r[7].count};
            case 1: return r[13];
            case 5: return r[9];
            case 8: return r[12];
            case 9: return r[10];
            case 10: return flag40 ? IndexRange{0, 0} : r[3];
            case 11: return r[2];
            case 12: return r[1];
            case 14: return {r[17].start, r[17].count + r[18].count};
            case 16: return r[21];
            default: return {0, 0};
        }
    }
    switch (layerId) {
        case 0: return r[5];
        case 1: return r[13];
        case 2: return r[14];
        case 3: return r[15];
        case 4: return r[16];
        case 5: return r[9];
        case 6: return r[0];
        case 7: return {r[7].start, r[7].count + r[8].count};
        case 8: return {r[11].start, r[11].count + r[12].count};
        case 9: return r[10];
        case 10: return {r[3].start, r[3].count + r[4].count};
        case 11: return r[2];
        case 12: return r[1];
        case 13: return r[6];
        case 14: return r[17];
        case 15: return {r[18].start, r[18].count + r[19].count};
        case 16: return {r[20].start, r[20].count + r[21].count};
        default: return {0, 0};
    }
}

// 40-byte ChunkLayerRenderObject layout verified from 0x792adc0 (createLayerRenderObject).
struct ChunkLayerRenderObject {
    std::uint64_t chunkIdx = 0;            // +0x00 (mChunkIdx returned by addToChunkQueue)
    void const* materialPtr = nullptr;     // +0x08
    std::uint32_t range1Start = 0;         // +0x10
    std::uint32_t range1Count = 0;         // +0x14
    std::uint32_t range2Start = 0;         // +0x18
    std::uint32_t range2Count = 0;         // +0x1c
    std::uint32_t visibleCameraMask = 0;   // +0x20
    std::uint8_t useUnsortedFlag = 0;      // +0x24 (hasSortedIndices && !isSortedTerrainLayer)
    std::uint8_t lod = 0;                  // +0x25
    std::uint8_t isShiftLayer = 0;         // +0x26
    std::uint8_t pad = 0;                  // +0x27
};
static_assert(sizeof(ChunkLayerRenderObject) == 40);

// Builds ChunkLayerRenderObject matching 0x792adc0 when primaryRange.count > 0.
inline ChunkLayerRenderObject buildLayerRenderObject(
    std::uint64_t chunkIdx,
    void const* materialPtr,
    IndexRange primaryRange,
    IndexRange const* unsortedRanges,
    std::size_t layerId,
    bool lowLod,
    bool flag40,
    bool hasSortedIndices,
    std::uint32_t visibleCameraMask
) noexcept {
    bool const useUnsorted = hasSortedIndices && !isSortedTerrainLayer(layerId);
    IndexRange const secondaryRange = useUnsorted
                                          ? primaryRange
                                          : computeRangeIndices(unsortedRanges, layerId, lowLod, flag40);
    ChunkLayerRenderObject obj{};
    obj.chunkIdx = chunkIdx;
    obj.materialPtr = materialPtr;
    obj.range1Start = primaryRange.start;
    obj.range1Count = primaryRange.count;
    obj.range2Start = secondaryRange.start;
    obj.range2Count = secondaryRange.count;
    obj.visibleCameraMask = visibleCameraMask;
    obj.useUnsortedFlag = useUnsorted ? 1 : 0;
    obj.lod = lowLod ? 1 : 0;
    obj.isShiftLayer = isShiftTerrainLayer(layerId) ? 1 : 0;
    obj.pad = 0;
    return obj;
}

// 2-slot direct-mapped per-frame cache for TerrainMaterialVariationManager::getMaterial(layer, lod).
// Scoped to a single frame (keyed on frame + varMgr + map metadata) so pointers into std::map nodes
// are never retained across frames where resource packs or managers could be recreated.
class MaterialLutCache {
public:
    struct Key {
        std::uint64_t frame = 0;
        void const* varMgr = nullptr;
        void const* mapHead = nullptr;
        void const* mapRoot = nullptr;
        std::size_t mapSize = 0;

        bool operator==(Key const&) const noexcept = default;
    };

    template <class LookupFn>
    void const* get(Key const& key, std::size_t layerId, bool lowLod, LookupFn&& lookup) {
        if (layerId >= kTerrainLayerCount) return lookup(layerId, lowLod);
        int slotIdx = -1;
        for (int i = 0; i < 2; ++i) {
            if (mSlots[i].valid && mSlots[i].key == key) {
                slotIdx = i;
                break;
            }
        }
        if (slotIdx < 0) {
            slotIdx = mNextEvict;
            mNextEvict ^= 1;
            mSlots[slotIdx].valid = true;
            mSlots[slotIdx].key = key;
            mSlots[slotIdx].populatedMask[0] = 0;
            mSlots[slotIdx].populatedMask[1] = 0;
        }
        auto& slot = mSlots[slotIdx];
        std::size_t const lodIdx = lowLod ? 1 : 0;
        std::uint32_t const bit = 1u << layerId;
        if ((slot.populatedMask[lodIdx] & bit) == 0) {
            slot.lut[lodIdx][layerId] = lookup(layerId, lowLod);
            slot.populatedMask[lodIdx] |= bit;
        }
        return slot.lut[lodIdx][layerId];
    }

    void clear() noexcept {
        for (auto& s : mSlots) {
            s.valid = false;
            s.populatedMask[0] = 0;
            s.populatedMask[1] = 0;
        }
        mNextEvict = 0;
    }

private:
    struct Slot {
        bool valid = false;
        Key key{};
        std::uint32_t populatedMask[2]{0, 0};
        void const* lut[2][kTerrainLayerCount]{};
    };

    Slot mSlots[2]{};
    int mNextEvict = 0;
};

} // namespace sr
