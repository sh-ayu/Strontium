#pragma once
#include "core/Bench.hpp"

namespace mobile {
// The standard benchmark alternates OFF/ON then ON/OFF. Require agreement
// across both orders and both clocks. Never infer a loss from FPS alone.
class CullingTrial {
    using Phase = sr::Bench::Phase;
    struct Segment {
        int count{};
        double wall{}, cpu{};
        bool losesTo(const Segment &off) const {
            if (count < 90 || off.count < 90 || wall < 4900 || off.wall < 4900) return false;
            double w = off.wall / off.count, c = off.cpu / off.count;
            return wall / count > w * 1.05 && wall / count > w + 0.5 &&
                   cpu / count > c * 1.05 && cpu / count > c + 0.2;
        }
    } parts[4]{};
    int index = -1;
    Phase previous = Phase::Idle;
    bool valid = false;

public:
    void start(bool enabled, bool timerOnly, bool sampleOnly) {
        *this = {};
        valid = enabled && !timerOnly && !sampleOnly;
    }
    void interval(Phase phase, double ms, int64_t renderNs) {
        if (!valid) return;
        if (phase != previous) {
            previous = phase;
            if (phase == Phase::MeasureOff || phase == Phase::MeasureOn) {
                ++index;
                if (index >= 4 || ((index == 1 || index == 2) != (phase == Phase::MeasureOn)))
                    valid = false;
            }
        }
        if (!valid || (phase != Phase::MeasureOff && phase != Phase::MeasureOn)) return;
        if (!(ms > 0 && ms <= 100) || renderNs <= 0 || renderNs > ms * 1e6) {
            valid = false;
            return;
        }
        auto &s = parts[index];
        ++s.count;
        s.wall += ms;
        s.cpu += renderNs / 1e6;
    }
    bool loss() const {
        return valid && index == 3 && parts[1].losesTo(parts[0]) && parts[2].losesTo(parts[3]);
    }
};
} // namespace mobile
