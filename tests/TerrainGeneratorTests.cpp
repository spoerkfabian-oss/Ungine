// Phase 46 terrain generator (CPU): noise, erosion, layer rules, the recipe in the file, resizing
// and the exports. The editor's window is covered by the GPU tests.
#include "Test.h"

#include "Engine/Core/ThreadPool.h"
#include "Engine/Terrain/TerrainGenerator.h"

#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <numeric>
#include <sstream>

using namespace Engine;
namespace fs = std::filesystem;

namespace {

fs::path GeneratorTempDir(const char* name)
{
    const fs::path  dir = fs::temp_directory_path() / "ungine_tests" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

std::vector<stbi_uc> Bytes(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

TerrainGeneratorInput Input(std::vector<TerrainStep> steps, std::uint32_t resolution = 129)
{
    TerrainGeneratorInput input{.resolution = resolution, .size = 256.0f, .heightScale = 64.0f, .splatResolution = 64, .layers = 3};
    input.recipe.seed  = 7;
    input.recipe.steps = std::move(steps);
    return input;
}

const TerrainStep kHills{.amount = 0.8f, .scale = 90.0f, .octaves = 5};

double Sum(const std::vector<std::uint16_t>& heights) { return std::accumulate(heights.begin(), heights.end(), 0.0); }

// Steepest rise between neighbors along x, meters per meter.
float Steepest(const GeneratedTerrain& t, const TerrainGeneratorInput& input)
{
    int most = 0;
    for (std::uint32_t z = 0; z < input.resolution; ++z)
        for (std::uint32_t x = 1; x < input.resolution; ++x) {
            const std::size_t i = static_cast<std::size_t>(z) * input.resolution + x;
            most = std::max(most, std::abs(static_cast<int>(t.heights[i]) - static_cast<int>(t.heights[i - 1])));
        }
    return static_cast<float>(most) / 65535.0f * input.heightScale / (input.size / static_cast<float>(input.resolution - 1));
}

} // namespace

TEST_CASE(TerrainGenerator_NoiseIsStableAndInRange)
{
    for (std::uint32_t kind = 0; kind < static_cast<std::uint32_t>(TerrainNoise::Count); ++kind) {
        TerrainStep step{.noise = static_cast<TerrainNoise>(kind), .scale = 40.0f, .octaves = 5, .warp = 10.0f};
        float       low = 1.0f, high = 0.0f, jump = 0.0f, otherSeed = 0.0f;
        for (int i = 0; i < 20000; ++i) {
            const glm::vec2 p(static_cast<float>(i % 200) * 3.7f - 300.0f, static_cast<float>(i / 200) * 5.3f - 300.0f);
            const float     v = TerrainNoiseValue(step, 1, p);
            low  = std::min(low, v);
            high = std::max(high, v);
            jump = std::max(jump, std::abs(v - TerrainNoiseValue(step, 1, p + 0.01f)));
            otherSeed = std::max(otherSeed, std::abs(v - TerrainNoiseValue(step, 2, p)));
        }
        std::printf("    %s: %.3f .. %.3f, jump %.4f\n", ToString(step.noise), low, high, jump);
        CHECK(low >= 0.0f && high <= 1.0f && high - low > 0.4f);
        CHECK(jump < 0.03f); // continuous, also across the cells
        CHECK(otherSeed > 0.1f);
    }
    // The same place gives the same height at every resolution.
    const auto coarse = GenerateTerrain(Input({kHills}, 65)), fine = GenerateTerrain(Input({kHills}, 129));
    CHECK(coarse && fine && coarse->heights[10 * 65 + 20] == fine->heights[20 * 129 + 40]);
}

TEST_CASE(TerrainGenerator_ErosionMovesGround)
{
    const TerrainGeneratorInput raw = Input({kHills});
    const auto                  before = GenerateTerrain(raw);

    // Thermal: steep slopes slide down to the angle; no ground gets lost or made.
    TerrainGeneratorInput thermal = Input({kHills, {.type = TerrainStepType::Thermal, .strength = 1.0f, .count = 200, .angle = 15.0f}});
    const auto            slid    = GenerateTerrain(thermal);
    CHECK(before && slid);
    std::printf("    steepest: %.3f -> %.3f (15 degrees = 0.268)\n", Steepest(*before, raw), Steepest(*slid, thermal));
    CHECK(Steepest(*before, raw) > 0.4f && Steepest(*slid, thermal) < 0.32f);
    CHECK(std::abs(Sum(slid->heights) / Sum(before->heights) - 1.0) < 1e-4);

    // Hydraulic: streams cut in (the wet places get lower), the range stays, nothing spikes.
    TerrainGeneratorInput water  = Input({kHills, {.type = TerrainStepType::Hydraulic, .strength = 0.5f, .density = 1.0f}});
    const auto            washed = GenerateTerrain(water);
    CHECK(washed && washed->clipped == 0.0f);
    std::vector<int> change(before->heights.size());
    for (std::size_t i = 0; i < change.size(); ++i)
        change[i] = std::abs(static_cast<int>(washed->heights[i]) - static_cast<int>(before->heights[i]));
    const double moved = std::accumulate(change.begin(), change.end(), 0.0) / static_cast<double>(change.size());
    std::printf("    water: %.0f / 65535 on average, steepest %.3f\n", moved, Steepest(*washed, water));
    CHECK(moved > 200.0 && Steepest(*washed, water) < 2.0f * Steepest(*before, raw));
    CHECK(*std::ranges::max_element(washed->heights) <= *std::ranges::max_element(before->heights));
    const std::vector<float> dryStreams = TerrainMoisture(before->heights, 129), streams = TerrainMoisture(washed->heights, 129);
    const auto wetPart = [](const std::vector<float>& m) { return std::ranges::count_if(m, [](float v) { return v > 0.8f; }); };
    std::printf("    stream samples: %td -> %td\n", wetPart(dryStreams), wetPart(streams));
    CHECK(wetPart(streams) > 0 && std::ranges::max(streams) <= 1.0f && std::ranges::min(streams) >= 0.0f);
}

TEST_CASE(TerrainGenerator_SameResultOnAnyThreadsAndCancel)
{
    ThreadPool jobs(4);
    for (std::uint32_t p = 0; p < static_cast<std::uint32_t>(TerrainPreset::Count); ++p) {
        TerrainData terrain = MakeFlatTerrain(65, 256.0f, 64.0f);
        SetTerrainPreset(static_cast<TerrainPreset>(p), terrain.size, terrain.generator, terrain.layers);
        const TerrainGeneratorInput input = MakeGeneratorInput(terrain);
        std::atomic<float>          progress{0.0f};
        const auto alone  = GenerateTerrain(input);
        const auto shared = GenerateTerrain(input, {.jobs = &jobs, .progress = &progress});
        // On a worker of the same pool while all others are busy with the same: must not hang.
        std::vector<std::future<std::optional<GeneratedTerrain>>> nested;
        for (int i = 0; i < 6; ++i)
            nested.push_back(jobs.Submit([&] { return GenerateTerrain(input, {.jobs = &jobs}); }));
        CHECK(alone && shared && progress.load() == 1.0f);
        CHECK(alone->heights == shared->heights && alone->splat == shared->splat);
        for (auto& n : nested) {
            const auto result = n.get();
            CHECK(result && result->heights == alone->heights && result->splat == alone->splat);
        }
        const auto [low, high] = std::ranges::minmax(alone->heights);
        std::printf("    %s: %.2f .. %.2f, %zu layers\n", ToString(static_cast<TerrainPreset>(p)), low / 65535.0f, high / 65535.0f,
                    terrain.layers.size());
        CHECK(high - low > 6000 && alone->clipped < 0.01f && !alone->splat.empty());
    }
    std::atomic<bool> cancel{true};
    CHECK(!GenerateTerrain(Input({kHills}), {.cancel = &cancel}));
}

TEST_CASE(TerrainGenerator_RulesPaintLayers)
{
    // A ramp in X that gets steep in its upper half; the heights stay (no steps).
    TerrainGeneratorInput input = Input({});
    input.current.resize(129 * 129);
    for (std::uint32_t z = 0; z < 129; ++z)
        for (std::uint32_t x = 0; x < 129; ++x)
            input.current[z * 129 + x] = static_cast<std::uint16_t>(x < 64 ? x * 30 : 1920 + (x - 64) * 900);
    input.recipe.rules = {{.layer = 1, .minSlope = 20.0f, .softness = 0.0f}, {.layer = 2, .minHeight = 0.7f, .softness = 0.0f},
                          {.layer = 5}}; // a layer the terrain does not have
    const auto painted = GenerateTerrain(input);
    CHECK(painted && painted->heights == input.current && painted->splat.size() == 64u * 64u * kMaxTerrainLayers);
    const auto weights = [&](std::uint32_t x) { return &painted->splat[(32u * 64u + x) * kMaxTerrainLayers]; };
    CHECK(weights(8)[0] == 255 && weights(40)[1] == 255 && weights(62)[2] == 255);

    // All rules off: nothing is painted (the layers stay as they are).
    for (TerrainRule& r : input.recipe.rules)
        r.enabled = false;
    const auto off = GenerateTerrain(input);
    CHECK(off && off->splat.empty());

    // Soft edges and moisture: every texel's weights still sum to 255.
    TerrainGeneratorInput soft = Input({kHills});
    soft.recipe.rules = {{.layer = 1, .minHeight = 0.3f, .maxHeight = 0.6f, .softness = 1.0f, .strength = 0.7f},
                         {.layer = 2, .minMoisture = 0.5f, .softness = 0.6f}};
    const auto blended = GenerateTerrain(soft);
    CHECK(blended.has_value());
    bool sums = true, wet = false;
    for (std::size_t i = 0; i < blended->splat.size(); i += kMaxTerrainLayers) {
        sums &= std::accumulate(&blended->splat[i], &blended->splat[i] + kMaxTerrainLayers, 0) == 255;
        wet |= blended->splat[i + 2] > 128;
    }
    CHECK(sums && wet);
}

TEST_CASE(TerrainGenerator_RecipeFilesAndBadValues)
{
    const fs::path dir = GeneratorTempDir("terrain_recipe");
    TerrainData    terrain = MakeFlatTerrain(65, 128.0f, 32.0f, 4.0f);
    SetTerrainPreset(TerrainPreset::Mountains, terrain.size, terrain.generator, terrain.layers);
    terrain.generator.seed = 4000000000u;
    terrain.generator.steps[0].enabled = false;
    CHECK(terrain.layers.size() == 3 && terrain.layers[0].name == "Grass"); // the untouched ground was replaced
    CHECK(SaveTerrain(dir / "a.uterrain", terrain));
    const auto loaded = LoadTerrain(dir / "a.uterrain");
    CHECK(loaded && loaded->generator == terrain.generator && loaded->heights == terrain.heights);
    // Terrains without a recipe (every file so far).
    CHECK(SaveTerrain(dir / "b.uterrain", MakeFlatTerrain(65)));
    std::ifstream     in(dir / "b.uterrain", std::ios::binary);
    std::stringstream content;
    content << in.rdbuf();
    CHECK(content.str().find("generator") == std::string::npos);
    const auto plain = LoadTerrain(dir / "b.uterrain");
    CHECK(plain && plain->generator.Empty());

    // A preset keeps the layers that are there.
    TerrainData own = MakeFlatTerrain(65);
    own.layers      = {{.name = "Path", .albedo = "/x/path.png"}, {.name = "Rock", .albedo = "/x/rock.png"}};
    SetTerrainPreset(TerrainPreset::Mountains, own.size, own.generator, own.layers);
    CHECK(own.layers.size() == 4 && own.layers[0].name == "Path" && own.layers[1].albedo == "/x/rock.png");
    CHECK(own.generator.rules.size() == 3 && own.generator.rules[1].layer == 1);

    std::string error;
    CHECK(!ParseTerrainRecipe("{", &error) && !error.empty());
    CHECK(!ParseTerrainRecipe("[]") && !ParseTerrainRecipe("{\"version\": 99, \"steps\": []}"));
    const auto odd = ParseTerrainRecipe(R"({"seed": -5, "steps": [7, {"type": "Volcano"},
        {"type": "Noise", "scale": -3, "octaves": 1e30, "amount": "much", "gain": 9}, {"type": "Terraces", "count": 0}],
        "rules": [{"layer": 1, "minHeight": 0.9, "maxHeight": 0.2}, null]})");
    CHECK(odd && odd->seed == 1 && odd->steps.size() == 2 && odd->rules.size() == 1);
    CHECK(odd->steps[0].scale == 0.1f && odd->steps[0].octaves == 6 && odd->steps[0].amount == 0.5f && odd->steps[0].gain == 1.0f);
    CHECK(odd->steps[1].count == 1 && odd->rules[0].minHeight == 0.2f && odd->rules[0].maxHeight == 0.9f);

