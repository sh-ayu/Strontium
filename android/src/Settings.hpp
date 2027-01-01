#pragma once
#include "core/Config.hpp"
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <chrono>
#include <climits>

namespace mobile {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
inline sr::ConfigData defaults() {
    sr::ConfigData c;
    c.enabled = false;
    c.blockEntityCulling.enabled = false;
    c.blockEntityCulling.occlusion = false;
    c.particleCulling.enabled = false;
    c.adaptivePerformance.targetFPS = 60;
    c.adaptivePerformance.maxLevel = 3;
    c.adaptivePerformance.adjustAnimations = false;
    c.adaptivePerformance.adjustTerrainDistance = false;
    c.entityCulling.occlusion = false;
    c.entityCulling.mobDistance = 64;
    c.entityCulling.itemDistance = 40;
    c.entityCulling.projectileDistance = 48;
    c.occlusion.maxDistance = 48;
    c.occlusion.blockLookupBudget = 2000;
    return c;
}
template <class F> void fields(sr::ConfigData &c, F visit) {
    visit("", "enabled", c.enabled);
    auto &e = c.entityCulling;
    visit("entityCulling", "enabled", e.enabled);
    visit("entityCulling", "distanceCulling", e.distanceCulling);
    visit("entityCulling", "cullBehindCamera", e.cullBehindCamera);
    visit("entityCulling", "occlusion", e.occlusion);
    visit("entityCulling", "mobDistance", e.mobDistance);
    visit("entityCulling", "itemDistance", e.itemDistance);
    visit("entityCulling", "projectileDistance", e.projectileDistance);
    auto &b = c.blockEntityCulling;
    visit("blockEntityCulling", "enabled", b.enabled);
    visit("blockEntityCulling", "occlusion", b.occlusion);
    visit("blockEntityCulling", "distanceCulling", b.distanceCulling);
    visit("blockEntityCulling", "maxDistance", b.maxDistance);
    visit("particleCulling", "enabled", c.particleCulling.enabled);
    visit("particleCulling", "maxDistance", c.particleCulling.maxDistance);
    visit("terrain", "foliageDistance", c.terrain.foliageDistance);
    auto &a = c.adaptivePerformance;
    visit("adaptivePerformance", "enabled", a.enabled);
    visit("adaptivePerformance", "targetFPS", a.targetFPS);
    visit("adaptivePerformance", "maxLevel", a.maxLevel);
    visit("adaptivePerformance", "adjustEntityDistance", a.adjustEntityDistance);
    visit("adaptivePerformance", "adjustParticles", a.adjustParticles);
    visit("adaptivePerformance", "adjustFoliage", a.adjustFoliage);
    visit("occlusion", "visibleRecheckFrames", c.occlusion.visibleRecheckFrames);
    visit("occlusion", "maxDistance", c.occlusion.maxDistance);
    visit("occlusion", "blockLookupBudget", c.occlusion.blockLookupBudget);
    visit("occlusion", "actorMargin", c.occlusion.actorMargin);
}
struct RenderOptions {
    bool spreadVisible{}, clip{}, cursor{}, hierarchy{}, glStall{}, deferTimer{}, sampleTimer{};
    int misses{};
    bool sampleTimer8{}, groupOcclusion{};
    bool skipSync{};
    int renderScale = 100; // percent of the window size, 100 leaves the game alone
};
struct Settings {
    RenderOptions options;
    sr::ConfigData value = defaults();
    bool autoPauseCulling = false;
    bool orderedTerrain = false;
    Json raw = Json::object();
    bool parse(Json j) noexcept {
        try {
            if (!j.is_object())
                return false;
            auto next = defaults();
            fields(next, [&](const char *section, const char *key, auto &v) {
                if (*section && !j.contains(section))
                    return;
                auto &o = *section ? j.at(section) : j;
                if (!o.is_object())
                    throw std::invalid_argument(section);
                if (!o.contains(key))
                    return;
                auto &x = o.at(key);
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, bool>) {
                    if (!x.is_boolean())
                        throw std::invalid_argument(key);
                } else if constexpr (std::is_same_v<T, int>) {
                    if (!x.is_number_integer() || x.template get<double>() > INT_MAX ||
                        x.template get<double>() < INT_MIN)
                        throw std::invalid_argument(key);
                } else if (!x.is_number())
                    throw std::invalid_argument(key);
                x.get_to(v);
            });
            bool ordered = false;
            if (j.contains("terrain")) ordered = j.at("terrain").value("skipOrderedSort", false);
            bool autoPause = false;
            RenderOptions opts;
            if (j.contains("androidRender")) {
                auto &o = j.at("androidRender");
                autoPause = o.value("autoPauseCulling", false);
                opts.clip = o.value("clip", false);
                opts.spreadVisible = o.value("spreadVisible", false);
                opts.cursor = o.value("cursor", false);
                opts.hierarchy = o.value("hierarchy", false);
                opts.sampleTimer8 = o.value("sampleTimer8", false);
                opts.groupOcclusion = o.value("groupOcclusion", false);
                opts.sampleTimer = o.value("sampleTimer", false);
                opts.deferTimer = o.value("deferTimer", false);
                opts.glStall = o.value("glStall", false);
                opts.skipSync = o.value("skipSync", false);
                if (o.contains("misses")) {
                    auto &m = o.at("misses");
                    if (!m.is_number_integer() || m.get<double>() < 0 || m.get<double>() > 8192) return false;
                    opts.misses = m.get<int>();
                }
                if (o.contains("renderScale")) {
                    auto &m = o.at("renderScale");
                    if (!m.is_number_integer() || m.get<double>() < 50 || m.get<double>() > 100) return false;
                    opts.renderScale = m.get<int>();
                }
            }
            sr::sanitize(next);
            autoPauseCulling = autoPause;
            options = opts;
            orderedTerrain = ordered;
            raw = std::move(j);
            value = next;
            return true;
        } catch (...) {
            return false;
        }
    }
    Json encode() const {
        auto j = raw;
        auto c = value;
        fields(c, [&](const char *section, const char *key, auto v) { (*section ? j[section] : j)[key] = v; });
        auto &o = j["androidRender"];
        o["clip"] = options.clip;
        o["spreadVisible"] = options.spreadVisible;
        o["cursor"] = options.cursor;
        o["hierarchy"] = options.hierarchy;
        o["autoPauseCulling"] = autoPauseCulling;
        o["sampleTimer8"] = options.sampleTimer8;
        o["groupOcclusion"] = options.groupOcclusion;
        o["sampleTimer"] = options.sampleTimer;
        o["deferTimer"] = options.deferTimer;
        o["glStall"] = options.glStall;
        o["skipSync"] = options.skipSync;
        o["misses"] = options.misses;
        o["renderScale"] = options.renderScale;
        j["terrain"]["skipOrderedSort"] = orderedTerrain;
        return j;
    }
    void reset() {
        value = defaults();
        options = {};
        autoPauseCulling = orderedTerrain = false;
    }
    // Only what was measured to help, or hides nothing that is on screen nearby. See NOTES.md.
    void recommend() {
        reset();
        value.enabled = true;
        auto &e = value.entityCulling;
        e.enabled = e.distanceCulling = e.cullBehindCamera = true;
        options.skipSync = true;
    }
    bool load(fs::path const &path) noexcept {
        try {
            std::ifstream file(path);
            return file && parse(Json::parse(file, nullptr, false));
        } catch (...) {
            return false;
        }
    }
    fs::path stage(fs::path const &path) const {
        auto temp = path;
        temp += ".tmp";
        std::ofstream file;
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.open(temp);
        file << encode().dump(2) << '\n';
        file.close();
        return temp;
    }
    void save(fs::path const &path) const {
        fs::rename(stage(path), path);
    }
};
struct Guard {
    fs::path marker;
    Clock::time_point started{}, last{};
    bool recovery = false, armed = false, passed = false;
    void begin(fs::path path) {
        marker = std::move(path);
        recovery = fs::exists(marker);
        if (recovery)
            fs::remove(marker);
    }
    void finish() {
        if (armed) {
            fs::remove(marker);
            armed = false;
        }
    }
    // File operations run only on the guard worker or during lifecycle setup.
    bool skip(Clock::time_point now) {
        if (recovery)
            return false;
        if (passed)
            return true;
        if (!armed) {
            std::ofstream out(marker);
            out << "culling\n";
            out.close();
            if (!out)
                return false;
            armed = true;
            started = now;
        }
        if (now - last > std::chrono::seconds(1))
            started = now;
        last = now;
        if (now - started >= std::chrono::seconds(30)) {
            finish();
            passed = true;
        }
        return true;
    }
    void idle(Clock::time_point now) {
        if (armed && now - last > std::chrono::seconds(1))
            finish();
    }
};
} // namespace mobile
