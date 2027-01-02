// Strontium - mod lifecycle, config hot reload, client commands, statistics and benchmark.

#include "core/AdaptivePerformance.hpp"
#include "core/Bench.hpp"
#include "core/Commands.hpp"
#include "core/ConfigJson.hpp"
#include "mod/Runtime.hpp"
#include "mod/SystemTweaks.hpp"
#include "mod/SamplingProfiler.hpp"
#include "mod/SymbolMap.hpp"
#include "mod/UiListenerProfile.hpp"
#include "mod/LLCompat.h"

#include <ll/api/memory/Hook.h>
#include <ll/api/mod/NativeMod.h>
#include <ll/api/mod/RegisterHelper.h>
#include <ll/api/service/TargetedBedrock.h>
#include <mc/client/game/ClientInstance.h>
#include <mc/client/game/MinecraftGame.h>
#include <mc/client/options/IOptionRegistry.h>
#include <mc/common/Globals.h>
#include <mc/deps/minecraft_renderer/framebuilder/FrameBuilder.h>
#include <mc/client/gui/GuiData.h>
#include <mc/client/player/LocalPlayer.h>
#include <mc/network/LoopbackPacketSender.h>
#include <mc/network/MinecraftPacketIds.h>
#include <mc/network/packet/CommandRequestPacket.h>
#include <mc/network/packet/TextPacket.h>
#include <mc/world/actor/Actor.h>
#include <mc/world/level/Level.h>

#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

using llcompat::raw;

namespace sr {

// Optional LightweightHud integration. Never share a settings pointer across DLLs.
static bool batchEnabled(bool VisualsConfig::*option) noexcept {
    InFlight guard;
    auto& rt = runtime();
    auto* s = rt.settings.load(std::memory_order_acquire);
    return s && s->active && (s->config.visuals.*option) && !rt.bypass.load(std::memory_order_relaxed);
}

extern "C" __declspec(dllexport) bool StrontiumBatchInventoryV1() noexcept {
    return batchEnabled(&VisualsConfig::batchInventoryHud);
}

extern "C" __declspec(dllexport) bool StrontiumBatchHudV1() noexcept {
    return batchEnabled(&VisualsConfig::batchHud);
}

extern "C" __declspec(dllexport) bool StrontiumBatchNeatV1() noexcept {
    return batchEnabled(&VisualsConfig::batchNeat);
}


Runtime& runtime() {
    static Runtime instance;
    return instance;
}

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void showMessage(std::string const& message) {
    if (auto client = ll::service::getClientInstance()) {
        client->getGuiData()->displayClientMessage("[Strontium] " + message, std::nullopt, false);
    }
}

bool writeAtomically(std::filesystem::path const& path, std::string const& text) {
    auto tmp = path;
    tmp += ".tmp";
    try {
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out.exceptions(std::ios::failbit | std::ios::badbit);
            out << text;
        }
        std::filesystem::rename(tmp, path);
        return true;
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        return false;
    }
}

std::optional<std::string> readBounded(std::filesystem::path const& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string contents(64 * 1024 + 1, '\0');
    in.read(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!in.eof() || in.bad()) return std::nullopt;
    contents.resize(static_cast<std::size_t>(in.gcount()));
    return contents;
}

std::string onOff(bool value) { return value ? "on" : "off"; }

class Mod {
public:
    bool load();
    bool enable();
    bool disable();

    void afterFrame();
    bool handlePacket(Packet const& packet);
    ll::io::Logger& logger() { return mSelf->getLogger(); }

private:
    // initial: first load at startup, falls back to defaults. Otherwise a failed read keeps the
    // last good config. force: apply even when the file text is unchanged.
    bool reload(bool force, bool initial = false);
    void publishLocked();
    void updateAdaptive(StatsSnapshot const& stats);
    std::string adaptiveTextLocked() const;
    void watch(std::stop_token stop);
    void queueMessage(std::string message);
    std::string statusText();
    std::vector<std::string> statsText();

    std::shared_ptr<ll::mod::NativeMod> mSelf;
    std::filesystem::path mConfigPath;
    std::optional<std::string> mLastConfigText;

    std::mutex mMutex;
    std::condition_variable_any mWorkerWake;
    ConfigData mConfig;
    std::optional<bool> mEnabledOverride;
    // Reuse immutable snapshots on level changes. Only config reloads create new sets.
    using Levels = std::array<Settings, 5>;
    std::vector<std::unique_ptr<Levels const>> mPublished;
    AdaptivePerformance mAdaptive; // guarded by mMutex
    bool mGameplayWindow = false; // game thread only
    Settings const* mWindowSettings = nullptr;
    bool mPowerThrottlingDisabled = false; // true while this mod has opted the process out
    bool mReloadRequested = false;
    std::vector<std::string> mMessages;
    // Producers set these under mMutex. Only the consumer clears them under
    // the same lock, so an enqueue racing with a drain survives the next poll.
    std::atomic<bool> mHasMessages{false};
    std::atomic<bool> mHasRequests{false};
    std::jthread mWorker;
    bool mRunning = false;

    // Game thread only.
    Bench mBench;
    AutoBench mAutoBench;
    BenchFocus mBenchFocus;
    Settings const* mBenchSettings = nullptr; // settings in effect when the benchmark started
    std::optional<int> mBenchStartRequest;   // seconds; guarded by mMutex
    bool mBenchStopRequest = false;          // guarded by mMutex
    Clock::time_point mStatsWindowStart = Clock::now();
    std::uint64_t mStatsWindowFrames = 0;
    StatsSnapshot mLastStats; // guarded by mMutex
    Actor const* mLastLocalPlayer = nullptr;
    bool mQueueProblemLogged = false;
    Clock::time_point mLastStatsStart{}; // game thread only
    StatsRequest mStatsRequest; // guarded by mMutex
    bool mUiProfileRequest = false;                // guarded by mMutex
    std::jthread mSampler;                         // /stro sample worker
    std::atomic<bool> mSamplerBusy{false};
    std::optional<Clock::time_point> mUiProfileStartAt, mUiProfileEndAt; // game thread only
};

