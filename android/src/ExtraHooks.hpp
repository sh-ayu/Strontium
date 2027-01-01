#pragma once
#include "TerrainGate.hpp"
#include "World.hpp"
namespace mobile {
using BlockRenderFn = void (*)(Ptr, Ptr, Ptr, Ptr, Ptr, Ptr, Ptr, uint32_t, Ptr, Ptr, int32_t, Ptr);
using ParticleFn = void (*)(Ptr, Ptr, float);
using TerrainFn = void (*)(Ptr, Ptr, Ptr, Ptr, Ptr, float, float);
inline BlockRenderFn blockOriginal{};
inline uintptr_t nativeBlockReturn{};
inline ParticleFn particleOriginal{};
inline TerrainFn terrainOriginal{};
void blockRender(Ptr, Ptr, Ptr, Ptr, Ptr, Ptr, Ptr, uint32_t, Ptr, Ptr, int32_t, Ptr);
void particle(Ptr, Ptr, float);
void terrain(Ptr, Ptr, Ptr, Ptr, Ptr, float, float);
// No World to merge against on another thread. Only diagnostic counters cross threads.
struct Outside {
    std::atomic<size_t> queue[5]{}, accepted{}, individual{}, batches{}, terrain{}, blocks{}, particles{};
    std::atomic<int64_t> queueNs{}, batchNs{}, blockNs{}, particleNs{};
    std::atomic<int> queueThread{};
    std::atomic<size_t> terrainSamples{}, terrainValid{}, terrainChanged{}, terrainFar[3]{};
    std::atomic<int64_t> terrainNs{}, terrainCheckNs{};
    void drain(Counts &);
};
inline Outside outsideWorld;
} // namespace mobile
