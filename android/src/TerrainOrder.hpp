#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mobile {
inline std::atomic_bool terrainFast{false};

namespace terrain_probe {
struct Candidate {
    std::array<int32_t, 3> xyz;
    int32_t priority;
};
static_assert(sizeof(Candidate) == 16 && offsetof(Candidate, priority) == 12);

// Only branches verified to perform no writes or calls on a non-decreasing range.
// The 3/4/5-element specializations and large partitions remain entirely native.
inline bool alreadyOrdered(const void *first, size_t count) {
    if (!first || !count || count > 23 || (count > 2 && count < 6)) return false;
    auto priority = [first](size_t index) {
        int32_t value;
        std::memcpy(&value, static_cast<const unsigned char *>(first) +
                    index * sizeof(Candidate) + offsetof(Candidate, priority), sizeof value);
        return value;
    };
    if (count == 1) return true;
    auto prev = priority(0);
    for (size_t i = 1; i < count; ++i) {
        auto next = priority(i);
        if (next < prev) return false;
        prev = next;
    }
    return true;
}
} // namespace terrain_probe
} // namespace mobile