Mod mod;

std::mutex tickMutex;
TickBench tickBench;
std::atomic<bool> measureTicks{false};
bool tickHookInstalled = false;

LL_TYPE_INSTANCE_HOOK(LocalTickHook, ll::memory::HookPriority::Normal, Level, &Level::$tick, void) {
    InFlight guard;
    if (!measureTicks.load(std::memory_order_acquire) || isClientSide()) {
        origin();
        return;
    }
    auto const begin = Clock::now();
    origin();
    double const ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    std::lock_guard lock(tickMutex);
    if (measureTicks.load(std::memory_order_relaxed)) tickBench.completed(ms);
}

LL_TYPE_INSTANCE_HOOK(FrameHook, ll::memory::HookPriority::Normal, MinecraftGame, &MinecraftGame::$update, void) {
    InFlight guard;
    {
        StatsTimer timer(runtime().counters.updateNs);
        origin();
    }
    try {
        mod.afterFrame();
    } catch (std::exception const& error) {
        mod.logger().error("Frame update failed: {}", error.what());
    }
}

LL_TYPE_INSTANCE_HOOK(CommandHook, ll::memory::HookPriority::Normal, LoopbackPacketSender,
                      &LoopbackPacketSender::$sendToServer, void, Packet& packet) {
    InFlight guard;
    try {
        if (mod.handlePacket(packet)) return;
    } catch (std::exception const& error) {
        mod.logger().error("Command handling failed: {}", error.what());
    }
    origin(packet);
}

bool Mod::load() {
    mSelf = ll::mod::NativeMod::current();
    if (!mSelf) return false;
    mConfigPath = mSelf->getConfigDir() / "config.json";
    try {
        std::filesystem::create_directories(mConfigPath.parent_path());
        if (!std::filesystem::exists(mConfigPath)) {
            if (!writeAtomically(mConfigPath, dumpConfig(ConfigData{}))) logger().warn("Unable to create config.json");
        } else if (auto text = readBounded(mConfigPath)) {
            // Older configs keep their values; keys added in newer versions get their defaults.
            try {
                if (auto updated = addMissingKeys(*text); !updated.empty()) {
                    if (writeAtomically(mConfigPath, updated)) logger().info("Added new settings to config.json");
                }
            } catch (std::exception const& error) {
                logger().warn("config.json is not valid JSON ({}). Defaults are used until it is fixed.", error.what());
            }
        }
    } catch (std::exception const& error) {
        logger().warn("Unable to prepare config.json: {}", error.what());
    }
    // Consume only the explicit opt-in token, never change config.json.
    auto const marker = mConfigPath.parent_path() / "autobench.once";
    std::error_code ec;
    if (std::filesystem::is_regular_file(marker, ec) && readBounded(marker) == "bench 30"
        && std::filesystem::remove(marker, ec)) {
        mAutoBench.armed = true;
        logger().info("AutoBench armed: waiting for 10 seconds of foreground single-player HUD");
    }
    reload(true, true);
    return true;
}

bool Mod::reload(bool force, bool initial) {
    auto text = readBounded(mConfigPath);
    if (!force && text == mLastConfigText) return true;
    mLastConfigText = text;
    ConfigData config;
    if (!text) {
        logger().warn("config.json is unreadable or larger than 64 KiB.{}", initial ? " Using defaults." : "");
        if (!initial) return false;
    } else {
        try {
            config = parseConfig(*text);
        } catch (std::exception const& error) {
            logger().warn("Unable to load config.json: {}{}", error.what(), initial ? ". Using defaults." : "");
            if (!initial) return false;
            config = ConfigData{};
        }
    }
    std::lock_guard lock(mMutex);
    if (initial || mConfig.enabled != config.enabled) mEnabledOverride.reset();
    mConfig = config;
    publishLocked();
    requestCacheReset();
    return true;
}

void Mod::publishLocked() {
    auto settings = std::make_unique<Levels>();
    for (int i = 0; i <= 4; ++i) {
        (*settings)[i].config = adaptiveSettings(mConfig, i);
        (*settings)[i].terrainLimits = TerrainLimits((*settings)[i].config.terrain);
        (*settings)[i].active = mRunning && mEnabledOverride.value_or(mConfig.enabled);
    }
    // Own it before publishing it, so a failed allocation cannot leave a dangling pointer behind.
    mPublished.push_back(std::move(settings));
    mAdaptive = {};
    runtime().settings.store(mPublished.back()->data(), std::memory_order_release);

    // The process setting is only touched once this mod has changed it, so a state set by
    // something else is left alone while the option is off.
    bool const wantDisabled = mRunning && mConfig.system.disablePowerThrottling;
    if (wantDisabled != mPowerThrottlingDisabled) {
        if (setPowerThrottlingDisabled(wantDisabled)) mPowerThrottlingDisabled = wantDisabled;
        else logger().warn("Unable to change the process power throttling state");
    }
}

bool Mod::enable() {
    {
        std::lock_guard lock(mMutex);
        mRunning = true;
        publishLocked();
    }
    if (FrameHook::hook() != 0) {
        logger().error("Could not hook MinecraftGame::update");
        disable();
        return false;
    }
    if (CommandHook::hook() != 0) {
        logger().error("Could not hook the local command sender");
        disable();
        return false;
    }
    if (!tickHookInstalled) tickHookInstalled = LocalTickHook::hook() == 0;
    if (!tickHookInstalled) logger().warn("Local TPS unavailable: Level::tick hook failed");
    installProfileHooks();
    allowBatchSkipHook();
    allowTerrainQueueHook();
    allowAnimThrottleHook();
    allowGpuSubAllocHook();
    if (!installRenderHooks()) {
        logger().error("Could not install the render hooks. Culling stays off.");
        disable();
        return false;
    }
    try {
        mWorker = std::jthread([this](std::stop_token stop) { watch(stop); });
    } catch (std::exception const& error) {
        logger().error("Unable to start the config watcher: {}", error.what());
    }
    logger().info("Strontium enabled");
    return true;
}

