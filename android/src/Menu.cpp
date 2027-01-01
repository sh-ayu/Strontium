#include "Runtime.hpp"
#include <pl/ModMenu.hpp>
#include "MenuSchema.hpp"
#include "GlStallProbe.hpp"
namespace mobile {
namespace {
constexpr char id[] = "Strontium";
std::mutex publishing;
void change(Runtime &r, std::string_view key, std::string_view value) {
    static std::mutex changes;
    std::lock_guard serialize(changes);
    std::unique_lock lock(r.mutex);
    if (r.busy() || !r.on)
        return;
    if (key == "resumeCulling" && r.cullingPaused) {
        r.cullingPaused = false;
        r.refresh();
        r.benchmark = "自動休止を解除 / Auto-pause cleared";
        return;
    }
    if (key == "diagnose") {
        if (!r.diagnosing && !r.bench.running() && !r.requestBench)
            r.requestReport = true;
        return;
    }
    if (key == "syncBench" && r.syncReady) {
        r.sampleBench = r.sampleBench8 = r.timerBench = r.scaleBench = false;
        r.syncBench = r.requestBench = true;
        return;
    }
    if (key == "scaleBench") {
        if (!r.scaleReady || r.scaleGuard.recovery || r.settings.options.renderScale >= FullScale) {
            r.benchmark = "先に「解像度」を100%未満にしてください / Lower the render scale first";
            return;
        }
        r.sampleBench = r.sampleBench8 = r.timerBench = r.syncBench = false;
        r.scaleBench = r.requestBench = true;
        return;
    }
    if (key == "bench" || ((key == "sampleBench" || key == "sampleBench8") && r.sampleReady) || (key == "timerBench" && r.timerReady)) {
        r.sampleBench8 = key == "sampleBench8";
        r.sampleBench = key == "sampleBench" || r.sampleBench8;
        r.timerBench = key == "timerBench";
        r.scaleBench = r.syncBench = false;
        if (!r.diagnosing && !r.requestReport && !r.bench.running())
            r.requestBench = true;
        return;
    }
    if (key == "refresh")
        return;
    auto generation = r.menuGeneration;
    lock.unlock();
    Settings next;
    if (!next.load(r.config)) {
        lock.lock();
        if (!r.on || generation != r.menuGeneration || r.busy()) return;
        r.benchmark = "設定読込失敗 / Invalid config";
        ERROR_LOG("Invalid config; retained settings");
        return;
    }
    if (key != "reload") {
        if (!edit(next, key, value))
            return;
    }
    fs::path staged;
    if (key != "reload") staged = next.stage(r.config);
    lock.lock();
    if (!r.on || generation != r.menuGeneration || r.busy() || std::atomic_load(&current).get() != &r) {
        lock.unlock();
        if (!staged.empty()) { std::error_code ec; fs::remove(staged, ec); }
        return;
    }
    if (!staged.empty()) fs::rename(staged, r.config);
    std::swap(r.settings, next);
    r.refresh();
    if (key == "recommended") r.benchmark = "おすすめ設定にしました / Recommended settings applied";
    if (key == "defaults") r.benchmark = "初期設定に戻しました / Defaults restored";
    lock.unlock();
}
} // namespace
void publish() {
    std::lock_guard serial(publishing);
    auto r = std::atomic_load(&current);
    if (!r)
        return;
    std::string json;
    {
        std::lock_guard lock(r->mutex);
        json = schema(*r).dump();
    }
    if (!pl::modmenu::setConfigSchemaJson(id, json))
        ERROR_LOG("Menu schema rejected");
}
bool menu() {
    pl::modmenu::ModuleInfo info;
    info.moduleId = id;
    info.displayName = id;
    info.defaultEnabled = true;
    info.description = "描画診断とカリング / Render diagnostics and culling";
    info.onToggle = [](std::string_view, bool on) {
        if (auto r = std::atomic_load(&current)) {
            r->on = on;
            if (!on)
                try {
                    std::lock_guard lock(r->mutex);
                    ++r->menuGeneration;
                    bool cancelled = r->busy();
                    measuring = false;
                    r->diagnosing = false;
                    endGlStall();
                    endViewports();
                    r->bench.cancel();
                    r->requestBench = r->requestReport = false;
                    r->guard.pause();
                    sampleUntil = 0; timerUntil = 0; syncUntil = 0; terrainFast = false;
                    terrainActive = false;
                    terrainGate.close();
                    if (cancelled)
                        r->benchmark = "計測中止 / Measurement cancelled";
                } catch (...) {
                    ERROR_LOG("Failed to clear guard");
                }
        }
    };
    info.onConfigChanged = [](std::string_view, std::string_view key, std::string_view value) {
        try {
            if (auto r = std::atomic_load(&current)) {
                change(*r, key, value);
                publish();
            }
        } catch (...) {
            ERROR_LOG("Menu update failed");
        }
    };
    if (!pl::modmenu::registerModule(info))
        return false;
    publish();
    return true;
}
} // namespace mobile
