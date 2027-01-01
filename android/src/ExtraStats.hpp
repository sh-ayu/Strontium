#pragma once
#include "Detail.hpp"
#include <atomic>
#include <array>
#include <cstdio>
namespace mobile {
struct DrawStats {
    size_t calls = 0, potential = 0, skipped = 0, other = 0;
    int64_t ns = 0;
    void add(DrawStats const &d) {
        calls += d.calls;
        potential += d.potential;
        skipped += d.skipped;
        other += d.other;
        ns += d.ns;
    }
};
struct ExtraStats {
    std::array<size_t, 12> blockStages{};
    size_t cursorHits = 0, denied = 0;
    size_t actorFastDraws = 0;
    size_t nativeReads = 0, wallHits = 0;
    size_t visibleHits = 0, chunkChecks = 0;
    int64_t blockDecisionNs = 0;
    DrawStats blocks, particles;
    size_t blockTests = 0, blockSteps = 0, blockUnknown = 0, blockHidden = 0;
    size_t terrainCalls = 0, validTerrain = 0, changed = 0, at64 = 0, at96 = 0, at128 = 0, samples = 0;
    int64_t originalNs = 0, checkNs = 0;
    void add(ExtraStats const &x) {
        for (size_t i = 0; i < blockStages.size(); ++i) blockStages[i] += x.blockStages[i];
        cursorHits += x.cursorHits;
        denied += x.denied;
        actorFastDraws += x.actorFastDraws;
        nativeReads += x.nativeReads;
        wallHits += x.wallHits;
        visibleHits += x.visibleHits;
        chunkChecks += x.chunkChecks;
        blockDecisionNs += x.blockDecisionNs;
        blocks.add(x.blocks);
        blockTests += x.blockTests;
        blockSteps += x.blockSteps;
        blockUnknown += x.blockUnknown;
        blockHidden += x.blockHidden;
        particles.add(x.particles);
        terrainCalls += x.terrainCalls;
        validTerrain += x.validTerrain;
        changed += x.changed;
        at64 += x.at64;
        at96 += x.at96;
        at128 += x.at128;
        samples += x.samples;
        originalNs += x.originalNs;
        checkNs += x.checkNs;
    }
    std::string describe() const {
        char buf[960];
        double scale = samples ? double(terrainCalls) / samples : 0;
        std::snprintf(buf, sizeof buf,
                      " | block calls=%zu candidate=%zu skipped=%zu other=%zu cpuMs=%.3f"
                      " blockTests=%zu blockSteps=%zu blockUnknown=%zu blockHidden=%zu | particle calls=%zu "
                      "candidate=%zu skipped=%zu other=%zu cpuMs=%.3f | terrain calls=%zu world=%zu far=%zu "
                      "far64=%zu far96=%zu far128=%zu samples=%zu estOriginalMs=%.3f estCheckMs=%.3f",
                      blocks.calls, blocks.potential, blocks.skipped, blocks.other, blocks.ns / 1e6,
                      blockTests, blockSteps, blockUnknown, blockHidden,
                      particles.calls, particles.potential, particles.skipped, particles.other, particles.ns / 1e6,
                      terrainCalls, validTerrain, changed, at64, at96, at128, samples, originalNs * scale / 1e6,
                      checkNs * scale / 1e6);
        std::string result = " | blockStages";
        for (auto count : blockStages) result += "/" + std::to_string(count);
        return result + buf + " blockDecisionMs=" + std::to_string(blockDecisionNs / 1e6) +
            " visibleHits=" + std::to_string(visibleHits) + " chunkChecks=" + std::to_string(chunkChecks) +
            " nativeReads=" + std::to_string(nativeReads) + " wallHits=" + std::to_string(wallHits) +
            " actorFastDraws=" + std::to_string(actorFastDraws) + " cursorHits=" + std::to_string(cursorHits) +
            " denied=" + std::to_string(denied);
    }
};
} // namespace mobile
