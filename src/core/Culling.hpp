// Strontium - culling decisions and per-target occlusion cache (no LeviLamina dependency).

#pragma once

#include "core/Config.hpp"
#include "core/Occlusion.hpp"

#include <algorithm>
#include <cmath>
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

// Conservative camera frustum with up to 5 inward-pointing unit plane normals:
// [0] = behind-camera plane (forward), [1..4] = left, right, bottom, top.
// Falls back to the behind-camera plane alone whenever basis/FOV/aspect inputs look unexpected.
struct CameraFrustum {
    Vec3d planes[5]{};
    int planeCount = 0;
    int failReason = 0; // 0 = 5p ok, 1 = pos, 2 = fwd, 3 = basis, 4 = ortho, 5 = fov/proj, 6 = wide

    static CameraFrustum buildFromTan(Vec3d const& forward, Vec3d const& right, Vec3d const& up, double tanH,
                                      double tanV, double extraHalfAngleRad = 0.14) noexcept {
        CameraFrustum out;
        auto finiteVec = [](Vec3d const& v) noexcept {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        };
        auto dot3 = [](Vec3d const& a, Vec3d const& b) noexcept {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        };
        auto unitLike = [&](Vec3d const& v) noexcept {
            if (!finiteVec(v)) return false;
            double const l2 = dot3(v, v);
            return l2 >= 0.9 && l2 <= 1.1;
        };
        auto normalize = [&](Vec3d const& v) noexcept {
            double const inv = 1.0 / std::sqrt(dot3(v, v));
            return Vec3d{v.x * inv, v.y * inv, v.z * inv};
        };

        if (!unitLike(forward)) {
            out.failReason = 2;
            return out;
        }
        Vec3d const f = normalize(forward);
        out.planes[0] = f;
        out.planeCount = 1;

        if (!unitLike(right) || !unitLike(up)) {
            out.failReason = 3;
            return out;
        }
        Vec3d const r = normalize(right);
        Vec3d const u = normalize(up);
        if (std::abs(dot3(f, r)) > 0.02 || std::abs(dot3(f, u)) > 0.02 || std::abs(dot3(r, u)) > 0.02) {
            out.failReason = 4;
            return out;
        }
        if (!std::isfinite(tanH) || !std::isfinite(tanV) || tanH <= 0.05 || tanV <= 0.05 || tanH > 12.0 || tanV > 12.0
            || !std::isfinite(extraHalfAngleRad) || extraHalfAngleRad < 0.0) {
            out.failReason = 5;
            return out;
        }
        double const halfH = std::atan(tanH) + extraHalfAngleRad;
        double const halfV = std::atan(tanV) + extraHalfAngleRad;
        if (halfH >= 1.48 || halfV >= 1.43) {
            out.failReason = 6;
            return out;
        }
        double const safeTanH = std::tan(halfH);
        double const safeTanV = std::tan(halfV);
        if (!std::isfinite(safeTanH) || !std::isfinite(safeTanV) || safeTanH <= 0.0 || safeTanV <= 0.0
            || safeTanH > 12.0 || safeTanV > 12.0) {
            out.failReason = 6;
            return out;
        }

        out.planes[1] = normalize({f.x * safeTanH + r.x, f.y * safeTanH + r.y, f.z * safeTanH + r.z});
        out.planes[2] = normalize({f.x * safeTanH - r.x, f.y * safeTanH - r.y, f.z * safeTanH - r.z});
        out.planes[3] = normalize({f.x * safeTanV + u.x, f.y * safeTanV + u.y, f.z * safeTanV + u.z});
        out.planes[4] = normalize({f.x * safeTanV - u.x, f.y * safeTanV - u.y, f.z * safeTanV - u.z});
        out.planeCount = 5;
        out.failReason = 0;
        return out;
    }

    static CameraFrustum build(Vec3d const& forward, Vec3d const& right, Vec3d const& up, double fovValue,
                               double aspectRatio, double extraHalfAngleRad = 0.14) noexcept {
        if (!std::isfinite(aspectRatio) || aspectRatio < 0.3 || aspectRatio > 6.0 || !std::isfinite(fovValue)) {
            auto out = behindOnly(forward);
            if (out.planeCount == 1) out.failReason = 5;
            return out;
        }
        constexpr double kPi = 3.14159265358979323846;
        double fovRad = 0.0;
        if (fovValue >= 20.0 && fovValue <= 160.0) {
            fovRad = fovValue * (kPi / 180.0);
        } else if (fovValue >= 0.35 && fovValue <= 2.8) {
            fovRad = fovValue;
        } else {
            auto out = behindOnly(forward);
            if (out.planeCount == 1) out.failReason = 5;
            return out;
        }
        double const halfV = fovRad * 0.5;
        if (halfV >= 1.43) {
            auto out = behindOnly(forward);
            if (out.planeCount == 1) out.failReason = 6;
            return out;
        }
        double const tanV = std::tan(halfV);
        double const tanH = tanV * aspectRatio;
        return buildFromTan(forward, right, up, tanH, tanV, extraHalfAngleRad);
    }

    static CameraFrustum behindOnly(Vec3d const& forward, int reason = 1) noexcept {
        CameraFrustum out;
        if (!std::isfinite(forward.x) || !std::isfinite(forward.y) || !std::isfinite(forward.z)) {
            out.failReason = 2;
            return out;
        }
        double const l2 = forward.x * forward.x + forward.y * forward.y + forward.z * forward.z;
        if (l2 < 0.9 || l2 > 1.1) {
            out.failReason = 2;
            return out;
        }
        double const inv = 1.0 / std::sqrt(l2);
        out.planes[0] = {forward.x * inv, forward.y * inv, forward.z * inv};
        out.planeCount = 1;
        out.failReason = reason;
        return out;
    }
};

// Returns true when `box` lies completely outside any plane of `frustum` (shifted outward by
// `margin` blocks for safety). Rejects invalid inputs conservatively (false).
inline bool isBoxOutsideFrustum(Vec3d const& eye, CameraFrustum const& frustum, Box const& box,
                                double margin = 0.5) noexcept {
    if (frustum.planeCount <= 0) return false;
    if (!std::isfinite(eye.x) || !std::isfinite(eye.y) || !std::isfinite(eye.z)) return false;
    if (!std::isfinite(box.min.x) || !std::isfinite(box.min.y) || !std::isfinite(box.min.z) ||
        !std::isfinite(box.max.x) || !std::isfinite(box.max.y) || !std::isfinite(box.max.z)) return false;
    for (int i = 0; i < frustum.planeCount; ++i) {
        Vec3d const& n = frustum.planes[i];
        double const px = n.x >= 0.0 ? box.max.x : box.min.x;
        double const py = n.y >= 0.0 ? box.max.y : box.min.y;
        double const pz = n.z >= 0.0 ? box.max.z : box.min.z;
        double const dot = (px - eye.x) * n.x + (py - eye.y) * n.y + (pz - eye.z) * n.z;
        if (dot < -margin) return true;
    }
    return false;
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
