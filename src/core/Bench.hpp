// Strontium - in-game A/B frame-rate benchmark (no LeviLamina dependency).

#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace sr {

struct FrameSummary {
    std::size_t frames = 0;
    double seconds = 0;
    double averageFps = 0;
    double averageMs = 0;
    double onePercentLowFps = 0; // average FPS of the slowest 1% of frames
};

FrameSummary summarize(std::vector<double> const& frameMs);

// Runs OFF (optimizations bypassed) then ON, each with a short warm-up, measuring frame times.
class Bench {
public:
    using Clock = std::chrono::steady_clock;
    enum class Phase { Idle, WarmOff, MeasureOff, WarmOn, MeasureOn };

    void start(Clock::time_point now, double measureSeconds, double warmSeconds = 2.0);
    void cancel() { mPhase = Phase::Idle; }

    // Call once per frame. Returns a report when the run finishes.
    std::optional<std::string> frame(Clock::time_point now);

    bool running() const { return mPhase != Phase::Idle; }
    // True while the optimizations should be bypassed.
    bool bypass() const { return mPhase == Phase::WarmOff || mPhase == Phase::MeasureOff; }
    Phase phase() const { return mPhase; }

private:
    void enter(Phase phase, Clock::time_point now);

    Phase mPhase = Phase::Idle;
    Clock::time_point mPhaseStart{};
    std::optional<Clock::time_point> mLastFrame;
    double mMeasure = 10, mWarm = 2;
    std::vector<double> mOff, mOn;
};

std::string formatReport(FrameSummary const& off, FrameSummary const& on);

} // namespace sr
