#include "Engine/Terrain/TerrainRecipe.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace Engine {

using json = nlohmann::json;

namespace {

constexpr int kRecipeVersion = 1;

constexpr std::array kStepNames{"Noise", "Island", "Levels", "Terraces", "Smooth", "Thermal erosion", "Water erosion"};
constexpr std::array kNoiseNames{"Perlin", "Simplex", "Ridged", "Billow"};
constexpr std::array kBlendNames{"Add", "Subtract", "Multiply", "Max", "Min"};
static_assert(kStepNames.size() == static_cast<std::size_t>(TerrainStepType::Count));
static_assert(kNoiseNames.size() == static_cast<std::size_t>(TerrainNoise::Count));
static_assert(kBlendNames.size() == static_cast<std::size_t>(TerrainBlend::Count));

template <class E, std::size_t N>
const char* NameOf(const std::array<const char*, N>& names, E value)
{
    return names[std::min(static_cast<std::size_t>(value), N - 1)];
}

template <class T>
void Read(const json& j, const char* key, T& value)
{
    if (const auto it = j.find(key); it != j.end()) {
        try {
            value = it->get<T>();
        } catch (const json::exception&) { // wrong type: keep the default
        }
    }
}

// Negative and fractional numbers of a hand-edited file must not wrap around.
void ReadCount(const json& j, const char* key, std::uint32_t& value)
{
    if (const auto it = j.find(key); it != j.end() && it->is_number()) {
        const double number = it->get<double>();
        if (number >= 0.0 && number <= 4294967295.0)
            value = static_cast<std::uint32_t>(number);
    }
}

// False: the file names something this version does not have.
template <class E, std::size_t N>
bool ReadName(const json& j, const char* key, const std::array<const char*, N>& names, E& value)
{
    std::string name;
    Read(j, key, name);
    if (name.empty())
        return true;
    const auto it = std::ranges::find_if(names, [&](const char* n) { return name == n; });
    if (it == names.end())
        return false;
    value = static_cast<E>(it - names.begin());
    return true;
}

void Limit(float& value, float low, float high, float fallback)
{
    value = std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

} // namespace

const char* ToString(TerrainStepType type) { return NameOf(kStepNames, type); }
const char* ToString(TerrainNoise noise) { return NameOf(kNoiseNames, noise); }
const char* ToString(TerrainBlend blend) { return NameOf(kBlendNames, blend); }

void SanitizeTerrainRecipe(TerrainRecipe& recipe)
{
    if (recipe.steps.size() > kMaxTerrainSteps)
        recipe.steps.resize(kMaxTerrainSteps);
    if (recipe.rules.size() > kMaxTerrainRules)
        recipe.rules.resize(kMaxTerrainRules);
    const TerrainStep d;
    for (TerrainStep& s : recipe.steps) {
        if (s.type >= TerrainStepType::Count)
            s.type = d.type;
        if (s.noise >= TerrainNoise::Count)
            s.noise = d.noise;
        if (s.blend >= TerrainBlend::Count)
            s.blend = d.blend;
        Limit(s.amount, 0.0f, 2.0f, d.amount);
        Limit(s.scale, 0.1f, 1.0e6f, d.scale);
        s.octaves = std::clamp(s.octaves, 1u, 12u);
        Limit(s.lacunarity, 1.0f, 4.0f, d.lacunarity);
        Limit(s.gain, 0.0f, 1.0f, d.gain);
        Limit(s.warp, 0.0f, 1.0e5f, d.warp);
        Limit(s.strength, 0.0f, 1.0f, d.strength);
        Limit(s.radius, 0.05f, 2.0f, d.radius);
        Limit(s.falloff, 0.01f, 1.0f, d.falloff);
        Limit(s.power, 0.1f, 8.0f, d.power);
        s.count = std::clamp(s.count, 1u, 500u);
        Limit(s.angle, 1.0f, 85.0f, d.angle);
        Limit(s.density, 0.01f, 4.0f, d.density);
        Limit(s.carry, 0.0f, 1.0f, d.carry);
    }
    const auto range = [](float& low, float& high, float limit) {
        Limit(low, 0.0f, limit, 0.0f);
        Limit(high, 0.0f, limit, limit);
        if (low > high)
            std::swap(low, high);
    };
    for (TerrainRule& r : recipe.rules) {
        range(r.minHeight, r.maxHeight, 1.0f);
        range(r.minSlope, r.maxSlope, 90.0f);
        range(r.minMoisture, r.maxMoisture, 1.0f);
        Limit(r.softness, 0.0f, 1.0f, 0.2f);
        Limit(r.strength, 0.0f, 1.0f, 1.0f);
    }
}

std::string TerrainRecipeText(const TerrainRecipe& recipe)
{
    json j{{"version", kRecipeVersion}, {"seed", recipe.seed}, {"fromCurrent", recipe.fromCurrent},
           {"steps", json::array()}, {"rules", json::array()}};
    for (const TerrainStep& s : recipe.steps)
        j["steps"].push_back({{"type", ToString(s.type)}, {"enabled", s.enabled}, {"noise", ToString(s.noise)},
                              {"blend", ToString(s.blend)}, {"amount", s.amount}, {"scale", s.scale}, {"octaves", s.octaves},
                              {"lacunarity", s.lacunarity}, {"gain", s.gain}, {"warp", s.warp}, {"seed", s.seed},
                              {"strength", s.strength}, {"radius", s.radius}, {"falloff", s.falloff}, {"power", s.power},
                              {"count", s.count}, {"angle", s.angle}, {"density", s.density}, {"carry", s.carry}});
    for (const TerrainRule& r : recipe.rules)
        j["rules"].push_back({{"layer", r.layer}, {"enabled", r.enabled}, {"minHeight", r.minHeight}, {"maxHeight", r.maxHeight},
                              {"minSlope", r.minSlope}, {"maxSlope", r.maxSlope}, {"minMoisture", r.minMoisture},
                              {"maxMoisture", r.maxMoisture}, {"softness", r.softness}, {"strength", r.strength}});
    return j.dump();
}

std::optional<TerrainRecipe> ParseTerrainRecipe(std::string_view text, std::string* error)
{
    const auto fail = [&](std::string why) -> std::optional<TerrainRecipe> {
        if (error)
            *error = std::move(why);
        return std::nullopt;
    };
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !(j.contains("steps") || j.contains("rules")))
        return fail("not a terrain recipe");
    int version = 0;
    Read(j, "version", version);
    if (version > kRecipeVersion)
        return fail("the recipe was made by a newer version");
    TerrainRecipe recipe;
    ReadCount(j, "seed", recipe.seed);
    Read(j, "fromCurrent", recipe.fromCurrent);
    if (const auto it = j.find("steps"); it != j.end() && it->is_array())
        for (const json& e : *it) {
            TerrainStep s;
            if (!e.is_object() || !ReadName(e, "type", kStepNames, s.type))
                continue;
            (void)ReadName(e, "noise", kNoiseNames, s.noise);
            (void)ReadName(e, "blend", kBlendNames, s.blend);
            Read(e, "enabled", s.enabled);
            Read(e, "amount", s.amount);
            Read(e, "scale", s.scale);
            ReadCount(e, "octaves", s.octaves);
            Read(e, "lacunarity", s.lacunarity);
            Read(e, "gain", s.gain);
            Read(e, "warp", s.warp);
            ReadCount(e, "seed", s.seed);
            Read(e, "strength", s.strength);
            Read(e, "radius", s.radius);
            Read(e, "falloff", s.falloff);
            Read(e, "power", s.power);
            ReadCount(e, "count", s.count);
            Read(e, "angle", s.angle);
            Read(e, "density", s.density);
            Read(e, "carry", s.carry);
            recipe.steps.push_back(s);
            if (recipe.steps.size() == kMaxTerrainSteps)
                break;
        }
    if (const auto it = j.find("rules"); it != j.end() && it->is_array())
        for (const json& e : *it) {
            if (!e.is_object())
                continue;
            TerrainRule r;
            ReadCount(e, "layer", r.layer);
            Read(e, "enabled", r.enabled);
            Read(e, "minHeight", r.minHeight);
            Read(e, "maxHeight", r.maxHeight);
            Read(e, "minSlope", r.minSlope);
            Read(e, "maxSlope", r.maxSlope);
            Read(e, "minMoisture", r.minMoisture);
            Read(e, "maxMoisture", r.maxMoisture);
            Read(e, "softness", r.softness);
            Read(e, "strength", r.strength);
            recipe.rules.push_back(r);
            if (recipe.rules.size() == kMaxTerrainRules)
                break;
        }
    SanitizeTerrainRecipe(recipe);
    return recipe;
}

} // namespace Engine
