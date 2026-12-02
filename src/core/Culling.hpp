// Strontium - culling decisions and per-target occlusion cache (no LeviLamina dependency).

#pragma once

#include "core/Config.hpp"
#include "core/Occlusion.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace sr {

enum class ActorCategory { Mob, Item, Projectile, Player, Never };

// Bedrock ActorType values: the low byte is the actor id and the higher bits are category flags.
inline ActorCategory categorize(std::uint32_t actorType, bool isPlayer) {
    if (isPlayer) return ActorCategory::Player;
    std::uint32_t const id = actorType & 0xFFu;
    switch (id) {
    case 52: // wither
    case 53: // ender dragon
    case 93: // lightning bolt
        return ActorCategory::Never;
    case 64: // item
    case 69: // experience orb
        return ActorCategory::Item;
    case 72: // fireworks rocket
        return ActorCategory::Projectile;
    default: break;
    }
    constexpr std::uint32_t projectileFlag = 4194304u;
    constexpr std::uint32_t abstractArrowFlag = 8388608u;
    if (actorType & (projectileFlag | abstractArrowFlag)) return ActorCategory::Projectile;
    return ActorCategory::Mob;
}

// 0 = no distance limit.
inline int distanceLimit(EntityCullingConfig const& config, ActorCategory category) {
    if (!config.distanceCulling) return 0;
    switch (category) {
    case ActorCategory::Mob: return config.mobDistance;
    case ActorCategory::Item: return config.itemDistance;
    case ActorCategory::Projectile: return config.projectileDistance;
    case ActorCategory::Player: return config.playerDistance;
    case ActorCategory::Never: return 0;
    }
    return 0;
}

inline bool beyond(double distSq, int limit) {
    return limit > 0 && distSq > static_cast<double>(limit) * limit;
}

// Returns true when every corner of `box` lies strictly behind the camera plane (shifted back by
// `margin` blocks for safety). Rejects invalid/non-unit inputs conservatively (false).
inline bool isBoxBehindCamera(Vec3d const& eye, Vec3d const& forward, Box const& box, double margin = 0.5) noexcept {
    if (!std::isfinite(eye.x) || !std::isfinite(eye.y) || !std::isfinite(eye.z)) return false;
    if (!std::isfinite(forward.x) || !std::isfinite(forward.y) || !std::isfinite(forward.z)) return false;
    if (!std::isfinite(box.min.x) || !std::isfinite(box.min.y) || !std::isfinite(box.min.z) ||
        !std::isfinite(box.max.x) || !std::isfinite(box.max.y) || !std::isfinite(box.max.z)) return false;
    double const lenSq = forward.x * forward.x + forward.y * forward.y + forward.z * forward.z;
    if (lenSq < 0.9 || lenSq > 1.1) return false;
    double const px = forward.x >= 0.0 ? box.max.x : box.min.x;
    double const py = forward.y >= 0.0 ? box.max.y : box.min.y;
    double const pz = forward.z >= 0.0 ? box.max.z : box.min.z;
    double const dot = (px - eye.x) * forward.x + (py - eye.y) * forward.y + (pz - eye.z) * forward.z;
    return dot < -margin;
}

struct DistanceCandidate {
    double distSq = 0.0;
    std::size_t index = 0;
};

// Partitions `candidates` in O(N) so that the `cap` closest entries come first and everything
// from index `cap` onward is strictly no closer than the cap-th closest entry.
inline std::size_t partitionClosestCap(std::vector<DistanceCandidate>& candidates, std::size_t cap) {
    if (cap == 0 || candidates.size() <= cap) return candidates.size();
    std::nth_element(
        candidates.begin(),
        candidates.begin() + static_cast<std::ptrdiff_t>(cap),
        candidates.end(),
        [](DistanceCandidate const& a, DistanceCandidate const& b) {
            return a.distSq < b.distSq || (a.distSq == b.distSq && a.index < b.index);
        }
    );
    return cap;
}

// Remembers the last occlusion result for each target so that visible targets are only re-tested
// every few frames. Hidden targets are re-tested every frame, so they reappear without delay.
template <class Key>
class OcclusionCache {
public:
    struct Entry {
        std::uint64_t checkedFrame = 0;
        std::uint64_t seenFrame = 0;
        std::uint64_t unknownFrame = 0; // frame of the last out-of-budget test
        bool hidden = false;
        bool valid = false;
    };

    // Returns true when the target should be drawn this frame.
    template <class Test>
    bool visible(Key const& key, std::uint64_t frame, int recheckFrames, Test&& test) {
        auto& entry = mEntries[key];
        entry.seenFrame = frame;
        // A target drawn twice in one frame (opaque and alpha passes) is tested once.
        bool const due = !entry.valid || (entry.hidden && entry.checkedFrame != frame) ||
                         frame - entry.checkedFrame >= static_cast<std::uint64_t>(recheckFrames);
        if (!due || entry.unknownFrame == frame) return !entry.hidden;
        switch (test()) {
        case Visibility::Visible:
            entry.hidden = false;
            entry.valid = true;
            entry.checkedFrame = frame;
            break;
        case Visibility::Hidden:
            entry.hidden = true;
            entry.valid = true;
            entry.checkedFrame = frame;
            break;
        case Visibility::Unknown:
            // Out of budget: draw it and try again next frame.
            entry.hidden = false;
            entry.valid = false;
            entry.unknownFrame = frame;
            break;
        }
        return !entry.hidden;
    }

    void prune(std::uint64_t frame, std::uint64_t maxAge) {
        std::erase_if(mEntries, [&](auto const& item) { return frame - item.second.seenFrame > maxAge; });
    }

    void clear() { mEntries.clear(); }
    std::size_t size() const { return mEntries.size(); }

private:
    std::unordered_map<Key, Entry> mEntries;
};

} // namespace sr
