// Strontium - timing-only hooks for /stro stats. They never change behaviour; a hook that cannot
// be installed only leaves its column at zero.

#include "mod/Runtime.hpp"

#include <ll/api/memory/Hook.h>
#include <mc/client/game/ClientInstance.h>
#include <mc/client/game/MinecraftGame.h>
#include <mc/client/gui/controls/SpriteComponent.h>
#include <mc/client/gui/controls/TextComponent.h>
#include <mc/client/gui/controls/UIControl.h>
#include <mc/client/gui/controls/renderers/HudCursorRenderer.h>
#include <mc/client/gui/controls/renderers/InventoryItemRenderer.h>
#include <mc/client/gui/screens/ScreenView.h>
#include <mc/client/renderer/screen/MinecraftUIRenderContext.h>
#include <mc/client/renderer/game/GameRenderer.h>
#include <mc/client/renderer/game/LevelRenderPreRenderUpdateParameters.h>
#include <mc/client/renderer/game/LevelRenderer.h>
#include <mc/client/renderer/game/LevelRendererCamera.h>

#include <chrono>
#include <thread>
#include <vector>

namespace sr {
namespace {

using Clock = std::chrono::steady_clock;

// Marks the frame section for the sampling profiler; the previous section comes back on exit.
// Only the game thread (the one afterFrame runs on) is tagged, so a call from another thread
// does not change it.
struct PhaseScope {
    FramePhase previous;
    bool active;
    explicit PhaseScope(FramePhase phase) {
        auto& rt = runtime();
        active = tagPhases.load(std::memory_order_relaxed) &&
                 rt.gameThread.load(std::memory_order_relaxed) == std::this_thread::get_id();
        previous = active ? rt.phase.exchange(phase, std::memory_order_relaxed) : FramePhase::Other;
    }
    ~PhaseScope() {
        if (active) runtime().phase.store(previous, std::memory_order_relaxed);
    }
    PhaseScope(PhaseScope const&) = delete;
    PhaseScope& operator=(PhaseScope const&) = delete;
};

void charge(Counter& counter, Clock::time_point start) {
    counter.add(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count()
    ));
}

LL_TYPE_INSTANCE_HOOK(
    ClientUpdateProfile,
    ll::memory::HookPriority::Highest,
    ClientInstance,
    &ClientInstance::$update,
    bool,
    bool isInitFinished,
    bool allowGameUpdate
) {
    InFlight guard;
    PhaseScope phase(FramePhase::ClientLogic);
    if (!statsEnabled()) return origin(isInitFinished, allowGameUpdate);
    auto const start = Clock::now();
    bool const result = origin(isInitFinished, allowGameUpdate);
    charge(runtime().counters.clientUpdateNs, start);
    return result;
}

LL_TYPE_INSTANCE_HOOK(
    RenderFrameProfile,
    ll::memory::HookPriority::Highest,
    GameRenderer,
    &GameRenderer::renderCurrentFrame,
    void,
    float alpha
) {
    InFlight guard;
    PhaseScope phase(FramePhase::RenderFrame);
    if (!statsEnabled()) return origin(alpha);
    auto const start = Clock::now();
    origin(alpha);
    charge(runtime().counters.renderFrameNs, start);
}

// Game-side frame sections (timing only).
LL_TYPE_INSTANCE_HOOK(LevelRenderProfile, ll::memory::HookPriority::Highest, LevelRenderer,
                      &LevelRenderer::renderLevel, void, ScreenContext& screen, FrameRenderObject const& frame) {
    InFlight guard;
    PhaseScope phase(FramePhase::LevelRender);
    if (!statsEnabled()) return origin(screen, frame);
    auto const start = Clock::now();
    origin(screen, frame);
    charge(runtime().counters.levelRenderNs, start);
}

LL_TYPE_INSTANCE_HOOK(PreRenderProfile, ll::memory::HookPriority::Highest, LevelRenderer,
                      &LevelRenderer::preRenderUpdate, void, ScreenContext& screen,
                      LevelRenderPreRenderUpdateParameters& parameters) {
    InFlight guard;
    PhaseScope phase(FramePhase::PreRender);
    if (!statsEnabled()) return origin(screen, parameters);
    auto const start = Clock::now();
    origin(screen, parameters);
    charge(runtime().counters.preRenderNs, start);
}

LL_TYPE_INSTANCE_HOOK(SkyProfile, ll::memory::HookPriority::Highest, LevelRendererCamera,
                      &LevelRendererCamera::renderSky, void, ScreenContext& screen, ViewRenderObject const& view,
                      BaseSceneDirectionalLightRenderData const& light) {
    InFlight guard;
    if (!statsEnabled()) return origin(screen, view, light);
    auto const start = Clock::now();
    origin(screen, view, light);
    charge(runtime().counters.skyNs, start);
}

LL_TYPE_INSTANCE_HOOK(UpdateGraphicsProfile, ll::memory::HookPriority::Highest, MinecraftGame,
                      &MinecraftGame::updateGraphics, void,
                      Bedrock::NotNullNonOwnerPtr<IClientInstance> const& client, Timer const& timer) {
    InFlight guard;
    PhaseScope phase(FramePhase::UpdateGraphics);
    if (!statsEnabled()) return origin(client, timer);
    auto const start = Clock::now();
    origin(client, timer);
    charge(runtime().counters.updateGraphicsNs, start);
}

struct UiProbe {
    Counter outerNs, innerNs, calls;
};
UiProbe gUi[kUiProbeCount];

// Defines an outermost (Highest) and an innermost (Lowest) timing hook for one function.
#define SR_UI_PROBE(NAME, INDEX, TYPE, TARGET, ...)                                                                    \
    LL_TYPE_INSTANCE_HOOK(NAME##Outer, ll::memory::HookPriority::Highest, TYPE, TARGET, void, __VA_ARGS__) {         \
        InFlight guard;                                                                                                \
        if (!statsEnabled()) return origin(SR_FORWARD_ARGS);                                                           \
        auto const start = Clock::now();                                                                               \
        origin(SR_FORWARD_ARGS);                                                                                       \
        charge(gUi[INDEX].outerNs, start);                                                                             \
        gUi[INDEX].calls.add();                                                                                        \
    }                                                                                                                  \
    LL_TYPE_INSTANCE_HOOK(NAME##Inner, ll::memory::HookPriority::Lowest, TYPE, TARGET, void, __VA_ARGS__) {          \
        InFlight guard;                                                                                                \
        if (!statsEnabled()) return origin(SR_FORWARD_ARGS);                                                           \
        auto const start = Clock::now();                                                                               \
        origin(SR_FORWARD_ARGS);                                                                                       \
        charge(gUi[INDEX].innerNs, start);                                                                             \
    }

#define SR_FORWARD_ARGS context
SR_UI_PROBE(TextProbe, 1, TextComponent, &TextComponent::$render, UIRenderContext& context)
SR_UI_PROBE(SpriteProbe, 2, SpriteComponent, &SpriteComponent::render, UIRenderContext& context)
#undef SR_FORWARD_ARGS
#define SR_FORWARD_ARGS context, client, owner, pass
SR_UI_PROBE(ItemProbe, 3, InventoryItemRenderer, &InventoryItemRenderer::$render, MinecraftUIRenderContext& context,
            IClientInstance& client, UIControl& owner, int pass)
SR_UI_PROBE(CursorProbe, 4, HudCursorRenderer, &HudCursorRenderer::$render, MinecraftUIRenderContext& context,
            IClientInstance& client, UIControl& owner, int pass)
#undef SR_FORWARD_ARGS

LL_TYPE_INSTANCE_HOOK(
    ScreenInnerProfile,
    ll::memory::HookPriority::Lowest,
    ScreenView,
    &ScreenView::render,
    void,
    UIRenderContext& context
) {
    InFlight guard;
    if (!statsEnabled()) return origin(context);
    auto const start = Clock::now();
    origin(context);
    charge(gUi[0].innerNs, start);
}

LL_TYPE_INSTANCE_HOOK(
    ScreenRenderProfile,
    ll::memory::HookPriority::Highest,
    ScreenView,
    &ScreenView::render,
    void,
    UIRenderContext& context
) {
    InFlight guard;
    PhaseScope phase(FramePhase::Ui);
    if (!statsEnabled()) return origin(context);
    auto const start = Clock::now();
    origin(context);
    charge(runtime().counters.uiRenderNs, start);
    charge(gUi[0].outerNs, start);
    gUi[0].calls.add();
}

LL_TYPE_INSTANCE_HOOK(
    EndFrameProfile,
    ll::memory::HookPriority::Highest,
    MinecraftGame,
    &MinecraftGame::endFrame,
    void
) {
    InFlight guard;
    PhaseScope phase(FramePhase::EndFrame);
    if (!statsEnabled()) return origin();
    auto const start = Clock::now();
    origin();
    charge(runtime().counters.endFrameNs, start);
}

// The game's own endFrame, inside every other mod's hook on it (outer minus inner = other mods).
LL_TYPE_INSTANCE_HOOK(
    EndFrameInnerProfile,
    ll::memory::HookPriority::Lowest,
    MinecraftGame,
    &MinecraftGame::endFrame,
    void
) {
    InFlight guard;
    if (!statsEnabled()) return origin();
    auto const start = Clock::now();
    origin();
    charge(runtime().counters.endFrameInnerNs, start);
}

bool clientUpdate = false, renderFrame = false, screenRender = false, endFrame = false;

// Installed hooks, so that only those are removed again.
struct Installed {
    bool (*unhook)();
};
std::vector<Installed> gProbes;

template <class Hook>
void probe() {
    if (Hook::hook() == 0) gProbes.push_back({[] { return Hook::unhook(); }});
}

} // namespace

