// Strontium - O(log M) best-fit & coalescing free-block index for the GPU vertex sub-allocator
// (no LeviLamina dependency).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace sr {

// Exact 80-byte (0x50) POD layout of the game's vertex sub-allocator free block.
struct FreeBlockRaw {
    std::uint64_t backing = 0; // +0x00: BackingBuffer*
    std::uint64_t start = 0;   // +0x08: start byte offset
    std::uint64_t end = 0;     // +0x10: end byte offset
    std::array<std::uint8_t, 56> tail{}; // +0x18..+0x4f: GPU handles, flags, reserved

    std::uint64_t size() const noexcept { return end >= start ? (end - start) : 0; }
};
static_assert(sizeof(FreeBlockRaw) == 80, "FreeBlockRaw must match the game's 0x50-byte element");

// Replaces O(M) linear best-fit scan + O(M) memmove insert/erase with O(log M) balanced trees.
// Matches vanilla tie-breaking: smallest waste (size - allocSize) < 0xffffffff, breaking ties by
// lowest (backing, start).
class SubAllocIndex {
public:
    using AddrKey = std::pair<std::uint64_t, std::uint64_t>;                 // (backing, start)
    using SizeKey = std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>; // (size, backing, start)

    bool empty() const noexcept { return mByAddr.empty(); }
    std::size_t size() const noexcept { return mByAddr.size(); }

    void clear() {
        mByAddr.clear();
        mBySize.clear();
    }

    // Inserts a freed or remainder block and coalesces with any adjacent free blocks on the same
    // backing buffer. Returns the resulting coalesced block.
    FreeBlockRaw insertAndCoalesce(FreeBlockRaw block) {
        if (block.end <= block.start) return block;

        auto nextIt = mByAddr.lower_bound({block.backing, block.start});

        // Merge with immediate predecessor if contiguous on the same backing buffer.
        if (nextIt != mByAddr.begin()) {
            auto prevIt = std::prev(nextIt);
            if (prevIt->second.backing == block.backing && prevIt->second.end == block.start) {
                block.start = prevIt->second.start;
                // Keep predecessor's metadata (matches vanilla rbx->end = r14->end).
                block.tail = prevIt->second.tail;
                eraseNode(prevIt);
            }
        }

        // Merge with immediate successor if contiguous on the same backing buffer.
        if (nextIt != mByAddr.end() && nextIt->second.backing == block.backing
            && block.end == nextIt->second.start) {
            block.end = nextIt->second.end;
            eraseNode(nextIt);
        }

        insertNode(block);
        return block;
    }

    // Pops the best-fit block for `allocSize` (matching vanilla's waste < 0xffffffff bound).
    bool tryPopBestFit(std::uint64_t allocSize, FreeBlockRaw& out) {
        if (allocSize == 0 || mBySize.empty()) return false;
        auto it = mBySize.lower_bound({allocSize, 0, 0});
        if (it == mBySize.end()) return false;
        auto const [sz, backing, start] = *it;
        if (sz < allocSize || (sz - allocSize) >= 0xffffffffULL) return false;
        auto addrIt = mByAddr.find({backing, start});
        if (addrIt == mByAddr.end()) return false;
        out = addrIt->second;
        mBySize.erase(it);
        mByAddr.erase(addrIt);
        return true;
    }

    // Checks whether inserting `freed` would coalesce to a full backing buffer of `totalSize`.
    // If so (and `maxNeighbors` allows), removes up to 2 adjacent blocks from the index and writes
    // them in sorted order to `outNeighbors` so vanilla's destructor can perform the full reclaim.
    bool extractNeighborsIfFullReclaim(
        FreeBlockRaw const& freed,
        std::uint64_t       totalSize,
        FreeBlockRaw        outNeighbors[2],
        std::size_t&        outCount,
        std::size_t         maxNeighbors
    ) {
        outCount = 0;
        if (freed.end <= freed.start || totalSize == 0) return false;

        std::uint64_t mergedStart = freed.start;
        std::uint64_t mergedEnd = freed.end;
        auto nextIt = mByAddr.lower_bound({freed.backing, freed.start});

        bool hasPrev = false;
        auto prevIt = mByAddr.end();
        if (nextIt != mByAddr.begin()) {
            auto candidate = std::prev(nextIt);
            if (candidate->second.backing == freed.backing && candidate->second.end == freed.start) {
                hasPrev = true;
                prevIt = candidate;
                mergedStart = candidate->second.start;
            }
        }

        bool hasNext = false;
        if (nextIt != mByAddr.end() && nextIt->second.backing == freed.backing
            && freed.end == nextIt->second.start) {
            hasNext = true;
            mergedEnd = nextIt->second.end;
        }

        // Vanilla (0x148b9ed00..0x148b9ed0f) checks (end - start == backing->totalSize) because
        // BackingBuffer can start at a non-zero initial offset (+0x10). Vanilla's destructor
        // still performs the authoritative check and reclaim when we stage the neighbors.
        if (mergedEnd < mergedStart || (mergedEnd - mergedStart) != totalSize) return false;

        std::size_t const needed = (hasPrev ? 1u : 0u) + (hasNext ? 1u : 0u);
        if (needed > maxNeighbors) return false;

        if (hasPrev) {
            outNeighbors[outCount++] = prevIt->second;
            eraseNode(prevIt);
        }
        if (hasNext) {
            outNeighbors[outCount++] = nextIt->second;
            eraseNode(nextIt);
        }
        return true;
    }

private:
    void insertNode(FreeBlockRaw const& block) {
        auto [it, inserted] = mByAddr.emplace(AddrKey{block.backing, block.start}, block);
        if (inserted) {
            mBySize.emplace(block.size(), block.backing, block.start);
        }
    }

    void eraseNode(std::map<AddrKey, FreeBlockRaw>::iterator it) {
        mBySize.erase(SizeKey{it->second.size(), it->second.backing, it->second.start});
        mByAddr.erase(it);
    }

    std::map<AddrKey, FreeBlockRaw> mByAddr;
    std::set<SizeKey>               mBySize;
};

} // namespace sr