    // Whatever a caller passes: no crash, valid sizes.
    constexpr float       kNan = std::numeric_limits<float>::quiet_NaN(), kInf = std::numeric_limits<float>::infinity();
    TerrainGeneratorInput bad{.resolution = 3, .size = kNan, .heightScale = kInf, .splatResolution = 0, .layers = 99, .current = {1, 2}};
    for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(TerrainStepType::Count); ++t)
        bad.recipe.steps.push_back({.type = static_cast<TerrainStepType>(t), .amount = kNan, .scale = 0.0f, .octaves = 999, .warp = kInf,
                                    .strength = kInf, .radius = -1.0f, .falloff = kNan, .power = -kInf, .count = 0, .angle = 90.0f,
                                    .density = kNan, .carry = 77.0f});
    bad.recipe.rules = {{.layer = 7, .minHeight = kNan, .softness = kNan, .strength = kInf}};
    const auto survived = GenerateTerrain(bad);
    CHECK(survived && survived->heights.size() == 17u * 17u && survived->splat.size() == 16u * 16u * kMaxTerrainLayers);
}

TEST_CASE(TerrainGenerator_ResizeAndExports)
{
    const fs::path dir     = GeneratorTempDir("terrain_exports");
    TerrainData    terrain = MakeFlatTerrain(65, 128.0f, 32.0f);
    for (int i = 0; i < 4; ++i)
        terrain.layers.push_back({.name = "More"});
    for (std::uint32_t z = 0; z < 65; ++z)
        for (std::uint32_t x = 0; x < 65; ++x)
            terrain.heights[z * 65 + x] = static_cast<std::uint16_t>(x * 1000 + z);
    terrain.splat.assign(terrain.splat.size(), 0);
    for (std::uint32_t z = 0; z < 64; ++z)
        for (std::uint32_t x = 0; x < 64; ++x)
            terrain.splat[(z * 64 + x) * kMaxTerrainLayers + (x < 32 ? 1 : 4)] = 255;
    terrain.holes.assign(65 * 65, 0);
    terrain.holes[10 * 65 + 20] = 1;
    terrain.foliage.push_back({.densityMap = std::vector<std::uint8_t>(64 * 64, 200)});

    TerrainData big = terrain;
    ResizeTerrain(big, 129, 128);
    CHECK(big.resolution == 129 && big.splatResolution == 128 && big.heights.size() == 129u * 129u);
    bool same = true;
    for (float x = 1.0f; x < 127.0f; x += 7.3f)
        for (float z = 1.0f; z < 127.0f; z += 9.1f)
            same &= std::abs(TerrainHeight(big, {x, z}) - TerrainHeight(terrain, {x, z})) < 0.01f;
    CHECK(same && TerrainHole(big, {41.0f, 21.0f}) && !TerrainHole(big, {43.0f, 21.0f}));
    CHECK(std::ranges::count(big.holes, 1) == 4 && big.foliage[0].densityMap == std::vector<std::uint8_t>(128 * 128, 200));
    CHECK(big.splat[1] == 255 && big.splat[127 * kMaxTerrainLayers + 4] == 255);
    ResizeTerrain(big, 65, 64);
    CHECK(big.heights == terrain.heights);

    CHECK(ExportHeightmap(terrain, dir / "h.png", nullptr, 512) && ExportHeightmap(terrain, dir / "h.r16", nullptr, 512));
    CHECK(fs::file_size(dir / "h.r16") == 512u * 512u * 2u);
    int            w = 0, h = 0, n = 0;
    const std::vector<stbi_uc> heightFile = Bytes(dir / "h.png");
    stbi_us* const heights = stbi_load_16_from_memory(heightFile.data(), static_cast<int>(heightFile.size()), &w, &h, &n, 1);
    CHECK(heights && w == 512 && h == 512 && n == 1 && heights[0] == 0 && heights[511] == 64000);
    stbi_image_free(heights);

    CHECK(ExportSplatmaps(terrain, dir / "weights.png") && fs::exists(dir / "weights_0.png") && !fs::exists(dir / "weights_2.png"));
    for (int map = 0; map < 2; ++map) {
        const std::vector<stbi_uc> file = Bytes(dir / ("weights_" + std::to_string(map) + ".png"));
        stbi_uc* const texels = stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &w, &h, &n, 4);
        CHECK(texels && w == 64 && n == 4);
        if (texels) // layer 1 is G of the first map on the left, layer 4 R of the second on the right
            CHECK(texels[1] == (map == 0 ? 255 : 0) && texels[63 * 4] == (map == 0 ? 0 : 255));
        stbi_image_free(texels);
    }

    CHECK(ExportTerrainObj(terrain, dir / "t.obj"));
    std::ifstream obj(dir / "t.obj");
    std::string   line, first;
    std::size_t   vertices = 0, faces = 0;
    while (std::getline(obj, line)) {
        if (line.starts_with("v ") && vertices++ == 0)
            first = line;
        faces += line.starts_with("f ") ? 1u : 0u;
    }
    CHECK(first == "v -64.0000 0.0000 -64.0000" && vertices == 65u * 65u && faces == 2u * (64u * 64u - 1u));
}