void installProfileHooks() {
    clientUpdate = ClientUpdateProfile::hook() == 0;
    renderFrame = RenderFrameProfile::hook() == 0;
    screenRender = ScreenRenderProfile::hook() == 0;
    endFrame = EndFrameProfile::hook() == 0;
    probe<ScreenInnerProfile>();
    probe<EndFrameInnerProfile>();
    probe<LevelRenderProfile>();
    probe<PreRenderProfile>();
    probe<SkyProfile>();
    probe<UpdateGraphicsProfile>();
    probe<TextProbeOuter>();
    probe<TextProbeInner>();
    probe<SpriteProbeOuter>();
    probe<SpriteProbeInner>();
    probe<ItemProbeOuter>();
    probe<ItemProbeInner>();
    probe<CursorProbeOuter>();
    probe<CursorProbeInner>();
}

std::array<UiProbeSample, kUiProbeCount> takeUiProbes() {
    std::array<UiProbeSample, kUiProbeCount> out{};
    for (std::size_t i = 0; i < kUiProbeCount; ++i) {
        out[i] = {gUi[i].outerNs.take(), gUi[i].innerNs.take(), gUi[i].calls.take()};
    }
    return out;
}

bool uninstallProfileHooks() {
    bool ok = true;
    for (auto it = gProbes.rbegin(); it != gProbes.rend(); ++it) ok = it->unhook() && ok;
    gProbes.clear();
    if (endFrame) ok = EndFrameProfile::unhook() && ok;
    if (screenRender) ok = ScreenRenderProfile::unhook() && ok;
    if (renderFrame) ok = RenderFrameProfile::unhook() && ok;
    if (clientUpdate) ok = ClientUpdateProfile::unhook() && ok;
    clientUpdate = renderFrame = screenRender = endFrame = false;
    return ok;
}

} // namespace sr
