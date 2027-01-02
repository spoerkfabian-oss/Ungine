#include "Test.h"
#include "AllocationProbe.h"

#include "Engine/Assets/AssetHandle.h"
#include "Engine/Assets/AssetLeaseCache.h"
#include "Engine/Assets/Animation.h"
#include "Engine/Assets/GltfLoader.h"
#include "Engine/Assets/MeshOptimizer.h"
#include "Engine/Assets/Model.h"
#include "Engine/Assets/Primitives.h"
#include "Engine/Assets/TextureCooker.h"
#include "Engine/Core/BinaryReader.h"
#include "Engine/Core/FlatMap.h"
#include "Engine/Core/Input.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Core/ThreadPool.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Events/Events.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/RangeAllocator.h"
#include "Engine/Renderer/ShaderReload.h"
#include "Engine/Renderer/ShadowAtlas.h"
#include "Engine/Renderer/RenderQuality.h"
#include "Engine/Renderer/ShadowCascades.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/AabbTree.h"
#include "Engine/Scene/Frustum.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/UI/UiLayout.h"
#include "Engine/UI/UiSystem.h"

#include <glm/gtc/epsilon.hpp>
#include <glm/gtc/constants.hpp>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <latch>
#include <limits>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace Engine;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

TEST_CASE(ThreadPool_SubmitReturnsResults)
{
    ThreadPool pool(4);
    std::vector<std::future<int>> futures;
    for (int i = 0; i < 100; ++i)
        futures.push_back(pool.Submit([i] { return i * i; }));
    int sum = 0;
    for (auto& f : futures)
        sum += f.get();
    CHECK(sum == 328350); // sum of i^2 for i < 100
}

TEST_CASE(ThreadPool_ExceptionPropagatesThroughFuture)
{
    ThreadPool pool(1);
    auto future = pool.Submit([]() -> int { throw std::runtime_error("boom"); });
    bool caught = false;
    try {
        (void)future.get();
    } catch (const std::runtime_error& e) {
        caught = std::string_view{e.what()} == "boom";
    }
    CHECK(caught);
}

TEST_CASE(ThreadPool_WorkerSurvivesThrowingEnqueue)
{
    ThreadPool pool(1);
    pool.Enqueue([] { throw std::runtime_error("logged, not fatal"); });
    auto after = pool.Submit([] { return 7; });
    CHECK(after.wait_for(5s) == std::future_status::ready);
    CHECK(after.get() == 7);
}

TEST_CASE(ThreadPool_DestructorDrainsQueue)
{
    std::atomic<int> count{0};
    {
        ThreadPool pool(2);
        for (int i = 0; i < 1000; ++i)
            pool.Enqueue([&count] { count.fetch_add(1, std::memory_order_relaxed); });
    }
    CHECK(count.load() == 1000);
}

TEST_CASE(ThreadPool_JobsMayEnqueueJobs)
{
    std::atomic<int> count{0};
    {
        ThreadPool pool(1);
        pool.Enqueue([&] {
            count.fetch_add(1);
            pool.Enqueue([&] { count.fetch_add(1); }); // runs even though shutdown may have begun
        });
    }
    CHECK(count.load() == 2);
}

TEST_CASE(ThreadPool_RunsJobsConcurrently)
{
    constexpr int kThreads = 4;
    ThreadPool    pool(kThreads);
    std::latch    allStarted{kThreads}; // deadlocks unless all jobs run at the same time
    std::vector<std::future<void>> futures;
    for (int i = 0; i < kThreads; ++i)
        futures.push_back(pool.Submit([&] { allStarted.arrive_and_wait(); }));
    for (auto& f : futures)
        CHECK(f.wait_for(10s) == std::future_status::ready);
}

TEST_CASE(ThreadPool_DefaultThreadCountIsPositive)
{
    CHECK(ThreadPool::DefaultThreadCount() >= 1);
    ThreadPool pool;
    CHECK(pool.ThreadCount() == ThreadPool::DefaultThreadCount());
}

TEST_CASE(AssetHandle_NullEqualityHash)
{
    constexpr ModelHandle null;
    CHECK(!null);
    const ModelHandle a{.index = 3, .generation = 1};
    const ModelHandle b{.index = 3, .generation = 2}; // same slot, reused
    CHECK(a && b);
    CHECK(a != b);
    CHECK(a == (ModelHandle{3, 1}));

    std::unordered_set<ModelHandle> set{a, b, a};
    CHECK(set.size() == 2);
}

namespace {
Frustum TestFrustum() // camera at the origin looking down -Z, 90 degree FOV, reverse-Z infinite far
{
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    return Frustum::FromViewProjection(PerspectiveReverseZ(glm::radians(90.0f), 1.0f, 0.1f) * view);
}

Aabb Box(glm::vec3 center, float halfSize)
{
    return {center - glm::vec3(halfSize), center + glm::vec3(halfSize)};
}
} // namespace

TEST_CASE(Frustum_CullsOutsideKeepsInside)
{
    const Frustum f = TestFrustum();
    CHECK(f.Intersects(Box({0.0f, 0.0f, -5.0f}, 0.5f)));     // straight ahead
    CHECK(!f.Intersects(Box({0.0f, 0.0f, 5.0f}, 0.5f)));     // behind the camera
    CHECK(!f.Intersects(Box({100.0f, 0.0f, -5.0f}, 0.5f)));  // far right
    CHECK(!f.Intersects(Box({0.0f, -100.0f, -5.0f}, 0.5f))); // far below
    CHECK(f.Intersects(Box({0.0f, 0.0f, -1.0e6f}, 1.0f)));   // infinite far plane
    CHECK(f.Intersects(Box({0.0f, 0.0f, 0.0f}, 0.5f)));      // straddles the near plane
    CHECK(f.Intersects(Box({5.4f, 0.0f, -5.0f}, 0.5f)));     // pokes into the right edge (x <= -z)
    CHECK(!f.Intersects(Box({6.1f, 0.0f, -5.0f}, 0.5f)));    // just outside it (nearest corner x=5.6 > -z=5.5)
}

TEST_CASE(Frustum_ExpandedMovesPlanesByWorldDistance)
{
    const Frustum f = TestFrustum();
    // Right plane x + z <= 0: the box's nearest corner (5.6, -5.5) is 0.1 / sqrt(2) ~ 0.0707 outside.
    const Aabb side = Box({6.1f, 0.0f, -5.0f}, 0.5f);
    CHECK(!f.Intersects(side) && !f.Expanded(0.06f).Intersects(side) && f.Expanded(0.08f).Intersects(side));
    // Near plane z <= -0.1: the box behind the camera is 4.6 away (the plane is not normalized).
    const Aabb behind = Box({0.0f, 0.0f, 5.0f}, 0.5f);
    CHECK(!f.Expanded(4.5f).Intersects(behind) && f.Expanded(4.7f).Intersects(behind));
    CHECK(!f.Expanded(0.0f).Intersects(side) && !f.Expanded(-1.0f).Intersects(side) &&
          f.Expanded(-1.0f).Intersects(Box({0.0f, 0.0f, -5.0f}, 0.5f)));
}

TEST_CASE(Frustum_TransformAabb)
{
    const Aabb unit = Box(glm::vec3(0.0f), 0.5f);

    const Aabb moved = TransformAabb(unit, glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f)));
    CHECK(glm::all(glm::epsilonEqual(moved.min, glm::vec3(0.5f, 1.5f, 2.5f), 1e-5f)));
    CHECK(glm::all(glm::epsilonEqual(moved.max, glm::vec3(1.5f, 2.5f, 3.5f), 1e-5f)));

    // 45 degrees around Y: x/z extents grow to sqrt(2)/2, y unchanged.
    const Aabb rotated = TransformAabb(unit, glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0, 1, 0)));
    const float h = std::sqrt(2.0f) * 0.5f;
    CHECK(glm::all(glm::epsilonEqual(rotated.max, glm::vec3(h, 0.5f, h), 1e-5f)));

    // Mirroring must not produce an inverted box.
    const Aabb mirrored = TransformAabb(unit, glm::scale(glm::mat4(1.0f), glm::vec3(-2.0f, 1.0f, 1.0f)));
    CHECK(mirrored.min.x == -1.0f && mirrored.max.x == 1.0f);
}

TEST_CASE(Cascades_SplitDistribution)
{
    const auto uniform = ComputeCascadeSplits(1.0f, 101.0f, 4, 0.0f);
    CHECK(std::abs(uniform[0] - 26.0f) < 1e-3f && std::abs(uniform[1] - 51.0f) < 1e-3f);
    const auto logarithmic = ComputeCascadeSplits(1.0f, 10000.0f, 4, 1.0f);
    CHECK(std::abs(logarithmic[0] - 10.0f) < 1e-2f && std::abs(logarithmic[2] - 1000.0f) < 1.0f);

    const auto practical = ComputeCascadeSplits(0.1f, 60.0f, 4, 0.8f);
    CHECK(practical[0] > 0.1f && practical[0] < practical[1] && practical[1] < practical[2]);
    CHECK(practical[3] == 60.0f);
    CHECK(ComputeCascadeSplits(0.1f, 60.0f, 2, 0.5f)[1] == 60.0f);
}

TEST_CASE(Cascades_OrthoReverseZ)
{
    const glm::mat4 p    = OrthoReverseZ(-2.0f, 2.0f, -1.0f, 1.0f, 0.5f, 10.0f);
    const glm::vec4 near = p * glm::vec4(2.0f, -1.0f, -0.5f, 1.0f);
    const glm::vec4 far  = p * glm::vec4(-2.0f, 1.0f, -10.0f, 1.0f);
    CHECK(std::abs(near.x - 1.0f) < 1e-6f && std::abs(near.y + 1.0f) < 1e-6f && std::abs(near.z - 1.0f) < 1e-6f);
    CHECK(std::abs(far.x + 1.0f) < 1e-6f && std::abs(far.y - 1.0f) < 1e-6f && std::abs(far.z) < 1e-6f);
}

namespace {
CameraData TestCamera(glm::vec3 position, float yaw)
{
    const glm::vec3 forward{std::sin(yaw), -0.2f, -std::cos(yaw)};
    return {.view       = glm::lookAt(position, position + forward, glm::vec3(0.0f, 1.0f, 0.0f)),
            .projection = PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f),
            .position   = position,
            .nearPlane  = 0.1f};
}
} // namespace

TEST_CASE(Cascades_CoverTheirFrustumSlice)
{
    const ShadowSettings settings{.resolution = 2048, .maxDistance = 80.0f};
    const glm::vec3      light{-0.4f, -0.8f, -0.3f};
    const CameraData     camera   = TestCamera({3.0f, 2.0f, 5.0f}, 0.7f);
    const auto           cascades = ComputeCascades(camera, light, settings);

    // Every point of every slice must land inside its cascade (xy in [-1, 1], depth in [0, 1]).
    const glm::mat4 world = glm::inverse(camera.view);
    const float     tanX  = 1.0f / camera.projection[0][0];
    const float     tanY  = 1.0f / camera.projection[1][1];
    float           near  = camera.nearPlane;
    for (std::uint32_t c = 0; c < settings.cascadeCount; ++c) {
        for (const float d : {near, cascades[c].splitFar})
            for (const float sx : {-1.0f, 1.0f})
                for (const float sy : {-1.0f, 1.0f}) {
                    const glm::vec4 p = world * glm::vec4(sx * d * tanX, sy * d * tanY, -d, 1.0f);
                    const glm::vec4 q = cascades[c].viewProj * p;
                    CHECK(std::abs(q.x) <= 1.0f && std::abs(q.y) <= 1.0f && q.z >= 0.0f && q.z <= 1.0f);
                }
        near = cascades[c].splitFar;
    }
}

// Scene files may carry any resolution: the shadow map and the texel snapping both use the clamped
// size (a 4-billion-texel request used to reach the image allocation).
TEST_CASE(Cascades_ResolutionIsClamped)
{
    CHECK(ShadowMapResolution(ShadowSettings{.resolution = 0}) == 16u);
    CHECK(ShadowMapResolution(ShadowSettings{.resolution = 2048}) == 2048u);
    CHECK(ShadowMapResolution(ShadowSettings{.resolution = 0xFFFFFFFFu}) == 4096u);
    const glm::vec3  light{-0.4f, -0.8f, -0.3f};
    const CameraData camera = TestCamera({3.0f, 2.0f, 5.0f}, 0.7f);
    const auto huge   = ComputeCascades(camera, light, ShadowSettings{.resolution = 0xFFFFFFFFu});
    const auto capped = ComputeCascades(camera, light, ShadowSettings{.resolution = 4096});
    for (std::uint32_t c = 0; c < kMaxCascades; ++c)
        CHECK(huge[c].texelWorldSize == capped[c].texelWorldSize && huge[c].viewProj == capped[c].viewProj);
}

// Far cascades are kept while the camera stays inside their margin, redrawn at once when it leaves,
// and every few frames while something in them changes.
TEST_CASE(Cascades_CacheFarOnes)
{
    const ShadowSettings settings{.resolution = 2048, .maxDistance = 80.0f};
    const glm::vec3      light = glm::normalize(glm::vec3(-0.4f, -0.8f, -0.3f));
    CascadeCache         cache;
    std::array<Cascade, kMaxCascades> cascades{};
    const auto frame = [&](const glm::vec3& position, float yaw, const glm::vec3& sun, const ShadowSettings& s) {
        cascades = ComputeCascades(TestCamera(position, yaw), sun, s);
        return cache.Update(cascades, s.cascadeCount, sun, s);
    };
    const glm::vec3 home{0.0f, 2.0f, 0.0f};
    CHECK(frame(home, 0.1f, light, settings) == 0b1111u);
    const std::array<Cascade, kMaxCascades> first = cascades;
    for (int i = 0; i < 8; ++i)
        CHECK(frame(home, 0.1f, light, settings) == 0b0011u);

    // A small step: the near cascades follow, the far ones keep their matrices and still hold every
    // corner of the new slice.
    CHECK(frame(home + glm::vec3(0.3f, 0.0f, 0.2f), 0.1f, light, settings) == 0b0011u);
    CHECK(cascades[3].viewProj == first[3].viewProj && cascades[0].viewProj != first[0].viewProj);
    const auto covered = [&](const CameraData& camera) {
        const glm::mat4 world = glm::inverse(camera.view);
        bool            ok    = true;
        for (std::uint32_t c = 0; c < settings.cascadeCount; ++c)
            for (const float d : {c == 0 ? camera.nearPlane : cascades[c - 1].splitFar, cascades[c].splitFar})
                for (const float sx : {-1.0f, 1.0f})
                    for (const float sy : {-1.0f, 1.0f}) {
                        const glm::vec4 q = cascades[c].viewProj * world *
                                            glm::vec4(sx * d / camera.projection[0][0], sy * d / camera.projection[1][1], -d, 1.0f);
                        ok &= std::abs(q.x) <= 1.0f && std::abs(q.y) <= 1.0f && q.z >= 0.0f && q.z <= 1.0f;
                    }
        return ok;
    };
    // A walk with turns: always covered, and most frames keep the far maps.
    int farDrawn = 0;
    for (int i = 0; i < 200; ++i) {
        const glm::vec3 position = home + glm::vec3(0.07f * static_cast<float>(i), 0.0f, 0.03f * static_cast<float>(i));
        const float     yaw      = 0.1f + 0.01f * static_cast<float>(i);
        farDrawn += (frame(position, yaw, light, settings) & 0b1000u) != 0 ? 1 : 0;
        CHECK(covered(TestCamera(position, yaw)));
    }
    std::printf("    last cascade drawn in %d of 200 frames of walking\n", farDrawn);
    CHECK(farDrawn > 0 && farDrawn < 60);
    CHECK((frame({500.0f, 2.0f, 0.0f}, 0.1f, light, settings) & 0b1100u) == 0b1100u); // teleport: now

    // Changing content: at most every 2nd / 4th frame, in the same view. Far away: nothing.
    CHECK((frame({500.0f, 2.0f, 0.0f}, 0.1f, light, settings) & 0b1100u) == 0u);
    cache.MarkChanged(Aabb{{-900.0f, 0.0f, 0.0f}, {-899.0f, 1.0f, 1.0f}});
    for (int i = 0; i < 4; ++i)
        CHECK((frame({500.0f, 2.0f, 0.0f}, 0.1f, light, settings) & 0b1100u) == 0u);
    int second = 0, last = 0;
    for (int i = 0; i < 16; ++i) {
        cache.MarkChanged(Aabb{{500.0f, 0.0f, 0.0f}, {501.0f, 1.0f, 1.0f}});
        const std::uint32_t draw = frame({500.0f, 2.0f, 0.0f}, 0.1f, light, settings);
        second += (draw & 0b0100u) != 0 ? 1 : 0;
        last += (draw & 0b1000u) != 0 ? 1 : 0;
    }
    CHECK(second == 8 && last == 4);
    // A caster between the light and the map counts, one behind the map does not; infinite: always.
    const Cascade&  map = cascades[2];
    const glm::vec3 up  = map.sliceCenter - light * (map.depthRange * 3.0f), down = map.sliceCenter + light * (map.depthRange * 3.0f);
    CHECK(CascadeAffected(map, {up - 0.5f, up + 0.5f}) && !CascadeAffected(map, {down - 0.5f, down + 0.5f}));
    constexpr float kInf = std::numeric_limits<float>::infinity();
    CHECK(CascadeAffected(map, {glm::vec3(-kInf), glm::vec3(kInf)}));

    // Settings: at once. Off: every cascade, every frame, without the margin.
    ShadowSettings changed = settings;
    changed.slopeBias      = 3.0f;
    CHECK(frame({500.0f, 2.0f, 0.0f}, 0.1f, light, changed) == 0b1111u);
    changed.cacheFar = false;
    for (int i = 0; i < 3; ++i)
        CHECK(frame({500.0f, 2.0f, 0.0f}, 0.1f, light, changed) == 0b1111u);
}

