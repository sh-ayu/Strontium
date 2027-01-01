#include "DrawProfile.hpp"
#include "TimerPolicy.hpp"
#include "GlStall.hpp"
void glStallTests() {
    using namespace gl_stall;
    UniformTrace trace;
    UniformCounts stats;
    uint32_t matrix[16]{};
    auto upload = [&] { trace.observe(stats, 0, 95, 2, 1, matrix); trace.finish(stats, true); };
    upload(); upload();
    matrix[15] = 1;
    upload();
    CHECK(stats.bins[0].calls == 3 && stats.bins[0].compared == 2 && stats.bins[0].equal == 1);
    CHECK(stats.sameRangeEqual == 1 && stats.sameRangeUnknown == 1);
    trace.invalidate();
    upload();
    trace.observe(stats, 2, 95, 2, 2, matrix);
    upload();
    CHECK(stats.bins[0].compared == 2 && stats.sameRangeUnknown == 3);
    UniformCounts merged;
    merged.merge(stats);
    CHECK(merged.line().find("mat4=5/2/1") != std::string::npos);
    {
        UniformTrace decoder;
        UniformCounts seen;
        auto send = [&](uint32_t call, uint32_t program, uint32_t site = 0x135f6600) {
            decoder.observe(seen, 0, program, 2, 1, matrix, false, site, call);
        };
        send(1, 4); send(2, 4); send(4, 4); send(5, 5);
        send(6, 5, 123); send(7, 5);
        decoder.invalidate();
        send(8, 5);
        matrix[15] ^= 1;
        send(9, 5);
        CHECK(seen.replay == 7 && seen.consecutive == 1 && seen.candidateBytes == 64);
        UniformCounts copy;
        copy.merge(seen);
        CHECK(copy.line().find("replay=7 consecutive=1 candidateBytes=64") != std::string::npos);
    }
    MeshTrace mt;
    MeshCounts mc;
    MeshTrace::Range range{0, 0x135f4474, 0, 108, 8, 0x1403, 6, 4};
    mt.seenVertex = true;
    auto issue = [&](unsigned pos) {
        mt.stream.attribute(2, 9, 16, pos);
        mt.stream.pending = 0;
        mt.draw(mc, range, 1);
    };
    issue(0); issue(16);
    CHECK(mc.contiguous == 1 && mc.six == 1);
    mt.uniform = true;
    issue(32);
    CHECK(mc.same == 2 && mc.quiet == 1);
    range.ebo = 0;
    issue(48); issue(64);
    CHECK(mc.same == 2 && mc.known == 3);
    range.ebo = 8;
    issue(80); issue(128);
    CHECK(mc.contiguous == 1 && mc.quiet == 2);
    DrawFrame profile;
    DrawProfile total(256);
    DrawState state;
    state.framebuffer(0x8ca8, 2);
    CHECK(state.fb == UINT32_MAX);
    state.framebuffer(0x8ca9, 3);
    CHECK(state.fb == 3);
    state.buffer(profile, 0x8892, 5);
    state.buffer(profile, 0x8893, 9);
    state.buffer(profile, 0x8892, 5);
    CHECK(profile.binds == 2 && profile.repeats == 1);
    for (unsigned i = 0; i < 500; ++i) {
        profile.record({0, i, 3, 4, 6, 4}, 0, 0, 0);
    }
    total.merge(profile);
    total.merge(profile);
    unsigned observed = total.overflow;
    for (auto &e : total.table) observed += e.hits;
    CHECK(total.overflow > 0 && observed == 1000 && total.calls[0] == 1000);
    std::vector<std::string> detail;
    total.emit(detail, names);
    CHECK(detail.at(1).find("total=1000") != std::string::npos);
    DrawProfile wide;
    wide.merge(profile);
    CHECK(wide.overflow == 0);
    DrawKey key{0, 5, 3, 4, 6, 4, 1};
    profile.record(key, 0, 0x1403, 9);
    profile.record(key, 12, 0x1403, 9);
    profile.record(key, 24, 0x1403, 10);
    CHECK(profile.adjacent == 1);
    Data d;
    auto frame = [](uint32_t id, uint64_t a, uint64_t b) {
        Frame f;
        f.id = id;
        f.start = id * 10000000ll;
        f.wall = 2000000;
        f.gpuBegin = a;
        f.gpuEnd = b;
        f.calls = 100;
        return f;
    };
    CHECK(gpu({}).samples == 0 && gpu({frame(1, 0, 0)}).samples == 0);
    // Half busy, with one repeated result, one unavailable result and one reversed pair.
    auto half = gpu({frame(1, 10000000, 15000000), frame(2, 10000000, 15000000), frame(3, 0, 0),
                     frame(4, 25000000, 20000000), frame(5, 20000000, 25000000)});
    CHECK(half.samples == 2 && half.p50 == 5 && half.busy > 66.6 && half.busy < 66.7);
    // Overlap and full containment must not count twice.
    auto full = gpu({frame(1, 10000000, 20000000), frame(2, 15000000, 25000000), frame(3, 16000000, 17000000)});
    CHECK(full.samples == 3 && full.busy > 99.99 && full.busy < 100.01);
    for (uint32_t i = 1; i <= 9; ++i) d.add(frame(i, i * 10000000, i * 10000000 + 5000000));
    Slow s;
    s.wall = 8000000;
    s.off = 7500000;
    s.caller = 0x135f7b38;
    s.call = 0;
    d.add(s);
    d.add(s);
    s.call = Gap;
    s.off = 5000000;
    d.add(s);
    auto text = summary(d);
    CHECK(text.find("top glDrawArrays caller=135f7b38 n=2 wallMs=16.0 offMs=15.0 maxMs=8.00 offShare=75.0%") !=
          std::string::npos);
    CHECK(text.find("top gap") > text.find("top glDrawArrays"));
    CHECK(summary({}).find("(unavailable)") != std::string::npos);
    auto r = rows(d);
    CHECK(r.size() == 5 && r[2].find(" gap ") != std::string::npos);
    CHECK(r[3].starts_with("gf 1,10000,2000,0,0,10000,5000,0,0,100 2,") && r[4].starts_with("gf 9,"));
    for (auto &row : r) CHECK(row.size() < 1000);
    for (size_t i = 0; i < Data::MaxSlow; ++i) d.add(s);
    CHECK(d.slow.size() == Data::MaxSlow && d.dropped == 3);

    auto now = Clock::now();
    CHECK(!renderStopped(false, now - 9s, now) && !renderStopped(true, {}, now));
    CHECK(!renderStopped(true, now - 2s, now) && renderStopped(true, now - 3s, now));
    CHECK(!mismatchDisables(false, true, true) && !mismatchDisables(true, false, false));
    CHECK(mismatchDisables(true, true, false) && mismatchDisables(true, false, true));

    CHECK(optionalPoll(0x135f5ae0) && !optionalPoll(0x135f63a4) && !optionalPoll(0x135f63cc));
    TimerDelay delay;
    TimerRing ring{32, 0, 1, 31};
    CHECK(delay.defer(1, ring, 10));
    CHECK(delay.defer(1, ring, 21));
    CHECK(!delay.defer(1, ring, 22));
    CHECK(!delay.defer(1, ring, 25));
    CHECK(!delay.defer(1, {32, 0, 0, 0}, 25));
    CHECK(!delay.defer(1, {32, 3, 3, 0}, 25));
    CHECK(!delay.defer(1, {32, 1, 25, 0}, 25));
    CHECK(!delay.defer(1, {0, 0, 0, 0}, 25));
    CHECK(!delay.defer(1, {32, 32, 2, 0}, 25));
    CHECK(delay.defer(1, {32, 1, 2, 0}, 25));
    auto q = 1ull << 28;
    CHECK(gpu({frame(1,q,2*q),frame(2,2*q,3*q)}).samples == 0);
    Settings old;
    CHECK(old.parse(Json::parse(R"({"androidRender":{"clip":true,"misses":7},"later":1})")));
    CHECK(!old.options.sampleTimer);
    CHECK(edit(old, "sampleTimer", "true") && old.options.sampleTimer);
    CHECK(old.encode()["androidRender"]["sampleTimer"] == true);
    CHECK(!old.parse(Json::parse(R"({"androidRender":{"sampleTimer":1}})")));
    TimerSampler sampler;
    unsigned skipped = 0;
    for (int i = 0; i < 940; ++i)
        skipped += sampler.skip(1, 0x135f1a74, 256, 0, i * 10, i * 10 + 50);
    CHECK(skipped == 705);
    CHECK(!sampler.skip(1, 0x135f2480, 256, 0, 9400, 9450));
    CHECK(!sampler.skip(1, 0x135f1a74, 256, 1, 9400, 9450));
    CHECK(!sampler.skip(1, 0x135f1a74, 255, 0, 9400, 9450));
    CHECK(!sampler.skip(1, 0x135f1a74, 256, 0, 9450, 9450));
    CHECK(!sampler.skip(1, 0x135f1a74, 256, 0, 9451, 9500));
    CHECK(sampler.skip(1, 0x135f1a74, 256, 0, 9460, 9500));
    CHECK(!sampler.skip(2, 0x135f1a74, 256, 0, 9461, 9500));
    delay.result(1, true);
    CHECK(!delay.defer(1, {32, 3, 3, 2}, 26));
    delay.result(1, false);
    CHECK(delay.defer(1, {32, 3, 3, 2}, 27));
    CHECK(!old.options.deferTimer);
    CHECK(edit(old, "deferTimer", "true") && old.options.deferTimer);
    CHECK(old.encode()["androidRender"]["deferTimer"] == true);
    CHECK(!old.options.glStall && old.options.clip && old.encode()["androidRender"]["glStall"] == false);
    CHECK(edit(old, "glStall", "true") && old.options.glStall && old.options.misses == 7);
    CHECK(old.encode()["later"] == 1 && !edit(old, "glStall", "2"));
    CHECK(!old.parse(Json::parse(R"({"androidRender":{"glStall":"yes"}})")) && old.options.glStall);
}
