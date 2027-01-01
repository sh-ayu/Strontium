#pragma once
#include "CullingTrial.hpp"

inline void cullingTrialTests() {
    using Phase = sr::Bench::Phase;
    auto run = [](bool enabled, bool timer, bool sample, double wall, int cpu, bool repeat, int count) {
        mobile::CullingTrial trial;
        trial.start(enabled, timer, sample);
        for (int i = 0; i < 4; ++i) {
            bool on = i == 1 || i == 2;
            bool loss = on && (repeat || i == 1);
            trial.interval(on ? Phase::WarmOn : Phase::WarmOff, 500, 0);
            for (int n = 0; n < count; ++n)
                trial.interval(on ? Phase::MeasureOn : Phase::MeasureOff, loss ? wall : 20,
                               loss ? cpu : 4000000);
        }
        return trial.loss();
    };
    CHECK(run(true, false, false, 22, 5000000, true, 250));
    CHECK(!run(false, false, false, 22, 5000000, true, 250));
    CHECK(!run(true, true, false, 22, 5000000, true, 250));
    CHECK(!run(true, false, true, 22, 5000000, true, 250));
    CHECK(!run(true, false, false, 22, 5000000, false, 250));
    CHECK(!run(true, false, false, 22, 4000000, true, 250));
    CHECK(!run(true, false, false, 20, 5000000, true, 250));
    CHECK(!run(true, false, false, 22, 5000000, true, 50));
    CHECK(!run(true, false, false, 120, 5000000, true, 250));
}