// Dynamic resolution: finds a scale that fits, stays there, goes back up when there is room.
TEST_CASE(RenderScale_FollowsTheFrameTime)
{
    RenderScaleController     control;
    DynamicResolutionSettings settings{.enabled = false, .targetFps = 60.0f};
    CHECK(control.Update(settings, 0.8f, 100.0) == 0.8f); // off: the scene's scale
    settings.enabled = true;
    // GPU model: a fixed part (shadow maps) + a part per pixel; the timings arrive 2 frames late.
    double fixedMs = 6.0, pixelMs = 20.0;
    std::array<float, 2> late{1.0f, 1.0f};
    const auto run = [&](int frames) {
        int   changes = 0;
        float scale   = late[1];
        for (int i = 0; i < frames; ++i) {
            const double s = static_cast<double>(late[0]);
            scale          = control.Update(settings, 1.0f, fixedMs + pixelMs * s * s);
            changes += scale != late[1] ? 1 : 0;
            late = {late[1], scale};
        }
        return std::pair{scale, changes};
    };
    const auto [scale, changes] = run(300);
    const double ms = fixedMs + pixelMs * static_cast<double>(scale) * static_cast<double>(scale);
    std::printf("    settled at %.2f (%.1f ms) after %d changes\n", static_cast<double>(scale), ms, changes);
    CHECK(ms <= 1000.0 / 60.0 && scale > 0.6f && changes <= 4);
    CHECK(run(2000).second <= 8); // no pumping between two scales
    pixelMs = 4.0;
    CHECK(run(1500).first == 1.0f);
    fixedMs = 100.0; // hopeless: the lowest scale, no further
    CHECK(run(400).first == 0.5f);
    CHECK(control.Update(settings, 1.0f, 0.0) == 0.5f); // no timestamps: keeps the scale
}

TEST_CASE(Cascades_StableUnderCameraMotion)
{
    const ShadowSettings settings{.resolution = 2048, .maxDistance = 80.0f};
    const glm::vec3      light{-0.4f, -0.8f, -0.3f};

    // Rotation only: same slice sizes -> identical projection scale in every cascade.
    const auto a = ComputeCascades(TestCamera({0.0f, 2.0f, 0.0f}, 0.1f), light, settings);
    const auto b = ComputeCascades(TestCamera({0.0f, 2.0f, 0.0f}, 2.3f), light, settings);
    for (std::uint32_t c = 0; c < 4; ++c)
        CHECK(a[c].viewProj[0][0] == b[c].viewProj[0][0] && a[c].texelWorldSize == b[c].texelWorldSize);

    // Small translation: a fixed world point moves by whole shadow texels only (no shimmering).
    const auto      moved = ComputeCascades(TestCamera({0.013f, 2.0f, 0.021f}, 0.1f), light, settings);
    const glm::vec4 point{1.0f, 0.0f, -4.0f, 1.0f};
    for (std::uint32_t c = 0; c < 4; ++c) {
        const glm::vec2 ta = glm::vec2(a[c].viewProj * point) * (0.5f * settings.resolution);
        const glm::vec2 tb = glm::vec2(moved[c].viewProj * point) * (0.5f * settings.resolution);
        const glm::vec2 d  = ta - tb;
        CHECK(std::abs(d.x - std::round(d.x)) < 1e-2f && std::abs(d.y - std::round(d.y)) < 1e-2f);
    }
}

TEST_CASE(Animation_EvaluateLinearStepCubicAndLoop)
{
    Model model;
    model.nodes.resize(3);
    model.nodes[2].local.position = {7.0f, 8.0f, 9.0f};

    AnimationClip clip;
    clip.duration = 1.0f;
    AnimationTrack translation{.node = 0,
                               .path = AnimationPath::Translation,
                               .interpolation = AnimationInterpolation::Linear,
                               .times = {0.0f, 1.0f},
                               .values = {{0.0f, 0.0f, 0.0f, 0.0f}, {2.0f, 4.0f, 6.0f, 0.0f}}};
    AnimationTrack rotation{.node = 1,
                            .path = AnimationPath::Rotation,
                            .interpolation = AnimationInterpolation::Linear,
                            .times = {0.0f, 1.0f},
                            .values = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 0.0f}}};
    AnimationTrack scale{.node = 2,
                         .path = AnimationPath::Scale,
                         .interpolation = AnimationInterpolation::Step,
                         .times = {0.0f, 1.0f},
                         .values = {{1.0f, 1.0f, 1.0f, 0.0f}, {3.0f, 3.0f, 3.0f, 0.0f}}};
    clip.tracks = {translation, rotation, scale};

    std::vector<Transform> pose(model.nodes.size());
    EvaluateAnimation(model, clip, 0.5f, AnimationPlayback::Once, pose);
    CHECK(glm::length(pose[0].position - glm::vec3{1.0f, 2.0f, 3.0f}) < 1.0e-5f);
    CHECK(std::abs(pose[1].rotation.y - std::sqrt(0.5f)) < 1.0e-4f);
    CHECK(std::abs(pose[1].rotation.w - std::sqrt(0.5f)) < 1.0e-4f);
    CHECK(glm::length(pose[2].scale - glm::vec3{1.0f}) < 1.0e-5f);
    CHECK(glm::length(pose[2].position - model.nodes[2].local.position) < 1.0e-5f); // untracked channels retain the bind pose

    AnimationTrack cubic{.node = 0,
                         .path = AnimationPath::Translation,
                         .interpolation = AnimationInterpolation::CubicSpline,
                         .times = {0.0f, 1.0f},
                         .values = {{0.0f, 0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f, 0.0f}},
                         .inTangents = {glm::vec4{0.0f}, glm::vec4{0.0f}},
                         .outTangents = {glm::vec4{0.0f}, glm::vec4{0.0f}}};
    clip.tracks = {cubic};
    EvaluateAnimation(model, clip, 0.5f, AnimationPlayback::Once, pose);
    CHECK(std::abs(pose[0].position.x - 1.0f) < 1.0e-5f);

    clip.tracks = {translation};
    EvaluateAnimation(model, clip, 1.5f, AnimationPlayback::Loop, pose);
    CHECK(std::abs(pose[0].position.x - 1.0f) < 1.0e-5f);
    EvaluateAnimation(model, clip, 1.5f, AnimationPlayback::Once, pose);
    CHECK(std::abs(pose[0].position.x - 2.0f) < 1.0e-5f);
}

TEST_CASE(Animation_BlendAndUnwrappedRootMotion)
{
    std::vector<Transform> from(1), to(1);
    to[0].position = {2.0f, 0.0f, 0.0f};
    // A quarter turn (a half turn has no unique shortest path: its quaternion's w rounds to -0).
    to[0].rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3{0.0f, 1.0f, 0.0f});
    to[0].scale = {3.0f, 3.0f, 3.0f};
    BlendAnimationPoses(from, to, 0.25f);
    CHECK(std::abs(from[0].position.x - 0.5f) < 1.0e-5f);
    CHECK(std::abs(from[0].scale.x - 1.5f) < 1.0e-5f);
    const glm::quat expected = glm::angleAxis(glm::half_pi<float>() * 0.25f, glm::vec3{0.0f, 1.0f, 0.0f});
    CHECK(std::abs(glm::dot(from[0].rotation, expected)) > 0.9999f);

    AnimationClip clip;
    clip.duration = 1.0f;
    clip.tracks.push_back({.node = 0,
                           .path = AnimationPath::Translation,
                           .interpolation = AnimationInterpolation::Linear,
                           .times = {0.0f, 1.0f},
                           .values = {{0.0f, 0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f, 0.0f}}});
    CHECK(std::abs(SampleRootMotion(clip, 0, 0.25f, true).x - 0.5f) < 1.0e-5f);
    CHECK(std::abs(SampleRootMotion(clip, 0, 1.25f, true).x - 2.5f) < 1.0e-5f);
    CHECK(std::abs(SampleRootMotion(clip, 0, 1.25f, false).x - 2.0f) < 1.0e-5f);
}

TEST_CASE(Animation_SkinnedBoundsFollowThePose)
{
    Model model;
    model.collisionPositions = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
    model.collisionIndices = {0, 1, 2};
    model.skinInfluences.resize(3);
    for (VertexSkinInfluence& influence : model.skinInfluences) {
        influence.joints = glm::u16vec4{0};
        influence.weights = {1.0f, 0.0f, 0.0f, 0.0f};
    }
    model.meshes.resize(1);
    model.meshes[0].submeshes.push_back({.firstIndex = 0, .indexCount = 3, .vertexOffset = 0});
    model.skins.resize(1);
    model.skins[0].joints.push_back({.node = 0});
    const std::array<glm::mat4, 1> palette{glm::translate(glm::mat4{1.0f}, glm::vec3{2.0f, 0.0f, 0.0f})};
    const auto bounds = ComputeSkinnedBounds(model, 0, 0, palette);
    CHECK(bounds.has_value());
    if (bounds) {
        CHECK(glm::length(bounds->first - glm::vec3{2.0f, 0.0f, 0.0f}) < 1.0e-5f);
        CHECK(glm::length(bounds->second - glm::vec3{3.0f, 1.0f, 0.0f}) < 1.0e-5f);
    }
}

