#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace mobile {
struct PresentStats {
    uint64_t calls{}, wall{}, cpu{}, peak{}, slow{}, offCpu{};
    int tid{};
    std::array<uint64_t, 512> durations{};

    void add(uint64_t wallNs, uint64_t cpuNs, int thread) noexcept {
        if (!calls) tid = thread;
        if (tid != thread) tid = -1;
        durations[calls % durations.size()] = wallNs;
        ++calls;
        wall += wallNs;
        cpu += cpuNs;
        peak = std::max(peak, wallNs);
        slow += wallNs >= 16667000;
        if (wallNs > cpuNs) offCpu += wallNs - cpuNs;
    }

    // Nearest rank over the latest samples. Only called outside the collector lock.
    uint64_t percentile(unsigned percent) const {
        if (!calls) return 0;
        auto work = durations;
        auto n = std::min<uint64_t>(calls, work.size());
        auto rank = (n * std::clamp(percent, 1u, 100u) + 99) / 100;
        auto at = work.begin() + (rank - 1);
        std::nth_element(work.begin(), at, work.begin() + n);
        return *at;
    }
};
} // namespace mobile
