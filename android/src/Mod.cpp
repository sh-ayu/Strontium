#include "Runtime.hpp"
#include "GlStallProbe.hpp"
#include "GpuSync.hpp"
#include <StrontiumModApi.hpp>
#include <pl/ModMenu.hpp>
namespace mobile {
std::shared_ptr<Runtime> current;
using Context = pl::mod::ModContext;
static std::mutex lifecycle;
static bool stop(void *, Context &) noexcept {
    try {
        std::lock_guard lock(lifecycle);
        auto r = std::atomic_exchange(&current, std::shared_ptr<Runtime>{});
        if (r) {
            r->on = false;
            measuring = false;
            sampleUntil = 0; timerUntil = 0; syncUntil = 0; terrainFast = false; terrainActive = false; terrainGate.close();
            pl::modmenu::unregisterModule("Strontium");
            std::lock_guard state(r->mutex);
            sampleUntil = 0; timerUntil = 0; syncUntil = 0; // after any frame that still held the mutex
            endGlStall();
            endViewports();
            r->guard.finish();
            r->scaleGuard.finish();
        }
        return true;
    } catch (...) {
        return false;
    }
}
static bool enable(void *, Context &ctx) noexcept {
    try {
        std::lock_guard lock(lifecycle);
        if (std::atomic_load(&current))
            return true;
        auto r = std::make_shared<Runtime>();
        r->data = ctx.dataDir();
        r->config = ctx.configDir() / "config.json";
        fs::create_directories(r->data);
        fs::create_directories(ctx.configDir());
        if (!fs::exists(r->config))
            r->settings.save(r->config);
        else if (!r->settings.load(r->config))
            ERROR_LOG("Config error; starting with safe defaults");
        r->guard.begin(r->data / "culling-guard.txt");
        r->scaleGuard.begin(r->data / "scale-guard.txt");
        if (!install(*r)) {
            r->guard.finish();
            r->scaleGuard.finish();
            return false;
        }
        r->refresh();
        LOG("1.0.2 Minecraft 1.26.71.1 queue=%d camera=%d opaque=%d recovery=%d culling=%d", r->queueReady,
            r->cameraReady, r->opaqueReady, r->guard.recovery, r->culling.load());
        std::atomic_store(&current, r);
        if (!menu()) {
            ERROR_LOG("Mod Menu registration failed");
            r->on = false;
            measuring = false;
            sampleUntil = 0; timerUntil = 0; syncUntil = 0; terrainFast = false; terrainActive = false; terrainGate.close();
            std::atomic_store(&current, std::shared_ptr<Runtime>{});
            std::lock_guard state(r->mutex);
            r->guard.finish();
            r->scaleGuard.finish();
            return false;
        }
        return true;
    } catch (std::exception const &e) {
        ERROR_LOG("Enable failed: %s", e.what());
    } catch (...) {
        ERROR_LOG("Enable failed");
    }
    stop(nullptr, ctx);
    return false;
}
} // namespace mobile
extern "C" PL_EXPORT pl::mod::ModRegistration *PLGetModRegistration() {
    static int token;
    static pl::mod::ModRegistration registration{&token, [](void *, pl::mod::ModContext &) { return true; },
                                                 mobile::enable, mobile::stop, mobile::stop};
    return &registration;
}