TEST_CASE(Gltf_SkinAndAnimationImport)
{
    const auto directory = fs::temp_directory_path() /
        std::format("ungine_animation_{}", std::chrono::steady_clock::now().time_since_epoch().count());
    fs::create_directories(directory);
    const auto gltfPath = directory / "fixture.gltf";
    const auto binPath = directory / "fixture.bin";

    std::vector<std::byte> bytes;
    const auto append = [&bytes](const auto& data) {
        while (bytes.size() % 4 != 0)
            bytes.push_back(std::byte{0});
        const std::size_t offset = bytes.size();
        const auto* first = reinterpret_cast<const std::byte*>(data.data());
        bytes.insert(bytes.end(), first, first + data.size() * sizeof(data[0]));
        return std::pair{offset, bytes.size() - offset};
    };
    const std::array<float, 9> positions{0, 0, 0, 1, 0, 0, 0, 1, 0};
    const std::array<std::uint16_t, 3> indices{0, 1, 2};
    const std::array<std::uint8_t, 12> joints{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const std::array<float, 12> weights{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    const std::array<float, 16> inverseBind{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const std::array<float, 2> times{0, 1};
    const std::array<float, 6> translations{0, 0, 0, 1, 0, 0};
    const auto positionView = append(positions);
    const auto indexView = append(indices);
    const auto jointView = append(joints);
    const auto weightView = append(weights);
    const auto inverseBindView = append(inverseBind);
    const auto timeView = append(times);
    const auto translationView = append(translations);
    {
        std::ofstream file(binPath, std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    {
        std::ofstream file(gltfPath);
        file << std::format(R"({{
  "asset": {{"version": "2.0"}},
  "scene": 0,
  "scenes": [{{"nodes": [0]}}],
  "nodes": [{{"name": "Root", "children": [1, 2]}}, {{"name": "Bone"}},
            {{"name": "Mesh", "mesh": 0, "skin": 0}}],
  "skins": [{{"name": "Rig", "skeleton": 1, "joints": [1], "inverseBindMatrices": 4}}],
  "animations": [{{"name": "Move", "samplers": [{{"input": 5, "output": 6}}],
                  "channels": [{{"sampler": 0, "target": {{"node": 1, "path": "translation"}}}}]}}],
  "meshes": [{{"primitives": [{{"attributes": {{"POSITION": 0, "JOINTS_0": 2, "WEIGHTS_0": 3}}, "indices": 1}}]}}],
  "buffers": [{{"uri": "fixture.bin", "byteLength": {}}}],
  "bufferViews": [
    {{"buffer": 0, "byteOffset": {}, "byteLength": {}}},
    {{"buffer": 0, "byteOffset": {}, "byteLength": {}}},
    {{"buffer": 0, "byteOffset": {}, "byteLength": {}}},
    {{"buffer": 0, "byteOffset": {}, "byteLength": {}}},
    {{"buffer": 0, "byteOffset": {}, "byteLength": {}}},
    {{"buffer": 0, "byteOffset": {}, "byteLength": {}}},
    {{"buffer": 0, "byteOffset": {}, "byteLength": {}}}
  ],
  "accessors": [
    {{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"}},
    {{"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}},
    {{"bufferView": 2, "componentType": 5121, "count": 3, "type": "VEC4"}},
    {{"bufferView": 3, "componentType": 5126, "count": 3, "type": "VEC4"}},
    {{"bufferView": 4, "componentType": 5126, "count": 1, "type": "MAT4"}},
    {{"bufferView": 5, "componentType": 5126, "count": 2, "type": "SCALAR"}},
    {{"bufferView": 6, "componentType": 5126, "count": 2, "type": "VEC3"}}
  ]
}})", bytes.size(), positionView.first, positionView.second, indexView.first, indexView.second,
                         jointView.first, jointView.second, weightView.first, weightView.second,
                         inverseBindView.first, inverseBindView.second, timeView.first, timeView.second,
                         translationView.first, translationView.second);
    }

    const ModelData data = LoadGltf(gltfPath);
    fs::remove_all(directory);
    CHECK(data.skins.size() == 1);
    CHECK(data.animations.size() == 1);
    CHECK(data.nodes.size() == 3);
    CHECK(data.skinInfluences.size() == 3);
    if (data.skins.size() == 1 && data.animations.size() == 1 && data.nodes.size() == 3 &&
        data.skinInfluences.size() == 3) {
        CHECK(data.skins[0].joints.size() == 1 && data.skins[0].joints[0].node == 1);
        CHECK(data.nodes[2].skin == 0);
        CHECK(data.animations[0].tracks.size() == 1 && data.animations[0].tracks[0].node == 1);
        CHECK(data.animations[0].duration == 1.0f);
        CHECK(data.skinInfluences[0].joints.x == 0);
        CHECK(data.skinInfluences[0].weights.x == 1.0f);
        const glm::mat4& bind = data.skins[0].joints[0].inverseBindMatrix;
        CHECK(bind[0][0] == 1.0f && bind[1][1] == 1.0f && bind[2][2] == 1.0f && bind[3][3] == 1.0f);
    }
}

TEST_CASE(Gltf_BasicTemplateAnimatedBanner)
{
    const fs::path source = fs::path(ENGINE_TEST_SOURCE_DIR) / "templates/Basic/Content";
    const ModelData model = LoadGltf(source / "Models/AnimatedBanner.gltf");
    CHECK(model.nodes.size() == 4);
    CHECK(model.skins.size() == 1 && model.skins[0].joints.size() == 2);
    CHECK(model.animations.size() == 1 && model.animations[0].tracks.size() == 1);
    CHECK(model.skinInfluences.size() == 8);
    if (model.nodes.size() == 4 && model.animations.size() == 1 && !model.animations[0].tracks.empty() &&
        model.skinInfluences.size() == 8) {
        CHECK(model.nodes[3].skin == 0);
        CHECK(model.animations[0].duration == 2.0f);
        CHECK(model.animations[0].tracks[0].node == 2);
        CHECK(model.animations[0].tracks[0].path == AnimationPath::Rotation);
        CHECK(model.skinInfluences[0].joints.x == 0 && model.skinInfluences[4].joints.x == 1);
    }

    Scene scene;
    const auto handles = LoadSceneFile(source / "Scenes/Main.scene.json", scene,
                                       static_cast<AssetManager*>(nullptr));
    CHECK(handles.empty());
    const Entity root = scene.FindByUuid(1007);
    CHECK(root != NullEntity && scene.GetRegistry().Has<Animator>(root));
    CHECK(scene.GetRegistry().Get<Animator>(root).playing);
    Entity mesh = NullEntity;
    scene.GetRegistry().ViewOf<Name>().Each([&](Entity entity, const Name& name) {
        if (name.value == "Banner Mesh")
            mesh = entity;
    });
    CHECK(mesh != NullEntity);
    if (mesh != NullEntity) {
        CHECK(scene.GetRegistry().Has<ModelNodeRef>(mesh));
        CHECK(scene.GetRegistry().Get<ModelNodeRef>(mesh).instanceRoot == root);
    }
}

int main(int argc, char** argv)
{
    Test::InstallCrashReport();
    return Test::RunAll(argc > 1 ? argv[1] : "");
}

TEST_CASE(Gltf_LightsPunctual)
{
    // Point + spot are imported per node, directional lights are skipped.
    const auto path = std::filesystem::temp_directory_path() / "engine_lights_test.gltf";
    {
        std::ofstream file(path);
        file << R"({
  "asset": {"version": "2.0"},
  "extensionsUsed": ["KHR_lights_punctual"],
  "extensions": {"KHR_lights_punctual": {"lights": [
    {"type": "point", "color": [1.0, 0.5, 0.25], "intensity": 20.0, "range": 5.0},
    {"type": "spot", "intensity": 100.0, "spot": {"innerConeAngle": 0.2, "outerConeAngle": 0.5}},
    {"type": "directional"}]}},
  "scene": 0,
  "scenes": [{"nodes": [0]}],
  "nodes": [
    {"name": "Root", "children": [1, 2, 3]},
    {"name": "Lamp", "translation": [1.0, 2.0, 3.0], "extensions": {"KHR_lights_punctual": {"light": 0}}},
    {"name": "Spot", "extensions": {"KHR_lights_punctual": {"light": 1}}},
    {"name": "Sun", "extensions": {"KHR_lights_punctual": {"light": 2}}}]
})";
    }
    const ModelData data = LoadGltf(path);
    std::filesystem::remove(path);

    CHECK(data.nodes.size() == 4);
    const auto find = [&](const char* name) -> const ModelNode* {
        for (const ModelNode& n : data.nodes)
            if (n.name == name)
                return &n;
        return nullptr;
    };
    const ModelNode* lamp = find("Lamp");
    const ModelNode* spot = find("Spot");
    const ModelNode* sun  = find("Sun");
    CHECK(lamp && spot && sun);
    if (!lamp || !spot || !sun)
        return;
    CHECK(lamp->light && lamp->light->type == LightType::Point);
    CHECK(lamp->light && lamp->light->intensity == 20.0f && lamp->light->range == 5.0f);
    CHECK(lamp->light && lamp->light->color == glm::vec3(1.0f, 0.5f, 0.25f));
    CHECK(lamp->local.position == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(spot->light && spot->light->type == LightType::Spot && spot->light->range == 0.0f);
    CHECK(spot->light && std::abs(spot->light->innerConeAngle - 0.2f) < 1e-6f &&
          std::abs(spot->light->outerConeAngle - 0.5f) < 1e-6f);
    CHECK(!sun->light);

    // Unbounded lights get a finite range where the illuminance falls below the cutoff.
    const float range = EffectiveRange(*spot->light);
    CHECK(std::abs(100.0f / (range * range) - kLightCutoffIlluminance) < 1e-4f);
    CHECK(EffectiveRange(*lamp->light) == 5.0f);
}

// A model takes its files from beside it; absolute paths, also of another computer, are refused.
TEST_CASE(Gltf_AbsolutePathsAreRefused)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_gltf_absolute";
    fs::create_directories(dir);
    std::ofstream(dir / "secret.bin", std::ios::binary) << std::string(64, 'x');
    const auto load = [&](const std::string& uri) -> std::string {
        std::ofstream(dir / "m.gltf", std::ios::trunc) << R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":16,"uri":")" + uri + "\"}]}";
        try {
            (void)LoadGltf(dir / "m.gltf");
            return {};
        } catch (const std::exception& e) {
            return e.what();
        }
    };
    CHECK(load("secret.bin").empty());
    const std::u8string absolute = (dir / "secret.bin").generic_u8string();
    CHECK(load(std::string(absolute.begin(), absolute.end())).find("absolute path") != std::string::npos);
    CHECK(load("//server/share/x.bin").find("absolute path") != std::string::npos);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(ShadowAtlas_PackingIsTightAndDisjoint)
{
    std::vector<std::uint32_t> sizes{1024};
    sizes.insert(sizes.end(), 6, 512);
    sizes.insert(sizes.end(), 10, 256);
    sizes.insert(sizes.end(), 4, 128);
    const auto packed = PackShadowTiles(sizes, 4096, 128);
    CHECK(packed.has_value());
    if (!packed)
        return;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const glm::uvec2 a = (*packed)[i];
        CHECK(a.x % sizes[i] == 0 && a.y % sizes[i] == 0); // aligned to its own size
        CHECK(a.x + sizes[i] <= 4096 && a.y + sizes[i] <= 4096);
        for (std::size_t j = i + 1; j < sizes.size(); ++j) {
            const glm::uvec2 b       = (*packed)[j];
            const bool       overlap = a.x < b.x + sizes[j] && b.x < a.x + sizes[i] && a.y < b.y + sizes[j] &&
                                 b.y < a.y + sizes[i];
            CHECK(!overlap);
        }
    }
    // Exactly full, then one tile too many.
    const std::vector<std::uint32_t> full(16, 1024);
    CHECK(PackShadowTiles(full, 4096, 128).has_value());
    const std::vector<std::uint32_t> over(17, 1024);
    CHECK(!PackShadowTiles(over, 4096, 128).has_value());
}

TEST_CASE(ShadowAtlas_CubeFacesAndBorder)
{
    // Face order +X, -X, +Y, -Y, +Z, -Z: the face axis maps to the view direction (-Z).
    const glm::vec3 light{1.0f, 2.0f, 3.0f};
    const glm::vec3 axes[kCubeFaces] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (std::uint32_t f = 0; f < kCubeFaces; ++f) {
        const glm::vec3 v = glm::vec3(CubeFaceView(light, f) * glm::vec4(light + axes[f] * 2.0f, 1.0f));
        CHECK(glm::all(glm::epsilonEqual(v, glm::vec3(0.0f, 0.0f, -2.0f), 1e-5f)));
    }
    // 90 degrees plus a 4-texel border on a 256 tile: the face edge lands 4 texels inside.
    const float t = ShadowTanHalfWithBorder(1.0f, 256, 4.0f);
    CHECK(std::abs(1.0f / t - (1.0f - 8.0f / 256.0f)) < 1e-6f);
}

namespace {
struct EcsValue {
    int v = 0;
};
struct EcsThrowing {
    explicit EcsThrowing(int value) : v(value)
    {
        if (value < 0)
            throw std::runtime_error("boom");
    }
    int v;
};
} // namespace

TEST_CASE(Ecs_ViewMutationAndExceptionSafety)
{
    { // destroying the current entity visits all
        Registry            r;
        std::vector<Entity> visited;
        for (int i = 0; i < 10; ++i)
            r.Emplace<EcsValue>(r.Create(), i);
        r.ViewOf<EcsValue>().Each([&](Entity e, EcsValue&) {
            visited.push_back(e);
            r.Destroy(e);
        });
        CHECK(visited.size() == 10 && r.AliveCount() == 0);
    }
    { // destroying other entities (e.g. a subtree): no double visits, the dead ones are skipped
        Registry            r;
        std::vector<Entity> es;
        for (int i = 0; i < 8; ++i) {
            es.push_back(r.Create());
            r.Emplace<EcsValue>(es.back(), i);
        }
        std::vector<int> seen;
        r.ViewOf<EcsValue>().Each([&](Entity e, EcsValue& value) {
            seen.push_back(value.v);
            if (value.v == 5) {
                r.Destroy(e);
                r.Destroy(es[0]);
                r.Destroy(es[7]);
                r.Emplace<EcsValue>(r.Create(), 100); // created during iteration: not visited
            }
        });
        std::ranges::sort(seen);
        const bool visitedOnce = std::ranges::adjacent_find(seen) == seen.end();
        CHECK(visitedOnce && std::ranges::find(seen, 100) == seen.end());
        // 5 is visited first or after its peers; 0 and 7 only if visited before 5 destroyed them.
        CHECK(std::ranges::find(seen, 5) != seen.end() && seen.size() >= 6 && seen.size() <= 8);
    }
    { // a throwing constructor leaves the pool unchanged
        Registry     r;
        const Entity a = r.Create();
        const Entity b = r.Create();
        r.Emplace<EcsThrowing>(a, 1);
        bool threw = false;
        try {
            r.Emplace<EcsThrowing>(b, -1);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw && !r.Has<EcsThrowing>(b) && r.Has<EcsThrowing>(a) && r.Get<EcsThrowing>(a).v == 1);
        r.Emplace<EcsThrowing>(b, 2);
        r.Remove<EcsThrowing>(a);
        CHECK(r.Get<EcsThrowing>(b).v == 2 && !r.Has<EcsThrowing>(a));
        int count = 0;
        r.ViewOf<EcsThrowing>().Each([&](Entity, EcsThrowing&) { ++count; });
        CHECK(count == 1);
        // Dead handles are rejected instead of corrupting the pool.
        r.Destroy(a);
        bool rejected = false;
        try {
            r.Emplace<EcsValue>(a, 3);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        CHECK(rejected && !r.Has<EcsValue>(a));
    }
    { // SetParent validates in release builds too
        Scene        scene;
        const Entity root  = scene.CreateEntity("Root");
        const Entity child = scene.CreateEntity("Child", root);
        const Entity leaf  = scene.CreateEntity("Leaf", child);
        const Entity dead  = scene.CreateEntity("Dead");
        scene.DestroyEntity(dead);
        CHECK(!scene.SetParent(root, leaf));  // cycle
        CHECK(!scene.SetParent(child, child)); // self
        CHECK(!scene.SetParent(dead, root) && !scene.SetParent(leaf, dead));
        const Registry& r = scene.GetRegistry();
        CHECK(r.Get<Hierarchy>(leaf).parent == child && r.Get<Hierarchy>(root).parent == NullEntity &&
              r.Get<Hierarchy>(root).children.size() == 1);
        CHECK(scene.SetParent(leaf, root, 0) && r.Get<Hierarchy>(root).children.front() == leaf);
        const Entity orphan = scene.CreateEntity("Orphan", dead); // dead parent: a root
        CHECK(r.Get<Hierarchy>(orphan).parent == NullEntity && !scene.IsAncestor(root, dead));
    }
}

TEST_CASE(Scene_UuidsAndSiblingOrder)
{
    Scene        scene;
    const Entity root = scene.CreateEntity("Root");
    const Entity a    = scene.CreateEntity("A", root);
    const Entity b    = scene.CreateEntity("B", root);
    const Entity c    = scene.CreateEntity("C", root, 42);
    Registry&    r    = scene.GetRegistry();
    CHECK(r.Get<Uuid>(c).value == 42 && scene.FindByUuid(42) == c);
    CHECK(r.Get<Uuid>(a).value != 0 && r.Get<Uuid>(a).value != r.Get<Uuid>(b).value);
    CHECK(scene.CreateEntity("Dup", NullEntity, 42) != c); // taken: gets a fresh one
    CHECK(scene.FindByUuid(42) == c);

    CHECK(scene.SiblingIndex(a) == 0 && scene.SiblingIndex(b) == 1 && scene.SiblingIndex(c) == 2);
    scene.SetParent(c, root, 0);
    CHECK(scene.SiblingIndex(c) == 0 && scene.SiblingIndex(a) == 1);
    CHECK(scene.IsAncestor(root, c) && !scene.IsAncestor(c, root));

    scene.DestroyEntity(root);
    CHECK(scene.FindByUuid(42) == NullEntity && !r.Valid(a));
    scene.Clear();
    CHECK(r.AliveCount() == 0);
}

TEST_CASE(UiLayout_AnchorsScalingHierarchyAndVisibility)
{
    Scene scene;
    Registry& registry = scene.GetRegistry();
    const Entity canvas = scene.CreateEntity("Canvas");
    registry.Emplace<UiCanvas>(canvas, UiCanvas{});
    const Entity panel = scene.CreateEntity("Panel", canvas);
    registry.Emplace<UiWidget>(panel, UiWidget{.type = UiWidgetType::Panel,
                                               .offsetMax = {960.0f, 540.0f}});
    const Entity button = scene.CreateEntity("Play", panel);
    registry.Emplace<UiWidget>(button, UiWidget{.type = UiWidgetType::Button,
                                                .anchorMin = {0.5f, 0.5f},
                                                .anchorMax = {0.5f, 0.5f},
                                                .offsetMax = {160.0f, 48.0f},
                                                .pivot = {0.5f, 0.5f}});

    const auto layout = BuildUiLayout(scene, canvas, {1280.0f, 720.0f});
    CHECK(layout.size() == 2);
    if (layout.size() != 2)
        return;
    CHECK(layout[0].entity == panel);
    CHECK(layout[0].rect.position == glm::vec2{0.0f});
    CHECK(glm::length(layout[0].rect.size - glm::vec2{640.0f, 360.0f}) < 1.0e-4f);
    CHECK(layout[1].entity == button);
    CHECK(glm::length(layout[1].rect.position - glm::vec2{266.6667f, 164.0f}) < 1.0e-3f); // centre (320, 180) - pivot * (106.7, 32)
    CHECK(glm::length(layout[1].rect.size - glm::vec2{106.6667f, 32.0f}) < 1.0e-3f);
    CHECK(layout[1].rect.Contains({300.0f, 170.0f}));
    CHECK(!layout[1].rect.Contains({400.0f, 170.0f}));

    registry.Get<UiCanvas>(canvas).visible = false;
    CHECK(BuildUiLayout(scene, canvas, {1280.0f, 720.0f}).empty());
    registry.Get<UiCanvas>(canvas).visible = true;
    registry.Get<UiWidget>(panel).visible = false;
    CHECK(BuildUiLayout(scene, canvas, {1280.0f, 720.0f}).empty());
}

TEST_CASE(UiSystem_MouseKeyboardAndSliderEvents)
{
    EventBus events;
    Input input(events);
    Scene scene;
    Registry& registry = scene.GetRegistry();
    const Entity canvas = scene.CreateEntity("Canvas");
    registry.Emplace<UiCanvas>(canvas, UiCanvas{.designSize = {640.0f, 480.0f}, .scaleWithViewport = false});
    const Entity button = scene.CreateEntity("Play", canvas);
    registry.Emplace<UiWidget>(button, UiWidget{.type = UiWidgetType::Button,
                                                .offsetMax = {200.0f, 60.0f}, .text = "Play"});
    const Entity slider = scene.CreateEntity("Volume", canvas);
    registry.Emplace<UiWidget>(slider, UiWidget{.type = UiWidgetType::Slider,
                                                .offsetMin = {0.0f, 100.0f}, .offsetMax = {240.0f, 140.0f}});

    UiSystem ui;
    input.NewFrame();
    events.Publish(MouseMoveEvent{50.0, 25.0});
    events.Publish(MouseButtonEvent{MouseButton::Left, InputAction::Press, 0});
    ui.Update(scene, input, {640.0f, 480.0f}, {640.0f, 480.0f});
    CHECK(ui.Hovered() == button && ui.Focused() == button);
    input.NewFrame();
    events.Publish(MouseButtonEvent{MouseButton::Left, InputAction::Release, 0});
    ui.Update(scene, input, {640.0f, 480.0f}, {640.0f, 480.0f});
    CHECK(ui.Events().size() == 1);
    if (ui.Events().size() != 1)
        return;
    CHECK(ui.Events()[0].entity == button && ui.Events()[0].type == UiEventType::Clicked);

    input.NewFrame();
    events.Publish(KeyEvent{Key::Space, 0, InputAction::Press, 0});
    ui.Update(scene, input, {640.0f, 480.0f}, {640.0f, 480.0f});
    CHECK(ui.Events().size() == 1);
    if (ui.Events().size() != 1)
        return;
    CHECK(ui.Events()[0].entity == button && ui.Events()[0].type == UiEventType::Clicked);

    input.NewFrame();
    events.Publish(MouseMoveEvent{120.0, 120.0});
    events.Publish(MouseButtonEvent{MouseButton::Left, InputAction::Press, 0});
    ui.Update(scene, input, {640.0f, 480.0f}, {640.0f, 480.0f});
    CHECK(ui.Hovered() == slider && ui.Focused() == slider);
    CHECK(std::abs(registry.Get<UiWidget>(slider).value - 0.5f) < 1.0e-5f);
    CHECK(ui.Events().size() == 1);
    if (ui.Events().size() != 1)
        return;
    CHECK(ui.Events()[0].type == UiEventType::ValueChanged);
}

TEST_CASE(Input_GamepadEdgesAndDisconnect)
{
    EventBus events;
    Input input(events);
    input.NewFrame();
    GamepadStateEvent connected;
    connected.connected = true;
    connected.buttons[GamepadButton::South] = 1;
    connected.axes[GamepadAxis::LeftX] = 0.5f;
    events.Publish(connected);
    CHECK(input.WasGamepadButtonPressed(GamepadButton::South));
    CHECK(input.IsGamepadButtonDown(GamepadButton::South));
    CHECK(input.GamepadAxisValue(GamepadAxis::LeftX) == 0.5f);

    input.NewFrame();
    events.Publish(connected);
    CHECK(!input.WasGamepadButtonPressed(GamepadButton::South));
    CHECK(input.IsGamepadButtonDown(GamepadButton::South));
    GamepadStateEvent disconnected;
    events.Publish(disconnected);
    CHECK(input.WasGamepadButtonReleased(GamepadButton::South));
    CHECK(!input.IsGamepadButtonDown(GamepadButton::South));
    CHECK(input.GamepadAxisValue(GamepadAxis::LeftX) == 0.0f);
}

TEST_CASE(SceneSerializer_SnapshotRestoreAndState)
{
    Scene        scene;
    Registry&    r      = scene.GetRegistry();
    const Entity parent = scene.CreateEntity("Parent");
    r.Emplace<ModelInstance>(parent, ModelInstance{.model = ModelHandle{7, 3}});
    r.Emplace<UiCanvas>(parent, UiCanvas{.designSize = {1600.0f, 900.0f}, .sortOrder = 3});
    scene.CreateEntity("First", parent);
    const Entity node = scene.CreateEntity("Node", parent);
    const Entity child = scene.CreateEntity("Child", node);
    scene.EditTransform(node).position = glm::vec3(1.0f, 2.0f, 3.0f);
    scene.EditTransform(node).rotation = glm::angleAxis(0.5f, glm::vec3(0.0f, 1.0f, 0.0f));
    r.Emplace<Light>(child, Light{.type = LightType::Spot, .intensity = 7.0f, .castShadows = false, .sourceRadius = 0.25f});
    r.Emplace<MeshRenderer>(node, MeshRenderer{.model = ModelHandle{3, 9}, .meshIndex = 2});
    r.Emplace<ModelNodeRef>(node, ModelNodeRef{.node = 0, .instanceRoot = parent});
    Animator animator;
    animator.clipIndex = 2;
    animator.blendClipIndex = 1;
    animator.blendWeight = 0.35f;
    animator.speed = 1.75f;
    animator.looping = false;
    animator.playing = false;
    animator.rootMotionNode = 4;
    animator.applyRootMotion = true;
    r.Emplace<Animator>(node, animator);
    r.Emplace<UiWidget>(node, UiWidget{.type = UiWidgetType::Slider,
                                       .anchorMin = {0.0f, 1.0f},
                                       .anchorMax = {1.0f, 1.0f},
                                       .offsetMin = {12.0f, -44.0f},
                                       .offsetMax = {-12.0f, 0.0f},
                                       .text = "Volume",
                                       .value = 0.4f,
                                       .minimum = -1.0f,
                                       .maximum = 1.0f});
    const std::uint64_t nodeUuid  = r.Get<Uuid>(node).value;
    const std::uint64_t childUuid = r.Get<Uuid>(child).value;

    // Delete + undo: same UUIDs, same place, same components.
    const Entity      roots[] = {node};
    const std::string snapshot = SnapshotEntities(scene, roots);
    scene.DestroyEntity(node);
    CHECK(scene.FindByUuid(nodeUuid) == NullEntity);
    const auto restored = RestoreEntities(scene, snapshot, RestoreMode::Original);
    CHECK(restored.size() == 1);
    const Entity node2  = scene.FindByUuid(nodeUuid);
    const Entity child2 = scene.FindByUuid(childUuid);
    CHECK(node2 != NullEntity && child2 != NullEntity && restored[0] == node2);
    CHECK(r.Get<Hierarchy>(node2).parent == parent && scene.SiblingIndex(node2) == 1);
    CHECK(r.Get<Hierarchy>(child2).parent == node2);
    CHECK(r.Get<Name>(node2).value == "Node");
    CHECK(r.Get<Transform>(node2).position == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(std::abs(glm::dot(r.Get<Transform>(node2).rotation,
                            glm::angleAxis(0.5f, glm::vec3(0.0f, 1.0f, 0.0f))) - 1.0f) < 1e-5f);
    CHECK(r.Has<MeshRenderer>(node2) && r.Get<MeshRenderer>(node2).model == (ModelHandle{3, 9}) &&
          r.Get<MeshRenderer>(node2).meshIndex == 2);
    CHECK(r.Has<ModelNodeRef>(node2) && r.Get<ModelNodeRef>(node2).node == 0 &&
          r.Get<ModelNodeRef>(node2).instanceRoot == parent);
    CHECK(r.Has<UiWidget>(node2));
    if (const UiWidget* widget = r.TryGet<UiWidget>(node2)) {
        CHECK(widget->type == UiWidgetType::Slider && widget->text == "Volume");
        CHECK((widget->anchorMin == glm::vec2{0.0f, 1.0f}));
        CHECK(widget->value == 0.4f && widget->minimum == -1.0f && widget->maximum == 1.0f);
    }
    CHECK(r.Has<UiCanvas>(parent) && r.Get<UiCanvas>(parent).designSize == (glm::vec2{1600.0f, 900.0f}) &&
          r.Get<UiCanvas>(parent).sortOrder == 3);
    CHECK(r.Has<Animator>(node2));
    if (const Animator* restoredAnimator = r.TryGet<Animator>(node2)) {
        CHECK(restoredAnimator->clipIndex == 2 && restoredAnimator->blendClipIndex == 1);
        CHECK(restoredAnimator->blendWeight == 0.35f && restoredAnimator->speed == 1.75f);
        CHECK(!restoredAnimator->looping && !restoredAnimator->playing);
        CHECK(restoredAnimator->rootMotionNode == 4 && restoredAnimator->applyRootMotion);
        CHECK(restoredAnimator->timeSeconds == 0.0f && restoredAnimator->blendTimeSeconds == 0.0f);
    }
    CHECK(r.Has<Light>(child2) && r.Get<Light>(child2).type == LightType::Spot &&
          r.Get<Light>(child2).intensity == 7.0f && !r.Get<Light>(child2).castShadows &&
          r.Get<Light>(child2).sourceRadius == 0.25f);

    // Duplicate: fresh UUIDs, appended to the same parent, subtree copied.
    const Entity dupRoots[] = {node2};
    const auto   dup = RestoreEntities(scene, SnapshotEntities(scene, dupRoots), RestoreMode::Duplicate);
    CHECK(dup.size() == 1 && dup[0] != node2 && r.Get<Uuid>(dup[0]).value != nodeUuid);
    CHECK(r.Get<Hierarchy>(dup[0]).parent == parent && scene.SiblingIndex(dup[0]) == 2);
    CHECK(r.Get<Hierarchy>(dup[0]).children.size() == 1 && r.Has<Light>(r.Get<Hierarchy>(dup[0]).children[0]));

    // Entity state: components only, absent ones are removed again.
    const std::string state = SnapshotEntityState(scene, node2);
    scene.EditTransform(node2).scale = glm::vec3(5.0f);
    r.Get<Name>(node2).value      = "Renamed";
    r.Remove<MeshRenderer>(node2);
    r.Get<Animator>(node2).blendWeight = 0.9f;
    r.Get<UiWidget>(node2).value = 0.9f;
    r.Emplace<Light>(node2);
    ApplyEntityState(scene, node2, state);
    CHECK(r.Get<Transform>(node2).scale == glm::vec3(1.0f) && r.Get<Name>(node2).value == "Node");
    CHECK(r.Has<MeshRenderer>(node2) && !r.Has<Light>(node2));
    CHECK(r.Get<Animator>(node2).blendWeight == 0.35f);
    CHECK(r.Get<UiWidget>(node2).value == 0.4f);
}

TEST_CASE(Scene_DirtyTransformsAndChanges)
{
    Scene     scene;
    Registry& r = scene.GetRegistry();
    // Two chains of 3 + a lone root.
    const Entity a  = scene.CreateEntity("A");
    const Entity a1 = scene.CreateEntity("A1", a);
    const Entity a2 = scene.CreateEntity("A2", a1);
    const Entity b  = scene.CreateEntity("B");
    const Entity b1 = scene.CreateEntity("B1", b);
    const Entity c  = scene.CreateEntity("C");
    scene.UpdateTransforms();
    CHECK(scene.CountStaleTransforms() == 0);
    SceneChanges first = scene.TakeChanges();
    CHECK(first.changed.size() == 6 && first.destroyed.empty() && !first.overflow);

    // Nothing dirty: nothing recomputed, nothing reported.
    scene.UpdateTransforms();
    CHECK(scene.LastTransformUpdate().updated == 0 && scene.TakeChanges().changed.empty());

    // Editing a child and its ancestor: one subtree, recomputed once.
    scene.EditTransform(a1).position = glm::vec3(1.0f, 0.0f, 0.0f);
    scene.EditTransform(a).position  = glm::vec3(0.0f, 2.0f, 0.0f);
    scene.UpdateTransforms();
    CHECK(scene.LastTransformUpdate().dirtyRoots == 1 && scene.LastTransformUpdate().updated == 3);
    CHECK(glm::vec3(r.Get<WorldTransform>(a2).matrix[3]) == glm::vec3(1.0f, 2.0f, 0.0f));
    CHECK(scene.CountStaleTransforms() == 0);
    SceneChanges changes = scene.TakeChanges();
    CHECK(changes.changed.size() == 3 && std::ranges::find(changes.changed, b) == changes.changed.end());

    // Reparenting marks the moved subtree; the world transform follows the new parent.
    scene.SetParent(b, a2);
    scene.UpdateTransforms();
    CHECK(scene.LastTransformUpdate().updated == 2 && scene.CountStaleTransforms() == 0);
    CHECK(glm::vec3(r.Get<WorldTransform>(b1).matrix[3]) == glm::vec3(1.0f, 2.0f, 0.0f));

    // MarkChanged reports without recomputing; destruction is reported with the old handles.
    (void)scene.TakeChanges();
    scene.MarkChanged(c);
    scene.MarkChanged(c);
    scene.DestroyEntity(a1); // with a2, b, b1
    changes = scene.TakeChanges();
    CHECK(changes.changed.size() == 1 && changes.changed[0] == c && changes.destroyed.size() == 4);

    // A destroyed dirty entity must not leave its flag to the slot's next owner.
    scene.EditTransform(c).position = glm::vec3(5.0f);
    scene.DestroyEntity(c);
    const Entity reused = scene.CreateEntity("Reused");
    scene.EditTransform(reused).position = glm::vec3(3.0f);
    scene.UpdateTransforms();
    CHECK(glm::vec3(r.Get<WorldTransform>(reused).matrix[3]) == glm::vec3(3.0f) && scene.CountStaleTransforms() == 0);
}

TEST_CASE(AabbTree_MatchesBruteForce)
{
    std::mt19937                          rng(1234);
    std::uniform_real_distribution<float> pos(-50.0f, 50.0f), ext(0.1f, 3.0f);
    const auto randomBox = [&] {
        const glm::vec3 c{pos(rng), pos(rng), pos(rng)};
        const glm::vec3 e{ext(rng), ext(rng), ext(rng)};
        return Aabb{c - e, c + e};
    };
    const auto overlaps = [](const Aabb& a, const Aabb& b) {
        return glm::all(glm::lessThanEqual(a.min, b.max)) && glm::all(glm::lessThanEqual(b.min, a.max));
    };

    AabbTree                  tree;
    std::vector<Aabb>         boxes;   // tight bounds by user data
    std::vector<std::int32_t> proxies; // -1: removed
    for (std::uint32_t i = 0; i < 2000; ++i) {
        boxes.push_back(randomBox());
        proxies.push_back(tree.Insert(boxes.back(), i));
    }
    // Moves (small and large) and removals.
    std::uniform_int_distribution<std::uint32_t> pick(0, 1999);
    for (int step = 0; step < 3000; ++step) {
        const std::uint32_t i = pick(rng);
        if (proxies[i] == AabbTree::kNull)
            continue;
        if (step % 7 == 0) {
            tree.Remove(proxies[i]);
            proxies[i] = AabbTree::kNull;
        } else {
            const glm::vec3 delta = step % 2 ? glm::vec3(0.01f) : glm::vec3(pos(rng) * 0.2f);
            boxes[i]              = {boxes[i].min + delta, boxes[i].max + delta};
            tree.Move(proxies[i], boxes[i]);
        }
    }
    CHECK(tree.Validate());
    const std::size_t alive = static_cast<std::size_t>(std::ranges::count_if(proxies, [](std::int32_t p) { return p != AabbTree::kNull; }));
    CHECK(tree.LeafCount() == alive);
    CHECK(tree.Height() <= 3 * static_cast<int>(std::log2(static_cast<float>(alive))) + 2); // balanced

    // Box queries: every overlapping tight box is reported (fat boxes may add extra candidates).
    for (int q = 0; q < 50; ++q) {
        const Aabb                 query = randomBox();
        std::vector<std::uint32_t> found;
        tree.Query(query, [&](std::int32_t proxy) { found.push_back(tree.UserData(proxy)); });
        for (std::uint32_t i = 0; i < boxes.size(); ++i)
            if (proxies[i] != AabbTree::kNull && overlaps(boxes[i], query))
                CHECK(std::ranges::find(found, i) != found.end());
    }

    // Raycast: nearest tight-box hit equals brute force.
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    for (int q = 0; q < 50; ++q) {
        const glm::vec3 origin{pos(rng), pos(rng), pos(rng)};
        const glm::vec3 dir = glm::normalize(glm::vec3(unit(rng), unit(rng), unit(rng)) + glm::vec3(1e-3f));
        const glm::vec3 inv = 1.0f / dir;
        float           brute = -1.0f;
        for (std::uint32_t i = 0; i < boxes.size(); ++i) {
            if (proxies[i] == AabbTree::kNull)
                continue;
            const float t = AabbTree::RayBox(origin, inv, boxes[i], 1e9f);
            if (t >= 0.0f && (brute < 0.0f || t < brute))
                brute = t;
        }
        float best = -1.0f;
        tree.Raycast(origin, dir, 1e9f, [&](std::int32_t proxy, float maxT) {
            const float t = AabbTree::RayBox(origin, inv, boxes[tree.UserData(proxy)], maxT);
            if (t < 0.0f)
                return maxT;
            best = t;
            return t;
        });
        CHECK(std::abs(best - brute) < 1e-4f);
    }

    // Remove everything: empty and valid.
    for (std::int32_t& p : proxies)
        if (p != AabbTree::kNull) {
            tree.Remove(p);
            p = AabbTree::kNull;
        }
    CHECK(tree.Validate() && tree.LeafCount() == 0 && tree.Height() == -1);
}

TEST_CASE(ShadowAtlas_BuddyAllocatorReusesAndMerges)
{
    ShadowTileAllocator alloc;
    alloc.Reset(4096, 128);
    CHECK(alloc.FreeArea() == 4096ull * 4096ull);

    struct Tile {
        glm::uvec2    offset;
        std::uint32_t size;
    };
    std::vector<Tile>   tiles;
    const std::uint32_t sizes[] = {1024, 128, 512, 256, 128, 1024, 512, 128, 256, 2048};
    for (std::uint32_t size : sizes) {
        const auto offset = alloc.Allocate(size);
        CHECK(offset.has_value());
        if (offset)
            tiles.push_back({*offset, size});
    }
    const auto disjoint = [&] {
        for (std::size_t i = 0; i < tiles.size(); ++i) {
            const Tile& a = tiles[i];
            if (a.offset.x % a.size != 0 || a.offset.y % a.size != 0 || a.offset.x + a.size > 4096 ||
                a.offset.y + a.size > 4096)
                return false;
            for (std::size_t j = i + 1; j < tiles.size(); ++j) {
                const Tile& b = tiles[j];
                if (a.offset.x < b.offset.x + b.size && b.offset.x < a.offset.x + a.size &&
                    a.offset.y < b.offset.y + b.size && b.offset.y < a.offset.y + a.size)
                    return false;
            }
        }
        return true;
    };
    CHECK(disjoint());
    std::uint64_t used = 0;
    for (const Tile& t : tiles)
        used += std::uint64_t{t.size} * t.size;
    CHECK(alloc.FreeArea() == 4096ull * 4096ull - used);

    // Freeing a tile and allocating the same size reuses space; the others keep their place.
    const Tile freed = tiles[1];
    alloc.Free(freed.offset, freed.size);
    tiles.erase(tiles.begin() + 1);
    const auto again = alloc.Allocate(128);
    CHECK(again.has_value());
    if (again)
        tiles.push_back({*again, 128});
    CHECK(disjoint());

    // Free everything: blocks merge back into the whole atlas.
    for (const Tile& t : tiles)
        alloc.Free(t.offset, t.size);
    CHECK(alloc.FreeArea() == 4096ull * 4096ull);
    const auto whole = alloc.Allocate(4096);
    CHECK(whole.has_value() && *whole == glm::uvec2(0));
    CHECK(!alloc.Allocate(128).has_value()); // full
}

// --- Physics ---------------------------------------------------------------------------------

namespace {

struct PhysicsFixture {
    ThreadPool                  pool{2};
    EventBus                    bus;
    Scene                       scene;
    PhysicsWorld                physics{pool, bus};
    std::vector<CollisionEvent> events;
    Subscription                sub = bus.Subscribe<CollisionEvent>([this](const CollisionEvent& e) { events.push_back(e); });

    Entity Body(const char* name, glm::vec3 position, BodyType type, Collider collider, Entity parent = NullEntity)
    {
        const Entity e = scene.CreateEntity(name, parent);
        scene.EditTransform(e).position = position;
        scene.GetRegistry().Emplace<RigidBody>(e, RigidBody{.type = type});
        scene.GetRegistry().Emplace<Collider>(e, collider);
        return e;
    }
    Entity Ground()
    {
        Collider box;
        box.halfExtents = {20.0f, 0.5f, 20.0f};
        return Body("Ground", {0.0f, -0.5f, 0.0f}, BodyType::Static, box);
    }
    static Collider Sphere(float radius)
    {
        Collider c;
        c.shape  = ColliderShape::Sphere;
        c.radius = radius;
        return c;
    }
    void Run(float seconds)
    {
        for (int i = 0, n = static_cast<int>(seconds * 60.0f); i < n; ++i)
            physics.Step(scene, 1.0f / 60.0f);
    }
    glm::vec3 WorldPosition(Entity e) const { return scene.GetRegistry().Get<WorldTransform>(e).matrix[3]; }
    std::size_t Count(bool begin, bool trigger) const
    {
        return static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [&](const CollisionEvent& e) {
            return e.begin == begin && e.trigger == trigger;
        }));
    }
};

bool Near(const glm::vec3& a, const glm::vec3& b, float eps) { return glm::all(glm::epsilonEqual(a, b, eps)); }

} // namespace

TEST_CASE(Physics_FallRestSleepAndEvents)
{
    PhysicsFixture f;
    const Entity   ground = f.Ground();
    const Entity   ball   = f.Body("Ball", {0.0f, 5.0f, 0.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.5f));
    f.physics.Sync(f.scene);
    CHECK(f.physics.Stats().bodies == 2);
    CHECK(f.physics.Activity(ground) == BodyActivity::Static);
    CHECK(f.physics.Activity(ball) == BodyActivity::Active);

    f.Run(4.0f);
    CHECK(std::abs(f.WorldPosition(ball).y - 0.5f) < 0.03f); // Jolt penetration slop 2 cm
    CHECK(f.scene.CountStaleTransforms() == 0);
    CHECK(f.physics.Activity(ball) == BodyActivity::Sleeping);
    // One Begin, no End although Jolt drops the contacts of sleeping bodies.
    CHECK(f.events.size() == 1);
    if (!f.events.empty()) {
        const CollisionEvent& e = f.events[0];
        CHECK(e.begin && !e.trigger);
        CHECK((e.a == ground && e.b == ball) || (e.a == ball && e.b == ground));
    }
    CHECK(f.physics.Stats().contactPairs == 1);

    // Kicked upwards: wakes up, leaves the ground (End), lands again (Begin).
    f.physics.AddImpulse(ball, {0.0f, 5.0f, 0.0f});
    CHECK(f.physics.Activity(ball) == BodyActivity::Active);
    f.Run(0.3f);
    CHECK(f.WorldPosition(ball).y > 0.8f);
    CHECK(f.Count(false, false) == 1);
    f.Run(3.0f);
    CHECK(f.Count(true, false) == 2);
    CHECK(std::abs(f.WorldPosition(ball).y - 0.5f) < 0.03f); // Jolt penetration slop 2 cm

    // Destroying a touching body ends its contact.
    f.scene.DestroyEntity(ball);
    f.physics.Sync(f.scene);
    CHECK(f.Count(false, false) == 2);
    CHECK(f.physics.Stats().bodies == 1 && f.physics.Stats().contactPairs == 0);
}

TEST_CASE(Physics_QueriesTeleportAndKinematic)
{
    PhysicsFixture f;
    const Entity   ground = f.Ground();
    const Entity   ball   = f.Body("Ball", {0.0f, 3.0f, 0.0f}, BodyType::Static, PhysicsFixture::Sphere(1.0f));
    f.physics.Sync(f.scene);

    auto hit = f.physics.Raycast({0.0f, 10.0f, 0.0f}, {0.0f, -2.0f, 0.0f}, 100.0f);
    CHECK(hit && hit->entity == ball && std::abs(hit->distance - 6.0f) < 1e-3f);
    CHECK(hit && Near(hit->normal, {0.0f, 1.0f, 0.0f}, 1e-3f) && Near(hit->point, {0.0f, 4.0f, 0.0f}, 1e-3f));
    hit = f.physics.Raycast({0.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, ball); // ignored
    CHECK(hit && hit->entity == ground && std::abs(hit->distance - 10.0f) < 1e-3f);
    CHECK(!f.physics.Raycast({0.0f, 10.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 100.0f));
    CHECK(!f.physics.Raycast({0.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 5.0f)); // too short

    const auto cast = f.physics.SphereCast({3.0f, 3.0f, 0.0f}, 0.5f, {-1.0f, 0.0f, 0.0f}, 10.0f);
    CHECK(cast && cast->entity == ball && std::abs(cast->distance - 1.5f) < 1e-2f);
    CHECK(cast && Near(cast->normal, {1.0f, 0.0f, 0.0f}, 1e-2f) && Near(cast->point, {1.0f, 3.0f, 0.0f}, 1e-2f));

    // Moving a static body by hand teleports it.
    f.scene.EditTransform(ball).position = {5.0f, 3.0f, 0.0f};
    f.physics.Sync(f.scene);
    CHECK(!f.physics.Raycast({0.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, ground));
    hit = f.physics.Raycast({5.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f);
    CHECK(hit && hit->entity == ball);

    // A kinematic box moved during simulation pushes a dynamic box out of its way.
    Collider box;
    box.halfExtents = glm::vec3(0.5f);
    const Entity pusher = f.Body("Pusher", {-3.0f, 0.5f, 0.0f}, BodyType::Kinematic, box);
    const Entity crate  = f.Body("Crate", {0.0f, 0.5f, 0.0f}, BodyType::Dynamic, box);
    f.Run(0.5f);
    for (int i = 0; i < 120; ++i) { // 2 m/s along +X for 2 s
        f.scene.EditTransform(pusher).position.x += 2.0f / 60.0f;
        f.physics.Step(f.scene, 1.0f / 60.0f);
    }
    CHECK(std::abs(f.WorldPosition(pusher).x - 1.0f) < 1e-3f);
    CHECK(f.WorldPosition(crate).x > 1.5f);
    CHECK(f.physics.Activity(pusher) == BodyActivity::Kinematic);

    // Removing the collider removes the body.
    f.scene.GetRegistry().Remove<Collider>(crate);
    f.physics.Sync(f.scene);
    CHECK(!f.physics.HasBody(crate) && f.physics.HasBody(pusher));
    f.physics.Reset();
    CHECK(f.physics.Stats().bodies == 0);
    f.physics.Sync(f.scene);
    CHECK(f.physics.Stats().bodies == 3);
}

TEST_CASE(Physics_TriggerScaleAndHierarchy)
{
    PhysicsFixture f;
    f.Ground();
    Collider zone;
    zone.halfExtents = {2.0f, 0.5f, 2.0f};
    zone.trigger     = true;
    const Entity trigger = f.Body("Zone", {0.0f, 3.0f, 0.0f}, BodyType::Static, zone);
    const Entity ball    = f.Body("Ball", {0.0f, 6.0f, 0.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.25f));
    f.Run(3.0f);
    CHECK(std::abs(f.WorldPosition(ball).y - 0.25f) < 0.02f); // fell through the trigger
    CHECK(f.Count(true, true) == 1 && f.Count(false, true) == 1);
    CHECK(f.Count(true, false) == 1); // ground
    // Queries ignore triggers.
    const auto hit = f.physics.Raycast({1.0f, 10.0f, 1.0f}, {0.0f, -1.0f, 0.0f}, 100.0f);
    CHECK(hit && hit->entity != trigger);

    // World scale scales the shape (box per axis, sphere by the largest axis).
    Collider unit;
    unit.halfExtents = glm::vec3(0.5f);
    const Entity parent = f.scene.CreateEntity("Parent");
    f.scene.EditTransform(parent).position = {10.0f, 0.0f, 0.0f};
    f.scene.EditTransform(parent).scale    = glm::vec3(2.0f);
    const Entity box = f.Body("Box", {0.0f, 3.0f, 0.0f}, BodyType::Static, unit, parent); // world (10, 6, 0), 2x2x2
    f.physics.Sync(f.scene);
    auto top = f.physics.Raycast({10.0f, 20.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f);
    CHECK(top && top->entity == box && std::abs(top->point.y - 7.0f) < 1e-3f);
    f.scene.EditTransform(box).scale = {1.0f, 2.0f, 1.0f}; // now 2x4x2
    f.physics.Sync(f.scene);
    top = f.physics.Raycast({10.0f, 20.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f);
    CHECK(top && std::abs(top->point.y - 8.0f) < 1e-3f);

    // A dynamic child of a rotated, translated parent: the local transform is written so that the
    // world transform matches the body; no stale transforms, no teleport feedback.
    const Entity holder = f.scene.CreateEntity("Holder");
    f.scene.EditTransform(holder).position = {-10.0f, 1.0f, 0.0f};
    f.scene.EditTransform(holder).rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const Entity child = f.Body("Child", {0.0f, 4.0f, 2.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.5f), holder);
    f.Run(3.0f);
    CHECK(f.scene.CountStaleTransforms() == 0);
    const glm::vec3 world = f.WorldPosition(child);
    CHECK(Near(world, {-8.0f, 0.5f, 0.0f}, 0.03f)); // local +Z rotated by 90 deg about Y = world +X
    const auto below = f.physics.Raycast(world + glm::vec3(0.0f, 5.0f, 0.0f), {0.0f, -1.0f, 0.0f}, 10.0f);
    CHECK(below && below->entity == child);
}

TEST_CASE(Physics_InvalidScaleDropsBody)
{
    PhysicsFixture f;
    f.Ground();
    const Entity ball = f.Body("Ball", {0.0f, 3.0f, 0.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.5f));
    f.physics.Sync(f.scene);
    CHECK(f.physics.HasBody(ball));

    // Degenerate scales are refused instead of feeding non-finite shape data to Jolt.
    // (Negative scales are a documented limitation: Decompose loses the sign, Scaled() uses abs.)
    f.scene.EditTransform(ball).scale = glm::vec3(0.0f);
    f.physics.Sync(f.scene);
    CHECK(!f.physics.HasBody(ball));
    f.scene.EditTransform(ball).scale = glm::vec3(std::numeric_limits<float>::quiet_NaN());
    f.physics.Sync(f.scene);
    CHECK(!f.physics.HasBody(ball));
    f.scene.EditTransform(ball).scale = glm::vec3(std::numeric_limits<float>::infinity());
    f.physics.Sync(f.scene);
    CHECK(!f.physics.HasBody(ball));

    // A valid scale brings the body back (creation is retried every Sync, like pending meshes).
    f.scene.EditTransform(ball).scale = glm::vec3(1.0f);
    f.physics.Sync(f.scene);
    CHECK(f.physics.HasBody(ball));
    f.Run(2.0f);
    CHECK(std::abs(f.WorldPosition(ball).y - 0.5f) < 0.03f); // falls and rests on the ground
}

TEST_CASE(Physics_LayerMatrixValidation)
{
    PhysicsSettings settings;
    CHECK(settings.LayersCollide(0, 1)); // everything collides by default
    settings.SetLayerCollision(0, 1, false);
    CHECK(!settings.LayersCollide(0, 1) && !settings.LayersCollide(1, 0)); // kept symmetric
    settings.SetLayerCollision(0, 1, true);
    CHECK(settings.LayersCollide(0, 1) && settings.LayersCollide(1, 0));

    // Out-of-range indices are ignored and never report a collision (was an out-of-bounds read).
    const auto before = settings.layerCollision;
    settings.SetLayerCollision(kPhysicsLayers, 0, false);
    settings.SetLayerCollision(0, kPhysicsLayers + 3, false);
    settings.SetLayerCollision(100, 100, false);
    CHECK(settings.layerCollision == before);
    CHECK(!settings.LayersCollide(kPhysicsLayers, 0));
    CHECK(!settings.LayersCollide(0, 100));
}

TEST_CASE(Physics_CharacterWalksClimbsAndJumps)
{
    PhysicsFixture f;
    f.Ground();
    Collider stepBox;
    stepBox.halfExtents = {1.0f, 0.1f, 2.0f}; // 20 cm step at x = 2..4
    f.Body("Step", {3.0f, 0.1f, 0.0f}, BodyType::Static, stepBox);
    Collider wall;
    wall.halfExtents = {0.2f, 2.0f, 2.0f};
    f.Body("Wall", {7.0f, 2.0f, 0.0f}, BodyType::Static, wall);

    const Entity player = f.scene.CreateEntity("Player");
    f.scene.EditTransform(player).position = {0.0f, 0.05f, 0.0f};
    f.scene.GetRegistry().Emplace<CharacterController>(player);
    f.Run(0.5f);
    auto state = f.physics.GetCharacterState(player);
    CHECK(state && state->onGround);
    CHECK(f.physics.Activity(player) == BodyActivity::Character);
    CHECK(std::abs(f.WorldPosition(player).y) < 0.05f);

    // Walk onto the step.
    f.physics.SetCharacterInput(player, {2.0f, 0.0f, 0.0f}, false);
    f.Run(1.5f);
    CHECK(f.WorldPosition(player).x > 2.5f);
    CHECK(std::abs(f.WorldPosition(player).y - 0.2f) < 0.05f);

    // Keep walking: stops at the wall (radius 0.3 + wall half width 0.2).
    f.Run(3.0f);
    CHECK(f.WorldPosition(player).x < 6.55f && f.WorldPosition(player).x > 6.3f);

    // Jump: leaves the ground, lands again.
    f.physics.SetCharacterInput(player, glm::vec3(0.0f), true);
    f.Run(0.25f);
    state = f.physics.GetCharacterState(player);
    CHECK(state && !state->onGround && f.WorldPosition(player).y > 0.5f);
    f.Run(2.0f);
    state = f.physics.GetCharacterState(player);
    CHECK(state && state->onGround && std::abs(f.WorldPosition(player).y) < 0.05f);

    // Teleport by hand, then removal.
    f.scene.EditTransform(player).position = {-5.0f, 1.0f, 0.0f};
    f.Run(1.0f);
    CHECK(Near(f.WorldPosition(player), {-5.0f, 0.0f, 0.0f}, 0.05f));
    f.scene.GetRegistry().Remove<CharacterController>(player);
    f.physics.Sync(f.scene);
    CHECK(!f.physics.HasBody(player) && f.physics.Stats().characters == 0);
}

// A jump (1.25 m high) that ends just below an edge still gets onto it, from every side of a turning box; what is higher
// than the jump and a step is not climbed.
TEST_CASE(Physics_CharacterJumpsOntoEdges)
{
    const auto jump = [](float height, float angle, float stepHeight = 0.35f) {
        PhysicsFixture f;
        f.Ground();
        Collider box;
        box.halfExtents   = {0.5f, 0.5f, 0.5f};
        const Entity cube = f.Body("Cube", {0.0f, height - 0.5f, 0.0f}, BodyType::Kinematic, box);
        const Entity e    = f.scene.CreateEntity("Figure");
        f.scene.EditTransform(e).position = {0.1f, 0.02f, 1.3f};
        f.scene.GetRegistry().Emplace<CharacterController>(e, CharacterController{.stepHeight = stepHeight});
        f.Run(0.1f);
        bool stood = false;
        for (int i = 0; i < 180; ++i) { // walks against it, one jump, walks on
            f.scene.EditTransform(cube).rotation = glm::angleAxis(glm::radians(angle + 0.75f * static_cast<float>(i)), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 at = f.WorldPosition(e);
            const glm::vec3 to{-at.x, 0.0f, -at.z};
            f.physics.SetCharacterInput(e, glm::length(to) > 0.05f ? glm::normalize(to) * 3.0f : glm::vec3(0.0f), i == 60);
            f.Run(1.1f / 60.0f);
            const auto state = f.physics.GetCharacterState(e);
            stood |= state && state->onGround && std::abs(f.WorldPosition(e).y - height) < 0.05f;
        }
        return stood;
    };
    int stood = 0;
    for (int i = 0; i < 12; ++i)
        stood += jump(1.5f, 7.5f * static_cast<float>(i)) ? 1 : 0; // the basic template's cube
    CHECK(stood == 12);
    CHECK(!jump(1.8f, 0.0f) && !jump(1.8f, 30.0f));
    CHECK(!jump(1.5f, 0.0f, 0.0f)); // without steps

    // A long fall along a wall is not stopped by a ledge; a figure that stays in its plane does not step out of it.
    PhysicsFixture f;
    f.Ground();
    Collider box;
    box.halfExtents = {0.5f, 0.5f, 0.5f};
    f.Body("Ledge", {1.0f, 4.0f, 0.0f}, BodyType::Static, box);
    f.Body("Beside", {10.0f, 0.5f, 0.81f}, BodyType::Static, box); // 1 m high, its side just outside the plane
    const auto figure = [&](glm::vec3 at, bool keepInPlane) {
        const Entity e = f.scene.CreateEntity("Figure");
        f.scene.EditTransform(e).position = at;
        f.scene.GetRegistry().Emplace<CharacterController>(e, CharacterController{.keepInPlane = keepInPlane});
        return e;
    };
    const Entity falling = figure({0.15f, 12.0f, 0.0f}, false), flat = figure({10.0f, 0.02f, 0.0f}, true);
    f.Run(0.1f);
    float highest = 0.0f;
    for (int i = 0; i < 180; ++i) {
        f.physics.SetCharacterInput(falling, {3.0f, 0.0f, 0.0f}, false);
        f.physics.SetCharacterInput(flat, {0.0f, 0.0f, 3.0f}, i == 10);
        f.Run(1.1f / 60.0f);
        const auto state = f.physics.GetCharacterState(flat);
        highest          = state && state->onGround ? std::max(highest, f.WorldPosition(flat).y) : highest;
    }
    CHECK(f.WorldPosition(falling).y < 0.1f);
    CHECK(highest < 0.1f && std::abs(f.WorldPosition(flat).z) < 1e-3f);
}

// Between two steps a script moves, tilts or removes something that is in motion: showing the motion must not undo that.
TEST_CASE(Physics_InterpolationKeepsWhatScriptsDo)
{
    PhysicsFixture f;
    Registry&      r    = f.scene.GetRegistry();
    const Entity   ball = f.Body("Ball", {0.0f, 50.0f, 0.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.5f));
    const Entity   gone = f.Body("Gone", {5.0f, 50.0f, 0.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.5f));
    const auto     character = [&](float x) {
        const Entity e = f.scene.CreateEntity("Character");
        f.scene.EditTransform(e).position = {x, 50.0f, 0.0f};
        r.Emplace<CharacterController>(e);
        return e;
    };
    const Entity walker = character(10.0f), body = character(15.0f);
    f.Run(0.2f);
    f.scene.EditTransform(ball).position   = {0.0f, 10.0f, 3.0f};
    f.scene.EditTransform(walker).position = {10.0f, 10.0f, 3.0f};
    const glm::quat tilt = glm::angleAxis(0.3f, glm::vec3(1.0f, 0.0f, 0.0f));
    r.Remove<CharacterController>(body);
    f.scene.EditTransform(body).rotation = tilt;
    f.scene.DestroyEntity(gone);
    f.physics.Interpolate(f.scene, 0.5f);
    CHECK(Near(f.WorldPosition(ball), {0.0f, 10.0f, 3.0f}, 1e-4f) && Near(f.WorldPosition(walker), {10.0f, 10.0f, 3.0f}, 1e-4f));
    CHECK(std::abs(glm::dot(f.scene.GetTransform(body).rotation, tilt)) > 0.9999f);
    f.physics.Step(f.scene, 1.0f / 60.0f);
    f.physics.Interpolate(f.scene, 0.5f);
    CHECK(Near(f.WorldPosition(ball), {0.0f, 10.0f, 3.0f}, 0.2f) && Near(f.WorldPosition(walker), {10.0f, 10.0f, 3.0f}, 0.2f));
}

TEST_CASE(Physics_InterpolationAndContinuousCollision)
{
    PhysicsFixture f;
    f.Ground();
    const Entity ball = f.Body("Ball", {0.0f, 5.0f, 0.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.5f));
    f.Run(0.5f);
    const float before = f.WorldPosition(ball).y;
    f.physics.Step(f.scene, 1.0f / 60.0f);
    const float after = f.WorldPosition(ball).y;
    CHECK(after < before);
    f.physics.Interpolate(f.scene, 0.5f); // shown halfway between the last two steps
    CHECK(std::abs(f.WorldPosition(ball).y - 0.5f * (before + after)) < 1e-4f);
    CHECK(f.scene.CountStaleTransforms() == 0);
    // The interpolated pose is no teleport: the next step continues from the simulation.
    f.physics.Step(f.scene, 1.0f / 60.0f);
    CHECK(f.WorldPosition(ball).y < after && f.physics.LinearVelocity(ball).y < -4.0f);
    f.physics.Interpolate(f.scene, 1.0f);
    // Falls asleep while shown between two steps: the next Interpolate shows the final pose.
    for (int i = 0; i < 300; ++i) {
        f.physics.Step(f.scene, 1.0f / 60.0f);
        f.physics.Interpolate(f.scene, 0.3f);
    }
    CHECK(f.physics.Activity(ball) == BodyActivity::Sleeping);
    CHECK(std::abs(f.WorldPosition(ball).y - 0.5f) < 0.03f);
    f.physics.settings.interpolate = false;
    f.physics.Interpolate(f.scene, 0.3f);
    CHECK(std::abs(f.WorldPosition(ball).y - 0.5f) < 0.03f);

    // A fast bullet against a thin wall (5 m per step, never inside it at a step): discrete
    // tunnels, continuous stops.
    Collider wall;
    wall.halfExtents = {0.05f, 2.0f, 2.0f};
    f.Body("Wall", {10.0f, 2.0f, 0.0f}, BodyType::Static, wall);
    const auto shoot = [&](bool continuous, float z) {
        const Entity bullet = f.Body("Bullet", {4.3f, 2.0f, z}, BodyType::Dynamic, PhysicsFixture::Sphere(0.1f));
        auto&        body   = f.scene.GetRegistry().Get<RigidBody>(bullet);
        body.gravityFactor  = 0.0f;
        body.continuous     = continuous;
        f.physics.Sync(f.scene);
        f.physics.SetLinearVelocity(bullet, {300.0f, 0.0f, 0.0f});
        f.Run(0.1f);
        return f.WorldPosition(bullet).x;
    };
    CHECK(shoot(false, -1.0f) > 10.5f);
    CHECK(shoot(true, 1.0f) < 10.0f);
}

TEST_CASE(Physics_LayersAndDynamicHierarchy)
{
    PhysicsFixture f;
    const Entity ground = f.Ground();
    Collider     sphere = PhysicsFixture::Sphere(0.5f);
    sphere.layer        = 1;
    const Entity ghost  = f.Body("Ghost", {0.0f, 2.0f, 0.0f}, BodyType::Dynamic, sphere);
    const Entity solid  = f.Body("Solid", {3.0f, 2.0f, 0.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.5f));
    f.physics.settings.SetLayerCollision(0, 1, false);
    CHECK(!f.physics.settings.LayersCollide(1, 0) && f.physics.settings.LayersCollide(1, 1));
    f.Run(1.5f);
    CHECK(f.WorldPosition(ghost).y < -2.0f); // fell through the ground (layer 0)
    CHECK(std::abs(f.WorldPosition(solid).y - 0.5f) < 0.03f);
    CHECK(f.Count(true, false) == 1); // only the solid ball touched the ground

    // Raycast layer mask: layer 0 excluded -> misses the ground.
    const auto hit = f.physics.Raycast({3.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 20.0f, NullEntity, 0xFFFE);
    CHECK(!hit);
    const auto all = f.physics.Raycast({-3.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 20.0f);
    CHECK(all && all->entity == ground);

    // Dynamic child of a dynamic parent: both simulated; the child's local transform is written
    // against the parent's new pose, so its world pose matches its body.
    Collider box;
    box.halfExtents     = {0.5f, 0.5f, 0.5f};
    const Entity parent = f.Body("Parent", {-4.0f, 3.0f, 0.0f}, BodyType::Dynamic, box);
    f.scene.EditTransform(parent).rotation = glm::angleAxis(0.3f, glm::vec3(0.0f, 1.0f, 0.0f));
    const Entity child = f.Body("Child", {2.0f, 1.0f, 0.0f}, BodyType::Dynamic, PhysicsFixture::Sphere(0.4f), parent);
    f.Run(0.3f);
    for (int i = 0; i < 3; ++i)
        f.physics.Interpolate(f.scene, 0.25f * static_cast<float>(i + 1));
    f.Run(3.0f);
    CHECK(f.scene.CountStaleTransforms() == 0);
    const glm::vec3 c    = f.WorldPosition(child);
    const auto      down = f.physics.Raycast(c + glm::vec3(0.0f, 3.0f, 0.0f), {0.0f, -1.0f, 0.0f}, 10.0f, parent);
    CHECK(down && down->entity == child && std::abs(down->point.y - (c.y + 0.4f)) < 0.01f);
    CHECK(std::abs(c.y - 0.4f) < 0.03f && std::abs(f.WorldPosition(parent).y - 0.5f) < 0.03f);
}

TEST_CASE(Physics_CharacterContactEvents)
{
    PhysicsFixture f;
    const Entity ground = f.Ground();
    Collider     zone;
    zone.halfExtents  = {0.5f, 1.0f, 1.0f};
    zone.trigger      = true;
    const Entity trigger = f.Body("Zone", {2.0f, 1.0f, 0.0f}, BodyType::Static, zone);
    Collider wall;
    wall.halfExtents = {0.2f, 2.0f, 2.0f};
    const Entity blocker = f.Body("Wall", {5.0f, 2.0f, 0.0f}, BodyType::Static, wall);

    const Entity player = f.scene.CreateEntity("Player");
    f.scene.EditTransform(player).position = {0.0f, 0.05f, 0.0f};
    f.scene.GetRegistry().Emplace<CharacterController>(player);
    const auto count = [&](Entity other, bool begin, bool isTrigger) {
        return std::count_if(f.events.begin(), f.events.end(), [&](const CollisionEvent& e) {
            return e.a == player && e.b == other && e.begin == begin && e.trigger == isTrigger;
        });
    };
    f.Run(1.0f);
    CHECK(count(ground, true, false) == 1); // standing: one Begin, no flicker
    CHECK(count(ground, false, false) == 0);

    f.physics.SetCharacterInput(player, {2.0f, 0.0f, 0.0f}, false);
    f.Run(1.2f); // x ~ 2.4: inside the trigger
    CHECK(count(trigger, true, true) == 1);
    f.Run(2.0f); // through the trigger, against the wall
    CHECK(count(trigger, false, true) == 1);
    CHECK(count(blocker, true, false) == 1);
    CHECK(count(ground, false, false) == 0);

    // Removing the character ends its contacts.
    f.scene.GetRegistry().Remove<CharacterController>(player);
    f.physics.Sync(f.scene);
    CHECK(count(ground, false, false) == 1 && count(blocker, false, false) == 1);
}

TEST_CASE(SceneSerializer_PhysicsComponents)
{
    Scene        scene;
    const Entity e = scene.CreateEntity("Body");
    Registry&    r = scene.GetRegistry();
    r.Emplace<RigidBody>(e, RigidBody{.type = BodyType::Kinematic, .mass = 3.0f, .linearDamping = 0.2f,
                                      .angularDamping = 0.3f, .gravityFactor = 0.5f, .allowSleeping = false,
                                      .continuous = true});
    Collider c;
    c.shape       = ColliderShape::Capsule;
    c.halfExtents = {1.0f, 2.0f, 3.0f};
    c.radius      = 0.7f;
    c.halfHeight  = 1.1f;
    c.center      = {0.0f, 0.5f, 0.0f};
    c.friction    = 0.9f;
    c.restitution = 0.4f;
    c.trigger     = true;
    c.layer       = 5;
    r.Emplace<Collider>(e, c);
    r.Emplace<CharacterController>(e, CharacterController{.radius = 0.4f, .height = 2.0f, .maxSlope = 0.5f,
                                                          .stepHeight = 0.25f, .jumpSpeed = 6.0f});

    const std::string   snapshot = SnapshotEntities(scene, std::span(&e, 1));
    const auto          copies   = RestoreEntities(scene, snapshot, RestoreMode::Duplicate);
    CHECK(copies.size() == 1);
    if (copies.size() == 1) {
        const Entity copy = copies[0];
        CHECK(r.Has<RigidBody>(copy) && r.Get<RigidBody>(copy) == r.Get<RigidBody>(e));
        CHECK(r.Has<Collider>(copy) && r.Get<Collider>(copy) == c);
        CHECK(r.Has<CharacterController>(copy) && r.Get<CharacterController>(copy) == r.Get<CharacterController>(e));
    }

    // Entity state (undo): removing components is restored too.
    const std::string state = SnapshotEntityState(scene, e);
    r.Remove<Collider>(e);
    r.Get<RigidBody>(e).mass = 9.0f;
    ApplyEntityState(scene, e, state);
    CHECK(r.Has<Collider>(e) && r.Get<Collider>(e) == c && r.Get<RigidBody>(e).mass == 3.0f);
}

TEST_CASE(SceneSerializer_EntityStateDiff)
{
    // Multi-editing: only what changed on one entity is applied to another.
    Scene        scene;
    Registry&    r = scene.GetRegistry();
    const Entity a = scene.CreateEntity("A");
    const Entity b = scene.CreateEntity("B");
    scene.EditTransform(a).position = {1.0f, 2.0f, 3.0f};
    scene.EditTransform(b).position = {7.0f, 8.0f, 9.0f};
    r.Emplace<Light>(a, Light{.intensity = 5.0f});
    r.Emplace<Collider>(a);
    r.Emplace<Collider>(b, Collider{.friction = 0.9f});
    r.Emplace<RigidBody>(b, RigidBody{.mass = 4.0f});

    const std::string before = SnapshotEntityState(scene, a);
    scene.EditTransform(a).position.x = 5.0f;   // one vector element
    r.Get<Collider>(a).restitution    = 0.5f;   // one field of a shared component
    r.Remove<Light>(a);                         // removed
    r.Emplace<CharacterController>(a);          // added
    r.Get<Name>(a).value = "Renamed";           // identity: not shared
    const std::string after = SnapshotEntityState(scene, a);

    CHECK(ApplyEntityStateDiff(scene, b, before, after));
    CHECK(scene.GetTransform(b).position == glm::vec3(5.0f, 8.0f, 9.0f));
    CHECK(r.Get<Collider>(b).restitution == 0.5f && r.Get<Collider>(b).friction == 0.9f);
    CHECK(r.Has<CharacterController>(b) && !r.Has<Light>(b) && r.Get<RigidBody>(b).mass == 4.0f);
    CHECK(r.Get<Name>(b).value == "B");
    CHECK(!ApplyEntityStateDiff(scene, b, before, after)); // idempotent
}

TEST_CASE(RangeAllocator_BestFitMergeGrow)
{
    RangeAllocator ranges(100);
    const auto a = ranges.Allocate(30);
    const auto b = ranges.Allocate(30);
    const auto c = ranges.Allocate(30);
    CHECK(a == 0u && b == 30u && c == 60u && ranges.Used() == 90);
    CHECK(!ranges.Allocate(11).has_value() && ranges.LargestFree() == 10);

    // Freeing the middle leaves a hole that is reused; freeing the neighbors merges everything.
    ranges.Free(*b, 30);
    CHECK(ranges.Allocate(20) == 30u); // [30, 50) from the hole, [50, 60) left
    CHECK(ranges.FreeBlocks() == 2);
    ranges.Free(30, 20);
    ranges.Free(*a, 30);
    CHECK(ranges.FreeBlocks() == 2 && ranges.LargestFree() == 60); // [0, 60) + [90, 100)
    ranges.Free(*c, 30);
    CHECK(ranges.FreeBlocks() == 1 && ranges.LargestFree() == 100 && ranges.Used() == 0);

    // Growing appends free space and merges with a free tail.
    CHECK(ranges.Allocate(100) == 0u && !ranges.Allocate(1).has_value());
    ranges.Grow(150);
    CHECK(ranges.Capacity() == 150 && ranges.Used() == 100 && ranges.Allocate(50) == 100u);
    ranges.Free(0, 100);
    ranges.Grow(200);
    CHECK(ranges.FreeBlocks() == 2 && ranges.LargestFree() == 100); // [0, 100) and [150, 200)
    CHECK(!ranges.Allocate(0).has_value());

    // Best fit: a small range goes into the smallest hole, so the large hole stays whole (first
    // fit would cut it and a later large range would no longer fit).
    RangeAllocator pool(100);
    const auto big = pool.Allocate(60), small = pool.Allocate(30);
    CHECK(big == 0u && small == 60u); // [90, 100) free
    pool.Free(*big, 60);              // [0, 60) free too
    CHECK(pool.Allocate(5) == 90u);
    CHECK(pool.Allocate(60) == 0u);
}

// --- Texture cooking ---------------------------------------------------------------------------

namespace {
std::vector<std::byte> EncodePng(const std::vector<std::uint8_t>& rgba, int w, int h)
{
    std::vector<std::byte> png;
    stbi_write_png_to_func(
        [](void* context, void* data, int size) {
            auto* out = static_cast<std::vector<std::byte>*>(context);
            const auto* p = static_cast<const std::byte*>(data);
            out->insert(out->end(), p, p + size);
        },
        &png, w, h, 4, rgba.data(), w * 4);
    return png;
}

double MeanError(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, int channels)
{
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (static_cast<int>(i % 4) < channels)
            sum += std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
    return sum / static_cast<double>(a.size() / 4 * static_cast<std::size_t>(channels));
}
} // namespace

TEST_CASE(TextureCooker_Bc7Bc5MipsKtx2AndCache)
{
    constexpr int W = 64, H = 48; // not square, not a multiple of 4 at the lower levels
    std::vector<std::uint8_t> color(W * H * 4), normal(W * H * 4);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            std::uint8_t* c = &color[(y * W + x) * 4];
            c[0] = static_cast<std::uint8_t>(x * 4);
            c[1] = static_cast<std::uint8_t>(y * 5);
            c[2] = static_cast<std::uint8_t>(((x / 8 + y / 8) & 1) ? 200 : 40);
            c[3] = 255;
            // Gentle bumps: unit normals in [0, 1] encoding.
            const glm::vec3 n = glm::normalize(glm::vec3(std::sin(x * 0.3f) * 0.4f, std::cos(y * 0.25f) * 0.4f, 1.0f));
            std::uint8_t* p = &normal[(y * W + x) * 4];
            p[0] = static_cast<std::uint8_t>((n.x * 0.5f + 0.5f) * 255.0f + 0.5f);
            p[1] = static_cast<std::uint8_t>((n.y * 0.5f + 0.5f) * 255.0f + 0.5f);
            p[2] = static_cast<std::uint8_t>((n.z * 0.5f + 0.5f) * 255.0f + 0.5f);
            p[3] = 255;
        }
    const std::vector<std::byte> colorPng = EncodePng(color, W, H), normalPng = EncodePng(normal, W, H);

    const fs::path cache = fs::temp_directory_path() / "ungine_texture_cache_test";
    fs::remove_all(cache);
    const TextureCookSettings settings{.compress = true, .cacheDirectory = cache, .quality = 0};

    // Color: BC7 sRGB with a full mip chain, close to the source.
    const CookResult first = CookTexture(colorPng, TextureKind::Color, settings);
    CHECK(first.image && !first.cacheHit);
    const TextureImage& img = *first.image;
    CHECK(img.format == VK_FORMAT_BC7_SRGB_BLOCK && img.width == W && img.height == H);
    CHECK(img.levels.size() == 7); // 64x48 ... 1x1
    for (std::size_t i = 0; i < img.levels.size(); ++i) {
        CHECK(img.levels[i].offset % 16 == 0);
        CHECK(img.levels[i].size == LevelBytes(img.format, img.levels[i].width, img.levels[i].height));
    }
    CHECK(img.levels[6].width == 1 && img.levels[6].height == 1 && img.levels[3].width == 8 && img.levels[3].height == 6);
    CHECK(MeanError(DecodeLevel(img, 0), color, 4) < 4.0);

    // Second cook of the same bytes: from the cache, identical data.
    const CookResult second = CookTexture(colorPng, TextureKind::Color, settings);
    CHECK(second.cacheHit && second.image->data == img.data && second.image->format == img.format);
    // The kind is part of the key.
    CHECK(!CookTexture(colorPng, TextureKind::Linear, settings).cacheHit);

    // Normal map: BC5 (X, Y), mips renormalized.
    const CookResult nrm = CookTexture(normalPng, TextureKind::Normal, settings);
    CHECK(nrm.image->format == VK_FORMAT_BC5_UNORM_BLOCK && nrm.image->levels.size() == 7);
    CHECK(MeanError(DecodeLevel(*nrm.image, 0), normal, 2) < 2.0);

    // Wider than graphics cards take: used smaller. Damaged headers that promise too much are refused before the memory is asked for.
    {
        const CookResult wide = CookTexture(EncodePng(std::vector<std::uint8_t>(40000 * 4, 200), 40000, 1), TextureKind::Color,
                                            {.compress = false, .cacheDirectory = {}, .quality = 0});
        CHECK(wide.image && wide.image->width == 10000 && wide.image->height == 1);
        std::string bmp("BM", 2); // 30000 x 30000 pixels, none of them there
        const auto  put = [&](std::uint32_t value, int bytes) {
            for (int i = 0; i < bytes; ++i)
                bmp += static_cast<char>((value >> (8 * i)) & 255u);
        };
        put(54, 4), put(0, 4), put(54, 4), put(40, 4), put(30000, 4), put(30000, 4), put(1, 2), put(24, 2), put(0, 4);
        put(0, 4), put(0, 4), put(0, 4), put(0, 4), put(0, 4);
        std::string why;
        try {
            (void)CookTexture(std::as_bytes(std::span(bmp.data(), bmp.size())), TextureKind::Color, settings);
        } catch (const std::exception& e) {
            why = e.what();
        }
        CHECK(why.find("30000x30000") != std::string::npos);
    }

    // KTX2 round trip, and KTX2 as a source is taken as it is.
    const std::vector<std::byte> ktx = WriteKtx2(img);
    CHECK(IsKtx2(ktx) && !IsKtx2(colorPng));
    const TextureImage back = ReadKtx2(ktx);
    CHECK(back.format == img.format && back.levels.size() == img.levels.size() && back.data == img.data);
    const CookResult fromKtx = CookTexture(ktx, TextureKind::Color, settings);
    CHECK(fromKtx.image->data == img.data);

    // Without compression: RGBA8 with CPU mips; a BC7 KTX2 source is decompressed.
    const TextureCookSettings plain{.compress = false, .cacheDirectory = {}, .quality = 0};
    const CookResult rgba = CookTexture(colorPng, TextureKind::Color, plain);
    CHECK(rgba.image->format == VK_FORMAT_R8G8B8A8_SRGB && rgba.image->levels.size() == 7);
    CHECK(DecodeLevel(*rgba.image, 0) == color);
    CHECK(CookTexture(ktx, TextureKind::Color, plain).image->format == VK_FORMAT_R8G8B8A8_SRGB);

    // Broken input throws.
    bool threw = false;
    try {
        const std::vector<std::byte> junk(100, std::byte{7});
        (void)CookTexture(junk, TextureKind::Color, settings);
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
    std::vector<std::byte> truncated(ktx.begin(), ktx.begin() + 90);
    threw = false;
    try {
        (void)ReadKtx2(truncated);
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
    fs::remove_all(cache);
}

namespace {
double SurfaceArea(const ModelData& data, const Submesh& sm, std::uint32_t firstIndex, std::uint32_t indexCount)
{
    double area = 0.0;
    for (std::uint32_t i = 0; i + 2 < indexCount; i += 3) {
        const auto p = [&](std::uint32_t k) {
            return data.vertices[static_cast<std::size_t>(sm.vertexOffset) + data.indices[firstIndex + i + k]].position;
        };
        area += 0.5 * static_cast<double>(glm::length(glm::cross(p(1) - p(0), p(2) - p(0))));
    }
    return area;
}
} // namespace

// Clusters of large meshes: together exactly the level's triangles, boxes that contain them, and cones
// that never call a cluster back-facing that shows a camera one of its triangles.
TEST_CASE(MeshOptimizer_Clusters)
{
    const auto triangles = [](const ModelData& d, const SubmeshLod& lod) {
        std::vector<std::array<std::uint32_t, 3>> out;
        for (std::uint32_t i = 0; i < lod.indexCount; i += 3) {
            std::array<std::uint32_t, 3> t{d.indices[lod.firstIndex + i], d.indices[lod.firstIndex + i + 1],
                                           d.indices[lod.firstIndex + i + 2]};
            std::ranges::rotate(t, std::ranges::min_element(t)); // the winding stays
            out.push_back(t);
        }
        std::ranges::sort(out);
        return out;
    };
    ModelData whole = MakeCapsule("Ball", 1.0f, 0.5f, MaterialData{}, 96, 48);
    ModelData data  = whole;
    (void)OptimizeMeshes(whole, {.clusters = false});
    (void)OptimizeMeshes(data, {});
    CHECK(whole.clusters.empty() && !data.clusters.empty());
    const Submesh &a = whole.meshes[0].submeshes[0], &b = data.meshes[0].submeshes[0];
    CHECK(a.lodCount == b.lodCount);

    std::uint32_t clustered = 0, contained = 0, corners = 0, backFacing = 0, wrong = 0;
    for (std::uint32_t l = 0; l < b.lodCount; ++l) {
        const SubmeshLod& lod = b.lods[l];
        CHECK(triangles(whole, a.lods[l]) == triangles(data, lod));
        CHECK((lod.clusterCount > 0) == (lod.indexCount / 3 >= kMinClusterTriangles));
        std::uint32_t next = 0;
        for (std::uint32_t c = 0; c < lod.clusterCount; ++c) {
            const MeshCluster& cluster = data.clusters[lod.firstCluster + c];
            CHECK(cluster.FirstTriangle() == next && cluster.TriangleCount() <= kMaxClusterTriangles);
            next += cluster.TriangleCount();
            const auto position = [&](std::uint32_t corner) {
                return data.vertices[data.indices[lod.firstIndex + cluster.FirstTriangle() * 3 + corner] +
                                     static_cast<std::uint32_t>(b.vertexOffset)].position;
            };
            for (std::uint32_t i = 0; i < cluster.TriangleCount() * 3; ++i) {
                ++corners;
                contained += glm::all(glm::lessThanEqual(glm::abs(position(i) - cluster.center), cluster.extent + 1e-6f)) ? 1u : 0u;
            }
            // The test of cluster_cull.comp.
            const auto      snorm = [&](int byte) { return static_cast<float>(static_cast<std::int8_t>(cluster.cone >> (byte * 8))) / 127.0f; };
            const glm::vec3 axis{snorm(0), snorm(1), snorm(2)};
            for (int view = 0; view < 64 && snorm(3) < 1.0f; ++view) {
                const float     yaw = static_cast<float>(view) * 2.4f, y = static_cast<float>(view % 9) / 4.0f - 1.0f;
                const glm::vec3 camera = glm::vec3(std::cos(yaw), y, std::sin(yaw)) * (1.2f + static_cast<float>(view % 5));
                const glm::vec3 toCluster = cluster.center - camera;
                if (glm::dot(toCluster, axis) < snorm(3) * glm::length(toCluster) + glm::length(cluster.extent))
                    continue;
                ++backFacing;
                for (std::uint32_t i = 0; i < cluster.TriangleCount() * 3; i += 3) {
                    const glm::vec3 p = position(i), n = glm::cross(position(i + 1) - p, position(i + 2) - p);
                    wrong += glm::dot(n, camera - p) > 1e-6f ? 1u : 0u;
                }
            }
        }
        clustered += lod.clusterCount;
        CHECK(lod.clusterCount == 0 || next * 3 == lod.indexCount);
    }
    std::printf("  %u clusters, %u back-facing views\n", clustered, backFacing);
    CHECK(clustered == data.clusters.size() && contained == corners && wrong == 0);
    CHECK(backFacing > clustered); // the cones are worth testing

    // Moving bounds and small meshes: none.
    ModelData skinned = MakeCapsule("Skinned", 1.0f, 0.0f, MaterialData{}, 96, 48);
    skinned.skinInfluences.resize(skinned.vertices.size(), VertexSkinInfluence{.joints = {}, .weights = {1.0f, 0.0f, 0.0f, 0.0f}});
    (void)OptimizeMeshes(skinned, {});
    CHECK(skinned.clusters.empty() && skinned.meshes[0].submeshes[0].lods[0].clusterCount == 0);
    ModelData box = MakeBox("Box", 1.0f, MaterialData{});
    (void)OptimizeMeshes(box, {});
    CHECK(box.clusters.empty());
    // Vertices without usable bounds: drawn as a whole.
    ModelData broken = MakeCapsule("Broken", 1.0f, 0.0f, MaterialData{}, 96, 48);
    broken.vertices[broken.indices[0]].position.x = std::numeric_limits<float>::quiet_NaN();
    BuildMeshClusters(broken);
    CHECK(broken.clusters.empty() && broken.meshes[0].submeshes[0].lods[0].clusterCount == 0);
}

TEST_CASE(MeshOptimizer_LodChainAndReordering)
{
    ModelData       data     = MakeCapsule("Ball", 1.0f, 0.0f, MaterialData{}, 96, 48);
    const ModelData original = data;
    const Submesh   before   = data.meshes[0].submeshes[0];
    const double    area     = SurfaceArea(original, before, before.firstIndex, before.indexCount);

    const MeshOptimizeStats stats = OptimizeMeshes(data, {});
    const Submesh&          sm    = data.meshes[0].submeshes[0];
    CHECK(stats.submeshes == 1 && stats.reorderedMeshes == 1);
    CHECK(sm.lodCount == 4 && stats.lodLevels == 3);
    CHECK(sm.lods[0].firstIndex == sm.firstIndex && sm.lods[0].indexCount == sm.indexCount && sm.lods[0].error == 0.0f);
    // LOD 0: same triangles (reordered), same surface.
    CHECK(sm.indexCount == before.indexCount);
    CHECK(std::abs(SurfaceArea(data, sm, sm.firstIndex, sm.indexCount) - area) < area * 1e-5);
    std::uint32_t vertexCount = 0;
    for (std::uint32_t i = 0; i < before.indexCount; ++i)
        vertexCount = std::max(vertexCount, original.indices[before.firstIndex + i] + 1);
    for (std::uint32_t l = 1; l < sm.lodCount; ++l) {
        const SubmeshLod& lod = sm.lods[l];
        CHECK(lod.indexCount > 0 && lod.indexCount % 3 == 0 && lod.indexCount < sm.lods[l - 1].indexCount);
        CHECK(lod.error >= sm.lods[l - 1].error && lod.error < 0.1f); // absolute (object space), radius 1
        CHECK(std::uint64_t{lod.firstIndex} + lod.indexCount <= data.indices.size());
        bool inRange = true;
        for (std::uint32_t i = 0; i < lod.indexCount; ++i)
            inRange = inRange && data.indices[lod.firstIndex + i] < vertexCount;
        CHECK(inRange);
        // A coarser sphere, but still the sphere.
        CHECK(std::abs(SurfaceArea(data, sm, lod.firstIndex, lod.indexCount) - area) < area * 0.08);
    }
    CHECK(sm.lods[3].indexCount < before.indexCount / 4);

    // Submeshes sharing their vertices keep the vertex order (only indices are optimized).
    ModelData shared = MakeCapsule("Pair", 0.5f, 0.5f, MaterialData{}, 16, 8);
    shared.meshes[0].submeshes.push_back(shared.meshes[0].submeshes[0]);
    std::vector<glm::vec3> positions;
    for (const Vertex& v : shared.vertices)
        positions.push_back(v.position);
    const MeshOptimizeStats sharedStats = OptimizeMeshes(shared, {.lodCount = 1});
    CHECK(sharedStats.reorderedMeshes == 0 && sharedStats.lodLevels == 0);
    bool same = true;
    for (std::size_t i = 0; i < positions.size(); ++i)
        same = same && shared.vertices[i].position == positions[i];
    CHECK(same);

    // Small meshes get no LODs; everything off leaves the data untouched.
    ModelData box = MakeBox("Box", 1.0f, MaterialData{});
    CHECK(OptimizeMeshes(box, {}).lodLevels == 0 && box.meshes[0].submeshes[0].lodCount == 1);
    ModelData untouched = MakeCapsule("Ball", 1.0f, 0.0f, MaterialData{}, 32, 16);
    const std::vector<std::uint32_t> indices = untouched.indices;
    (void)OptimizeMeshes(untouched, {.optimize = false, .lodCount = 1});
    CHECK(untouched.indices == indices);

    // Skin influences move with their vertices (the reorder used to leave them behind: a skinned
    // Fox exploded). Each vertex's joint index encodes its original position.
    ModelData skinned = MakeCapsule("Skinned", 1.0f, 0.0f, MaterialData{}, 32, 16);
    std::vector<glm::vec3> skinnedPositions;
    for (std::size_t i = 0; i < skinned.vertices.size(); ++i) {
        skinnedPositions.push_back(skinned.vertices[i].position);
        skinned.skinInfluences.push_back(VertexSkinInfluence{
            .joints = glm::u16vec4(static_cast<std::uint16_t>(i), 0, 0, 0), .weights = {1.0f, 0.0f, 0.0f, 0.0f}});
    }
    CHECK(OptimizeMeshes(skinned, {.lodCount = 1}).reorderedMeshes == 1);
    bool followed = skinned.skinInfluences.size() == skinned.vertices.size(), moved = false;
    for (const std::uint32_t index : skinned.indices) {
        const std::uint16_t source = skinned.skinInfluences[index].joints.x;
        followed = followed && source < skinnedPositions.size() &&
                   skinnedPositions[source] == skinned.vertices[index].position;
        moved = moved || source != index;
    }
    CHECK(followed && moved);
}

TEST_CASE(ShaderHotReload_CompileDebounceAndErrors)
{
    ShaderHotReload reload;
    if (!reload.Available()) {
        std::puts("  (no shader compiler: skipped)");
        return;
    }
    CHECK(reload.WatchedShaders() > 10); // the engine's shaders, from their depfiles

    const fs::path dir = fs::temp_directory_path() / "ungine_shader`s_reload_test"; // nothing for the shell to read into it
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path source = dir / "probe.comp", spv = dir / "probe.comp.spv";
    const auto     write  = [&](const char* text, int seconds) {
        std::ofstream(source, std::ios::trunc) << text;
        if (seconds != 0) // beyond the file system's timestamp resolution
            fs::last_write_time(source, fs::last_write_time(source) + std::chrono::seconds(seconds));
    };
    const auto read = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };

    write("#version 460\nlayout(local_size_x = 1) in;\nvoid main() {}\n", 0);
    CHECK(reload.Watch(source, spv) && fs::exists(spv));
    const std::string first = read(spv);
    CHECK(!first.empty() && reload.Generation() == 0);

    // A change is compiled once it has been stable for one poll.
    write("#version 460\nlayout(local_size_x = 1) in;\nlayout(std430, binding = 0) buffer B { uint v; };\n"
          "void main() { v = 7u; }\n", 5);
    CHECK(!reload.Poll(std::chrono::seconds(0)));
    CHECK(reload.Poll(std::chrono::seconds(0)) && reload.Generation() == 1);
    const std::string second = read(spv);
    CHECK(second != first && reload.LastError().empty());
    // The depfile names the real output (build tools check it), not the temporary one.
    CHECK(read(fs::path(spv) += ".d").starts_with(spv.string() + ":"));

    // Broken source: reported, the old SPIR-V stays, no new generation; not retried until changed.
    write("#version 460\nvoid main() { nope }\n", 10);
    (void)reload.Poll(std::chrono::seconds(0));
    CHECK(!reload.Poll(std::chrono::seconds(0)));
    CHECK(reload.Generation() == 1 && reload.Failures() == 1 && !reload.LastError().empty() && read(spv) == second);
    CHECK(!reload.Poll(std::chrono::seconds(0)) && reload.Failures() == 1);
    CHECK(!fs::exists(fs::path(spv) += ".tmp"));
    fs::remove_all(dir);
}

TEST_CASE(ModelInstance_RefreshFollowsNodeChanges)
{
    // A model reloaded with different nodes: instances are re-synced by node index.
    Model model;
    model.name = "Robot";
    model.meshes.resize(3);
    model.nodes = {{.name = "Body", .local = {}, .mesh = 0, .parent = -1, .light = std::nullopt},
                   {.name = "Arm", .local = {.position = {1.0f, 0.0f, 0.0f}}, .mesh = 1, .parent = 0, .light = std::nullopt},
                   {.name = "Lamp", .local = {}, .mesh = -1, .parent = 1, .light = Light{}}};
    const ModelHandle handle{3, 1};
    Scene             scene;
    Registry&         r    = scene.GetRegistry();
    const Entity      root = InstantiateModel(scene, handle, model);
    scene.EditTransform(root).position = {5.0f, 0.0f, 0.0f}; // user placement stays
    const Entity arm = r.Get<Hierarchy>(r.Get<Hierarchy>(root).children.at(0)).children.at(0);
    const Entity mine = scene.CreateEntity("Attached", arm); // user entity under a model node
    CHECK(r.Has<ModelInstance>(root) && r.Get<ModelNodeRef>(arm).node == 1);

    // New version: the arm is gone, the lamp hangs from the body, a new wheel with mesh 2.
    model.nodes = {{.name = "Body", .local = {.position = {0.0f, 1.0f, 0.0f}}, .mesh = 0, .parent = -1, .light = std::nullopt},
                   {.name = "Wheel", .local = {}, .mesh = 2, .parent = 0, .light = std::nullopt}};
    CHECK(RefreshModelInstances(scene, handle, model) == 1);
    scene.UpdateTransforms();
    CHECK(!r.Valid(arm) && r.Valid(mine) && r.Get<Hierarchy>(mine).parent == root);
    const Entity body = r.Get<Hierarchy>(root).children.at(0);
    CHECK(r.Get<Name>(body).value == "Body" && r.Get<Transform>(body).position.y == 1.0f);
    CHECK(r.Get<Transform>(root).position.x == 5.0f);
    const auto& bodyChildren = r.Get<Hierarchy>(body).children;
    CHECK(bodyChildren.size() == 1);
    const Entity wheel = bodyChildren.at(0);
    CHECK(r.Get<Name>(wheel).value == "Wheel" && r.Get<MeshRenderer>(wheel).meshIndex == 2 && !r.Has<Light>(wheel));
    CHECK(r.Get<ModelNodeRef>(wheel).node == 1);
    CHECK(scene.CountStaleTransforms() == 0);
    // Other models' instances are untouched.
    CHECK(RefreshModelInstances(scene, ModelHandle{4, 1}, model) == 0);
}

TEST_CASE(TextureCache_PruneOldestFirst)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_cache_prune_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto now = fs::file_time_type::clock::now();
    for (int i = 0; i < 5; ++i) {
        const fs::path file = dir / std::format("{}.ktx2", i);
        std::ofstream(file, std::ios::binary) << std::string(1000, 'x');
        fs::last_write_time(file, now - std::chrono::hours(10 - i)); // 0 oldest
    }
    std::ofstream(dir / "other.txt") << "kept";
    TextureCacheStats stats = PruneTextureCache(dir, 2500);
    CHECK(stats.removed == 3 && stats.files == 2 && stats.bytes == 2000);
    CHECK(!fs::exists(dir / "0.ktx2") && !fs::exists(dir / "2.ktx2") && fs::exists(dir / "3.ktx2") && fs::exists(dir / "4.ktx2"));
    CHECK(fs::exists(dir / "other.txt"));
    stats = PruneTextureCache(dir, 0);
    CHECK(stats.files == 0 && stats.removed == 2);
    fs::remove_all(dir);
}

TEST_CASE(Gltf_ExternalBufferUnicodePath)
{
    const fs::path dir = fs::temp_directory_path() / fs::path(u8"ungine_gltf_ünicöde");
    fs::remove_all(dir);
    fs::create_directories(dir);
    const float         positions[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const std::uint16_t indices[]   = {0, 1, 2};
    {
        std::ofstream bin(dir / fs::path(u8"däta.bin"), std::ios::binary);
        bin.write(reinterpret_cast<const char*>(positions), sizeof(positions));
        bin.write(reinterpret_cast<const char*>(indices), sizeof(indices));
        std::ofstream(dir / "tri.gltf") << R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
  "buffers": [{"byteLength": 42, "uri": "d%C3%A4ta.bin"}],
  "bufferViews": [{"buffer": 0, "byteLength": 36}, {"buffer": 0, "byteOffset": 36, "byteLength": 6}],
  "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
                {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}]})";
    }
    const ModelData data = LoadGltf(dir / "tri.gltf");
    CHECK(data.vertices.size() == 3 && data.indices.size() == 3 && data.vertices[1].position.x == 1.0f);
    CHECK(data.dependencies.size() == 1 && data.dependencies[0].filename() == fs::path(u8"däta.bin"));
    fs::remove_all(dir);
}

TEST_CASE(EventBus_MoveOnlyHandlers)
{
    EventBus     bus;
    struct Ping {
        int value = 0;
    };
    auto         owned = std::make_unique<int>(0);
    int*         seen  = owned.get();
    Subscription sub   = bus.Subscribe<Ping>([owned = std::move(owned)](const Ping& p) { *owned += p.value; });
    bus.Publish(Ping{2});
    bus.Enqueue(Ping{3});
    bus.Flush();
    CHECK(*seen == 5);
}

TEST_CASE(FlatMap_MapSubsetAndNothrowMove)
{
    // Components move without throwing on every standard library (MSVC's std::map does not).
    static_assert(std::is_nothrow_move_constructible_v<FlatMap<std::string, int>>);
    static_assert(std::is_nothrow_move_assignable_v<FlatMap<std::string, int>>);
    static_assert(Component<ScriptComponent>);

    FlatMap<std::string, int> m{{"b", 2}, {"a", 1}};
    m["c"]              = 3;
    m[std::string("a")] = 10;
    CHECK(m.size() == 3 && m.at("a") == 10 && m.contains("b") && !m.contains("z"));
    std::string keys;
    for (const auto& [key, value] : m)
        keys += key;
    CHECK(keys == "abc"); // key order, like std::map
    CHECK(m.find(std::string_view("c")) != m.end() && m.find("q") == m.end());
    CHECK(m.erase("b") == 1 && m.erase("b") == 0 && m.size() == 2);
    m.erase(m.begin());
    CHECK(m.size() == 1 && m.begin()->first == "c");
    bool threw = false;
    try {
        (void)m.at("a");
    } catch (const std::out_of_range&) {
        threw = true;
    }
    CHECK(threw);
    FlatMap<std::string, int> moved = std::move(m);
    const FlatMap<std::string, int> expected{{"c", 3}};
    CHECK(moved.size() == 1 && moved == expected);
}

namespace {

struct ByteWriter {
    std::vector<std::byte> out;
    template <class T>
    ByteWriter& Pod(const T& value)
    {
        const auto* p = reinterpret_cast<const std::byte*>(&value);
        out.insert(out.end(), p, p + sizeof(T));
        return *this;
    }
    ByteWriter& Text(std::string_view s)
    {
        Pod(std::uint64_t{s.size()});
        const auto* p = reinterpret_cast<const std::byte*>(s.data());
        out.insert(out.end(), p, p + s.size());
        return *this;
    }
};

} // namespace

// BinaryReader: every read is bounded by the remaining bytes, a failed read does not move, and
// counts that claim more than the data holds (also ones that would overflow) fail before any
// allocation.
TEST_CASE(BinaryReader_BoundsCountsAndStrings)
{
    ByteWriter w;
    w.Pod(std::uint32_t{0xA1B2C3D4u}).Pod(1.5f).Text("hello").Pod(std::uint64_t{3}).Pod(std::uint16_t{7}).Pod(std::uint16_t{8}).Pod(std::uint16_t{9});
    w.Pod(std::uint8_t{42});
    {
        BinaryReader  r(w.out);
        std::uint32_t u = 0;
        float         f = 0.0f;
        std::string   text;
        std::vector<std::uint16_t> values;
        std::uint8_t  last = 0;
        CHECK(r.Read(u) && u == 0xA1B2C3D4u && r.Read(f) && f == 1.5f && r.Position() == 8);
        CHECK(r.String(text) && text == "hello");
        CHECK(r.Array(values) && values == (std::vector<std::uint16_t>{7, 8, 9}));
        CHECK(r.Read(last) && last == 42 && r.AtEnd() && r.Remaining() == 0);
        CHECK(!r.Read(last) && r.AtEnd()); // nothing left: fails, stays at the end
    }

    // Truncated input: every kind of read fails without moving.
    {
        ByteWriter t;
        t.Pod(std::uint16_t{1});
        BinaryReader  r(t.out);
        std::uint32_t u = 99;
        CHECK(!r.Read(u) && u == 99 && r.Position() == 0);
        std::string text = "keep";
        std::size_t n    = 5;
        CHECK(!r.String(text) && text == "keep" && !r.Count(1, n) && n == 5 && r.Position() == 0);
        std::span<const std::byte> bytes;
        CHECK(!r.Bytes(3, bytes) && r.Bytes(2, bytes) && bytes.size() == 2 && r.AtEnd());
    }
    {
        ByteWriter t; // a string whose length prefix claims more than follows
        t.Text("abcdef");
        t.out.resize(t.out.size() - 1);
        BinaryReader r(t.out);
        std::string  text;
        CHECK(!r.String(text) && text.empty() && r.Position() == 0);
    }
    {
        ByteWriter t; // an array cut in the middle of its last element
        t.Pod(std::uint64_t{2}).Pod(std::uint32_t{1}).Pod(std::uint16_t{2});
        BinaryReader               r(t.out);
        std::vector<std::uint32_t> values{5};
        CHECK(!r.Array(values) && values == std::vector<std::uint32_t>{5} && r.Position() == 0);
    }

    // Counts near the 64-bit limit: `count * size` would wrap, `position + size` too. They fail
    // before anything is allocated (the probe refuses requests above 1 KB).
    for (const std::uint64_t claimed : {std::numeric_limits<std::uint64_t>::max(), std::uint64_t{1} << 62,
                                        std::numeric_limits<std::uint64_t>::max() / 4 + 1}) {
        ByteWriter t;
        t.Pod(claimed).Pod(std::uint64_t{0});
        BinaryReader               r(t.out);
        std::vector<std::uint32_t> values;
        std::string                text;
        std::size_t                n = 0;
        AllocationProbe::Begin(1024);
        const bool        readArray = r.Array(values), readString = r.String(text), readCount = r.Count(sizeof(std::uint32_t), n);
        const std::size_t largest   = AllocationProbe::End();
        CHECK(!readArray && !readString && !readCount && values.empty() && text.empty() && r.Position() == 0 && largest <= 1024);
        CHECK(r.Count(0, n) == (sizeof(std::size_t) >= sizeof(std::uint64_t)) && (sizeof(std::size_t) < 8 || n == claimed));
    }
    std::span<const std::byte> bytes;
    BinaryReader               empty({});
    CHECK(empty.AtEnd() && empty.Bytes(0, bytes) && bytes.empty() && !empty.Bytes(1, bytes));
}

// AssetLeaseCache: Acquire loads a key once and reuses it, Touch / Acquire keep it alive, Tick
// releases what was not used for more than keepTicks ticks, Clear and the destructor release the rest.
TEST_CASE(AssetLeaseCache_LeaseReuseExpiryAndRelease)
{
    std::vector<int> released;
    int              loads = 0;
    {
        AssetLeaseCache<int> cache([&](int h) { released.push_back(h); }, 2);
        const auto           load = [&](int h) { return [&loads, h] { ++loads; return h; }; };
        CHECK(cache.Acquire("a", load(1)) == 1 && cache.Acquire("b", load(2)) == 2);
        CHECK(cache.Acquire("a", load(99)) == 1 && loads == 2 && cache.Size() == 2); // reused, not loaded again
        CHECK(cache.Contains("a") && !cache.Contains("c"));
        cache.Touch("c"); // not held: no-op
        CHECK(!cache.Contains("c") && cache.Size() == 2);

        // Unused for keepTicks ticks: still held; one more: released.
        cache.Tick();
        cache.Tick();
        CHECK(cache.Size() == 2 && released.empty());
        cache.Touch("a"); // a is kept, b expires on the next tick
        cache.Tick();
        CHECK(cache.Contains("a") && !cache.Contains("b") && released == std::vector<int>{2});

        // A released key loads again on the next use.
        CHECK(cache.Acquire("b", load(3)) == 3 && loads == 3);
        cache.Tick();
        CHECK(cache.Acquire("b", load(99)) == 3); // used again: its clock restarts
        cache.Tick(); // a: last used 3 ticks ago
        CHECK(cache.Contains("b") && !cache.Contains("a") && released == (std::vector<int>{2, 1}));

        // A throwing load leaves nothing behind.
        bool threw = false;
        try {
            cache.Acquire("bad", []() -> int { throw std::runtime_error("load failed"); });
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw && !cache.Contains("bad") && cache.Size() == 1);

        cache.Clear();
        CHECK(cache.Size() == 0 && released == (std::vector<int>{2, 1, 3}));
        cache.Tick(); // nothing to release twice
        CHECK(released.size() == 3);
        CHECK(cache.Acquire("c", load(4)) == 4 && cache.Acquire("d", load(5)) == 5);
    }
    // The destructor releases what is still held (each handle exactly once).
    std::vector<int> tail(released.begin() + 3, released.end());
    std::ranges::sort(tail);
    CHECK(released.size() == 5 && tail == (std::vector<int>{4, 5}));

    // keepTicks 0: released by the first tick it was not used in.
    std::vector<int> zeroReleased;
    {
        AssetLeaseCache<int> cache([&](int h) { zeroReleased.push_back(h); }, 0);
        cache.Acquire("x", [] { return 7; });
        cache.Tick();
        CHECK(zeroReleased == std::vector<int>{7} && cache.Size() == 0);
    }
    CHECK(zeroReleased.size() == 1);
}

TEST_CASE(Profiling_CommandLineOptions)
{
    const auto take = [](std::vector<std::string> args, ProfileOptions& options, std::string* error = nullptr) {
        std::string text = TakeProfileOptions(args, options);
        if (error)
            *error = std::move(text);
        return args;
    };
    using Args = std::vector<std::string>;

    ProfileOptions off;
    CHECK(take({"app", "game.ungineproj", "--frames", "3"}, off) == (Args{"app", "game.ungineproj", "--frames", "3"}));
    CHECK(!off.Enabled());

    // The options may stand anywhere; the others stay in order.
    ProfileOptions live;
    CHECK(take({"app", "--profile", "game.ungineproj", "--profile-port", "5000", "--frames", "3"}, live) ==
          (Args{"app", "game.ungineproj", "--frames", "3"}));
    CHECK(live.live && live.Enabled() && live.file.empty() && live.port == 5000);

    // Absolute: the editor changes the working directory later.
    ProfileOptions file;
    CHECK(take({"app", "--profile=run.trace"}, file) == Args{"app"});
    CHECK(!file.live && file.Enabled() && file.file.is_absolute() && file.file.filename() == "run.trace");

    for (const Args& bad : {Args{"app", "--profile-port"}, Args{"app", "--profile-port", "0"}, Args{"app", "--profile-port", "70000"},
                            Args{"app", "--profile-port", "80x"}, Args{"app", "--profile="}}) {
        ProfileOptions options;
        std::string    error;
        CHECK(take(bad, options, &error) == Args{"app"});
        CHECK(!error.empty());
        CHECK(!options.Enabled() && options.port == timesaver::kDefaultPort);
    }
}

TEST_CASE(Profiling_SwitchIsOnByDefault)
{
    const fs::path folder = fs::temp_directory_path() / std::format("ungine-profile-{}", std::random_device{}());
    fs::create_directories(folder);
    CHECK(AlwaysProfile(folder));
    CHECK(SetAlwaysProfile(false, folder) && !AlwaysProfile(folder));
    CHECK(SetAlwaysProfile(true, folder) && AlwaysProfile(folder));
    std::ofstream(folder / "timesaver.json") << "{broken";
    CHECK(AlwaysProfile(folder));
    std::error_code ec;
    fs::remove_all(folder, ec);
}

// The last seconds stay on disk when the program crashes or ends with an exception, and go when it ends well.
TEST_CASE(Profiling_KeepsTheLastSecondsAfterAnError)
{
    const fs::path folder = fs::temp_directory_path() / std::format("ungine-crash-{}", std::random_device{}());
    fs::create_directories(folder);
    ProfileOptions options;
    options.live        = true;
    options.port        = 47; // nobody listens; not the usual one, which would start an installed Timesaver
    options.program     = "Ungine test program";
    options.crashMemory = true;
    options.crashFolder = folder;
    const auto recorded = [&] {
        std::string text;
        for (const auto& entry : fs::directory_iterator(folder))
            if (std::ifstream in(entry.path(), std::ios::binary); in && entry.path().extension() == ".trace")
                text.append(std::istreambuf_iterator<char>(in), {});
        return text;
    };
    {
        ProfilingSession session(options);
        CHECK(session.Active() == kProfilingBuilt && timesaver::keeps_crash_memory() == kProfilingBuilt);
        PROFILE_ZONE("Ended well");
    }
    CHECK(recorded().empty());
    try {
        ProfilingSession session(options);
        PROFILE_ZONE("Before the error");
        throw std::runtime_error("test");
    } catch (const std::exception&) {
    }
    const std::string text = recorded();
    CHECK((text.find("Before the error") != std::string::npos) == kProfilingBuilt && text.find("Ended well") == std::string::npos);
    CHECK((text.find("Main") != std::string::npos) == kProfilingBuilt);

    options.crashMemory = false; // the next session without it again
    {
        ProfilingSession session(options);
        CHECK(!timesaver::keeps_crash_memory());
    }
    std::error_code ec;
    fs::remove_all(folder, ec);
}

namespace {
void LoadWork(double ms)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double, std::milli>(ms);
    while (std::chrono::steady_clock::now() < end) {
    }
}
} // namespace

TEST_CASE(Load_StepsOfAFrame)
{
    LoadRecording::RegisterThread("Load test");
    LoadMonitor load;
    const auto  frame = [&] {
        {
            PROFILE_ZONE("Outer");
            LoadWork(1.0);
            for (int i = 0; i < 2; ++i) {
                PROFILE_ZONE("Inner");
                LoadWork(0.5);
            }
        }
        {
            PROFILE_WAIT("Wait");
            LoadWork(1.0);
            PROFILE_ZONE("In the wait");
        }
    };
    frame(); // nobody records
    load.EndFrame(nullptr);
    CHECK(load.Frames().empty());
    load.SetRecording(true);
    frame();
    load.EndFrame(nullptr, 77); // only begins: when the first frame started is not known
    CHECK(load.Frames().empty());
    frame();
    load.EndFrame(nullptr, 77);
    frame();
    load.EndFrame(nullptr, 77);
    CHECK(load.Frames().size() == 2);
    for (const LoadFrame& f : load.Frames()) {
        CHECK(!f.threads.empty() && f.threads.front().name == "Load test"); // the one that ends the frames comes first
        const auto& steps = f.threads.front().steps;
        CHECK(steps.size() == 5);
        if (steps.size() != 5)
            return;
        CHECK(std::string_view(steps[0].name) == "Outer" && steps[0].depth == 0 && !steps[0].wait && steps[0].ms >= 2.0f);
        CHECK(std::string_view(steps[2].name) == "Inner" && steps[2].depth == 1 && steps[2].ms >= 0.5f && steps[2].start >= steps[1].start + 0.5f);
        CHECK(std::string_view(steps[3].name) == "Wait" && steps[3].wait && steps[3].ms >= 1.0f && steps[4].depth == 1);
        CHECK(std::abs(f.cpuMs - steps[0].ms) < 0.01f); // waiting is no work, nor is what happens inside it
        CHECK(f.frameMs >= steps[0].ms + steps[3].ms && f.gpuMs < 0.0f && f.videoMemory == 77 && f.memory > 1000000);
    }
    const auto rows = load.SummarizeThread("Load test", 100);
    CHECK(rows.size() == 4);
    if (rows.size() == 4) {
        CHECK(std::string_view(rows[1].name) == "Inner" && rows[1].parent == 0 && rows[1].calls == 2.0f && rows[1].average >= 1.0f);
        CHECK(rows[1].highest >= rows[1].average && rows[2].wait && rows[3].parent == 2);
    }
    CHECK(load.SummarizeThread("nobody", 100).empty() && load.SummarizePasses(100).empty());

    const std::string csv = load.Csv();
    CHECK(std::ranges::count(csv, '\n') == 3); // names and two frames
    CHECK(csv.find("\"Load test > Outer > Inner\"") != std::string::npos);
    const auto commas = [](std::string_view line) { return std::ranges::count(line, ','); };
    std::istringstream lines(csv);
    std::string        head, line;
    std::getline(lines, head);
    while (std::getline(lines, line))
        CHECK(commas(line) == commas(head));

    // Time that was no frame (minimized) is not counted.
    load.SkipTime();
    LoadWork(5.0);
    load.EndFrame(nullptr);
    load.EndFrame(nullptr);
    CHECK(load.Frames().size() == 3 && load.Frames().back().frameMs < 5.0f);

    load.SetRecording(false);
    frame();
    load.EndFrame(nullptr);
    CHECK(load.Frames().size() == 3);
}

TEST_CASE(Load_ThreadsAndFullRings)
{
    LoadRecording::RegisterThread("Load test");
    LoadMonitor load;
    load.SetRecording(true);
    load.EndFrame(nullptr);
    std::atomic<bool> inside = false, leave = false;
    std::thread       worker([&] {
        LoadRecording::RegisterThread("Load worker");
        PROFILE_ZONE("Long");
        inside = true;
        while (!leave)
            std::this_thread::yield();
    });
    while (!inside)
        std::this_thread::yield();
    LoadWork(1.0);
    load.EndFrame(nullptr); // the step goes on into the next frame: both have their part
    LoadWork(1.0);
    leave = true;
    worker.join();
    load.EndFrame(nullptr);
    load.EndFrame(nullptr);
    float parts[3]{};
    for (std::size_t i = 0; i < 3; ++i)
        for (const LoadThread& t : load.Frames()[i].threads)
            if (t.name == "Load worker")
                parts[i] = t.busyMs;
    CHECK(parts[0] > 0.9f && parts[1] > 0.9f && parts[2] == 0.0f);
    CHECK(parts[1] <= load.Frames()[1].frameMs + 0.01f);
    CHECK(std::ranges::none_of(load.Frames().back().threads, [](const LoadThread& t) { return t.name == "Load worker"; })); // it is gone

    // Far more steps than a ring holds, nested and in a row: the rest is left out, nothing gets mixed up.
    const auto nest = [](const auto& self, int depth) -> void {
        PROFILE_ZONE("Nested");
        if (depth > 0)
            self(self, depth - 1);
    };
    nest(nest, 6000);
    for (int i = 0; i < 20000; ++i) {
        PROFILE_ZONE("Many");
    }
    load.EndFrame(nullptr);
    {
        PROFILE_ZONE("After");
    }
    load.EndFrame(nullptr);
    const auto& after = load.Frames().back().threads.front().steps;
    CHECK(after.size() == 1 && std::string_view(after.front().name) == "After" && after.front().depth == 0);

    // A step that began before the recording did, and one that ends after it.
    load.SetRecording(false);
    {
        PROFILE_ZONE("Before");
        load.SetRecording(true);
        load.EndFrame(nullptr);
    }
    {
        PROFILE_ZONE("Until after");
        load.EndFrame(nullptr);
        load.SetRecording(false);
    }
    load.SetRecording(true);
    load.EndFrame(nullptr);
    load.EndFrame(nullptr);
    CHECK(load.Frames().back().threads.front().steps.empty());
}

TEST_CASE(Load_RemembersStutters)
{
    LoadRecording::RegisterThread("Load test");
    LoadMonitor load;
    load.SetRecording(true);
    const auto frame = [&](double slow) {
        {
            PROFILE_ZONE("Update");
            LoadWork(0.3);
            PROFILE_ZONE("Scripts");
            LoadWork(0.1 + slow);
        }
        load.EndFrame(nullptr);
    };
    for (int i = 0; i < 70; ++i)
        frame(0.0);
    load.ClearHitches(); // (a busy computer)
    frame(40.0);
    bool found = false;
    for (const LoadHitch& h : load.Hitches())
        found |= h.cause.starts_with("Processor: Scripts +") && h.frame.frameMs > 40.0f && h.usualMs < 20.0f && h.frame.threads.front().steps.size() == 2;
    CHECK(found);
    load.ClearHitches();
    std::this_thread::sleep_for(std::chrono::milliseconds(60)); // not by any step
    frame(0.0);
    CHECK(!load.Hitches().empty() && load.Hitches().front().cause.starts_with("Not by Ungine"));
}

TEST_CASE(Profiling_RecordsWorkersAndPhysicsIntoAFile)
{
    const fs::path file = fs::temp_directory_path() / std::format("ungine-profile-{}.trace", std::random_device{}());
    ProfileOptions options;
    options.file    = file;
    options.program = "Ungine test program";
    {
        ProfilingSession session(options);
        CHECK(session.Active() == kProfilingBuilt); // a normal build only warns
        NameProfiledThread("Test");
        ThreadPool pool(1);
        pool.Submit([] {}).get();
        Scene        scene;
        EventBus     bus;
        PhysicsWorld physics(pool, bus);
        physics.Step(scene, 1.0f / 60.0f);
    }
    std::string text;
    if (std::ifstream in(file, std::ios::binary); in)
        text.assign(std::istreambuf_iterator<char>(in), {});
    std::error_code ec;
    fs::remove(file, ec);
    CHECK(!text.empty() == kProfilingBuilt);
    if constexpr (kProfilingBuilt) {
        for (const char* name : {"Ungine test program", "Worker 0", "Job", "Physics step (Jolt)"}) // names are stored uncompressed
            CHECK(text.find(name) != std::string::npos);
    }
}
