#pragma once
// Include in Hooks.cpp only. The report is consumed by Runtime.cpp.
#include "World.hpp"
#include "PresentStats.hpp"
#include "RenderScale.hpp"
#include <pl/memory/Hook.hpp>
#include <cerrno>
#include <unistd.h>

namespace mobile {
namespace present_probe {
using Fn = void (*)(Ptr, Ptr);
inline Fn original{};
inline std::atomic_bool active{};
using Sample = PresentStats;
inline Sample data[2];
inline uint64_t lastObservedSequence{};
inline std::atomic_flag busy = ATOMIC_FLAG_INIT;
inline void observe(Ptr state, Ptr surface) {
    if (!measuring.load(std::memory_order_relaxed) || !state)
        return original(state, surface);
    auto p = uintptr_t(state);
    if (!field<uintptr_t>(p + 0x30) || (!surface && !field<uintptr_t>(p + 0x20)))
        return original(state, surface);
    // Label by requested path. The game may return before it reaches swap.
    const bool swappy = field<unsigned char>(p + 0x38) != 0;
    int saved = errno;
    auto cpu = cpuNow();
    auto start = Clock::now();
    errno = saved;
    original(state, surface);
    saved = errno;
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    auto end = cpuNow();
    if (elapsed >= 0 && cpu > 0 && end >= cpu && measuring.load(std::memory_order_relaxed) &&
        !busy.test_and_set(std::memory_order_acquire)) {
        lastObservedSequence = diagnosticFrame.load(std::memory_order_relaxed);
        data[swappy].add(uint64_t(elapsed), uint64_t(end - cpu), gettid());
        busy.clear(std::memory_order_release);
    }
    errno = saved;
}
inline void present(Ptr state, Ptr surface) {
    observe(state, surface);
    try {
        applyRenderScale(state, surface);
    } catch (...) {
    }
}
} // namespace present_probe

inline bool installPresentProbe(uintptr_t base) {
    using namespace present_probe;
    if (active) return true;
    if (!base) return false;
    // 1.26.71.1 only, following the loader's build-id check. Never chain an altered entry.
    constexpr uint32_t entry[] = {0xa9bd7bfd,0xf9000bf5,0xa9024ff4,0x910003fd,0xf9401808,0xb4000768,
                                  0xb0006fb4,0xf9438689,0xeb08013f,0x540006e1};
    constexpr uint32_t route[] = {0xa9410420,0x3940e268,0x340001c8,0x9409d18f,0x1400000d,
                                  0xf9401260,0xb40000a0,0xf9401661,0xf9400e63,0xaa0103e2,
                                  0x940971bc,0xf9401260,0xb40000a0,0x3940e268,0xf9401661,
                                  0x35fffe88,0x9409719a};
    uint32_t a[std::size(entry)], b[std::size(route)];
    if (!read(base + 0x135fb958, a) || !read(base + 0x135fb9b8, b) ||
        std::memcmp(entry, a, sizeof a) || std::memcmp(route, b, sizeof b)) return false;
    active = pl::memory::hook(reinterpret_cast<Ptr>(base + 0x135fb958), reinterpret_cast<Ptr>(present),
                              reinterpret_cast<Ptr *>(&original), pl::memory::HookPriority::Normal) == 0;
    return active;
}

std::string presentReport() {
    using namespace present_probe;
    if (!active) return "presentWrapper=unavailable";
    if (busy.test_and_set(std::memory_order_acquire)) return "presentWrapper=busy";
    auto observed = lastObservedSequence;
    lastObservedSequence = 0;
    Sample snapshot[]{data[0], data[1]};
    data[0] = data[1] = {};
    busy.clear(std::memory_order_release);
    std::string text = "presentWrapper requestedPath tid/calls/meanWallMs/meanCpuMs/maxWallMs/slow/p95Ms/p99Ms/meanOffCpuMs";
    for (int i = 0; i < 2; ++i) {
        auto &s = snapshot[i];
        char buf[256];
        auto scale = s.calls ? 1e-6 / s.calls : 0.;
        std::snprintf(buf, sizeof buf, " %s=%d/%llu/%.3f/%.3f/%.3f/%llu/%.3f/%.3f/%.3f", i ? "Swappy" : "EGL",
                      s.tid, (unsigned long long)s.calls, s.wall * scale, s.cpu * scale,
                      s.peak / 1e6, (unsigned long long)s.slow, s.percentile(95) / 1e6,
                      s.percentile(99) / 1e6, s.offCpu * scale);
        text += buf;
    }
    return text + " latestRenderAtPresent=" + std::to_string(observed);
}
} // namespace mobile
