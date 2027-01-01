#pragma once
// queueChunk runs while the chunk list is built, outside renderLevel, so there is no World to ask.
// renderLevel publishes the main camera and the far LOD distance here for a short time.
#include <atomic>
#include <cstdint>
namespace mobile {
struct TerrainGate {
    std::atomic<uintptr_t> camera{};
    std::atomic<int64_t> until{};
    std::atomic<int> foliage{};
    void publish(uintptr_t main, int64_t now, int far) {
        foliage.store(far, std::memory_order_relaxed);
        camera.store(main, std::memory_order_relaxed);
        until.store(main ? now + 250 : 0, std::memory_order_release);
    }
    void close() { until.store(0, std::memory_order_release); }
    bool accepts(uintptr_t seen, int64_t now) const {
        return now < until.load(std::memory_order_acquire) && seen &&
               seen == camera.load(std::memory_order_relaxed);
    }
};
inline TerrainGate terrainGate;
} // namespace mobile
