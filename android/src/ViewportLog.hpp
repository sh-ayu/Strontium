#pragma once
// Pure part of the render size check for A/B runs. No GL or Android calls.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
namespace mobile {
// Written by the GL thread, read after the run. Caller provides the locking.
struct ViewportLog {
    enum Side : unsigned { None, Off, On };
    struct Row {
        int32_t width{}, height{};
        std::array<uint64_t, 2> calls{};
    };
    static constexpr size_t Max = 64;
    std::array<Row, Max> rows{};
    size_t used = 0;
    std::array<uint64_t, 2> total{}, lost{};

    void add(unsigned side, int32_t w, int32_t h) {
        if (side != Off && side != On) return;
        ++total[side - 1];
        size_t i = 0;
        while (i < used && (rows[i].width != w || rows[i].height != h)) ++i;
        if (i == Max) {
            ++lost[side - 1];
            return;
        }
        if (i == used) rows[used++] = {w, h, {}};
        ++rows[i].calls[side - 1];
    }
    double share(Row const &r, unsigned side) const {
        return total[side - 1] ? double(r.calls[side - 1]) / double(total[side - 1]) : 0;
    }
    // Same: every size appears on both sides with the same share. A few calls may fall on the
    // other side of a phase change, or belong to a short-lived view, so sizes below 0.1% are ignored.
    enum class Verdict { Unknown, Same, Different };
    Verdict verdict() const {
        if (!total[0] || !total[1] || lost[0] || lost[1]) return Verdict::Unknown;
        for (size_t i = 0; i < used; ++i) {
            auto off = share(rows[i], Off), on = share(rows[i], On);
            if (std::max(off, on) < .001) continue;
            if (!rows[i].calls[0] || !rows[i].calls[1] || std::abs(off - on) > .01) return Verdict::Different;
        }
        return Verdict::Same;
    }
    std::string describe() const {
        auto v = verdict();
        std::string out = v == Verdict::Same        ? "viewport=same"
                          : v == Verdict::Different ? "viewport=DIFFERENT"
                                                    : "viewport=unknown";
        char buf[96];
        std::snprintf(buf, sizeof buf, " calls=%llu/%llu lost=%llu/%llu", (unsigned long long)total[0],
                      (unsigned long long)total[1], (unsigned long long)lost[0], (unsigned long long)lost[1]);
        out += buf;
        std::vector<Row> order(rows.begin(), rows.begin() + used);
        std::stable_sort(order.begin(), order.end(), [](Row const &a, Row const &b) {
            return int64_t(a.width) * a.height > int64_t(b.width) * b.height;
        });
        for (auto &r : order) {
            std::snprintf(buf, sizeof buf, " %dx%d=%.2f%%/%.2f%%", r.width, r.height, 100 * share(r, Off),
                          100 * share(r, On));
            out += buf;
        }
        return out;
    }
};
// Differences of a running counter, taken only between measured frames.
struct PhaseCounter {
    uint64_t last{};
    std::array<uint64_t, 2> sum{};
    void start(uint64_t now) { *this = {now, {}}; }
    void step(unsigned side, uint64_t now) {
        if (side == ViewportLog::Off || side == ViewportLog::On) sum[side - 1] += now - last;
        last = now;
    }
};
} // namespace mobile
