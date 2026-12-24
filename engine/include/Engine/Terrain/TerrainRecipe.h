#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

// How a terrain was generated: steps from top to bottom that build the heights, then rules that
// paint the layers. Stored in the .uterrain file ("generator"), so it can be changed later.

inline constexpr std::size_t kMaxTerrainSteps = 32;
inline constexpr std::size_t kMaxTerrainRules = 32;

enum class TerrainStepType : std::uint8_t { Noise, Island, Levels, Terraces, Smooth, Thermal, Hydraulic, Count };
enum class TerrainNoise : std::uint8_t { Perlin, Simplex, Ridged, Billow, Count };
enum class TerrainBlend : std::uint8_t { Add, Subtract, Multiply, Max, Min, Count };
[[nodiscard]] const char* ToString(TerrainStepType type); // as shown and stored
[[nodiscard]] const char* ToString(TerrainNoise noise);
[[nodiscard]] const char* ToString(TerrainBlend blend);

// One step; the type decides which values count. Heights are fractions of the terrain's height scale.
struct TerrainStep {
    TerrainStepType type    = TerrainStepType::Noise;
    bool            enabled = true;

    // Noise
    TerrainNoise  noise      = TerrainNoise::Perlin;
    TerrainBlend  blend      = TerrainBlend::Add;
    float         amount     = 0.5f;   // height of the noise (Multiply: how much it counts)
    float         scale      = 100.0f; // meters per hill
    std::uint32_t octaves    = 6;
    float         lacunarity = 2.0f;   // detail: scale from octave to octave
    float         gain       = 0.5f;   // roughness: height from octave to octave
    float         warp       = 0.0f;   // meters the noise is bent
    std::uint32_t seed       = 0;      // added to the recipe's

    float strength = 0.5f; // Island, Terraces, Smooth, Thermal, Hydraulic: 0..1
    float radius   = 0.9f; // Island: 1 = touches the terrain's edges
    float falloff  = 0.6f; // Island: part of the radius that slopes down
    float power    = 1.0f; // Levels: > 1 flatter valleys, < 1 flatter peaks
    std::uint32_t count = 8; // Terraces: number of them; Smooth, Thermal: passes
    float angle    = 35.0f; // Thermal: steepest slope that loose ground keeps (degrees)
    float density  = 1.0f;  // Hydraulic: raindrops per height sample
    float carry    = 0.5f;  // Hydraulic: 0..1, how much ground the water carries away

    bool operator==(const TerrainStep&) const = default;
};

// Paints a layer where height, slope and moisture fit; later rules cover earlier ones. Layer 0 is
// everywhere underneath.
struct TerrainRule {
    std::uint32_t layer       = 0;
    bool          enabled     = true;
    float         minHeight   = 0.0f, maxHeight = 1.0f;     // fraction of the height scale
    float         minSlope    = 0.0f, maxSlope = 90.0f;     // degrees
    float         minMoisture = 0.0f, maxMoisture = 1.0f;   // 0 ridges .. 1 where the water gathers
    float         softness    = 0.2f;                       // 0 hard edges .. 1
    float         strength    = 1.0f;

    bool operator==(const TerrainRule&) const = default;
};

struct TerrainRecipe {
    std::uint32_t            seed = 1;
    bool                     fromCurrent = false; // the steps change the heights as they are (sculpted, imported)
    std::vector<TerrainStep> steps;
    std::vector<TerrainRule> rules; // none: the painted layers stay as they are

    [[nodiscard]] bool Empty() const { return steps.empty() && rules.empty(); }
    bool operator==(const TerrainRecipe&) const = default;
};

// Clamps every value to what the generator accepts (files, other programs).
void SanitizeTerrainRecipe(TerrainRecipe& recipe);
// JSON with a version. Reading skips steps this version does not know; nullopt: not a recipe.
[[nodiscard]] std::string                  TerrainRecipeText(const TerrainRecipe& recipe);
[[nodiscard]] std::optional<TerrainRecipe> ParseTerrainRecipe(std::string_view text, std::string* error = nullptr);

} // namespace Engine
