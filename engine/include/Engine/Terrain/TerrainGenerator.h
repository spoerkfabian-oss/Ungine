#pragma once
#include "Engine/Terrain/TerrainData.h"
#include "Engine/Terrain/TerrainRecipe.h"

#include <glm/glm.hpp>

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace Engine {

class ThreadPool;

// Builds heights and layer weights from a TerrainRecipe. Pure functions on copies: they may run on
// any thread. The same input gives the same terrain, whatever the number of threads.

struct TerrainGeneratorInput {
    TerrainRecipe              recipe{};
    std::uint32_t              resolution      = 257;
    float                      size            = 256.0f; // meters
    float                      heightScale     = 64.0f;  // meters
    std::uint32_t              splatResolution = 256;
    std::uint32_t              layers          = 1;      // rules of layers beyond are skipped
    std::vector<std::uint16_t> current{};                // TerrainRecipe::fromCurrent: resolution^2 heights
};
[[nodiscard]] TerrainGeneratorInput MakeGeneratorInput(const TerrainData& terrain); // with its recipe

struct TerrainGeneratorControl {
    ThreadPool*              jobs     = nullptr; // helps; the calling thread works too (a pool job may call)
    const std::atomic<bool>* cancel   = nullptr;
    std::atomic<float>*      progress = nullptr; // 0..1
};

struct GeneratedTerrain {
    std::vector<std::uint16_t> heights;
    std::vector<std::uint8_t>  splat;           // empty without enabled rules
    float                      clipped = 0.0f;  // part of the samples that were above / below the range
};
// nullopt: cancelled.
[[nodiscard]] std::optional<GeneratedTerrain> GenerateTerrain(const TerrainGeneratorInput& input,
                                                              const TerrainGeneratorControl& control = {});

// 0..1 per height sample: where rain water gathers (valleys, stream beds).
[[nodiscard]] std::vector<float> TerrainMoisture(std::span<const std::uint16_t> heights, std::uint32_t resolution);
// The noise of a step at a place in meters, 0..1.
[[nodiscard]] float TerrainNoiseValue(const TerrainStep& step, std::uint32_t seed, glm::vec2 meters);

enum class TerrainPreset : std::uint8_t { Hills, Mountains, Island, Mesas, Dunes, Count };
[[nodiscard]] const char* ToString(TerrainPreset preset);
// The preset's recipe, sized for the terrain, and its layers (Grass, Rock, Sand, Snow): layers of that
// name are used, missing ones added; a single untouched ground layer is replaced.
void SetTerrainPreset(TerrainPreset preset, float size, TerrainRecipe& recipe, std::vector<TerrainLayer>& layers);

} // namespace Engine
