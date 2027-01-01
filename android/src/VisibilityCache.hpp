#pragma once
#include "Decisions.hpp"
#include "Diagnostics.hpp"
#include <memory>
namespace mobile {
struct ActorKey {
    uintptr_t actor, registry;
    uint32_t entity;
    bool operator==(ActorKey const &) const = default;
};
} // namespace mobile
template <> struct std::hash<mobile::ActorKey> {
    size_t operator()(mobile::ActorKey const &k) const noexcept {
        return (k.actor >> 4) ^ (k.registry >> 3) ^ (size_t(k.entity) * 2654435761u);
    }
};
namespace mobile {
// Two slots per bucket, with full identity checks and no extra allocation.
// Collisions force a new test; never accept a result for a different generation.
struct ActorVisibility {
    static int intervalFor(uint32_t id, int base, bool spread, uint64_t tested = 0) {
        if (!spread || base <= 1 || base >= 60) return base;
        uint32_t h = id * 2654435761u;
        // Mix the last test frame, never the lookup frame: expiry stays fixed until retested.
        if (tested) {
            h ^= uint32_t(tested) * 0x9e3779b9u;
            h ^= h >> 16;
            h *= 0x85ebca6bu;
        }
        return base + int((h >> 16) % unsigned(std::min(base, 61 - base)));
    }
    struct Slot {
        ActorKey key{};
        uint64_t frame = 0;
        sr::Visibility result = sr::Visibility::Unknown;
        uint8_t base{}, expiry{};
        bool reusable(uint64_t now, int interval, bool spread) const {
            int limit = spread && base == interval ? expiry : interval;
            return result == sr::Visibility::Visible && limit > 0 && now >= frame &&
                   now - frame < uint64_t(limit);
        }
    };
    std::array<Slot, 4096> slots{};
    void clear() { for (auto &s : slots) s.frame = 0; }
    size_t select(ActorKey key) const {
        auto h = std::hash<ActorKey>{}(key);
        size_t a = (h ^ (h >> 16)) % slots.size();
        if (slots[a].key == key) return a;
        size_t b = a ^ 1u;
        if (slots[b].key == key) return b;
        return slots[a].frame <= slots[b].frame ? a : b;
    }
    bool recentlyVisible(ActorKey key, uint64_t frame, int interval, bool spread = false) const {
        auto &s = slots[select(key)];
        return s.frame && s.key == key && s.reusable(frame, interval, spread);
    }
    template <class Test>
    bool visible(ActorKey key, uint64_t frame, int interval, Test test, bool spread = false) {
        auto &s = slots[select(key)];
        if (s.frame && s.key == key && (s.frame == frame ||
            s.reusable(frame, interval, spread)))
            return s.result != sr::Visibility::Hidden;
        s = {key, frame, test()};
        if (spread && interval > 1 && interval < 60 && s.result == sr::Visibility::Visible) {
            s.base = uint8_t(interval);
            s.expiry = uint8_t(intervalFor(key.entity, interval, true, frame));
        }
        return s.result != sr::Visibility::Hidden;
    }
};
// One cache per render thread. Only identity tokens and boolean results survive the frame.
struct VisibleBlocks {
    // A reused address can only cause extra drawing. Never store a hidden result.
    struct Entry { uintptr_t component, block, pos; uint64_t frame; };
    std::array<Entry, 512> entries{};
    Entry &slot(uintptr_t component, uintptr_t pos) {
        auto h = (component >> 4) ^ (pos >> 3);
        return entries[(h ^ (h >> 9)) % entries.size()];
    }
    bool draw(uintptr_t component, uintptr_t block, uintptr_t pos, uint64_t frame, int interval) {
        auto &e = slot(component, pos);
        return interval > 1 && e.frame && frame >= e.frame && frame - e.frame < uint64_t(interval) &&
               e.component == component && e.block == block && e.pos == pos;
    }
};
struct VisibilityCache {
    VisibleBlocks visibleBlocks;
    // Keep neighbouring voxels in one 4x4x4 tile. Both masks expire every pass.
    struct Tile {
        int x, y, z;
        uint32_t stamp;
        uint64_t known, solid;
    };
    std::array<Tile, 1024> tiles{};
    uint32_t stamp = 0;
    size_t queries = 0, misses = 0, denied = 0, cursorHits = 0;
    // An index avoids retaining a pointer into a moved or copied cache.
    size_t lastTile = 0;
    bool cursorEnabled = false;
    ActorVisibility actors;
    sr::OcclusionCache<uint64_t> blocks;
    struct ChunkEntry {
        uint64_t key = 0, stamp = 0;
        bool present = false;
    };
    std::array<ChunkEntry, 64> chunks{};
    uint64_t frame = 0;
    uintptr_t source = 0, camera = 0;
    void begin(uintptr_t next, uintptr_t view, bool cursor = false) {
        if (source != next || camera != view) {
            actors.clear();
            blocks.clear();
            visibleBlocks = {};
            source = next;
            camera = view;
        }
        cursorEnabled = cursor;
        queries = misses = denied = cursorHits = 0;
        if (++stamp == 0) {
            tiles.fill({});
            stamp = 1;
        }
        if (++frame % 120 == 0) {
            blocks.prune(frame, 120);
        }
    }
    template <class Lookup> bool loaded(ChunkPos pos, Lookup lookup) {
        auto key = (uint64_t(uint32_t(pos.x)) << 32) | uint32_t(pos.z);
        auto &slot = chunks[(uint32_t(pos.x) * 17u + uint32_t(pos.z)) % chunks.size()];
        if (!frame || slot.stamp != frame || slot.key != key)
            slot = {key, frame, lookup(pos)};
        return slot.present;
    }
    template <class Lookup> bool cell(int x, int y, int z, Lookup lookup, int *remainingMisses = nullptr) {
        ++queries;
        const int a = x >> 2, b = y >> 2, c = z >> 2;
        auto matches = [&](const Tile &t) {
            return t.stamp == stamp && t.x == a && t.y == b && t.z == c;
        };
        size_t index;
        if (cursorEnabled && matches(tiles[lastTile])) {
            index = lastTile;
            ++cursorHits;
        } else {
            const auto hash = uint32_t(a)*73856093u ^ uint32_t(b)*19349663u ^ uint32_t(c)*83492791u;
            index = hash % tiles.size();
            if (cursorEnabled) lastTile = index;
            if (!matches(tiles[index])) tiles[index] = {a, b, c, stamp, 0, 0};
        }
        auto &tile = tiles[index];
        const auto bit = uint64_t{1} << ((x & 3) | ((y & 3) << 2) | ((z & 3) << 4));
        if (!(tile.known & bit)) {
            // A denied cell remains unknown and cannot become an occluder.
            // Callers check the denial count to avoid caching the test as visible.
            if (remainingMisses) {
                if (*remainingMisses <= 0) {
                    ++denied;
                    return false;
                }
                --*remainingMisses;
            }
            ++misses;
            if (lookup(x, y, z)) tile.solid |= bit;
            tile.known |= bit;
        }
        return (tile.solid & bit) != 0;
    }
};
template <class T> struct ScopedValue {
    T &value;
    T old;
    ScopedValue(T &slot, T next) : value(slot), old(slot) { slot = next; }
    ~ScopedValue() { value = old; }
    ScopedValue(ScopedValue const &) = delete;
};
} // namespace mobile
