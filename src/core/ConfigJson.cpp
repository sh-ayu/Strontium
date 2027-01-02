#include "core/ConfigJson.hpp"

#include <nlohmann/json.hpp>

#include <climits>
#include <stdexcept>

namespace sr {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(EntityCullingConfig, enabled, occlusion, occludePlayers,
                                                cullBehindCamera, distanceCulling, mobDistance, itemDistance,
                                                projectileDistance, playerDistance, maxVisibleEntities,
                                                skipHiddenPreparation, skipUnlitInVibrantVisuals, animationThrottle,
                                                animationThrottleDistance)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BlockEntityCullingConfig, enabled, occlusion, distanceCulling,
                                                maxDistance)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ParticleCullingConfig, enabled, maxDistance, disableAll)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(VisualsConfig, disableRainEffects, disableSky, disableNameTags,
                                                disableEntityEffects, batchInventoryHud, batchHud, batchNeat)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TerrainConfig, maxVerticalDelta, maxBelowDepth, maxDistance,
                                                foliageDistance, prefetchChunk)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(OcclusionConfig, maxDistance, visibleRecheckFrames,
                                                blockLookupBudget, actorMargin, reuseBlockers)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SystemConfig, disablePowerThrottling, fastGpuSubAllocator, prefetchBacking)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AdaptivePerformanceConfig, enabled, targetFPS, maxLevel,
                                                adjustFoliage, adjustParticles, adjustAnimations,
                                                adjustEntityDistance, adjustTerrainDistance)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ConfigData, version, enabled, showMessages, entityCulling,
                                                blockEntityCulling, particleCulling, visuals, terrain, occlusion,
                                                system, adaptivePerformance)

namespace {
using Json = nlohmann::json;

void requireTypes(Json const& value, Json const& defaults, std::string const& path) {
    if (defaults.is_object()) {
        if (!value.is_object()) throw std::runtime_error(path + ": expected an object");
        for (auto const& [key, field] : defaults.items()) {
            if (auto it = value.find(key); it != value.end()) requireTypes(*it, field, path + "." + key);
        }
    } else if (defaults.is_number_integer()) {
        bool fits = false;
        if (value.is_number_unsigned()) fits = value.get<Json::number_unsigned_t>() <= INT_MAX;
        else if (value.is_number_integer()) {
            auto const number = value.get<Json::number_integer_t>();
            fits = number >= INT_MIN && number <= INT_MAX;
        }
        if (!fits) throw std::runtime_error(path + ": expected a 32-bit integer");
    } else if (defaults.is_number_float()) {
        if (!value.is_number()) throw std::runtime_error(path + ": expected a number");
    } else if (value.type() != defaults.type()) {
        throw std::runtime_error(path + ": unexpected type");
    }
}

bool fillMissing(Json& target, Json const& defaults) {
    bool changed = false;
    for (auto const& [key, field] : defaults.items()) {
        auto it = target.find(key);
        if (it == target.end()) {
            target[key] = field;
            changed = true;
        } else if (field.is_object() && it->is_object()) {
            changed |= fillMissing(*it, field);
        }
    }
    return changed;
}

} // namespace

ConfigData parseConfig(std::string_view text) {
    Json merged = ConfigData{};
    auto const edited = Json::parse(text);
    requireTypes(edited, merged, "config");
    merged.merge_patch(edited);
    auto config = merged.get<ConfigData>();
    sanitize(config);
    return config;
}

std::string dumpConfig(ConfigData const& config) { return Json(config).dump(4) + "\n"; }

std::string addMissingKeys(std::string_view text) {
    auto edited = Json::parse(text);
    if (!edited.is_object()) return {};
    requireTypes(edited, Json(ConfigData{}), "config"); // leave invalid files untouched
    if (!fillMissing(edited, Json(ConfigData{}))) return {};
    return edited.dump(4) + "\n";
}

} // namespace sr
