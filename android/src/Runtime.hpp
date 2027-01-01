#pragma once
#include "Settings.hpp"
#include "CullingTrial.hpp"
#include "TerrainGate.hpp"
#include "TimerPolicy.hpp"
#include "GpuSync.hpp"
#include "ViewportLog.hpp"
#include "TerrainOrder.hpp"
#include "GuardWorker.hpp"
#include "RenderScale.hpp"
#include "Stats.hpp"
#include "Diagnostics.hpp"
#include "Targets.hpp"
#include <android/log.h>
#include <atomic>
#include <mutex>
#include <memory>
#include <thread>
namespace mobile {
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "Strontium", __VA_ARGS__)
#define ERROR_LOG(...) __android_log_print(ANDROID_LOG_ERROR, "Strontium", __VA_ARGS__)
using namespace std::chrono_literals;
struct Runtime : std::enable_shared_from_this<Runtime> {
    std::mutex mutex;
    uint64_t menuGeneration{};
    Settings settings;
    GuardWorker guard, scaleGuard;
    bool scaleReady = false, scaleBench = false, syncReady = false, syncBench = false;
    uint64_t syncBaseline{};
    ScaleCheck scaleCheck;
    ScaleState scaleStart;
    AutoDetail adaptive;
    bool sampleReady = false, sampleBench = false, sampleBench8 = false;
    uint64_t sampleBaseline{};
    bool sortReady = false, timerReady = false, timerBench = false;
    uint64_t timerBaseline{};
    // Timer A/B only: what each measured side really did.
    PhaseCounter benchIssued, benchSkipped, benchDeferred;
    bool viewportReady = false;
    std::string timerBenchDetails() const;
    bool blockReady = false, particleReady = false, terrainReady = false, shadowReady = false;
    bool busy() const { return requestBench || requestReport || bench.running() || diagnosing; }
    void save(std::string text, std::vector<std::string> rows = {});
    fs::path config, data;
    std::atomic_bool on{true}, diagnosing{false}, culling{false};
    bool queueReady = false, opaqueReady = false, cameraReady = false;
    bool requestBench = false, requestReport = false, dryRun = false;
    sr::Bench bench;
    CullingTrial trial;
    bool cullingPaused = false;
    CpuComparison cpuBench;
    int previousTid = 0;
    int64_t previousCpu = 0;
    int64_t previousRenderNs = 0;
    ThreadCheck tids;
    PersistentMismatch threadMismatch, sourceMismatch;
    Profile totals;
    uint64_t totalFrames = 0, totalQueued = 0, totalSkipped = 0;
    int64_t totalLevel = 0, totalDispatch = 0;
    bool batchReady = false, queueHook = false;
    std::string header() const;
    std::string summary(double span) const;
    std::atomic_bool blocked{false};
    std::string reason;
    unsigned sourceMatches = 0, sourceMismatches = 0;
    void block(const char *why);
    void checkThreads();
    Clock::time_point lastTick{}, lastUpdate{}, start{}, last{}, diagnosis{}, lastNearby{};
    int nearby = -1;
    std::vector<double> frames;
    Counts counts;
    std::string stats = "待機中 / Idle", report, benchmark;
    std::thread::id updateThread{};
    int64_t initialCpu = 0;
    double ratio = -1;
    Clock::time_point cpuStart{};
    void refresh() {
        if (!settings.autoPauseCulling || !settings.value.enabled) cullingPaused = false;
        culling = !cullingPaused && settings.value.enabled && !guard.recovery && shadowReady && cameraReady;
        if (!culling || (!settings.options.sampleTimer && !settings.options.sampleTimer8)) sampleUntil = 0;
        if (!culling || !settings.options.deferTimer) timerUntil = 0;
        if (!culling || !settings.options.skipSync) syncUntil = 0;
        if (!culling || !settings.orderedTerrain) terrainFast = false;
        if (!culling)
            guard.pause();
        setRenderScale(settings.options.renderScale);
    }
    // Caller holds mutex. Rendering can stop for good, so the end of a frame cannot be the only exit.
    void abandonDiagnosis(Clock::time_point now);
    void update();
    sr::ConfigData frame(RenderOptions &options, bool &measureLevel);
    void end(int64_t ns, bool nested, Counts &local);
};
extern std::shared_ptr<Runtime> current;
inline std::atomic<uint64_t> diagnosticFrame{};
inline std::atomic_bool measuring = false, terrainActive = false;
inline auto running() {
    auto r = std::atomic_load(&current);
    if (r && !r->on)
        return std::shared_ptr<Runtime>{};
    return r;
}
inline int64_t cpuNow() {
    timespec t{};
    return clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) ? 0 : int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}
bool menu();
void publish();
bool install(Runtime &);
} // namespace mobile
