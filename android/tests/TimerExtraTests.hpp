#pragma once
#include "TimerPolicy.hpp"
#include "MenuSchema.hpp"
inline void timerExtraTests() {
    using namespace mobile;
    Settings settings, restored;
    CHECK(settings.parse(Json::object()));
    CHECK(!settings.options.sampleTimer8 && !settings.options.groupOcclusion);
    CHECK(edit(settings, "sampleTimer8", "true"));
    CHECK(edit(settings, "groupOcclusion", "true"));
    CHECK(restored.parse(settings.encode()));
    CHECK(restored.options.sampleTimer8 && restored.options.groupOcclusion && !restored.options.sampleTimer);
    TimerSampler sampler;
    auto skip = [&](int64_t now, bool eight = true, unsigned forced = 0) {
        auto lease = sampleLease(now, eight);
        return sampler.skip(1, 0x135f1a74, 256, forced, now, lease / 2, lease % 2 != 0);
    };
    for (int i = 0; i < 17; ++i) CHECK(skip(i * 10) == (i % 8 != 0));
    CHECK(skip(195) && skip(230) && skip(259));
    CHECK(!skip(260));
    CHECK(skip(261) && !skip(262, true, 1) && !skip(263));
    for (int i = 0; i < 9; ++i) CHECK(skip(264 + i * 35, false) == (i % 4 != 0));
    CHECK(!skip(545));
    CHECK(!sampler.skip(1, 0x135f1a74, 256, 0, 546, 546, true));
}
