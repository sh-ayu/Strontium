// Strontium - state shared between the render hooks and the mod lifecycle.

#pragma once

#include "core/Config.hpp"
#include "core/TerrainCull.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <optional>
#include <string>
#include <cstdint>
#include <thread>

class Actor;

namespace sr {

// Immutable once published. Replaced as a whole when the config or the master switch changes.
struct Settings {
    ConfigData config;
    TerrainLimits terrainLimits;
    bool active = false; // master switch (config.enabled, overridden by /stro on|off)
};

// Only stats and diagnose consume these counters. Sampling uses phase tags independently.
inline std::atomic<bool> collectStats{false};
inline std::atomic<bool> tagPhases{false};

inline bool statsEnabled() { return collectStats.load(std::memory_order_relaxed); }

// Serialized by the mod mutex. The first snapshot can include frames from before
// the request, especially after a stall. Wait for a complete window in that case.
struct StatsRequest {
    using Clock = std::chrono::steady_clock;
    void start(Clock::time_point now, std::chrono::seconds delay) {
        requested = now;
        due = now + delay;
        collectStats.store(true, std::memory_order_relaxed);
    }
    void cancel() { collectStats.store(false, std::memory_order_relaxed); }
    bool finishIfReady(Clock::time_point now, Clock::time_point windowStart) {
        if (!statsEnabled() || now < due || windowStart < requested) return false;
        cancel();
        return true;
    }

private:
    Clock::time_point requested{}, due{};
};

struct Counter {
    std::atomic<std::uint64_t> value{0};
    void add(std::uint64_t n = 1) {
        if (statsEnabled()) value.fetch_add(n, std::memory_order_relaxed);
    }
    std::uint64_t take() { return value.exchange(0, std::memory_order_relaxed); }
};

struct StatsTimer {
    using Clock = std::chrono::steady_clock;
    explicit StatsTimer(Counter& counter) : target(statsEnabled() ? &counter : nullptr) {
        if (target) start = Clock::now();
    }
    ~StatsTimer() {
        if (target) {
            auto const ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
            target->add(static_cast<std::uint64_t>(ns.count()));
        }
    }
    StatsTimer(StatsTimer const&) = delete;
    StatsTimer& operator=(StatsTimer const&) = delete;

private:
    Counter* target;
    Clock::time_point start;
};

struct Counters {
    Counter actorsSeen, actorsDistance, actorsOccluded, actorsOtherPass;
    Counter queueSeen, queueDistance, queueBehindCamera, queueOccluded, queueCapped;
    Counter blocksSeen, blocksDistance, blocksOccluded, blocksOtherPass, blocksKeptForMetadata;
    Counter particlesSeen, particlesCulled;
    Counter rayLookups, budgetExhausted, worldLookups;
    Counter updateNs, worldPassNs, queueBuildNs, queueCarried;
    Counter clientUpdateNs, renderFrameNs, uiRenderNs, endFrameNs, endFrameInnerNs;
    Counter levelRenderNs, preRenderNs, skyNs, updateGraphicsNs;
    Counter rdRenderThreadUs, rdWaitUs, rdSamples;
    Counter actorDrawNs, actorDrawCount, checkNs;
    Counter batchSkipped, nativeShadowEntries, queueSkyDark;
    Counter nameTagsCulled;
    Counter terrainChunksTotal, terrainSkippedVertical, terrainSkippedDistance, terrainSkippedFoliage;
    Counter animChecked, animSkipped;
    Counter gpuAllocHits, gpuAllocMisses, gpuFreeFast, gpuFreeReclaim;
};

// UI functions timed twice: outermost (includes every other mod's hook on that function) and
// innermost (the game's own code only). The difference is what other mods add.
inline constexpr std::size_t kUiProbeCount = 5;
inline constexpr char const* kUiProbeNames[kUiProbeCount] = {
    "ScreenView::render", "TextComponent::render", "SpriteComponent::render", "InventoryItemRenderer::render",
    "HudCursorRenderer::render"};
struct UiProbeSample {
    std::uint64_t outerNs = 0, innerNs = 0, calls = 0;
};

struct StatsSnapshot {
    std::array<UiProbeSample, kUiProbeCount> ui{};
    std::uint64_t frames = 0;
    double seconds = 0;
    std::uint64_t actorsSeen = 0, actorsDistance = 0, actorsOccluded = 0, actorsOtherPass = 0;
    std::uint64_t queueSeen = 0, queueDistance = 0, queueBehindCamera = 0, queueOccluded = 0, queueCapped = 0;
    std::uint64_t blocksSeen = 0, blocksDistance = 0, blocksOccluded = 0, blocksOtherPass = 0, blocksKeptForMetadata = 0;
    std::uint64_t particlesSeen = 0, particlesCulled = 0;
    std::uint64_t rayLookups = 0, budgetExhausted = 0, worldLookups = 0;
    std::uint64_t updateNs = 0, worldPassNs = 0, queueBuildNs = 0, queueCarried = 0;
    std::uint64_t clientUpdateNs = 0, renderFrameNs = 0, uiRenderNs = 0, endFrameNs = 0, endFrameInnerNs = 0;
    std::uint64_t levelRenderNs = 0, preRenderNs = 0, skyNs = 0, updateGraphicsNs = 0;
    std::uint64_t rdRenderThreadUs = 0, rdWaitUs = 0, rdSamples = 0;
    double rdGpuMs = -1, rdTargetMs = -1;
    std::uint64_t actorDrawNs = 0, actorDrawCount = 0, checkNs = 0;
    std::uint64_t batchSkipped = 0, nativeShadowEntries = 0, queueSkyDark = 0;
    std::uint64_t nameTagsCulled = 0;
    std::uint64_t terrainChunksTotal = 0, terrainSkippedVertical = 0, terrainSkippedDistance = 0, terrainSkippedFoliage = 0;
    std::uint64_t animChecked = 0, animSkipped = 0;
    std::uint64_t gpuAllocHits = 0, gpuAllocMisses = 0, gpuFreeFast = 0, gpuFreeReclaim = 0;
};

// Which part of the frame the game thread is in, set by the timing hooks (ProfileHooks.cpp) and
// read by the sampling profiler while that thread is suspended. Nested sections restore the outer one.
enum class FramePhase : std::uint8_t {
    Other,
    ClientLogic,
    UpdateGraphics,
    RenderFrame,
    PreRender,
    LevelRender,
    Ui,
    EndFrame,
    Count
};
inline constexpr char const* kFramePhaseNames[static_cast<std::size_t>(FramePhase::Count)] = {
    "outside the timed sections", "client logic", "update graphics", "render frame (other)",
    "level pre-render",           "render level", "UI screens",      "end frame"};

struct Runtime {
    std::atomic<Settings const*> settings{nullptr};
    std::atomic<bool> bypass{false}; // set while the benchmark measures the OFF phase
    std::atomic<std::uint64_t> frame{1};
    std::atomic<std::thread::id> gameThread{};
    std::atomic<Actor const*> localPlayer{nullptr};
    std::atomic<Actor const*> localVehicle{nullptr};
    // Vibrant Visuals is on: every queued actor also feeds the shadow maps (the game does not mark
    // shadow-only entries itself), so culled actors must stay in the batch for their shadows.
    std::atomic<bool> vibrantVisuals{false};
    std::atomic<int> frustumPlanes{0};
    std::atomic<int> frustumFailReason{0};
    std::atomic<int> inFlight{0};
    std::atomic<FramePhase> phase{FramePhase::Other};
    std::atomic<std::uint32_t> phaseThread{0}; // Win32 id of the thread that sets `phase`
    Counters counters;
};

Runtime& runtime();

// Render hook installation. Returns false (with everything rolled back) if any hook fails.
bool installRenderHooks();
bool uninstallRenderHooks();
// Timing-only hooks for /stro stats; failures are ignored.
void installProfileHooks();
// Takes (and resets) the UI probe totals since the last call.
std::array<UiProbeSample, kUiProbeCount> takeUiProbes();
bool uninstallProfileHooks();
// Called on the game thread once per frame, after the frame is done.
void onFrameEnd(std::uint64_t frame);
// Drops cached occlusion results (on level change or config reload).
void requestCacheReset();
// Set when the entity render queue did not look like the SDK layout (queue filtering is off).
std::optional<std::size_t> renderQueueLayoutProblem();
// True when the data-driven batch may skip this actor: the option is on, the queue hook switched
// the actor to ShadowOnly this frame, the world view is being drawn on the game thread, and the
// game has not produced shadow-only entries of its own recently (shadow maps are off).
bool shouldSkipBatchAdd(Actor const* actor);
// Game thread only: the game queued shadow-only entries of its own in the last 600 frames.
bool nativeShadowsRecent();
// Batch skip hook (BatchSkipHook.cpp). Installed on first use, after version and byte checks.
void ensureBatchSkipHook();
void allowBatchSkipHook(); // called on enable
bool uninstallBatchSkipHook();
std::string batchSkipHookStatus();
bool batchSkipHookInstalled();
// Optional terrain sub-chunk culling hook (TerrainQueueHook.cpp).
void ensureTerrainQueueHook();
void allowTerrainQueueHook();
bool uninstallTerrainQueueHook();
std::string terrainQueueHookStatus();
bool terrainQueueHookInstalled();
// Optional entity animation throttling hook (AnimThrottleHook.cpp).
struct WorldPassInfo {
    bool        active = false;
    double      eyeX = 0, eyeY = 0, eyeZ = 0;
    std::size_t visibleActors = 0;
};
WorldPassInfo currentWorldPassInfo();
void ensureAnimThrottleHook();
void allowAnimThrottleHook();
bool uninstallAnimThrottleHook();
std::string animThrottleHookStatus();
bool animThrottleHookInstalled();
// Optional O(log M) GPU vertex sub-allocator hook (GpuSubAllocHook.cpp).
void ensureGpuSubAllocHook();
void allowGpuSubAllocHook();
bool uninstallGpuSubAllocHook();
std::string gpuSubAllocHookStatus();
bool gpuSubAllocHookInstalled();
// Arke with a shader pack enabled (ArkeGuard.cpp); polled by the config watcher thread.
void pollArkeState();
bool arkeShadersActive();

// Tracks threads currently inside any Strontium hook so disable() can drain before unhooking.
// Uses a per-thread nesting depth so inner hot-path hooks (e.g. _addToRenderChunkQueue, called
// ~15k-20k times/frame inside queueChunk / MinecraftGame::update) avoid redundant atomic RMWs.
struct InFlight {
    InFlight() {
        if (depth()++ == 0) runtime().inFlight.fetch_add(1, std::memory_order_acq_rel);
    }
    ~InFlight() {
        if (--depth() == 0) runtime().inFlight.fetch_sub(1, std::memory_order_acq_rel);
    }
    InFlight(InFlight const&) = delete;
    InFlight& operator=(InFlight const&) = delete;

private:
    static std::uint32_t& depth() {
        static thread_local std::uint32_t d = 0;
        return d;
    }
};

} // namespace sr
