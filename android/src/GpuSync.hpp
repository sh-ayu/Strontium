#pragma once
// The game measures GPU time with timer queries. When it collects a result it also asks whether the
// measurement was disturbed (GL_GPU_DISJOINT_EXT). On a Mali phone that question alone made the render
// thread wait about 6 ms, in about half of the frames. Nothing that is drawn depends on the answer.
// This header has no GL or Android calls.
#include <atomic>
#include <cstdint>
namespace mobile {
inline std::atomic<int64_t> syncUntil{};
inline std::atomic<uint64_t> syncSkipped{};
// Only the two questions inside the collector at 0x135f9858. The capability test at start-up is left alone.
inline bool avoidableSync(uint32_t name, uintptr_t lr, int64_t now, int64_t until) {
    return name == 0x8fbb && (lr == 0x135f9938 || lr == 0x135f9970) && now < until;
}
} // namespace mobile
