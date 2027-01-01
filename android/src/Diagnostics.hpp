#pragma once
#include "core/Bench.hpp"
#include <algorithm>
#include <numeric>
#include <cstdint>
#include <cstdio>
#include <string>
#include <chrono>
namespace mobile {
// During diagnostics the tick hook samples BlockSource even if only distance culling is on.
// Probe identity without changing the switches that allow a draw to be skipped.
inline bool needsSourceProbe(bool diagnostic, bool ready, bool blocked, bool actor, bool block) {
    return ready && !blocked && (diagnostic || actor || block);
}
inline const char *occlusionStatus(bool dry, bool actor, bool block, bool matched) {
    if (!dry && !actor && !block) return "off";
    if (!matched) return "unverified";
    return dry ? "dry run" : "enabled";
}
// A diagnostic normally ends with a rendered frame. Leaving the world must end it too.
inline bool renderStopped(bool diagnostic, std::chrono::steady_clock::time_point lastFrame,
                          std::chrono::steady_clock::time_point now) {
    return diagnostic && lastFrame != std::chrono::steady_clock::time_point{} &&
           now - lastFrame >= std::chrono::seconds(3);
}
// Dry runs only count mismatches. They must not disable occlusion for the rest of the session.
inline bool mismatchDisables(bool real, bool actor, bool block) { return real && (actor || block); }
inline bool needLevelCpu(bool diagnostic, bool benchmark) {
    return diagnostic || benchmark;
}
inline bool cpuSampleDue(bool changedThread, std::chrono::steady_clock::duration elapsed) {
    return changedThread || elapsed >= std::chrono::seconds(1);
}
// Only consume a completed window that Runtime::end is about to clear.
inline sr::FrameSummary consumeWindow(std::vector<double> &ms) {
    sr::FrameSummary out{};
    if (ms.empty()) return out;
    out.frames = ms.size();
    double total = std::accumulate(ms.begin(), ms.end(), 0.);
    out.seconds = total / 1000.;
    out.averageMs = total / ms.size();
    out.averageFps = total > 0 ? 1000. * ms.size() / total : 0.;
    size_t n = std::max<size_t>(1, ms.size()/100);
    std::partial_sort(ms.begin(), ms.begin()+n, ms.end(), std::greater<>());
    double tail = std::accumulate(ms.begin(), ms.begin()+n, 0.);
    out.onePercentLowFps = tail > 0 ? 1000. * n / tail : 0.;
    return out;
}
struct CpuComparison {
    struct Side {
        int64_t ns = 0;
        uint64_t frames = 0;
        uint64_t slow = 0;
        double slowMs = 0, slowCpuMs = 0;
        uint64_t samples = 0;
        double threadMs = 0, offCpuMs = 0, worstMs = 0;
        double average() const { return frames ? ns / 1e6 / frames : 0; }
    } off, on;
    void add(sr::Bench::Phase phase, int64_t ns) {
        if (ns <= 0)
            return;
        if (phase != sr::Bench::Phase::MeasureOff && phase != sr::Bench::Phase::MeasureOn)
            return;
        auto &side = phase == sr::Bench::Phase::MeasureOff ? off : on;
        side.ns += ns;
        ++side.frames;
    }
    void interval(sr::Bench::Phase phase, double ms, int64_t renderNs, int64_t threadNs = 0) {
        if (ms < 16.667 || renderNs <= 0 ||
            (phase != sr::Bench::Phase::MeasureOff && phase != sr::Bench::Phase::MeasureOn)) return;
        auto &s = phase == sr::Bench::Phase::MeasureOff ? off : on;
        if (ms > s.worstMs) s.worstMs = ms;
        if (threadNs >= renderNs && threadNs / 1e6 <= ms) {
            ++s.samples;
            s.threadMs += threadNs / 1e6;
            s.offCpuMs += ms - threadNs / 1e6;
        }
        ++s.slow;
        s.slowMs += ms;
        s.slowCpuMs += renderNs / 1e6;
    }
    std::string result() const {
        if (!off.frames || !on.frames)
            return " | renderLevel CPU n/a | GPU time unavailable";
        char buf[420];
        std::snprintf(buf, sizeof buf,
                      " | renderLevel CPU ms/frame OFF %.3f ON %.3f (%+.1f%%) | GPU time unavailable"
                      " | >=16.667ms count/meanMs/renderCpuMs OFF %llu/%.2f/%.2f ON %llu/%.2f/%.2f",
                      off.average(), on.average(), 100. * (on.average() / off.average() - 1),
                      (unsigned long long)off.slow, off.slow ? off.slowMs/off.slow : 0, off.slow ? off.slowCpuMs/off.slow : 0,
                      (unsigned long long)on.slow, on.slow ? on.slowMs/on.slow : 0, on.slow ? on.slowCpuMs/on.slow : 0);
        auto detail = [](Side const &s) {
            char text[100];
            std::snprintf(text, sizeof text, "%llu/%.2f/%.2f/%.2f", (unsigned long long)s.samples,
                          s.samples ? s.threadMs/s.samples : 0, s.samples ? s.offCpuMs/s.samples : 0, s.worstMs);
            return std::string(text);
        };
        return std::string(buf) + " | slow valid/threadCpuMs/offCpuMs/worstMs OFF " + detail(off) + " ON " + detail(on);
    }
};
struct PersistentMismatch {
    using Time = std::chrono::steady_clock::time_point;
    Time since{}, last{};
    bool active = false;
    bool observe(bool bad, Time now) {
        if (!bad) {
            active = false;
            return false;
        }
        if (!active || now - last > std::chrono::seconds(1)) {
            active = true;
            since = now;
        }
        last = now;
        return now - since >= std::chrono::seconds(3);
    }
};
struct ThreadCheck {
    int update = 0, tick = 0, render = 0, queue = 0;
    bool mismatch() const {
        return render && ((tick && tick != render) || (update && update != render) || (queue && queue != render));
    }
    bool verified() const { return render && tick && update && queue && !mismatch(); }
};
struct Bounds {
    int16_t maxY, minY;
    bool contains(int y) const { return y >= minY && y < maxY; }
};
struct ChunkPos {
    int x, z;
};
inline ChunkPos chunkAt(int x, int z) { return {x >> 4, z >> 4}; }
} // namespace mobile
