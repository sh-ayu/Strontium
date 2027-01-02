// Strontium - in-game A/B frame-rate benchmark (no LeviLamina dependency).

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sr {

// One request per launch. Only consecutive foreground HUD frames qualify.
struct AutoBench {
    using Clock = std::chrono::steady_clock;
    bool armed = false;
    std::optional<Clock::time_point> since;
    bool ready(Clock::time_point now, bool gameplay) {
        if (!armed || !gameplay) {
            since.reset();
            return false;
        }
        if (!since) since = now;
        if (now - *since < std::chrono::seconds(10)) return false;
        armed = false;
        return true;
    }
};

struct BenchFocus {
    std::uint64_t frames = 0, foreground = 0, losses = 0;
    bool previous = true;
    void observe(bool active) {
        ++frames;
        if (active) ++foreground;
        if (previous && !active) ++losses;
        previous = active;
    }
};

struct FrameSummary {
    std::size_t frames = 0;
    double seconds = 0;
    double averageFps = 0;
    double averageMs = 0;
    double onePercentLowFps = 0; // average FPS of the slowest 1% of frames
};

FrameSummary summarize(std::vector<double> const& frameMs);

// Runs OFF (optimizations bypassed) and ON, each with a short warm-up, measuring frame times.
// With several rounds the order alternates (OFF ON, ON OFF, ...) so slow drift in the scene or
// the machine (chunks loading, mobs moving, clocks changing) cancels out instead of biasing one side.
class Bench {
public:
    using Clock = std::chrono::steady_clock;
    enum class Phase { Idle, WarmOff, MeasureOff, WarmOn, MeasureOn };

    // measureSeconds is the total measured time per side, split evenly over the rounds.
    void start(Clock::time_point now, double measureSeconds, double warmSeconds = 2.0, int rounds = 1);
    void cancel() { mPhase = Phase::Idle; }

    // Call once per frame. Returns a report when the run finishes.
    std::optional<std::string> frame(Clock::time_point now);

    bool running() const { return mPhase != Phase::Idle; }
    // True while the optimizations should be bypassed.
    bool bypass() const { return mPhase == Phase::WarmOff || mPhase == Phase::MeasureOff; }
    int rounds() const { return mRounds; }
    Phase phase() const { return mPhase; }

private:
    void enter(Phase phase, Clock::time_point now);
    bool segmentIsOff(int segment) const { return ((segment % 2) == 0) == ((segment / 2) % 2 == 0); }
    void enterSegment(int segment, Clock::time_point now);

    Phase mPhase = Phase::Idle;
    Clock::time_point mPhaseStart{};
    std::optional<Clock::time_point> mLastFrame;
    double mMeasure = 10, mWarm = 2;
    int mRounds = 1, mSegment = 0;
    std::vector<double> mOff, mOn;
    // Per-round FPS of each side, for the spread between rounds.
    std::vector<double> mRoundOff, mRoundOn;
    std::size_t mSegmentStartIndex = 0;
};

// One writer on the server thread, sampled at phase boundaries under the caller's lock.
class TickBench {
public:
    void transition(Bench::Phase next, Bench::Clock::time_point now);
    void completed(double milliseconds);
    std::string report() const;

private:
    struct Side {
        std::uint64_t count = 0;
        double totalMs = 0;
        double seconds = 0;
    };
    Side mOff, mOn;
    Bench::Phase mPhase = Bench::Phase::Idle;
    Bench::Clock::time_point mStart{};
    std::uint64_t mStartCount = 0;
    bool mMissing = false;
};

std::string formatReport(FrameSummary const& off, FrameSummary const& on);
// Adds the gain of each round, e.g. " | rounds +4.1 -0.5 +3.0".
std::string formatRounds(std::vector<double> const& off, std::vector<double> const& on);

} // namespace sr
