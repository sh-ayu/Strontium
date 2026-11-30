#include "core/Bench.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <numeric>

namespace sr {

FrameSummary summarize(std::vector<double> const& frameMs) {
    FrameSummary out;
    out.frames = frameMs.size();
    if (frameMs.empty()) return out;
    double const total = std::accumulate(frameMs.begin(), frameMs.end(), 0.0);
    out.seconds = total / 1000.0;
    out.averageMs = total / static_cast<double>(frameMs.size());
    out.averageFps = total > 0 ? 1000.0 * static_cast<double>(frameMs.size()) / total : 0;

    std::vector<double> sorted = frameMs;
    std::sort(sorted.begin(), sorted.end(), std::greater<>());
    std::size_t const worst = std::max<std::size_t>(1, sorted.size() / 100);
    double const worstTotal = std::accumulate(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(worst), 0.0);
    out.onePercentLowFps = worstTotal > 0 ? 1000.0 * static_cast<double>(worst) / worstTotal : 0;
    return out;
}

void Bench::start(Clock::time_point now, double measureSeconds, double warmSeconds) {
    mMeasure = measureSeconds;
    mWarm = warmSeconds;
    mOff.clear();
    mOn.clear();
    enter(Phase::WarmOff, now);
    mLastFrame.reset();
}

void Bench::enter(Phase phase, Clock::time_point now) {
    // The previous frame time is kept, so the first interval of a phase is not lost.
    mPhase = phase;
    mPhaseStart = now;
}

std::optional<std::string> Bench::frame(Clock::time_point now) {
    if (mPhase == Phase::Idle) return std::nullopt;
    double const elapsed = std::chrono::duration<double>(now - mPhaseStart).count();
    if (mLastFrame) {
        double const ms = std::chrono::duration<double, std::milli>(now - *mLastFrame).count();
        if (mPhase == Phase::MeasureOff) mOff.push_back(ms);
        else if (mPhase == Phase::MeasureOn) mOn.push_back(ms);
    }
    mLastFrame = now;

    switch (mPhase) {
    case Phase::WarmOff:
        if (elapsed >= mWarm) enter(Phase::MeasureOff, now);
        break;
    case Phase::MeasureOff:
        if (elapsed >= mMeasure) enter(Phase::WarmOn, now);
        break;
    case Phase::WarmOn:
        if (elapsed >= mWarm) enter(Phase::MeasureOn, now);
        break;
    case Phase::MeasureOn:
        if (elapsed >= mMeasure) {
            mPhase = Phase::Idle;
            return formatReport(summarize(mOff), summarize(mOn));
        }
        break;
    case Phase::Idle: break;
    }
    return std::nullopt;
}

std::string formatReport(FrameSummary const& off, FrameSummary const& on) {
    char buffer[256];
    double const gain = off.averageFps > 0 ? (on.averageFps / off.averageFps - 1.0) * 100.0 : 0;
    std::snprintf(buffer, sizeof buffer,
                  "OFF %.1f FPS (1%% low %.1f, %.2f ms) | ON %.1f FPS (1%% low %.1f, %.2f ms) | %+.1f%%",
                  off.averageFps, off.onePercentLowFps, off.averageMs, on.averageFps, on.onePercentLowFps,
                  on.averageMs, gain);
    return buffer;
}

} // namespace sr
