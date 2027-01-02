// Strontium - O(log M) best-fit & coalescing free-block index for the GPU vertex sub-allocator
// (no LeviLamina dependency).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <iterator>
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
        mBySize.clear();
        mByAddr.clear();
    }

    void insertAndCoalesce(FreeBlockRaw block) {
        std::size_t ignored;
        releaseOrStage(block, 0, nullptr, ignored, 0);
    }

    // Pops the best-fit block for `allocSize` (matching vanilla's waste < 0xffffffff bound).
    bool tryPopBestFit(std::uint64_t allocSize, FreeBlockRaw& out) {
        if (allocSize == 0 || mBySize.empty()) return false;
        auto it = mBySize.lower_bound({allocSize, 0, 0});
        if (it == mBySize.end()) return false;
        auto const sz = std::get<0>(it->first);
        if (sz < allocSize || (sz - allocSize) >= 0xffffffffULL) return false;
        // Address-map iterators survive unrelated inserts and removals.
        // The size entry is always detached before its address entry.
        auto addrIt = it->second;
        out = addrIt->second;
        spareSize = mBySize.extract(it);
        spareAddr = mByAddr.extract(addrIt);
        return true;
    }

    // One address lookup for both paths. Return true only when vanilla must
    // reclaim the backing buffer; otherwise the index already owns the range.
    bool releaseOrStage(FreeBlockRaw block, std::uint64_t totalSize, FreeBlockRaw* neighbors,
                        std::size_t& count, std::size_t capacity) {
        count = 0;
        if (block.end <= block.start) return false;
        auto next = mByAddr.lower_bound({block.backing, block.start});
        auto prev = next == mByAddr.begin() ? mByAddr.end() : std::prev(next);
        bool const left = prev != mByAddr.end() && prev->second.backing == block.backing
                          && prev->second.end == block.start;
        bool const right = next != mByAddr.end() && next->second.backing == block.backing
                           && next->second.start == block.end;
        if (left) {
            block.start = prev->second.start;
            block.tail = prev->second.tail; // vanilla retains predecessor metadata
        }
        if (right) block.end = next->second.end;
        bool const stage = neighbors && totalSize && block.size() == totalSize
                           && std::size_t(left) + std::size_t(right) <= capacity;
        if (left) {
            if (stage) neighbors[count++] = prev->second;
            eraseNode(prev);
        }
        if (right) {
            if (stage) neighbors[count++] = next->second;
            eraseNode(next);
        }
        if (!stage) insertNode(block);
        return stage;
    }

private:
    void insertNode(FreeBlockRaw const& block) {
        // Reuse at most one detached pair per pool. Both nodes belong to
        // these same containers, and neither holds a live GPU allocation.
        if (spareAddr && spareSize) {
            spareAddr.key() = {block.backing, block.start};
            spareAddr.mapped() = block;
            auto result = mByAddr.insert(std::move(spareAddr));
            if (result.inserted) {
                spareSize.key() = SizeKey{block.size(), block.backing, block.start};
                spareSize.mapped() = result.position;
                mBySize.insert(std::move(spareSize));
            }
            return;
        }
        auto [it, inserted] = mByAddr.emplace(AddrKey{block.backing, block.start}, block);
        if (inserted) {
            mBySize.emplace(SizeKey{block.size(), block.backing, block.start}, it);
        }
    }

    void eraseNode(std::map<AddrKey, FreeBlockRaw>::iterator it) {
        spareSize = mBySize.extract(SizeKey{it->second.size(), it->second.backing, it->second.start});
        spareAddr = mByAddr.extract(it);
    }

    std::map<AddrKey, FreeBlockRaw> mByAddr;
    std::map<SizeKey, decltype(mByAddr)::iterator> mBySize;
    decltype(mBySize)::node_type spareSize;
    decltype(mByAddr)::node_type spareAddr;
};

// Per-thread lookup for the append-only pool registry. Values must remain
// at stable addresses until module unload. Never caches any GPU handles.
template<class Shadow>
class PoolLookup {
    struct Entry { void* key{}; Shadow* value{}; };
    Entry recent{}, other{};
public:
    template<class Resolve>
    Shadow& get(void* key, Resolve&& resolve) {
        if (recent.key == key && recent.value) return *recent.value;
        auto* value = other.key == key && other.value ? other.value : &resolve(key);
        other = recent;
        recent = {key, value};
        return *value;
    }
};

} // namespace sr
