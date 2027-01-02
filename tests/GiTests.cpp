// Bounced light without a GPU: ray trees, files, settings.
#include "Engine/Core/FileSystem.h"
#include "Engine/Renderer/Gi.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Renderer/GiBvh.h"
#include "Test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <optional>
#include <random>
#include <set>
#include <vector>

using namespace Engine;

namespace {
std::optional<float> Hit(const GiTriangle& t, const glm::vec3& o, const glm::vec3& d)
{
    const glm::vec3 e1 = t.b - t.a, e2 = t.c - t.a, p = glm::cross(d, e2);
    const float     det = glm::dot(e1, p);
    if (det == 0.0f)
        return std::nullopt;
    const glm::vec3 s = o - t.a, q = glm::cross(s, e1);
    const float     u = glm::dot(s, p) / det, v = glm::dot(d, q) / det, at = glm::dot(e2, q) / det;
    return u >= 0.0f && v >= 0.0f && u + v <= 1.0f && at > 0.0f ? std::optional(at) : std::nullopt;
}

bool Meets(const GiNode& n, const glm::vec3& o, const glm::vec3& d, float limit)
{
    const glm::vec3 a = (n.lo - o) / d, b = (n.hi - o) / d, lo = glm::min(a, b), hi = glm::max(a, b);
    return std::max({lo.x, lo.y, lo.z, 0.0f}) <= std::min({hi.x, hi.y, hi.z, limit}) * 1.0001f + 1e-4f;
}

// As the shader does it; also the deepest stack.
float Nearest(const std::vector<GiNode>& nodes, const std::vector<GiTriangle>& triangles, const glm::vec3& o, const glm::vec3& d, std::size_t& deepest)
{
    float                      best = std::numeric_limits<float>::max();
    std::vector<std::uint32_t> stack{0};
    while (!stack.empty()) {
        deepest        = std::max(deepest, stack.size());
        const GiNode n = nodes[stack.back()];
        stack.pop_back();
        if (!Meets(n, o, d, best))
            continue;
        if (n.count == 0) {
            stack.push_back(n.first);
            stack.push_back(n.first + 1);
        }
        for (std::uint32_t i = 0; i < n.count; ++i)
            best = std::min(best, Hit(triangles[n.first + i], o, d).value_or(best));
    }
    return best;
}
} // namespace

TEST_CASE(Gi_RayTreeFindsWhatAllTrianglesFind)
{
    std::mt19937                          random(7);
    std::uniform_real_distribution<float> place(-10.0f, 10.0f), size(-1.0f, 1.0f);
    const auto point = [&](auto& d) { return glm::vec3(d(random), d(random), d(random)); };
    for (const std::size_t count : {std::size_t{1}, std::size_t{5}, std::size_t{3000}}) {
        std::vector<GiTriangle> triangles;
        for (std::size_t i = 0; i < count; ++i) {
            const glm::vec3 p = point(place);
            triangles.push_back({p, static_cast<std::uint32_t>(i), p + point(size), 0, p + point(size), 0});
        }
        const std::vector<GiTriangle> all   = triangles;
        const std::vector<GiNode>     nodes = BuildGiMesh(triangles);
        CHECK(triangles.size() == count && !nodes.empty());
        std::set<std::uint32_t> kept;
        for (const GiTriangle& t : triangles)
            kept.insert(t.ia);
        CHECK(kept.size() == count); // every one is in exactly one leaf
        std::size_t deepest = 0;
        int         hits = 0, wrong = 0;
        for (int ray = 0; ray < 300; ++ray) {
            const glm::vec3 o = point(place), d = glm::normalize(point(size) + glm::vec3(1e-3f));
            float           expected = std::numeric_limits<float>::max();
            for (const GiTriangle& t : all)
                expected = std::min(expected, Hit(t, o, d).value_or(expected));
            hits += expected < 1e30f ? 1 : 0;
            wrong += Nearest(nodes, triangles, o, d, deepest) == expected ? 0 : 1;
        }
        CHECK(wrong == 0 && (count < 3000 || hits > 50));
        CHECK(deepest <= ENGINE_GI_STACK);
    }
}

TEST_CASE(Gi_RayTreeStaysShallow)
{
    // Everything in one place, and sizes that grow by doubling: both tempt a tree into a long chain.
    for (const bool same : {true, false}) {
        std::vector<Aabb> boxes;
        for (int i = 0; i < 20000; ++i) {
            const float x = same ? 0.0f : std::pow(2.0f, static_cast<float>(i % 60)) * (1.0f + static_cast<float>(i) * 1e-5f);
            boxes.push_back({glm::vec3(x, 0.0f, 0.0f), glm::vec3(x + 1.0f, 1.0f, 1.0f)});
        }
        const GiTree                                          tree = BuildGiTree(boxes, 1);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> stack{{0u, 1u}};
        std::uint32_t                                         levels = 0, leaves = 0;
        while (!stack.empty()) {
            const auto [node, depth] = stack.back();
            stack.pop_back();
            levels = std::max(levels, depth);
            leaves += tree.nodes[node].count;
            if (tree.nodes[node].count == 0) {
                stack.emplace_back(tree.nodes[node].first, depth + 1);
                stack.emplace_back(tree.nodes[node].first + 1, depth + 1);
            }
        }
        CHECK(levels <= ENGINE_GI_STACK && leaves == boxes.size());
    }
    CHECK(BuildGiTree({}, 1).nodes.empty());
    std::vector<GiTriangle> broken(1);
    broken[0].a.x = std::numeric_limits<float>::quiet_NaN();
    CHECK(BuildGiMesh(broken).empty() && broken.empty());
}

