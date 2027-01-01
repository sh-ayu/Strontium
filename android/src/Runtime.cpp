#include "ExtraHooks.hpp"
#include "GlStallProbe.hpp"
#include <ctime>
#include <unistd.h>
namespace mobile {
std::string terrainReport();
std::string presentReport();
// Caller holds mutex. Do not resume occlusion during a session after a proven mismatch.
void Runtime::block(const char *why) {
    if (blocked.exchange(true))
        return;
    reason = why;
    ERROR_LOG("Occlusion disabled: %s (update=%d tick=%d render=%d queue=%d)", why, tids.update, tids.tick,
              tids.render, tids.queue);
}
void Runtime::checkThreads() {
    if (threadMismatch.observe(
            tids.mismatch() && Clock::now() - lastTick < 250ms && Clock::now() - lastUpdate < 250ms, Clock::now()))
        block("TID mismatch");
}
static unsigned measuredSide(sr::Bench::Phase phase) {
    return phase == sr::Bench::Phase::MeasureOff  ? ViewportLog::Off
           : phase == sr::Bench::Phase::MeasureOn ? ViewportLog::On
                                                  : ViewportLog::None;
}
void Runtime::abandonDiagnosis(Clock::time_point now) {
    if (!renderStopped(diagnosing, last, now)) return;
    diagnosing = measuring = false;
    endGlStall();
    frames.clear();
    counts = {};
    report.clear();
    last = start = {};
    benchmark = "診断中断 / Diagnosis stopped: no world rendering";
    LOG("%s", benchmark.c_str());
}
void Runtime::update() {
    std::lock_guard lock(mutex);
    auto now = Clock::now();
    abandonDiagnosis(now);

    tids.update = gettid();
    lastUpdate = now;
    const bool changed = updateThread != std::this_thread::get_id();
    if (!cpuSampleDue(changed, now - cpuStart)) return;
    const auto cpu = cpuNow();
    if (changed) {
        updateThread = std::this_thread::get_id();
        initialCpu = cpu;
        cpuStart = now;
        ratio = -1;
    } else {
        ratio = cpu && initialCpu ? 100. * (cpu - initialCpu) /
                                        std::chrono::duration_cast<std::chrono::nanoseconds>(now - cpuStart).count()
                                  : -1;
        initialCpu = cpu;
        cpuStart = now;
    }
}
sr::ConfigData Runtime::frame(RenderOptions &options, bool &measureLevel) {
    std::lock_guard lock(mutex);
    auto now = Clock::now();

    tids.render = gettid();
    if (requestReport) {
        adaptive.controller.pause();
        requestReport = false;
        dryRun = !culling;
        terrainReport();
        presentReport();
        diagnosing = true;
        diagnosis = start = now;
        benchmark = "診断中 / Diagnosing";
        last = {};
        frames.clear();
        outsideWorld.drain(counts);
        outsideWorld.queueThread = 0;
        counts = {};
        timerBaseline = timerDeferrals.load();
        sampleBaseline = timerSkipped.load();
        report = header();
        if (settings.options.glStall) report += beginGlStall(address[Level] - targets[Level].rva) + "\n";
        totals = {};
        totalFrames = totalQueued = totalSkipped = 0;
        totalLevel = totalDispatch = 0;
        sourceMatches = sourceMismatches = 0;
        nearby = -1;
    }
    if (requestBench) {
        adaptive.controller.pause();
        requestBench = false;
        scaleCheck = {};
        scaleStart = renderScaleState();
        if (culling || scaleBench) {
            timerBaseline = timerDeferrals.load();
            sampleBaseline = timerSkipped.load();
            syncBaseline = syncSkipped.load();
            cpuBench = {};
            trial.start(settings.autoPauseCulling, timerBench, sampleBench || scaleBench || syncBench);
            bench.start(now, 10, 2, 2);
            benchIssued.start(timerIssued.load());
            benchSkipped.start(timerSkipped.load());
            benchDeferred.start(timerDeferrals.load());
            viewportReady = (sampleBench || timerBench || syncBench) && beginViewports(address[Level] - targets[Level].rva);
            benchmark = "A/B 計測中 / Running";
        } else
            benchmark = "カリングを有効にしてください / Enable culling first";
    }
    if (bench.running() && !culling && !scaleBench) {
        bench.cancel();
        endViewports();
        benchmark = "中止 / Cancelled";
    }
    if (bench.running()) {
        auto cpu = cpuNow();
        trial.interval(bench.phase(), std::chrono::duration<double, std::milli>(now - last).count(),
                       previousTid == tids.render ? previousRenderNs : 0);
        if (last != Clock::time_point{})
            cpuBench.interval(bench.phase(), std::chrono::duration<double, std::milli>(now-last).count(),
                              previousRenderNs, previousTid == tids.render && previousCpu && cpu ? cpu - previousCpu : 0);
        previousTid = tids.render;
        previousCpu = cpu;
    }
    const bool timerRun = bench.running() && (sampleBench || timerBench || syncBench);
    if (timerRun) {
        auto side = measuredSide(bench.phase());
        benchIssued.step(side, timerIssued.load());
        benchSkipped.step(side, timerSkipped.load());
        benchDeferred.step(side, timerDeferrals.load());
    }
    if (scaleBench && bench.running())
        if (auto side = measuredSide(bench.phase())) {
            auto s = renderScaleState();
            scaleCheck.add(side == ViewportLog::On, s.full, s.real);
        }
    auto result = bench.frame(now);
    if (timerRun) benchSide = measuredSide(bench.phase());
    if (result) {
        benchmark = shortResult(*result) + *result + cpuBench.result();
        if (timerRun) {
            endViewports();
            auto details = timerBenchDetails();
            LOG("%s", details.c_str());
            auto verdict = viewportReady ? viewportLog().verdict() : ViewportLog::Verdict::Unknown;
            benchmark += verdict == ViewportLog::Verdict::Same        ? " | 描画寸法は同じ / Same render size"
                         : verdict == ViewportLog::Verdict::Different ? " | 描画寸法が違う・比較無効 / Render size differs"
                                                                      : " | 描画寸法は不明 / Render size unknown";
        }
        if (scaleBench) {
            auto s = renderScaleState();
            benchmark += " | 解像度 / Render scale 100% -> " + std::to_string(settings.options.renderScale) + "% " + scaleCheck.text() +
                         " changes=" + std::to_string(s.changes - scaleStart.changes) +
                         " refused=" + std::to_string(s.refused - scaleStart.refused) +
                         " waits=" + std::to_string(s.waits - scaleStart.waits);
            benchmark += scaleCheck.valid() ? " 切替を確認 / Applied" : " 切替を確認できず・比較無効 / Not applied, invalid";
        }
        if (syncBench) {
            auto skipped = syncSkipped.load() - syncBaseline;
            benchmark += " | sync-only skipped=" + std::to_string(skipped);
            if (!skipped) benchmark += " (inactive)";
        }
        if (trial.loss()) {
            cullingPaused = true;
            refresh();
            benchmark += " | 両周でフレーム・CPU時間悪化 / Culling paused after both rounds";
        }
        if (sampleBench) {
            auto skipped = timerSkipped.load() - sampleBaseline;
            benchmark += sampleBench8 ? " | sample8-only skipped=" : " | sample-only skipped=";
            benchmark += std::to_string(skipped);
            if (!skipped) benchmark += " (inactive)";
        }
        if (timerBench) {
            auto deferred = timerDeferrals.load() - timerBaseline;
            benchmark += " | timer-only deferred=" + std::to_string(deferred);
            if (!deferred) benchmark += " (inactive)";
        }
        LOG("%s", benchmark.c_str());
    }
    if (last != Clock::time_point{} && now - last < 2s)
        frames.push_back(std::chrono::duration<double, std::milli>(now - last).count());
    if (last == Clock::time_point{})
        start = now;
    last = now;
    measureLevel = needLevelCpu(diagnosing, bench.running());
    options = settings.options;
    if (diagnosing) diagnosticFrame.fetch_add(1, std::memory_order_relaxed);
    auto c = adaptive.apply(settings.value);
    const bool isolated = (sampleBench || timerBench || scaleBench || syncBench) && bench.running();
    setRenderScale(scaleBench && bench.running() && bench.bypass() ? FullScale : settings.options.renderScale);
    c.enabled = culling && (isolated || !bench.bypass()) && !(diagnosing && dryRun);
    const bool defer = on && c.enabled && timerReady &&
                       (isolated ? timerBench && !bench.bypass() : settings.options.deferTimer);
    const bool eight = isolated ? sampleBench8 : settings.options.sampleTimer8;
    const bool sample = on && c.enabled && sampleReady &&
                        (isolated ? sampleBench && !bench.bypass() : (settings.options.sampleTimer || eight));
    sampleUntil.store(sample ? sampleLease(timerMillis(), eight) : 0, std::memory_order_relaxed);
    timerUntil.store(defer ? timerMillis() + 50 : 0, std::memory_order_relaxed);
    const bool sync = on && c.enabled && syncReady &&
                      (isolated ? syncBench && !bench.bypass() : settings.options.skipSync);
    syncUntil.store(sync ? timerMillis() + 50 : 0, std::memory_order_relaxed);
    terrainFast.store(on && c.enabled && sortReady && settings.orderedTerrain, std::memory_order_relaxed);
    c.entityCulling.occlusion &= opaqueReady && !blocked;
    c.blockEntityCulling.occlusion &= opaqueReady && !blocked;
    return c;
}
std::string Runtime::timerBenchDetails() const {
    auto pair = [](const char *name, PhaseCounter const &c) {
        return std::string(" ") + name + "=" + std::to_string(c.sum[0]) + "/" + std::to_string(c.sum[1]);
    };
    return "timerBench OFF/ON" + pair("issued", benchIssued) + pair("skipped", benchSkipped) +
           pair("deferred", benchDeferred) + " autoLevel=" + std::to_string(adaptive.level()) + " " +
           (viewportReady ? viewportLog().describe() : "viewport=unavailable");
}
static std::string temperature() {
    int t;
    if (std::ifstream("/sys/class/power_supply/battery/temp") >> t && t >= -400 && t <= 1000)
        return " batteryC=" + std::to_string(t * 0.1);
    return " batteryC=n/a";
}
void Runtime::end(int64_t ns, bool nested, Counts &local) {
    std::unique_lock lock(mutex);
    if (diagnosing)
        counts.merge(local);
    previousRenderNs = ns;
    cpuBench.add(bench.phase(), ns);
    if (nested)
        counts.nestedNs += ns;
    ++counts.level;
    counts.levelNs += ns;
    auto now = Clock::now();
    bool finish = diagnosing && now - diagnosis >= 10s;
    if (now - start < 1s && !finish)
        return;
    if (diagnosing) {
        outsideWorld.drain(counts);
        if (int tid = outsideWorld.queueThread.exchange(0)) {
            tids.queue = tid;
            checkThreads();
        }
        stats = counts.format(frames, ratio, now - lastNearby < 1500ms ? nearby : -1);
        stats +=
            " spanMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count());
        char details[400];
        std::snprintf(details, sizeof details,
                      " | renderLevel CPU %.3f ms/frame | GPU time unavailable | TID update=%d tick=%d render=%d "
                      "queue=%d | BlockSource match=%u mismatch=%u | occlusion=%s",
                      counts.levelNs / 1e6 / counts.level, tids.update, tids.tick, tids.render, tids.queue,
                      sourceMatches, sourceMismatches,
                      blocked                                             ? reason.c_str()
                      : !opaqueReady                                      ? "signature unavailable"
                      : occlusionStatus(dryRun,
                            culling && settings.value.entityCulling.enabled && settings.value.entityCulling.occlusion,
                            culling && settings.value.blockEntityCulling.enabled && settings.value.blockEntityCulling.occlusion,
                            sourceMatches != 0));
        stats += details;
        stats += " renderSequence=" + std::to_string(diagnosticFrame.load());
        if (threadMismatch.active || sourceMismatch.active)
            stats += " transientMismatch=1";
        stats += counts.describe(counts.level, counts.levelNs, counts.dispatchNs,
                                 std::chrono::duration<double, std::milli>(now - start).count());
        stats += " | actorTests=" + std::to_string(counts.actorTests) +
                 " groupChecks=" + std::to_string(counts.groupChecks) +
                 " groupHits=" + std::to_string(counts.groupHits) +
                 " steps=" + std::to_string(counts.actorSteps) +
                 " unknown=" + std::to_string(counts.actorUnknown) +
                 " exhaustedFrames=" + std::to_string(counts.actorExhausted) +
                 " cellQueries=" + std::to_string(counts.cellQueries) +
                 " cellMisses=" + std::to_string(counts.cellMisses);
        auto extraText = counts.extra.describe();
        stats += extraText;
        totals.add(counts);
        totalFrames += counts.level;
        totalQueued += counts.queued;
        totalSkipped += counts.skipped;
        totalLevel += counts.levelNs;
        totalDispatch += counts.dispatchNs;
        sourceMatches = sourceMismatches = 0;
        LOG("%.*s", int(stats.size() - extraText.size()), stats.c_str());
        LOG("Extra%s", extraText.c_str());
        auto terrain = terrainReport();
        auto present = presentReport();
        LOG("%s", terrain.c_str());
        LOG("%s", present.c_str());
        report += stats + "\n" + terrain + "\n" + present + "\n";
        if (finish) {
            diagnosing = false;
            auto text = summary(std::chrono::duration<double, std::milli>(now - diagnosis).count());
            text += "timerIssue ready=" + std::to_string(sampleReady) +
                    " skipped=" + std::to_string(timerSkipped.load() - sampleBaseline) + "\n";
            text += "gpuSync ready=" + std::to_string(syncReady) + " skippedTotal=" + std::to_string(syncSkipped.load()) + "\n";
            text += "timerDrain ready=" + std::to_string(timerReady) +
                    " requested=" + std::to_string(settings.options.deferTimer) +
                    " deferred=" + std::to_string(timerDeferrals.load() - timerBaseline) + "\n";
            LOG("%s", text.c_str());
            report += text;
            std::vector<std::string> rows;
            if (auto gl = glStallReport(rows); !gl.empty()) {
                for (size_t from = 0, to; from < gl.size(); from = to + 1) {
                    to = std::min(gl.find('\n', from), gl.size());
                    LOG("%s", gl.substr(from, to - from).c_str());
                }
                report += gl;
            }
            auto output = std::move(report);
            benchmark = "保存中 / Saving";
            frames.clear();
            counts = {};
            start = now;
            lock.unlock();
            try {
                save(std::move(output), std::move(rows));
            } catch (...) {
                ERROR_LOG("Cannot start report writer");
                std::lock_guard state(mutex);
                benchmark = "保存失敗 / Save failed";
            }
            return;
        }
    } else if (!frames.empty()) {
        auto f = consumeWindow(frames);
        auto options = settings.value.adaptivePerformance;
        options.enabled &= culling.load();
        adaptive.window(options, std::chrono::duration<double>(now - start).count(), f.averageFps, ratio,
                        busy() || now - lastTick > 250ms);
        char buf[200];
        std::snprintf(buf, sizeof buf, "%.1f FPS | %.2f ms | 1%% low %.1f FPS | main CPU %.1f%%", f.averageFps,
                      f.averageMs, f.onePercentLowFps, ratio);
        stats = std::string(buf) + " | Auto Lv." + std::to_string(adaptive.level()) + " | cap~" +
                (adaptive.cap ? std::to_string(int(adaptive.cap)) : "?");
    }
    frames.clear();
    counts = {};
    start = now;
}
void Runtime::save(std::string text, std::vector<std::string> rows) {
    auto self = shared_from_this();
    std::thread([self, text = std::move(text), rows = std::move(rows)] {
        // logd drops bursts from one process, so leave gaps.
        for (size_t i = 0; i < rows.size(); ++i) {
            LOG("%s", rows[i].c_str());
            if (i % 32 == 31) std::this_thread::sleep_for(20ms);
        }
        if (!rows.empty()) LOG("glStall rows=%zu end", rows.size());
        try {
            auto t = std::time(nullptr);
            std::tm tm{};
            localtime_r(&t, &tm);
            char name[64];
            std::strftime(name, sizeof name, "diagnose-%Y%m%d-%H%M%S.txt", &tm);
            std::ofstream out(self->data / name);
            out.exceptions(std::ios::failbit | std::ios::badbit);
            auto pos = text.find('\n');
            out << text.substr(0, pos) << temperature() << text.substr(pos);
            for (auto &row : rows) out << row << '\n';
            out.close();
            LOG("Diagnostic saved: %s", name);
            std::lock_guard lock(self->mutex);
            if (!self->busy())
                self->benchmark = name;
        } catch (...) {
            ERROR_LOG("Diagnostic file write failed");
            std::lock_guard lock(self->mutex);
            if (!self->busy())
                self->benchmark = "保存失敗 / Save failed";
        }
    }).detach();
}
} // namespace mobile
