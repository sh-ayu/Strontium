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

void Bench::start(Clock::time_point now, double measureSeconds, double warmSeconds, int rounds) {
    mRounds = std::max(1, rounds);
    mMeasure = measureSeconds / mRounds;
    mWarm = warmSeconds;
    mOff.clear();
    mOn.clear();
    mRoundOff.clear();
    mRoundOn.clear();
    mLastFrame.reset();
    enterSegment(0, now);
}

void Bench::enter(Phase phase, Clock::time_point now) {
    // The previous frame time is kept, so the first interval of a phase is not lost.
    mPhase = phase;
    mPhaseStart = now;
}

void Bench::enterSegment(int segment, Clock::time_point now) {
    mSegment = segment;
    enter(segmentIsOff(segment) ? Phase::WarmOff : Phase::WarmOn, now);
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
    case Phase::WarmOn:
        if (elapsed >= mWarm) {
            bool const off = mPhase == Phase::WarmOff;
            mSegmentStartIndex = off ? mOff.size() : mOn.size();
            enter(off ? Phase::MeasureOff : Phase::MeasureOn, now);
        }
        break;
    case Phase::MeasureOff:
    case Phase::MeasureOn:
        if (elapsed >= mMeasure) {
            bool const off = mPhase == Phase::MeasureOff;
            auto& all = off ? mOff : mOn;
            std::vector<double> const part(all.begin() + static_cast<std::ptrdiff_t>(mSegmentStartIndex), all.end());
            (off ? mRoundOff : mRoundOn).push_back(summarize(part).averageFps);
            if (mSegment + 1 < 2 * mRounds) {
                enterSegment(mSegment + 1, now);
            } else {
                mPhase = Phase::Idle;
                auto report = formatReport(summarize(mOff), summarize(mOn));
                if (mRounds > 1) report += formatRounds(mRoundOff, mRoundOn);
                return report;
            }
        }
        break;
    case Phase::Idle: break;
    }
    return std::nullopt;
}

void TickBench::transition(Bench::Phase next, Bench::Clock::time_point now) {
    using Phase = Bench::Phase;
    if (mPhase == Phase::MeasureOff || mPhase == Phase::MeasureOn) {
        auto& side = mPhase == Phase::MeasureOff ? mOff : mOn;
        side.seconds += std::chrono::duration<double>(now - mStart).count();
        if (side.count == mStartCount) mMissing = true;
    }
    mPhase = next;
    mStart = now;
    mStartCount = next == Phase::MeasureOff ? mOff.count : mOn.count;
}

void TickBench::completed(double milliseconds) {
    if (mPhase != Bench::Phase::MeasureOff && mPhase != Bench::Phase::MeasureOn) return;
    auto& side = mPhase == Bench::Phase::MeasureOff ? mOff : mOn;
    ++side.count;
    side.totalMs += milliseconds;
}

std::string TickBench::report() const {
    if (mMissing || !mOff.count || !mOn.count || mOff.seconds <= 0 || mOn.seconds <= 0) {
        return "Local TPS unavailable: no server ticks in one or more intervals.";
    }
    char buffer[256];
    std::snprintf(buffer, sizeof buffer,
                  "Local server: OFF %.2f TPS (%.2f ms/level tick, %llu ticks) | ON %.2f TPS (%.2f ms/level tick, %llu ticks)",
                  mOff.count / mOff.seconds, mOff.totalMs / mOff.count, static_cast<unsigned long long>(mOff.count),
                  mOn.count / mOn.seconds, mOn.totalMs / mOn.count, static_cast<unsigned long long>(mOn.count));
    return buffer;
}

std::string formatRounds(std::vector<double> const& off, std::vector<double> const& on) {
    std::string out = " | rounds";
    char buffer[32];
    for (std::size_t i = 0; i < std::min(off.size(), on.size()); ++i) {
        double const gain = off[i] > 0 ? (on[i] / off[i] - 1.0) * 100.0 : 0;
        std::snprintf(buffer, sizeof buffer, " %+.1f", gain);
        out += buffer;
    }
    return out;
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
