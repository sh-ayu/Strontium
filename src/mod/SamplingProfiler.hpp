// Strontium - in-process sampling profiler for /stro sample.
//
// Suspends the busiest game threads about once per millisecond, records their call stacks and,
// after the run, writes a per-thread report of the hottest functions (names come from
// LeviLamina's PreLoader symbol data). Diagnostic only; nothing in the game is changed.

#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace sr {

struct ProfileResult {
    std::filesystem::path reportPath;
    std::vector<std::string> summary; // a few lines for the chat
};

// Runs synchronously on the calling (non-game) thread. `stop` is polled to abort early.
ProfileResult runSamplingProfile(double seconds, std::filesystem::path const& outputDir,
                                 std::function<bool()> const& stop);

} // namespace sr
