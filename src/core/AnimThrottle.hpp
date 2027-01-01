// Strontium - distance & crowd-based entity animation throttling logic (no LeviLamina dependency).

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace sr {

// Computes how many frames elapse between full AnimationComponent updates for one actor.
// Returns 1 to update every frame (no throttling), or 2..4 to skip intermediate frames while
// keeping the previous frame's BoneOrientations.
inline int animationUpdateInterval(double distSq, int baseDistance, std::size_t visibleActors) noexcept {
    if (!std::isfinite(distSq) || distSq < 0.0 || baseDistance < 0) return 1;

    if (baseDistance == 0) {
        if (distSq >= 48.0 * 48.0) return 4;
        if (distSq >= 24.0 * 24.0) return 3;
        return 2;
    }

    double const d1 = static_cast<double>(baseDistance);
    double const d2 = d1 * 2.0;
    double const d3 = d1 * 3.0;
    if (distSq >= d3 * d3) return 4;
    if (distSq >= d2 * d2) return 3;
    if (distSq >= d1 * d1) return 2;

    // Close range: stay at full rate normally, step down only under heavy entity crowds.
    if (visibleActors >= 120) return 3;
    if (visibleActors >= 48) return 2;
    return 1;
}

// Mixes an actor identifier into a well-distributed phase offset so actors update on staggered
// frames rather than all spiking on the same frame.
inline std::uint64_t mixActorPhase(std::uint64_t actorKey) noexcept {
    std::uint64_t x = actorKey;
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

inline bool shouldSkipAnimationUpdate(
    double        distSq,
    int           baseDistance,
    std::size_t   visibleActors,
    std::uint64_t frame,
    std::uint64_t actorKey
) noexcept {
    int const interval = animationUpdateInterval(distSq, baseDistance, visibleActors);
    if (interval <= 1) return false;
    auto const iv = static_cast<std::uint64_t>(interval);
    auto const phase = mixActorPhase(actorKey) % iv;
    return ((frame % iv) + phase) % iv != 0;
}

} // namespace sr
