#pragma once
#include "core/Bench.hpp"
#include "Decisions.hpp"
#include "ExtraStats.hpp"
#include <array>
#include <cstdint>
#include <cstdio>
#include <unordered_set>
namespace mobile {
// The 1.26.71.1 Batch entry compares two pointers before taking its empty path.
// Do not assume element size, dereference the span, or count it as GPU draws.
struct BatchTiming {
    enum Kind { Empty, Nonempty, Unknown, Count };
    struct Sample { size_t calls{}; int64_t cpu{}, wall{}, peak{}; };
    std::array<Sample, Count> data{};
    static Kind classify(bool readable, uintptr_t first, uintptr_t last) {
        if (!readable || last < first || (first && first < 65536) || (!first && last)) return Unknown;
        return first == last ? Empty : Nonempty;
    }
    void add(Kind k, Sample s) {
        auto &d = data[k];
        d.calls += s.calls;
        d.cpu += s.cpu;
        d.wall += s.wall;
        if (s.peak > d.peak) d.peak = s.peak;
    }
    std::string describe() const {
        std::string out = "worldBatch calls/cpuMs/wallMs/maxWallMs";
        const char *names[] = {"empty", "nonempty", "unknown"};
        for (size_t i = 0; i < Count; ++i) {
            char buf[128];
            const auto &d = data[i];
            std::snprintf(buf, sizeof buf, " %s=%zu/%.3f/%.3f/%.3f", names[i], d.calls,
                          d.cpu / 1e6, d.wall / 1e6, d.peak / 1e6);
            out += buf;
        }
        return out;
    }
};
struct Profile {
    BatchTiming worldBatch;
    ExtraStats extra;
    std::array<size_t, size_t(Decision::Count)> reasons{};
    int64_t queueNs = 0, batchNs = 0, decisionNs = 0, updateNs = 0, tickNs = 0, nestedNs = 0;
    size_t batches = 0;
    size_t cellQueries = 0, cellMisses = 0;
    size_t groupChecks = 0, groupHits = 0;
    size_t actorSteps = 0, actorUnknown = 0, actorExhausted = 0, actorTests = 0;
    size_t n(Decision d) const { return reasons[size_t(d)]; }
    size_t potential() const { return n(Decision::Distance) + n(Decision::Outside) + n(Decision::Hidden); }
    void add(Profile const &p) {
        extra.add(p.extra);
        for (size_t i = 0; i < BatchTiming::Count; ++i)
            worldBatch.add(static_cast<BatchTiming::Kind>(i), p.worldBatch.data[i]);
        for (size_t i = 0; i < reasons.size(); ++i)
            reasons[i] += p.reasons[i];
        queueNs += p.queueNs;
        batchNs += p.batchNs;
        decisionNs += p.decisionNs;
        updateNs += p.updateNs;
        tickNs += p.tickNs;
        nestedNs += p.nestedNs;
        batches += p.batches;
        cellQueries += p.cellQueries;
        cellMisses += p.cellMisses;
        actorSteps += p.actorSteps;
        actorUnknown += p.actorUnknown;
        actorExhausted += p.actorExhausted;
        actorTests += p.actorTests;
        groupChecks += p.groupChecks;
        groupHits += p.groupHits;
    }
    double accounted(int64_t levelNs) const { return (levelNs + updateNs + tickNs - nestedNs) / 1e6; }
    std::string describe(size_t levels, int64_t levelNs, int64_t dispatchNs, double spanMs) const {
        const double frames = levels ? double(levels) : 1;
        auto pct = [&](double ms) { return spanMs > 0 ? 100. * ms / spanMs : 0.; };
        auto sum = accounted(levelNs);
        char buf[1400];
        std::snprintf(
            buf, sizeof buf,
            " | candidates distance=%zu outside=%zu hidden=%zu | reasons noWorld=%zu batchMismatch=%zu "
            "cameraFailed=%zu nonFullDraw=%zu protected=%zu invalidBox=%zu noTick=%zu visible=%zu | CPU total ms "
            "decision=%.3f queue=%.3f batch=%.3f (%zu calls) queuePlusBatch=%.3f entityUpper=%.3f | CPU ms/frame "
            "renderLevel=%.3f "
            "(%.1f%%) update=%.3f (%.1f%%) tick=%.3f (%.1f%%) combined=%.3f (%.1f%%) residual=%.3f (%.1f%%)",
            n(Decision::Distance), n(Decision::Outside), n(Decision::Hidden), n(Decision::NoWorld),
            n(Decision::BatchMismatch), n(Decision::CameraFailed), n(Decision::ShadowPass), n(Decision::Protected),
            n(Decision::InvalidBox), n(Decision::NoTick), n(Decision::Draw), decisionNs / 1e6, queueNs / 1e6,
            batchNs / 1e6, batches, (queueNs + batchNs) / 1e6, (queueNs + batchNs + dispatchNs) / 1e6,
            levelNs / 1e6 / frames, pct(levelNs / 1e6), updateNs / 1e6 / frames, pct(updateNs / 1e6),
            tickNs / 1e6 / frames, pct(tickNs / 1e6), sum / frames, pct(sum), (spanMs - sum) / frames,
            pct(spanMs - sum));
        return buf;
    }
};
struct Counts : Profile {
    uint64_t queued = 0, accepted = 0, individual = 0, skipped = 0, passes[5]{}, dispatch = 0, level = 0,
             eligible = 0;
    int64_t levelNs = 0, dispatchNs = 0;
    std::unordered_set<uintptr_t> actors, queueActors;
    void merge(Counts &c) {
        add(c);
        queued += c.queued;
        accepted += c.accepted;
        individual += c.individual;
        skipped += c.skipped;
        dispatch += c.dispatch;
        dispatchNs += c.dispatchNs;
        eligible += c.eligible;
        for (int i = 0; i < 5; ++i)
            passes[i] += c.passes[i];
        actors.merge(c.actors);
        queueActors.merge(c.queueActors);
    }
    void queue(unsigned pass, bool result, bool culled, uintptr_t actor) {
        ++queued;
        ++passes[pass < 4 ? pass : 4];
        queueActors.insert(actor);
        if (culled)
            ++skipped;
        else if (result)
            ++accepted;
        else
            ++individual;
    }
    std::string format(std::vector<double> const &frames, double busy, int nearby) const {
        auto f = sr::summarize(frames);
        char buf[1024];
        auto total = accepted + individual;
        std::snprintf(
            buf, sizeof buf,
            "%.1f FPS | %.2f ms | 1%% low %.1f FPS | main CPU %.1f%% | renderLevel %zu (%.3f ms CPU) | dispatch "
            "%zu (%.3f ms CPU) unique=%zu nearbyMob128=%d | queue=%zu unique=%zu accepted=%zu (%.1f%%) "
            "individual=%zu (%.1f%%) skipped=%zu eligible=%zu shadow[0,1,2,3,other]=%zu,%zu,%zu,%zu,%zu",
            f.averageFps, f.averageMs, f.onePercentLowFps, busy, size_t(level), levelNs / 1e6, size_t(dispatch),
            dispatchNs / 1e6, actors.size(), nearby, size_t(queued), queueActors.size(), size_t(accepted),
            total ? 100. * accepted / total : 0., size_t(individual), total ? 100. * individual / total : 0.,
            size_t(skipped), size_t(eligible), size_t(passes[0]), size_t(passes[1]), size_t(passes[2]),
            size_t(passes[3]), size_t(passes[4]));
        return buf;
    }
};
// One plain line in front of the detailed A/B report. Empty when the report has another form.
inline std::string shortResult(std::string const &report) {
    double off, offLow, on, onLow;
    if (std::sscanf(report.c_str(), "OFF %lf FPS (1%% low %lf, %*f ms) | ON %lf FPS (1%% low %lf,", &off, &offLow, &on,
                    &onLow) != 4 || off <= 0)
        return {};
    char buf[200];
    std::snprintf(buf, sizeof buf, "結果 / Result: %.1f → %.1f FPS (%+.1f%%), 1%% low %.1f → %.1f\n", off, on,
                  (on / off - 1) * 100, offLow, onLow);
    return buf;
}
} // namespace mobile
