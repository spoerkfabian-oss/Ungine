#pragma once
#include "Engine/Core/ThreadPool.h"
#include "Engine/Terrain/TerrainGenerator.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Engine {

// Runs the terrain generator in the background, one terrain at a time. Main thread only.
class TerrainGeneration {
public:
    struct Result {
        std::string           path; // the terrain it was started for
        TerrainGeneratorInput input;
        GeneratedTerrain      terrain;
    };

    TerrainGeneration() = default;
    ~TerrainGeneration() { Cancel(); } // the pool waits for the job, which stops at once

    TerrainGeneration(const TerrainGeneration&)            = delete;
    TerrainGeneration& operator=(const TerrainGeneration&) = delete;

    void Start(std::string path, TerrainGeneratorInput input); // drops a running one
    void Cancel();
    [[nodiscard]] bool  Busy() const { return m_Job != nullptr; } // until its result was taken
    [[nodiscard]] float Progress() const { return m_Job ? m_Job->progress.load(std::memory_order_relaxed) : 0.0f; }
    [[nodiscard]] float Seconds() const; // since the start
    [[nodiscard]] std::optional<Result> Take(); // once it is finished

private:
    struct Job { // shared with the worker: a cancelled one may run a little longer
        std::string           path;
        TerrainGeneratorInput input;
        std::atomic<bool>     cancel{false};
        std::atomic<float>    progress{0.0f};
    };
    std::shared_ptr<Job>                         m_Job;
    std::future<std::optional<GeneratedTerrain>> m_Result;
    std::chrono::steady_clock::time_point        m_Started;
    std::unique_ptr<ThreadPool>                  m_Jobs; // from the first use on; last: joined first
};

// The 2D map of the Terrain window: sRGB RGBA pixels, north (-Z) up.
enum class TerrainMapMode : int { Layers, Contours, Height, Slope, Moisture, Count };
inline constexpr std::uint32_t kTerrainMapSize = 256; // per side
[[nodiscard]] std::vector<std::uint8_t> TerrainMapPixels(const TerrainData& terrain, TerrainMapMode mode);

} // namespace Engine
