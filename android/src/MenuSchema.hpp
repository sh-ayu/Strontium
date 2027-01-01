#pragma once
#include "Settings.hpp"
#include <charconv>
namespace mobile {
template <class State> Json schema(State &r) {
    Json nodes = Json::array();
    const char *category = "main";
    auto node = [&](const char *type, const char *key, const char *title, std::string desc = "") -> Json & {
        nodes.push_back({{"id", key},
                         {"key", key},
                         {"type", type},
                         {"category", category},
                         {"title", title},
                         {"description", desc}});
        return nodes.back();
    };
    auto toggle = [&](const char *key, const char *title, bool value, const char *desc = "") {
        node("toggle", key, title, desc)["current_value"] = value ? "true" : "false";
    };
    auto slider = [&](const char *key, const char *title, int v, int lo = 0, int hi = 1024,
                      const char *unit = " blocks", const char *hint = "0 は無制限 / 0 = unlimited") {
        auto &n = node("slider_int", key, title, hint);
        n["current_value"] = std::to_string(v);
        n["min_value"] = std::to_string(lo);
        n["max_value"] = std::to_string(hi);
        n["step"] = "1";
        n["unit"] = unit;
    };
    auto &c = r.settings.value;
    auto &e = c.entityCulling;
    if (r.busy())
        node("info", "busy", "計測中 / Measuring",
             "設定変更と再読込は終了後に。モジュールをオフにすると中止します。 / Settings locked. Turning off the "
             "module cancels measurement.");
    if (r.guard.recovery)
        node("info", "safe", "前回の異常終了で停止 / Recovery",
             "再起動までカリング無効 / Culling disabled until restart");
    else if (!r.shadowReady || !r.cameraReady)
        node("info", "unavailable", "カリング利用不可 / Culling unavailable",
             "署名またはカメラを確認できません / Missing signature or camera");
    else {
        node("button", "recommended", "おすすめ設定にする / Use recommended settings",
             "遠くと画面外のMobなどを省きます。今の設定は置き換わります / "
             "Skips distant and off-screen mobs. Replaces the current settings");
        toggle("enabled", "軽量化（カリング） / Culling", c.enabled, "影も消える場合があります / Shadows may disappear");
    }
    node("info", "stats", "統計 / Statistics", r.stats + "\n" + r.benchmark);
    node("button", "refresh", "統計を更新 / Refresh stats");
    node("button", "bench", "効果を測る（A/B） / Measure the effect",
         "軽量化のオフとオンを比べます。押したらメニューを閉じ、約28秒動かず待つ / "
         "Compares culling off and on. Close this menu and stand still for 28 s");
    if constexpr (requires { r.cullingPaused; }) {
        if (r.cullingPaused)
            node("button", "resumeCulling", "自動休止中・カリングを再開 / Resume paused culling");
    }
    if (r.scaleReady) {
        if (r.scaleGuard.recovery)
            node("info", "scaleSafe", "解像度の変更は停止中 / Render scale paused",
                 "前回、変更直後に終了したため、次の起動まで100%で動きます / The last session ended right after a "
                 "change. Running at 100% until the next start");
        slider("renderScale", "解像度 / Render scale", r.settings.options.renderScale, 50, 100, "%",
               "GPUが限界のときだけ軽くなります。文字も粗くなり、一部のModの表示がずれることがあります。100は変更なし / "
               "Only helps when the GPU is the limit. Text gets blurry too. 100 leaves the game alone");
        nodes.back()["step"] = "5";
        node("button", "scaleBench", "解像度の効果を測る（A/B） / Measure render scale",
             "100%と今の設定を比べます。約28秒、動かず待つ / Compares 100% with the setting above. Stand still for 28 s");
    } else
        node("info", "noScale", "解像度の変更は利用不可 / Render scale unavailable");
    node("button", "defaults", "初期設定に戻す / Reset to defaults", "すべてオフ、解像度100% / Everything off, render scale 100%");
    if (!r.guard.recovery && r.shadowReady && r.cameraReady) {
        category = "entity";
        if (r.queueReady) {
            toggle("entity", "エンティティ / Entities", e.enabled);
            toggle("distanceCulling", "距離 / Distance", e.distanceCulling);
            slider("mobDistance", "モブ / Mobs", e.mobDistance);
            slider("itemDistance", "アイテム / Items", e.itemDistance);
            slider("projectileDistance", "飛翔体 / Projectiles", e.projectileDistance);
        } else
            node("info", "noQueue", "一括追加を利用できません / Queue unavailable");
        toggle("cullBehindCamera", "画面外 / Outside view", e.cullBehindCamera);
        if (r.blocked)
            node("info", "blocked", "遮蔽停止 / Occlusion disabled", r.reason);
        else if (r.opaqueReady && r.queueReady)
            toggle("occlusion", "遮蔽（実験） / Occlusion (experimental)", e.occlusion,
                   "不透明な壁の裏を省略 / Skip behind opaque blocks");
        category = "effects";
        auto &b = c.blockEntityCulling;
        if (r.blockReady) {
            toggle("blockEnabled", "ブロックエンティティ / Block entities", b.enabled,
                   "チェスト系のみ / Chest variants only");
            toggle("blockDistance", "距離 / Distance", b.distanceCulling);
            slider("blockLimit", "描画距離 / Block range", b.maxDistance, 8, 1024, " blocks", "");
            if (r.opaqueReady && !r.blocked)
                toggle("blockOcclusion", "遮蔽（実験） / Occlusion (experimental)", b.occlusion);
        } else
            node("info", "noBlock", "ブロック描画を利用できません / Block hook unavailable");
        if (r.particleReady) {
            toggle("particleEnabled", "粒子の距離制限 / Particle distance", c.particleCulling.enabled);
            slider("particleLimit", "粒子の描画距離 / Particle range", c.particleCulling.maxDistance, 8, 1024,
                   " blocks", "");
        } else
            node("info", "noParticle", "粒子を利用できません / Particle hook unavailable");
        category = "terrain";
        if (r.terrainReady) {
            slider("foliageDistance", "遠景への切替距離 / Far LOD", c.terrain.foliageDistance, 0, 256, " blocks",
                   "0 は無効、1～31 は32に補正 / 0 disables, minimum 32");
        } else
            node("info", "noTerrain", "地形を利用できません / Terrain hook unavailable");
        category = "auto";
        auto &a = c.adaptivePerformance;
        toggle("autoEnabled", "自動調整 / Adaptive Performance", a.enabled,
               "有効な描画設定のみ一時調整 / Temporarily adjust enabled features");
        slider("targetFPS", "目標 FPS / Target FPS", a.targetFPS, 15, 500, " FPS", "");
        slider("maxLevel", "最大レベル / Max level", a.maxLevel, 0, 4, "", "0 は無効 / 0 disables");
        if (r.queueReady)
            toggle("adjustEntityDistance", "エンティティ距離 / Entity range", a.adjustEntityDistance);
        if (r.particleReady)
            toggle("adjustParticles", "粒子距離 / Particle range", a.adjustParticles);
        if (r.terrainReady)
            toggle("adjustFoliage", "遠景切替 / Far LOD", a.adjustFoliage);
    }
    category = "advanced";
    node("button", "diagnose", "10秒診断 / Diagnose 10 s");
    toggle("glStall", "診断でGL停止を記録 / Record GL stalls", r.settings.options.glStall,
           "10秒診断の間だけ有効。計測負荷あり / Only during a 10 s diagnosis, adds overhead");
    if (r.sampleReady) {
        toggle("sampleTimer", "GPU計測を4フレームに1回（実験） / Sample GPU timer", r.settings.options.sampleTimer,
               "カリング有効時のみ。統計の更新頻度が下がります / Requires culling. Less frequent statistics.");
        node("button", "sampleBench", "GPU計測 1/4 のみ A/B / Sampling 1/4 A/B");
        toggle("sampleTimer8", "GPU計測を8回に1回（実験） / Sample GPU timer 1/8", r.settings.options.sampleTimer8,
               "カリング有効時のみ。1/4より優先し、100ms経過後の初回は計測 / Overrides 1/4, samples after 100 ms");
        node("button", "sampleBench8", "GPU計測 1/8 のみ A/B / Sampling 1/8 A/B");
    }
    if (r.syncReady) {
        toggle("skipSync", "GPUの同期待ちをなくす / Skip the GPU sync wait", r.settings.options.skipSync,
               "ゲームの計測が描画を止めるのを防ぎます。カリング有効時のみ / Stops the game's own timing from blocking "
               "rendering. Requires culling");
        node("button", "syncBench", "GPUの同期待ちのみ A/B / Sync-only A/B");
    } else
        node("info", "syncMissing", "GPUの同期待ちは対象外 / Sync wait unavailable");
    toggle("deferTimer", "GPU計測結果の回収を遅らせる（実験） / Defer GPU timer", r.settings.options.deferTimer,
           "カリング有効時のみ。描画統計が遅れます / Requires culling. Delays statistics.");
    if (r.timerReady) node("button", "timerBench", "GPU計測の遅延のみ A/B / Timer-only A/B");
    else node("info", "timerMissing", "GPU計測の遅延は利用不可 / Timer hook unavailable");
    toggle("autoPauseCulling", "A/Bでカリングを自動休止（実験） / Auto-pause culling",
           r.settings.autoPauseCulling, "通常A/Bの両周で描画CPUとフレーム時間が悪化した場合のみ / Requires both rounds to regress");
    if (r.sortReady)
        toggle("orderedTerrain", "整列済みの地形候補を再ソートしない / Skip sorted terrain lists",
               r.settings.orderedTerrain, "実験機能。短い候補列のみ / Experimental, short lists only");
    toggle("fastClip", "視野判定の事前計算 / Clip planes", r.settings.options.clip);
    toggle("spreadVisible", "可視Mobの再判定を分散（実験） / Spread visible checks", r.settings.options.spreadVisible);
    toggle("tileCursor", "連続セル参照 / Tile cursor", r.settings.options.cursor);
    toggle("groupOcclusion", "グループ遮蔽判定（実験） / Group occlusion", r.settings.options.groupOcclusion);
    toggle("wallGroup", "壁面の組み合わせ / Combined wall coverage", r.settings.options.hierarchy);
    slider("missLimit", "ブロック照会上限 / Native lookup limit", r.settings.options.misses,
           0, 8192, " / frame", "0 は追加制限なし / 0 disables the extra limit");
    node("button", "reload", "設定を再読込 / Reload config");
    return {{"version", 2},
            {"default_category", "main"},
            {"categories", Json::array({{{"id", "main"}, {"title", "基本 / Main"}},
                                        {{"id", "entity"}, {"title", "エンティティ / Entities"}},
                                        {{"id", "effects"}, {"title", "ブロックと粒子 / Blocks & particles"}},
                                        {{"id", "terrain"}, {"title", "地形 / Terrain"}},
                                        {{"id", "auto"}, {"title", "自動調整 / Adaptive"}},
                                        {{"id", "advanced"}, {"title", "実験と診断 / Advanced"}}})},
            {"nodes", nodes}};
}
inline bool edit(Settings &next, std::string_view key, std::string_view value) {
    if (key == "recommended") return next.recommend(), true;
    if (key == "defaults") return next.reset(), true;
    struct Binding {
        const char *id;
        const char *section;
        const char *field;
    };
    static constexpr Binding controls[] = {{"enabled", "", "enabled"},
                                           {"entity", "entityCulling", "enabled"},
                                           {"distanceCulling", "entityCulling", "distanceCulling"},
                                           {"cullBehindCamera", "entityCulling", "cullBehindCamera"},
                                           {"occlusion", "entityCulling", "occlusion"},
                                           {"mobDistance", "entityCulling", "mobDistance"},
                                           {"itemDistance", "entityCulling", "itemDistance"},
                                           {"projectileDistance", "entityCulling", "projectileDistance"},
                                           {"blockEnabled", "blockEntityCulling", "enabled"},
                                           {"blockDistance", "blockEntityCulling", "distanceCulling"},
                                           {"blockLimit", "blockEntityCulling", "maxDistance"},
                                           {"blockOcclusion", "blockEntityCulling", "occlusion"},
                                           {"particleEnabled", "particleCulling", "enabled"},
                                           {"particleLimit", "particleCulling", "maxDistance"},
                                           {"foliageDistance", "terrain", "foliageDistance"},
                                           {"orderedTerrain", "terrain", "skipOrderedSort"},
                                           {"fastClip", "androidRender", "clip"},
                                           {"spreadVisible", "androidRender", "spreadVisible"},
                                           {"tileCursor", "androidRender", "cursor"},
                                           {"wallGroup", "androidRender", "hierarchy"},
                                           {"autoPauseCulling", "androidRender", "autoPauseCulling"},
                                           {"groupOcclusion", "androidRender", "groupOcclusion"},
                                           {"sampleTimer8", "androidRender", "sampleTimer8"},
                                           {"sampleTimer", "androidRender", "sampleTimer"},
                                           {"deferTimer", "androidRender", "deferTimer"},
                                           {"glStall", "androidRender", "glStall"},
                                           {"skipSync", "androidRender", "skipSync"},
                                           {"missLimit", "androidRender", "misses"},
                                           {"renderScale", "androidRender", "renderScale"},
                                           {"autoEnabled", "adaptivePerformance", "enabled"},
                                           {"targetFPS", "adaptivePerformance", "targetFPS"},
                                           {"maxLevel", "adaptivePerformance", "maxLevel"},
                                           {"adjustEntityDistance", "adaptivePerformance", "adjustEntityDistance"},
                                           {"adjustParticles", "adaptivePerformance", "adjustParticles"},
                                           {"adjustFoliage", "adaptivePerformance", "adjustFoliage"}};
    for (auto &binding : controls)
        if (key == binding.id) {
            auto j = next.encode();
            auto &field = (*binding.section ? j.at(binding.section) : j).at(binding.field);
            if (field.is_boolean()) {
                if (value != "true" && value != "false" && value != "0" && value != "1")
                    return false;
                field = value == "true" || value == "1";
            } else {
                int v;
                auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), v);
                if (error != std::errc{} || end != value.data() + value.size())
                    return false;
                field = v;
            }
            return next.parse(j);
        }
    return false;
}
} // namespace mobile
