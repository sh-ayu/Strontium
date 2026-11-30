// Strontium - timing-only hooks for /stro stats. They never change behaviour; a hook that cannot
// be installed only leaves its column at zero.

#include "mod/Runtime.hpp"

#include <ll/api/memory/Hook.h>
#include <mc/client/game/ClientInstance.h>
#include <mc/client/game/MinecraftGame.h>
#include <mc/client/gui/screens/ScreenView.h>
#include <mc/client/renderer/game/GameRenderer.h>

#include <chrono>

namespace sr {
namespace {

using Clock = std::chrono::steady_clock;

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
    auto const start = Clock::now();
    origin(alpha);
    charge(runtime().counters.renderFrameNs, start);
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
    auto const start = Clock::now();
    origin(context);
    charge(runtime().counters.uiRenderNs, start);
}

LL_TYPE_INSTANCE_HOOK(
    EndFrameProfile,
    ll::memory::HookPriority::Highest,
    MinecraftGame,
    &MinecraftGame::endFrame,
    void
) {
    InFlight guard;
    auto const start = Clock::now();
    origin();
    charge(runtime().counters.endFrameNs, start);
}

bool clientUpdate = false, renderFrame = false, screenRender = false, endFrame = false;

} // namespace

void installProfileHooks() {
    clientUpdate = ClientUpdateProfile::hook() == 0;
    renderFrame = RenderFrameProfile::hook() == 0;
    screenRender = ScreenRenderProfile::hook() == 0;
    endFrame = EndFrameProfile::hook() == 0;
}

bool uninstallProfileHooks() {
    bool ok = true;
    if (endFrame) ok = EndFrameProfile::unhook() && ok;
    if (screenRender) ok = ScreenRenderProfile::unhook() && ok;
    if (renderFrame) ok = RenderFrameProfile::unhook() && ok;
    if (clientUpdate) ok = ClientUpdateProfile::unhook() && ok;
    clientUpdate = renderFrame = screenRender = endFrame = false;
    return ok;
}

} // namespace sr