bool Mod::disable() {
    mWorker.request_stop();
    mWorkerWake.notify_all();
    if (mWorker.joinable()) mWorker.join();
    {
        std::lock_guard lock(mMutex);
        mRunning = false;
        mStatsRequest.cancel();
        publishLocked(); // culling off and power throttling restored before the hooks go away
    }
    measureTicks.store(false, std::memory_order_release);
    mBench.cancel();
    mAutoBench = {};
    runtime().bypass.store(false);
    if (uiProfileRunning()) stopUiProfile(); // puts the original UI listeners back
    mSampler.request_stop();
    if (mSampler.joinable()) mSampler.join();
    mUiProfileStartAt.reset();
    mUiProfileEndAt.reset();
    // Culling is already off, so hook bodies only pass through to the original. Let the ones in
    // progress finish while the hooks (and their trampolines) are still installed, then remove
    // the hooks and wait once more for anything that slipped in between.
    auto drain = [](std::chrono::milliseconds limit) {
        auto const deadline = Clock::now() + limit;
        while (runtime().inFlight.load(std::memory_order_acquire) > 0 && Clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        return runtime().inFlight.load(std::memory_order_acquire) == 0;
    };
    drain(500ms);
    if (tickHookInstalled && LocalTickHook::unhook()) tickHookInstalled = false;
    bool const profiles = uninstallProfileHooks();
    bool const batch = uninstallBatchSkipHook();
    bool const terrain = uninstallTerrainQueueHook();
    bool const anim = uninstallAnimThrottleHook();
    bool const suballoc = uninstallGpuSubAllocHook();
    bool const renders = uninstallRenderHooks() && profiles && batch && terrain && anim && !tickHookInstalled;
    bool const commands = CommandHook::unhook();
    bool const frames = FrameHook::unhook();
    bool const drained = drain(500ms);
    if (drained) {
        std::lock_guard lock(mMutex);
        runtime().settings.store(nullptr, std::memory_order_release);
        mPublished.clear();
    } else {
        logger().warn("Hook bodies still running at disable; keeping settings alive");
    }
    if (!renders || !commands || !frames) logger().warn("Some hooks could not be removed");
    // The pool index still owns free blocks the game cannot see, so this hook has to outlive us.
    if (!suballoc) logger().info("GPU sub-allocator hook: {}. It stays until the game exits.", gpuSubAllocHookStatus());
    return renders && commands && frames && suballoc && drained;
}

void Mod::watch(std::stop_token stop) {
    while (!stop.stop_requested()) {
        bool requested;
        {
            std::lock_guard lock(mMutex);
            requested = std::exchange(mReloadRequested, false);
        }
        bool const ok = reload(requested);
        pollArkeState();
        if (requested) queueMessage(ok ? "Config reloaded." : "Config reload failed. See the log.");
        std::unique_lock lock(mMutex);
        mWorkerWake.wait_for(lock, stop, 500ms, [this] { return mReloadRequested; });
    }
}

void Mod::queueMessage(std::string message) {
    std::lock_guard lock(mMutex);
    if (mMessages.size() >= 16) return;
    mMessages.push_back(std::move(message));
    mHasMessages.store(true, std::memory_order_release);
}

void Mod::updateAdaptive(StatsSnapshot const& stats) {
    auto& rt = runtime();
    auto const* current = rt.settings.load(std::memory_order_acquire);
    bool const valid = mGameplayWindow && current && current == mWindowSettings &&
                       current->active && current->config.adaptivePerformance.enabled && !mBench.running();
    mGameplayWindow = true;
    mWindowSettings = current;
    double cap = 0;
    if (valid) {
        auto constrain = [&](double limit) {
            if (std::isfinite(limit) && limit > 0 && (!cap || limit < cap)) cap = limit;
        };
        if (auto client = ll::service::getClientInstance()) constrain(client->getOptions().getMaxFrameRate());
        if (stats.rdTargetMs > 0) constrain(1000.0 / stats.rdTargetMs);
        if (auto* builder = renderDragonFrameBuilder(); builder && builder->isVSyncEnabled_DEPRECATED()) {
            constrain(foregroundRefreshRate());
        }
    }
    std::lock_guard lock(mMutex);
    if (!valid || current != rt.settings.load(std::memory_order_acquire)) {
        mAdaptive.pause();
        return;
    }
    int const level = mAdaptive.update(mConfig.adaptivePerformance, stats.seconds, stats.frames / stats.seconds, cap);
    mWindowSettings = &(*mPublished.back())[level];
    if (current != mWindowSettings) rt.settings.store(mWindowSettings, std::memory_order_release);
}

void takeStats(Counters& c, StatsSnapshot& s) {
    s.actorsSeen = c.actorsSeen.take();
    s.actorsDistance = c.actorsDistance.take();
    s.actorsOccluded = c.actorsOccluded.take();
    s.actorsOtherPass = c.actorsOtherPass.take();
    s.queueSeen = c.queueSeen.take();
    s.queueDistance = c.queueDistance.take();
    s.queueBehindCamera = c.queueBehindCamera.take();
    s.queueOccluded = c.queueOccluded.take();
    s.queueCapped = c.queueCapped.take();
    s.blocksSeen = c.blocksSeen.take();
    s.blocksDistance = c.blocksDistance.take();
    s.blocksOccluded = c.blocksOccluded.take();
    s.blocksOtherPass = c.blocksOtherPass.take();
    s.blocksKeptForMetadata = c.blocksKeptForMetadata.take();
    s.particlesSeen = c.particlesSeen.take();
    s.particlesCulled = c.particlesCulled.take();
    s.rayLookups = c.rayLookups.take();
    s.budgetExhausted = c.budgetExhausted.take();
    s.worldLookups = c.worldLookups.take();
    s.actorDrawNs = c.actorDrawNs.take();
    s.actorDrawCount = c.actorDrawCount.take();
    s.checkNs = c.checkNs.take();
    s.batchSkipped = c.batchSkipped.take();
    s.nativeShadowEntries = c.nativeShadowEntries.take();
    s.queueSkyDark = c.queueSkyDark.take();
    s.nameTagsCulled = c.nameTagsCulled.take();
    s.terrainChunksTotal = c.terrainChunksTotal.take();
    s.terrainSkippedVertical = c.terrainSkippedVertical.take();
    s.terrainSkippedDistance = c.terrainSkippedDistance.take();
    s.terrainSkippedFoliage = c.terrainSkippedFoliage.take();
    s.animChecked = c.animChecked.take();
    s.animSkipped = c.animSkipped.take();
    s.gpuAllocHits = c.gpuAllocHits.take();
    s.gpuAllocMisses = c.gpuAllocMisses.take();
    s.gpuFreeFast = c.gpuFreeFast.take();
    s.gpuFreeReclaim = c.gpuFreeReclaim.take();
    s.updateNs = c.updateNs.take();
    s.worldPassNs = c.worldPassNs.take();
    s.queueBuildNs = c.queueBuildNs.take();
    s.queueCarried = c.queueCarried.take();
    s.clientUpdateNs = c.clientUpdateNs.take();
    s.renderFrameNs = c.renderFrameNs.take();
    s.uiRenderNs = c.uiRenderNs.take();
    s.endFrameNs = c.endFrameNs.take();
    s.endFrameInnerNs = c.endFrameInnerNs.take();
    s.levelRenderNs = c.levelRenderNs.take();
    s.preRenderNs = c.preRenderNs.take();
    s.skyNs = c.skyNs.take();
    s.updateGraphicsNs = c.updateGraphicsNs.take();
    s.ui = takeUiProbes();
    s.rdRenderThreadUs = c.rdRenderThreadUs.take();
    s.rdWaitUs = c.rdWaitUs.take();
    s.rdSamples = c.rdSamples.take();
}

void Mod::afterFrame() {
    auto& rt = runtime();
    rt.gameThread.store(std::this_thread::get_id(), std::memory_order_relaxed);
    rt.phaseThread.store(static_cast<std::uint32_t>(currentThreadId()), std::memory_order_relaxed);
    auto const frame = rt.frame.fetch_add(1, std::memory_order_relaxed) + 1;

    Actor const* local = nullptr;
    Actor const* vehicle = nullptr;
    auto const* snapshot = rt.settings.load(std::memory_order_acquire);
    bool const adaptive = snapshot && snapshot->active && snapshot->config.adaptivePerformance.enabled;
    bool gameplay = false;
    bool autoEligible = false;
    if (auto client = ll::service::getClientInstance()) {
        if (auto* player = client->getLocalPlayer()) {
            local = player;
            vehicle = player->getVehicle();
            gameplay = (adaptive || mAutoBench.armed) && !mBench.running() && !client->isShowingMenu() &&
                       client->getTopScreenName() == "hud_screen" && gameInForeground();
            autoEligible = mAutoBench.armed && gameplay && snapshot && snapshot->active
                && !client->isPrimaryLevelMultiplayer();
        }
        if (frame % 30 == 0 || frame < 4) {
            rt.vibrantVisuals.store(client->getOptions().isVibrantVisualsEnabledAndSupported(), std::memory_order_relaxed);
        }
    }
    mGameplayWindow = mGameplayWindow && gameplay;
    if (local != mLastLocalPlayer) {
        mAutoBench.since.reset();
        if (mBench.running()) {
            measureTicks.store(false, std::memory_order_release);
            mBench.cancel();
            rt.bypass.store(false, std::memory_order_relaxed);
            queueMessage("Benchmark cancelled: local player changed.");
        }
        mGameplayWindow = false;
        if (adaptive) {
            std::lock_guard lock(mMutex);
            mAdaptive = {};
            if (mRunning) rt.settings.store(mPublished.back()->data(), std::memory_order_release);
        }
        mLastLocalPlayer = local;
        requestCacheReset();
    }
    rt.localPlayer.store(local, std::memory_order_relaxed);
    rt.localVehicle.store(vehicle, std::memory_order_relaxed);
    onFrameEnd(frame);
    // The batch skip and terrain culling hooks are installed (after their checks) only once enabled.
    if (auto const* settings = rt.settings.load(std::memory_order_acquire); settings && settings->active) {
        if (settings->config.entityCulling.skipHiddenPreparation && !batchSkipHookInstalled()) ensureBatchSkipHook();
        if (settings->config.entityCulling.enabled && settings->config.entityCulling.animationThrottle && !animThrottleHookInstalled()) {
            ensureAnimThrottleHook();
        }
        if (settings->config.system.fastGpuSubAllocator && !gpuSubAllocHookInstalled()) {
            ensureGpuSubAllocHook();
        }
        if (settings->terrainLimits.enabled && !terrainQueueHookInstalled()) {
            ensureTerrainQueueHook();
        }
    }
    // RenderDragon's own timings for the last completed frame (read-only queries).
    if (auto* builder = statsEnabled() ? renderDragonFrameBuilder() : nullptr) {
        auto const timings = builder->getLastFrameTimings();
        double const renderThread = timings.renderThreadDurationInSeconds;
        double const wait = timings.waitUntilCompletedDurationInSeconds;
        if (std::isfinite(renderThread) && std::isfinite(wait) && renderThread >= 0 && wait >= 0 && renderThread < 10 && wait < 10) {
            rt.counters.rdRenderThreadUs.add(static_cast<std::uint64_t>(renderThread * 1e6));
            rt.counters.rdWaitUs.add(static_cast<std::uint64_t>(wait * 1e6));
            rt.counters.rdSamples.add();
        }
    }
    if (!mQueueProblemLogged) {
        if (auto const size = renderQueueLayoutProblem()) {
            mQueueProblemLogged = true;
            logger().warn("Entity render queue layout check failed (size {}). Queue culling is off for this session.", *size);
        }
    }

    auto const now = Clock::now();
    ++mStatsWindowFrames;
    if (now - mStatsWindowStart >= 1s) {
        StatsSnapshot s;
        s.frames = mStatsWindowFrames;
        s.seconds = std::chrono::duration<double>(now - mStatsWindowStart).count();
        if (statsEnabled()) takeStats(rt.counters, s);
        if (auto* builder = (adaptive || statsEnabled()) ? renderDragonFrameBuilder() : nullptr) {
            // Already in milliseconds: in-game it read ~5-6 (x1000 gave 5044 ms at 112 FPS, next to a
            // 5.8 ms render thread), so it is not seconds like the name of the other value suggests.
            s.rdGpuMs = builder->getAverageGPUTime();
            s.rdTargetMs = builder->getTargetFrameTime() * 1000.0;
        }
        mLastStatsStart = mStatsWindowStart;
        mStatsWindowStart = now;
        mStatsWindowFrames = 0;
        if (adaptive) updateAdaptive(s);
        std::lock_guard lock(mMutex);
        mLastStats = s;
    }

    if (mAutoBench.armed && mAutoBench.ready(now, autoEligible)) {
        std::lock_guard lock(mMutex);
        if (!mBenchStopRequest && !mBenchStartRequest) {
            mBenchStartRequest = 30;
            mHasRequests.store(true, std::memory_order_release);
            logger().info("AutoBench starting: 30 seconds per side");
        }
    }
    bool uiRequested = false;
    if (mHasRequests.load(std::memory_order_acquire)) {
        std::optional<int> start;
        bool stop;
        {
            std::lock_guard lock(mMutex);
            start = std::exchange(mBenchStartRequest, std::nullopt);
            stop = std::exchange(mBenchStopRequest, false);
            uiRequested = std::exchange(mUiProfileRequest, false);
            mHasRequests.store(false, std::memory_order_release);
        }
        if (stop || start) mAutoBench = {};
        if (stop) {
            measureTicks.store(false, std::memory_order_release);
            mBench.cancel();
            rt.bypass.store(false, std::memory_order_relaxed);
        }
        if (start) {
            auto const* settings = rt.settings.load(std::memory_order_acquire);
            if (settings && settings->active) {
                mBenchSettings = settings;
                mBenchFocus = {};
                // Rounds of about 5 s per side, alternating the order, with a 1 s warm-up each.
                mBench.start(now, *start, 1.0, std::max(1, static_cast<int>(*start / 5)));
                measureTicks.store(false, std::memory_order_release);
                {
                    std::lock_guard lock(tickMutex);
                    tickBench = {};
                    // A tick can begin during warm-up and finish in the measured window.
                    tickBench.transition(mBench.phase(), Clock::now());
                    measureTicks.store(true, std::memory_order_release);
                }
                rt.bypass.store(true, std::memory_order_relaxed);
            } else {
                queueMessage("Strontium is off. Run /stro on before the benchmark.");
            }
        }
    }
    auto logFrameLimit = [this](char const* source) {
        auto client = ll::service::getClientInstance();
        if (!client) return;
        auto* builder = renderDragonFrameBuilder();
        bool const foreground = gameInForeground();
        logger().info("{} frame limit: option={} FPS, VSync={}, foreground={}, refresh={} Hz, HUD={}",
                      source, client->getOptions().getMaxFrameRate(),
                      builder ? (builder->isVSyncEnabled_DEPRECATED() ? "on" : "off") : "unknown",
                      foreground, foreground ? foregroundRefreshRate() : 0,
                      !client->isShowingMenu() && client->getTopScreenName() == "hud_screen");
    };
    if (mBench.running() && rt.settings.load(std::memory_order_acquire) != mBenchSettings) {
        measureTicks.store(false, std::memory_order_release);
        mBench.cancel();
        rt.bypass.store(false, std::memory_order_relaxed);
        queueMessage("Benchmark cancelled: settings changed during the run.");
    }
    if (mBench.running()) {
        mBenchFocus.observe(gameInForeground());
        auto const previous = mBench.phase();
        auto const report = mBench.frame(now);
        if (previous != mBench.phase()) {
            std::lock_guard lock(tickMutex);
            tickBench.transition(mBench.phase(), Clock::now());
            measureTicks.store(mBench.running(), std::memory_order_release);
        }
        rt.bypass.store(mBench.bypass(), std::memory_order_relaxed);
        if (report) {
            logFrameLimit("Benchmark");
            logger().info("Benchmark focus: {}/{} foreground frames, {} losses (including warm-up)",
                          mBenchFocus.foreground, mBenchFocus.frames, mBenchFocus.losses);
            logger().info("Benchmark: {}", *report);
            queueMessage("Benchmark: " + *report);
            auto const ticks = tickHookInstalled ? tickBench.report() : "Local TPS unavailable: tick hook failed.";
            logger().info("Benchmark: {}", ticks);
            queueMessage(ticks);
        }
    }

    // UI listener profile: starts 2 s after the command (chat closed), runs 5 s.
    {
        if (uiRequested) {
            if (uiProfileRunning() || mUiProfileStartAt)
                queueMessage("UI listener timing is already running; its result covers this request.");
            else mUiProfileStartAt = now + 2s;
        }
        if (mUiProfileStartAt && now >= *mUiProfileStartAt) {
            mUiProfileStartAt.reset();
            std::size_t const wrapped = startUiProfile();
            logger().info("UI listener profile started ({} listeners)", wrapped);
            if (wrapped == 0) queueMessage("No UI render listeners were found.");
            else mUiProfileEndAt = now + 5s;
        }
        if (mUiProfileEndAt && now >= *mUiProfileEndAt) {
            mUiProfileEndAt.reset();
            for (auto& line : stopUiProfile()) {
                logger().info("{}", line);
                queueMessage(std::move(line));
            }
        }
    }

    bool statsDue = false;
    if (statsEnabled()) {
        std::lock_guard lock(mMutex);
        statsDue = mStatsRequest.finishIfReady(now, mLastStatsStart);
    }
    if (statsDue) {
        logFrameLimit("Stats");
        for (auto& line : statsText()) {
            logger().info("Stats: {}", line);
            queueMessage(std::move(line));
        }
    }

    if (!mHasMessages.load(std::memory_order_acquire)) return;
    std::vector<std::string> messages;
    {
        std::lock_guard lock(mMutex);
        messages.swap(mMessages);
        mHasMessages.store(false, std::memory_order_release);
    }
    for (auto const& message : messages) showMessage(message);
}

std::string Mod::adaptiveTextLocked() const {
    auto const* current = runtime().settings.load(std::memory_order_acquire);
    if (!current || !current->active || !mConfig.adaptivePerformance.enabled) return "Adaptive: off";
    auto const& cfg = current->config;
    return fmt::format("Adaptive: level {}/{} | target {} FPS | foliage {} | particles {} | animation {}",
                       mAdaptive.level(), cfg.adaptivePerformance.maxLevel, cfg.adaptivePerformance.targetFPS,
                       cfg.terrain.foliageDistance, cfg.particleCulling.maxDistance,
                       cfg.entityCulling.animationThrottle ? std::to_string(cfg.entityCulling.animationThrottleDistance) : "off");
}

std::string Mod::statusText() {
    std::lock_guard lock(mMutex);
    bool const active = mEnabledOverride.value_or(mConfig.enabled);
    auto const* current = runtime().settings.load(std::memory_order_acquire);
    auto const& c = current ? current->config : mConfig;
    return fmt::format(
        "{} | entities {} (occlusion {}, distance {}) | block entities {} (occlusion {}, distance {}) | "
        "particles {} ({} blocks) | skip hidden preparation {} | power throttling off: {} | {}",
        active ? "ON" : "OFF",
        onOff(c.entityCulling.enabled),
        onOff(c.entityCulling.occlusion),
        onOff(c.entityCulling.distanceCulling),
        onOff(c.blockEntityCulling.enabled),
        onOff(c.blockEntityCulling.occlusion),
        onOff(c.blockEntityCulling.distanceCulling),
        onOff(c.particleCulling.enabled),
        c.particleCulling.maxDistance,
        onOff(c.entityCulling.skipHiddenPreparation),
        onOff(c.system.disablePowerThrottling), adaptiveTextLocked()
    );
}

std::vector<std::string> Mod::statsText() {
    StatsSnapshot s;
    std::string adaptive;
    {
        std::lock_guard lock(mMutex);
        s = mLastStats;
        adaptive = adaptiveTextLocked();
    }
    if (s.frames == 0) return {"No statistics yet. Try again in a second."};
    std::string actorsLine;
    // Diagnostic: how many actors are loaded near the player, to compare with the number the
    // render hook sees per frame. A large gap means entities are drawn through another path.
    if (auto client = ll::service::getClientInstance()) {
        if (auto* player = client->getLocalPlayer()) {
            auto const& origin = player->getPosition();
            std::size_t near = 0, total = 0;
            for (Actor* actor : player->getLevel().getRuntimeActorList()) {
                if (!actor || actor == player) continue;
                ++total;
                auto const& p = actor->getPosition();
                double const dx = p.x - origin.x, dy = p.y - origin.y, dz = p.z - origin.z;
                if (dx * dx + dy * dy + dz * dz <= 64.0 * 64.0) ++near;
            }
            actorsLine = fmt::format("Loaded actors: {} within 64 blocks, {} in total", near, total);
        }
    }
    double const f = static_cast<double>(s.frames);
    double const avgDrawUs = s.actorDrawCount ? s.actorDrawNs / 1000.0 / static_cast<double>(s.actorDrawCount) : 0;
    std::vector<std::string> lines{
        fmt::format("{:.0f} FPS over the last {:.1f} s{}", f / s.seconds, s.seconds,
                    runtime().bypass.load() ? " (benchmark OFF phase)" : ""),
        fmt::format("Entities/frame: {:.1f} drawn-checked, culled {:.1f} by distance + {:.1f} by occlusion, {:.1f} outside the world view",
                    s.actorsSeen / f, s.actorsDistance / f, s.actorsOccluded / f, s.actorsOtherPass / f),
        fmt::format("Entity render queue/frame: {:.1f} candidates checked, switched to shadow-only {:.1f} by distance + {:.1f} off-screen ({}p{}) + {:.1f} by occlusion + {:.1f} by cap | nametags skipped {:.1f}",
                    s.queueSeen / f, s.queueDistance / f, s.queueBehindCamera / f,
                    runtime().frustumPlanes.load(std::memory_order_relaxed),
                    runtime().frustumPlanes.load(std::memory_order_relaxed) == 5
                        ? std::string()
                        : fmt::format(":r={}", runtime().frustumFailReason.load(std::memory_order_relaxed)),
                    s.queueOccluded / f, s.queueCapped / f, s.nameTagsCulled / f),
        fmt::format("Preparation skipped/frame: {:.1f} (in darkness {:.1f}) | game's own shadow-only entries/frame: {:.1f} | skip hook: {}",
                    s.batchSkipped / f, s.queueSkyDark / f, s.nativeShadowEntries / f,
                    batchSkipHookStatus() + (arkeShadersActive() ? " (paused: Arke shaders on)" : "")
                        + (runtime().vibrantVisuals.load() ? " (Vibrant Visuals: only entities in darkness)" : "")),
        fmt::format("Animation throttle/frame: {:.1f} skipped / {:.1f} checked | hook: {}",
                    s.animSkipped / f, s.animChecked / f, animThrottleHookStatus()),
        fmt::format("GPU sub-allocator/frame: {:.1f} hit / {:.1f} miss, {:.1f} fast free / {:.1f} reclaim | hook: {}",
                    s.gpuAllocHits / f, s.gpuAllocMisses / f, s.gpuFreeFast / f, s.gpuFreeReclaim / f,
                    gpuSubAllocHookStatus()),
        fmt::format("Block entities/frame: {:.1f} checked, culled {:.1f} by distance + {:.1f} by occlusion ({:.1f} kept), {:.1f} outside the world view",
                    s.blocksSeen / f, s.blocksDistance / f, s.blocksOccluded / f, s.blocksKeptForMetadata / f, s.blocksOtherPass / f),
        fmt::format("Particle emitters/frame: {:.1f} checked, {:.1f} not drawn", s.particlesSeen / f, s.particlesCulled / f),
        fmt::format("Terrain queue/frame: {:.1f} chunks (skipped {:.1f} vertical + {:.1f} distance, {:.1f} far-LOD) | hook: {}",
                    s.terrainChunksTotal / f, s.terrainSkippedVertical / f, s.terrainSkippedDistance / f,
                    s.terrainSkippedFoliage / f,
                    terrainQueueHookStatus()),
        fmt::format("Cost {:.3f} ms/frame ({:.0f} cell tests, {:.0f} world lookups, budget hit {}x) | dispatcher entity draw {:.1f} us each",
                    s.checkNs / 1e6 / f, s.rayLookups / f, s.worldLookups / f, s.budgetExhausted, avgDrawUs),
        fmt::format("Frame {:.2f} ms = game update {:.2f} ms (world view {:.2f}, entity queue {:.2f}, rest {:.2f}) + {:.2f} ms outside update | queue carried over {:.1f}/frame",
                    s.seconds * 1000.0 / f, s.updateNs / 1e6 / f, s.worldPassNs / 1e6 / f, s.queueBuildNs / 1e6 / f,
                    std::max(0.0, (s.updateNs - std::min(s.updateNs, s.worldPassNs + s.queueBuildNs)) / 1e6 / f),
                    std::max(0.0, s.seconds * 1000.0 / f - s.updateNs / 1e6 / f), s.queueCarried / f),
        fmt::format("Inside: client logic {:.2f} ms | render frame {:.2f} ms (UI screens {:.2f}) | end frame {:.2f} ms{}",
                    s.clientUpdateNs / 1e6 / f, s.renderFrameNs / 1e6 / f, s.uiRenderNs / 1e6 / f, s.endFrameNs / 1e6 / f,
                    // No inner timing (its hook did not install): no split rather than a wrong one.
                    s.endFrameInnerNs == 0 ? std::string()
                                           : fmt::format(" (game {:.2f}, other mods {:.2f})", s.endFrameInnerNs / 1e6 / f,
                                                         std::max(0.0, (s.endFrameNs - std::min(s.endFrameNs, s.endFrameInnerNs)) / 1e6 / f))),
        fmt::format("Game: update graphics {:.2f} ms | level pre-render {:.2f} ms | render level {:.2f} ms (world view {:.2f}, sky {:.2f})",
                    s.updateGraphicsNs / 1e6 / f, s.preRenderNs / 1e6 / f, s.levelRenderNs / 1e6 / f,
                    s.worldPassNs / 1e6 / f, s.skyNs / 1e6 / f),
        fmt::format("RenderDragon: render thread {:.2f} ms, main waits {:.2f} ms for completion, GPU avg {:.2f} ms, target frame {:.2f} ms",
                    s.rdSamples ? s.rdRenderThreadUs / 1000.0 / s.rdSamples : -1.0,
                    s.rdSamples ? s.rdWaitUs / 1000.0 / s.rdSamples : -1.0, s.rdGpuMs, s.rdTargetMs),
        adaptive,
        actorsLine,
    };
    // Per-function UI timing: "all" includes other mods' hooks on that function, "game" is the
    // game's own code. Only functions that were called are listed.
    for (std::size_t i = 0; i < kUiProbeCount; ++i) {
        auto const& u = s.ui[i];
        if (u.calls == 0) continue;
        double const all = u.outerNs / 1e6 / f, game = u.innerNs / 1e6 / f;
        lines.push_back(fmt::format("UI {}: {:.2f} ms/frame (game {:.2f}, other mods {:.2f}), {:.0f} calls/frame",
                                    kUiProbeNames[i], all, game, std::max(0.0, all - game), u.calls / f));
    }
    return lines;
}

bool Mod::handlePacket(Packet const& packet) {
    ParsedCommand command;
    switch (packet.getId()) {
    case MinecraftPacketIds::CommandRequest:
        command = parseCommand(raw(static_cast<CommandRequestPacket const&>(packet).mCommand));
        break;
    case MinecraftPacketIds::Text:
        command = std::visit([](auto const& body) { return parseCommand(raw(body.mMessage)); },
                             raw(static_cast<TextPacket const&>(packet).mBody));
        break;
    default: return false;
    }
    if (command.kind == CommandKind::NotOurs) return false;

    std::vector<std::string> lines;
    switch (command.kind) {
    case CommandKind::NotOurs: return false;
    case CommandKind::Status: lines.push_back(statusText()); break;
    case CommandKind::On:
    case CommandKind::Off:
    case CommandKind::Toggle: {
        std::lock_guard lock(mMutex);
        bool const current = mEnabledOverride.value_or(mConfig.enabled);
        bool const next = command.kind == CommandKind::Toggle ? !current : command.kind == CommandKind::On;
        mEnabledOverride = next;
        publishLocked();
        if (mConfig.showMessages) lines.push_back(next ? "Enabled." : "Disabled.");
        break;
    }
    case CommandKind::Reload: {
        std::lock_guard lock(mMutex);
        mReloadRequested = true;
        mWorkerWake.notify_all();
        break;
    }
    case CommandKind::Stats: {
        {
            std::lock_guard lock(mMutex);
            mStatsRequest.start(Clock::now(), 3s);
        }
        lines.push_back("Close the chat. Statistics for normal play follow in 3 s.");
        break;
    }
    case CommandKind::Diagnose:
    case CommandKind::Sample: {
        bool const diagnose = command.kind == CommandKind::Diagnose;
        if (mSamplerBusy.exchange(true)) {
            lines.push_back("A sampling run is already in progress.");
            break;
        }
        if (diagnose) {
            // Everything in one go: statistics (before sampling starts), UI listener timing and a
            // sampling profile with the game thread split by frame section. All of it is logged.
            std::lock_guard lock(mMutex);
            mStatsRequest.start(Clock::now(), 2s);
            mUiProfileRequest = true;
            mHasRequests.store(true, std::memory_order_release);
        }
        if (mSampler.joinable()) mSampler.join();
        auto const dir = mSelf->getModDir() / "profiles";
        double const seconds = command.seconds;
        int const waitTenths = diagnose ? 30 : 20; // diagnose: statistics are taken first, at 2 s
        mSampler = std::jthread([this, dir, seconds, waitTenths](std::stop_token stop) {
            try {
                // Give the player time to close the chat.
                for (int i = 0; i < waitTenths && !stop.stop_requested(); ++i) std::this_thread::sleep_for(100ms);
                if (!stop.stop_requested()) {
                    logger().info("Sampling profile started ({} s)", seconds);
                    tagPhases.store(true, std::memory_order_relaxed);
                    auto result = runSamplingProfile(seconds, dir, [&] { return stop.stop_requested(); });
                    tagPhases.store(false, std::memory_order_relaxed);
                    logger().info("Sampling profile written to {}", result.reportPath.string());
                    for (auto& line : result.summary) {
                        logger().info("Profile: {}", line);
                        queueMessage(std::move(line));
                    }
                    queueMessage("Profile saved: " + result.reportPath.filename().string());
                }
            } catch (std::exception const& error) {
                tagPhases.store(false, std::memory_order_relaxed);
                logger().error("Sampling profile failed: {}", error.what());
                queueMessage("Sampling profile failed. See the log.");
            }
            mSamplerBusy.store(false);
        });
        if (diagnose) {
            lines.push_back(fmt::format("Close the chat and keep playing normally. Statistics at 2 s, UI timing 2-7 s, "
                                        "sampling 3-{} s. Results go to the chat and the log.",
                                        3 + command.seconds));
        } else {
            lines.push_back(fmt::format("Close the chat. Sampling starts in 2 s and runs {} s (the game may stutter slightly).",
                                        command.seconds));
        }
        break;
    }
    case CommandKind::Symbols: {
        if (mSamplerBusy.exchange(true)) {
            lines.push_back("A sampling or symbol run is already in progress.");
            break;
        }
        if (mSampler.joinable()) mSampler.join();
        auto const dir = mSelf->getModDir() / "symbols";
        mSampler = std::jthread([this, dir](std::stop_token) {
            try {
                auto const result = buildSymbolMap(dir / "names.txt", dir / "map.txt");
                if (!result.error.empty()) {
                    logger().warn("Symbol map: {}", result.error);
                    queueMessage("Symbol map failed: " + result.error);
                } else {
                    logger().info("Symbol map: {} of {} names resolved ({} unknown, {} outside the game)",
                                  result.resolved, result.names, result.missing, result.outside);
                    for (auto const& sample : result.samples) logger().info("  {}", sample);
                    queueMessage(fmt::format("Symbol map: {} of {} names resolved.", result.resolved, result.names));
                }
            } catch (std::exception const& error) {
                logger().error("Symbol map failed: {}", error.what());
            }
            mSamplerBusy.store(false);
        });
        lines.push_back("Building the symbol map...");
        break;
    }
    case CommandKind::UiProfile: {
        std::lock_guard lock(mMutex);
        mUiProfileRequest = true;
        mHasRequests.store(true, std::memory_order_release);
        lines.push_back("Close the chat. UI listener timing starts in 2 s and reports after 5 s.");
        break;
    }
    case CommandKind::Bench: {
        auto const* settings = runtime().settings.load(std::memory_order_acquire);
        if (!settings || !settings->active) {
            lines.push_back("Strontium is off. Run /stro on before the benchmark.");
            break;
        }
        {
            std::lock_guard lock(mMutex);
            mBenchStartRequest = command.seconds;
            mHasRequests.store(true, std::memory_order_release);
        }
        lines.push_back(fmt::format(
            "Benchmark started: {0} s with Strontium bypassed and {0} s active, alternating in {1} round(s) "
            "(1 s warm-up each). Keep the camera still and use an uncapped frame rate.",
            command.seconds, std::max(1, static_cast<int>(command.seconds / 5))
        ));
        break;
    }
    case CommandKind::BenchStop:
        {
            std::lock_guard lock(mMutex);
            mBenchStopRequest = true;
            mBenchStartRequest.reset();
            mHasRequests.store(true, std::memory_order_release);
        }
        lines.push_back("Benchmark cancelled.");
        break;
    case CommandKind::Help:
        lines.push_back("/stro [status | on | off | toggle | reload | stats | uiprofile | sample [3-30] | diagnose [3-30] | bench [5-60 | stop] | help]");
        break;
    case CommandKind::Invalid: lines.push_back(command.error); break;
    }
    for (auto const& line : lines) showMessage(line);
    return true;
}

} // namespace
} // namespace sr

LL_REGISTER_MOD(sr::Mod, sr::mod)
