#pragma once
#include "ViewportLog.hpp"
inline void viewportTests() {
    using namespace mobile;
    using V = ViewportLog::Verdict;
    auto fill = [](int offWidth, int onWidth, int stray = 0) {
        ViewportLog log;
        for (int i = 0; i < 1000; ++i) {
            log.add(ViewportLog::Off, 2400, 1080);
            log.add(ViewportLog::Off, offWidth, 1080);
            log.add(ViewportLog::On, 2400, 1080);
            log.add(ViewportLog::On, onWidth, 1080);
        }
        for (int i = 0; i < stray; ++i) log.add(ViewportLog::On, 640, 360);
        return log;
    };
    CHECK(ViewportLog{}.verdict() == V::Unknown);
    CHECK(fill(1200, 1200).verdict() == V::Same);
    // A one pixel change is a different render size.
    CHECK(fill(2399, 2398).verdict() == V::Different);
    CHECK(fill(1200, 1200, 1).verdict() == V::Same);
    CHECK(fill(1200, 1200, 40).verdict() == V::Different);
    // Calls outside the measured part are not counted.
    ViewportLog log;
    log.add(ViewportLog::None, 1, 1);
    CHECK(log.used == 0 && log.total[0] == 0);
    // The size is sometimes reduced on one side only.
    for (int i = 0; i < 100; ++i) {
        log.add(ViewportLog::Off, 2400, 1080);
        log.add(ViewportLog::On, i < 95 ? 2400 : 2280, i < 95 ? 1080 : 1026);
    }
    CHECK(log.verdict() == V::Different);
    CHECK(log.describe().find("viewport=DIFFERENT calls=100/100 lost=0/0 2400x1080=100.00%/95.00% 2280x1026=0.00%/5.00%") == 0);
    // Never claim equality when the table was too small.
    ViewportLog full;
    for (int i = 0; i <= int(ViewportLog::Max); ++i) {
        full.add(ViewportLog::Off, i, 1);
        full.add(ViewportLog::On, i, 1);
    }
    CHECK(full.lost[0] == 1 && full.verdict() == V::Unknown);
    PhaseCounter c;
    c.start(10);
    c.step(ViewportLog::None, 15);
    c.step(ViewportLog::Off, 18);
    c.step(ViewportLog::On, 25);
    c.step(ViewportLog::Off, 26);
    CHECK(c.sum[0] == 4 && c.sum[1] == 7);
}