TEST_CASE(Gi_BakedFile)
{
    BakedGi baked{.origin = {1.0f, -2.0f, 3.0f}, .spacing = 1.5f, .dims = {2, 3, 4}, .longest = 4.5f, .probes = std::vector<GiBakedProbe>(24)};
    for (std::size_t i = 0; i < baked.probes.size(); ++i) {
        baked.probes[i].valid        = static_cast<std::uint32_t>(i % 2);
        baked.probes[i].light[3]     = static_cast<std::uint16_t>(i);
        baked.probes[i].distances[7] = static_cast<std::uint8_t>(i);
    }
    const std::vector<std::byte> bytes = EncodeBakedGi(baked);
    const auto                   back  = DecodeBakedGi(bytes);
    CHECK(back && back->origin == baked.origin && back->spacing == 1.5f && back->dims == baked.dims && back->longest == 4.5f);
    CHECK(back && back->probes.size() == 24 && std::memcmp(back->probes.data(), baked.probes.data(), 24 * sizeof(GiBakedProbe)) == 0);

    // Damaged files: a message, never a crash or a huge allocation.
    for (std::size_t size = 0; size < bytes.size(); size += 7) {
        std::string error;
        CHECK(!DecodeBakedGi(std::span(bytes).first(size), &error) && !error.empty());
    }
    const auto with = [&](std::size_t offset, auto value) {
        std::vector<std::byte> changed = bytes;
        std::memcpy(changed.data() + offset, &value, sizeof value);
        return DecodeBakedGi(changed);
    };
    CHECK(!with(4, std::uint32_t{99}));              // version
    CHECK(!with(8, std::numeric_limits<float>::quiet_NaN())); // origin
    CHECK(!with(20, 0.0f));                          // spacing
    CHECK(!with(24, std::uint32_t{0xFFFFFFFF}));     // size
    CHECK(!with(36, -1.0f));                         // longest distance
    const auto infinite = with(40 + 156, std::uint16_t{0x7C00}); // light of the second probe
    CHECK(infinite && infinite->probes[1].valid == 0 && infinite->probes[1].light[0] == 0);

    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "ungine_gi_file";
    std::filesystem::create_directories(dir);
    const std::filesystem::path file = GiFileFor(dir / "Main.scene.json");
    CHECK(file.filename() == "Main.ugi" && GiFileFor("Level.uscene") == "Level.ugi");
    CHECK(LoadBakedGi(file) == nullptr);
    CHECK(SaveBakedGi(file, baked));
    const auto loaded = LoadBakedGi(file);
    CHECK(loaded && loaded->probes.size() == 24);
    std::filesystem::remove_all(dir);
}

TEST_CASE(Gi_BakeGridCoversTheSceneAndStaysSmall)
{
    const GiGrid room = GiBakeGrid({-5.0f, 0.0f, -5.0f}, {5.0f, 3.0f, 5.0f}, 1.0f);
    CHECK(room.spacing == 1.0f);
    for (int c = 0; c < 3; ++c)
        CHECK(room.origin[c] < (c == 1 ? 0.0f : -5.0f) && room.origin[c] + static_cast<float>(room.dims[c] - 1) > (c == 1 ? 3.0f : 5.0f));
    const GiGrid land = GiBakeGrid(glm::vec3(-1000.0f), glm::vec3(1000.0f), 1.0f);
    CHECK(land.dims.x * land.dims.y * land.dims.z <= kMaxBakedGiProbes && land.spacing > 40.0f && land.spacing < 70.0f);
    CHECK(GiBakeGrid(glm::vec3(0.0f), glm::vec3(std::numeric_limits<float>::infinity()), 1.0f).dims.x == 0);
    CHECK(GiBakeGrid(glm::vec3(0.0f), glm::vec3(0.0f), std::numeric_limits<float>::quiet_NaN()).dims.x > 0);
}

TEST_CASE(Gi_SettingsAndQuality)
{
    CHECK(GiSettings{}.method == GiMethod::Off); // what exists keeps its look
    for (std::size_t i = 0; i < static_cast<std::size_t>(GiMethod::Count); ++i)
        CHECK(GiMethodFromString(ToString(static_cast<GiMethod>(i))) == static_cast<GiMethod>(i));
    CHECK(!GiMethodFromString("radiosity"));
    const GiSettings bad = Sanitized({.method         = static_cast<GiMethod>(77),
                                      .intensity      = std::numeric_limits<float>::quiet_NaN(),
                                      .spacing        = 0.0f,
                                      .distance       = std::numeric_limits<float>::infinity(),
                                      .probesPerFrame = 0xFFFFFFFF});
    CHECK(bad.method == GiMethod::Off && bad.intensity == 1.0f && bad.spacing == 0.25f && bad.distance == 24.0f && bad.probesPerFrame == 8192);

    const auto limited = [](GraphicsQuality quality, DetailLevel level) {
        SceneFeatures f;
        f.gi.method = GiMethod::Live;
        GraphicsDetails details;
        details[GraphicsTopic::BouncedLight] = level;
        LimitQuality(f, quality, details);
        return f.gi;
    };
    CHECK(limited(GraphicsQuality::High, DetailLevel::Auto).probesPerFrame == 512);
    CHECK(limited(GraphicsQuality::Low, DetailLevel::Auto).probesPerFrame == 128 && limited(GraphicsQuality::Low, DetailLevel::Auto).method == GiMethod::Live);
    CHECK(limited(GraphicsQuality::High, DetailLevel::Off).method == GiMethod::Off);
    SceneFeatures off; // never turns it on
    GraphicsDetails high;
    high[GraphicsTopic::BouncedLight] = DetailLevel::High;
    LimitQuality(off, GraphicsQuality::High, high);
    CHECK(off.gi.method == GiMethod::Off);
}
