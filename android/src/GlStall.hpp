#pragma once
// Pure part of the opt-in GL stall recording: storage and text. No GL or Android calls.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>
namespace mobile::gl_stall {
// Names come from GlSlots.inc. The extra entry covers time between two observed calls.
inline constexpr const char *names[] = {
#define GL_SLOT(name, rva, source, kind, a, b, ...) #name,
#include "GlSlots.inc"
#undef GL_SLOT
    "gap"};
inline constexpr unsigned Gap = std::size(names) - 1;
inline constexpr int64_t Threshold = 1000000;

struct Slow {
    int64_t start{}, wall{}, off{}; // ns, steady clock. off = time the thread was not running.
    uint32_t caller{}, a{}, b{}, target{}, frame{}, index{};
    int tid{};
    uint16_t call{};
};
struct Frame {
    int64_t start{}, wall{}, off{}, swap{};
    uint64_t gpuBegin{}, gpuEnd{}; // Result of an earlier frame. Zero when the timer is off.
    int64_t waitRender{}, waitSubmit{};
    uint32_t id{}, calls{}, draws{};
};
struct Data {
    static constexpr size_t MaxSlow = 4096, MaxFrames = 4096;
    std::vector<Slow> slow;
    std::vector<Frame> frames;
    size_t dropped = 0;
    void reserve() {
        slow.reserve(MaxSlow);
        frames.reserve(MaxFrames);
    }
    void add(Slow const &s) { slow.size() < MaxSlow ? slow.push_back(s) : void(++dropped); }
    void add(Frame const &f) { frames.size() < MaxFrames ? frames.push_back(f) : void(++dropped); }
};
struct Gpu {
    size_t samples = 0;
    double p50 = 0, p95 = 0, mean = 0, busy = 0; // ms, busy in percent of the covered span
};
inline double rank(std::vector<double> &v, double p) {
    if (v.empty()) return 0;
    auto n = std::min(v.size() - 1, size_t(p * double(v.size())));
    std::nth_element(v.begin(), v.begin() + n, v.end());
    return v[n];
}
// The game repeats an old result until a new one is ready. Overlapping frames count once.
inline bool coarseTimer(std::vector<Frame> const &frames) {
    // Reject a clock quantized to 2^28 ns as observed on the 13T.
    unsigned count = 0;
    for (auto &f : frames) {
        if (!f.gpuBegin) continue;
        if ((f.gpuBegin | f.gpuEnd) & ((1ull << 28) - 1)) return false;
        ++count;
    }
    return count >= 2;
}
inline Gpu gpu(std::vector<Frame> const &frames) {
    if (coarseTimer(frames)) return {};
    std::vector<std::pair<uint64_t, uint64_t>> t;
    for (auto &f : frames)
        if (f.gpuBegin && f.gpuEnd > f.gpuBegin && f.gpuEnd - f.gpuBegin < 1000000000)
            t.push_back({f.gpuBegin, f.gpuEnd});
    std::sort(t.begin(), t.end());
    t.erase(std::unique(t.begin(), t.end()), t.end());
    Gpu out{t.size()};
    if (t.empty()) return out;
    std::vector<double> ms;
    uint64_t covered = 0, end = t[0].first, last = 0;
    for (auto [a, b] : t) {
        ms.push_back(double(b - a) / 1e6);
        out.mean += ms.back() / double(t.size());
        if (b > end) covered += b - std::max(a, end), end = b;
        last = end;
    }
    out.busy = 100. * double(covered) / double(last - t[0].first);
    out.p50 = rank(ms, .5);
    out.p95 = rank(ms, .95);
    return out;
}
inline std::string summary(Data const &d) {
    std::vector<double> wall, waits, swaps;
    uint64_t calls = 0, draws = 0;
    for (auto &f : d.frames) {
        wall.push_back(f.wall / 1e6);
        waits.push_back(f.waitRender / 1e6);
        swaps.push_back(f.swap / 1e6);
        calls += f.calls;
        draws += f.draws;
    }
    auto g = gpu(d.frames);
    auto n = std::max<size_t>(1, d.frames.size());
    char buf[512];
    std::snprintf(buf, sizeof buf,
                  "glStall frames=%zu submitMs p50/p95=%.2f/%.2f waitRenderMs p50/p95=%.2f/%.2f swapMs p95=%.2f "
                  "calls/frame=%.0f draws/frame=%.0f dropped=%zu\n"
                  "glStall nativeGpu samples=%zu meanMs=%.2f p50=%.2f p95=%.2f busy=%.1f%%%s\n",
                  d.frames.size(), rank(wall, .5), rank(wall, .95), rank(waits, .5), rank(waits, .95),
                  rank(swaps, .95), double(calls) / double(n), double(draws) / double(n), d.dropped, g.samples, g.mean,
                  g.p50, g.p95, g.busy, g.samples ? "" : coarseTimer(d.frames) ? " (unavailable: quantized)" : " (unavailable)");
    std::string text = buf;
    struct Sum {
        size_t n = 0;
        int64_t wall = 0, off = 0, peak = 0;
    };
    std::map<std::pair<uint16_t, uint32_t>, Sum> groups;
    int64_t total = 0;
    for (auto &s : d.slow) {
        auto &x = groups[{s.call, s.caller}];
        ++x.n;
        x.wall += s.wall;
        x.off += s.off;
        x.peak = std::max(x.peak, s.wall);
        total += s.off;
    }
    std::vector<std::pair<std::pair<uint16_t, uint32_t>, Sum>> order(groups.begin(), groups.end());
    std::stable_sort(order.begin(), order.end(), [](auto &a, auto &b) { return a.second.off > b.second.off; });
    if (order.size() > 24) order.resize(24);
    for (auto &[key, x] : order) {
        std::snprintf(buf, sizeof buf, "glStall top %s caller=%x n=%zu wallMs=%.1f offMs=%.1f maxMs=%.2f offShare=%.1f%%\n",
                      names[std::min<unsigned>(key.first, Gap)], key.second, x.n, x.wall / 1e6, x.off / 1e6,
                      x.peak / 1e6, total ? 100. * double(x.off) / double(total) : 0.);
        text += buf;
    }
    return text;
}
// Compact rows for logcat, which is the only way to read the data on a device without root.
inline std::vector<std::string> rows(Data const &d) {
    std::vector<std::string> out;
    char buf[256];
    for (auto &s : d.slow) {
        std::snprintf(buf, sizeof buf, "gs t=%lld f=%u i=%u %s w=%.2f off=%.2f r=%x a=%u b=%u fb=%u tid=%d",
                      (long long)(s.start / 1000), s.frame, s.index, names[std::min<unsigned>(s.call, Gap)],
                      s.wall / 1e6, s.off / 1e6, s.caller, s.a, s.b, s.target, s.tid);
        out.push_back(buf);
    }
    for (size_t i = 0; i < d.frames.size(); ++i) {
        auto &f = d.frames[i];
        auto us = [](int64_t v) { return (long long)(v / 1000); };
        std::snprintf(buf, sizeof buf, "%u,%lld,%lld,%lld,%lld,%llu,%lld,%lld,%lld,%u", f.id, us(f.start), us(f.wall),
                      us(f.off), us(f.swap), (unsigned long long)(f.gpuBegin / 1000),
                      us(int64_t(f.gpuEnd - f.gpuBegin)), us(f.waitRender), us(f.waitSubmit), f.calls);
        if (i % 8 == 0) out.push_back("gf");
        out.back() += std::string(" ") + buf;
    }
    return out;
}
} // namespace mobile::gl_stall
