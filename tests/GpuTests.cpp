// Integration tests on a real Vulkan device (needs a display; CI: Xvfb + lavapipe).
#include "Test.h"
#include "BlueprintTestUtil.h"
#include "MorphTestUtil.h"

#include "Editor/ImGuiLayer.h"
#include "Editor/BookWindow.h"
#include "Editor/Editor.h"
#include "Editor/Keys.h"
#include "Editor/LoadWindow.h"
#include "Editor/ProjectLauncher.h"
#include "Editor/ScriptGraphEditor.h"
#include "Editor/ParticleEditor.h"
#include "Editor/AnimGraphEditor.h"
#include "Editor/BehaviorEditor.h"
#include "Engine/Ai/AiSystem.h"
#include "Editor/MaterialEditor.h"
#include "Editor/UiPointer.h"
#include "Editor/UiTheme.h"
#include "Editor/TerrainGeneration.h"
#include "Editor/WindowBar.h"
#include "Automation/Remote.h"
#include "Engine/Core/Project.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Assets/Animation.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Assets/ContentCooker.h"
#include "Engine/Assets/Primitives.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Audio/SoundCue.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Input.h"
#include "Engine/Game/GameSystems.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/ThreadPool.h"
#include "Engine/Core/Window.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Events/Events.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Renderer/LoadDisplay.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Physics/PhysicsMaterial.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Physics/Ragdoll.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Renderer/TextOverlay.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Decals.h"
#include "Engine/Scene/Frustum.h"
#include "Engine/Scene/LevelStreaming.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Sprites/Sprite.h"
#include "Engine/Sprites/TileMap.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Scene/SpatialIndex.h"
#include "Engine/Script/ScriptRegistry.h"
#include "Engine/Script/ScriptSystem.h"
#include "Engine/Terrain/TerrainBrush.h"
#include "Engine/Terrain/TerrainData.h"
#include "Engine/Terrain/TerrainGenerator.h"
#include "Engine/Renderer/Vulkan/VkUtils.h"
#include "Engine/Renderer/Vulkan/VulkanContext.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_internal.h> // window state storage (open headers)
#include <glm/gtc/matrix_transform.hpp>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <string_view>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <random>
#include <thread>
#include <vector>

using namespace Engine;
namespace fs = std::filesystem;

namespace {

// One window per process (GLFW), so every test shares this.
struct Fixture {
    EventBus                       events;
    std::unique_ptr<Window>        window;
    std::unique_ptr<VulkanContext> context;
    std::unique_ptr<Renderer>      renderer;
    std::unique_ptr<ThreadPool>    jobs;
    std::unique_ptr<AssetManager>  assets;

    std::vector<ModelHandle> loaded, failed;
    Subscription             loadedSub, failedSub;

    Fixture()
    {
        window   = std::make_unique<Window>(WindowDesc{.title = "EngineGpuTests", .width = 320, .height = 240}, events);
        glfwSetWindowPos(window->Native(), 60, 40); // as on a desktop: places on the screen are not places in the window
        context  = std::make_unique<VulkanContext>(*window, VulkanContextDesc{.appName = "EngineGpuTests",
                                                                              .enableValidation = true});
        renderer = std::make_unique<Renderer>(*context, *window, events, RendererDesc{.vsync = false});
        jobs     = std::make_unique<ThreadPool>(4);
        assets   = std::make_unique<AssetManager>(*renderer, *jobs, events);
        loadedSub = events.Subscribe<AssetLoadedEvent<Model>>([this](const auto& e) { loaded.push_back(e.handle); });
        failedSub = events.Subscribe<AssetFailedEvent<Model>>([this](const auto& e) { failed.push_back(e.handle); });
    }

    ~Fixture()
    {
        context->WaitIdle();
        assets.reset(); // same teardown order as Application
        jobs.reset();
    }

    // Runs frames (asset update + empty frame) until `done`, the frame budget or 120 s are spent.
    bool Pump(const std::function<bool()>& done, int maxFrames = 1000000)
    {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < maxFrames && std::chrono::steady_clock::now() - start < std::chrono::seconds(120); ++i) {
            window->PollEvents();
            events.Flush();
            assets->Update();
            if (done())
                return true;
            if (auto frame = renderer->BeginFrame())
                renderer->EndFrame(*frame);
        }
        return false;
    }
};

Fixture*        g_Fixture = nullptr;
const fs::path  kBox      = fs::path(ENGINE_ASSET_DIR) / "models" / "BoxTextured.glb";
const fs::path  kSpheres  = fs::path(ENGINE_ASSET_DIR) / "models" / "MetalRoughSpheresNoTextures.glb";

Fixture& F() { return *g_Fixture; }

template <class Handle>
bool Settled(Handle h)
{
    const AssetState s = F().assets->State(h);
    return s != AssetState::Loading && s != AssetState::Uploading;
}

// Documentation screenshots (UNGINE_TEST_SCREENSHOT) of the whole X screen via ImageMagick. The
// result is checked: glibc's fortified system() is warn_unused_result, which a (void) cast does not
// silence in GCC Release builds.
void CaptureScreen(const char* file)
{
    if (std::system((std::string("import -window root ") + file).c_str()) != 0)
        std::printf("  screenshot to '%s' failed (ImageMagick 'import' missing?)\n", file);
}

} // namespace

TEST_CASE(Asset_LoadBecomesReady)
{
    const ModelHandle h = F().assets->LoadModel(kBox);
    CHECK(h);
    CHECK(F().assets->State(h) == AssetState::Loading);
    CHECK(F().assets->Get(h) == nullptr);

    F().loaded.clear();
    CHECK(F().Pump([&] { return Settled(h); }));
    CHECK(F().assets->State(h) == AssetState::Ready);
    const Model* model = F().assets->Get(h);
    CHECK(model && !model->meshes.empty() && model->textures.size() == 1);
    CHECK(F().loaded.size() == 1 && F().loaded[0] == h);

    F().assets->Release(h);
    CHECK(F().assets->State(h) == AssetState::Invalid);
    CHECK(F().assets->Get(h) == nullptr);
}

TEST_CASE(Asset_CacheSharesHandleAndRefCounts)
{
    const ModelHandle a = F().assets->LoadModel(kBox);
    const ModelHandle b = F().assets->LoadModel(kBox.parent_path() / ".." / "models" / kBox.filename());
    CHECK(a == b);
    CHECK(F().assets->RefCount(a) == 2);
    CHECK(F().assets->CachedCount() == 1);
    CHECK(F().Pump([&] { return Settled(a); }));

    F().assets->Release(a);
    CHECK(F().assets->State(a) == AssetState::Ready); // one reference left
    F().assets->Release(b);
    CHECK(F().assets->State(a) == AssetState::Invalid);
    CHECK(F().assets->CachedCount() == 0);
}

TEST_CASE(Asset_MissingFileFails)
{
    F().failed.clear();
    const ModelHandle h = F().assets->LoadModel("does/not/exist.glb");
    CHECK(F().Pump([&] { return Settled(h); }));
    CHECK(F().assets->State(h) == AssetState::Failed);
    CHECK(!F().assets->Error(h).empty());
    CHECK(F().failed.size() == 1 && F().failed[0] == h);
    F().assets->Release(h);
    CHECK(F().assets->State(h) == AssetState::Invalid);
}

TEST_CASE(Asset_ReleaseWhileLoadingThenReload)
{
    const ModelHandle first = F().assets->LoadModel(kBox);
    F().assets->Release(first); // job still running: handle is stale at once
    CHECK(F().assets->State(first) == AssetState::Invalid);
    CHECK(F().assets->CachedCount() == 0);

    const ModelHandle second = F().assets->LoadModel(kBox); // must not hit the orphaned entry
    CHECK(second != first);
    CHECK(F().Pump([&] { return Settled(second); }));
    CHECK(F().assets->State(second) == AssetState::Ready);
    CHECK(F().assets->State(first) == AssetState::Invalid);
    F().assets->Release(second);
}

TEST_CASE(Asset_StaleHandleAfterSlotReuse)
{
    const ModelHandle old = F().assets->LoadModel(kBox);
    CHECK(F().Pump([&] { return Settled(old); }));
    F().assets->Release(old);

    const ModelHandle fresh = F().assets->LoadModel(kBox);
    CHECK(fresh.index == old.index && fresh.generation != old.generation);
    CHECK(F().assets->State(old) == AssetState::Invalid);
    CHECK(F().Pump([&] { return Settled(fresh); }));
    CHECK(F().assets->Get(old) == nullptr && F().assets->Get(fresh) != nullptr);
    F().assets->Release(fresh);
}

TEST_CASE(Asset_ManyConcurrentLoads)
{
    // Distinct files -> distinct cache entries -> parallel jobs hammering uploader + bindless.
    const fs::path dir = fs::temp_directory_path() / "engine_gpu_tests";
    fs::create_directories(dir);
    std::vector<ModelHandle> handles;
    for (int i = 0; i < 16; ++i) {
        const fs::path copy = dir / ("box" + std::to_string(i) + ".glb");
        fs::copy_file(kBox, copy, fs::copy_options::overwrite_existing);
        handles.push_back(F().assets->LoadModel(copy));
    }
    CHECK(F().assets->CachedCount() == handles.size());
    CHECK(F().Pump([&] {
        for (ModelHandle h : handles)
            if (!Settled(h))
                return false;
        return true;
    }));
    for (ModelHandle h : handles) {
        CHECK(F().assets->State(h) == AssetState::Ready);
        F().assets->Release(h);
    }
    F().Pump([] { return false; }, 4); // let deferred releases run
    fs::remove_all(dir);
}

TEST_CASE(Asset_GeneratedModelIsNotCached)
{
    const std::size_t cached = F().assets->CachedCount();
    const ModelHandle a      = F().assets->CreateModel(MakePlane("Plane", 4.0f, MaterialData{.name = "Gray"}));
    const ModelHandle b      = F().assets->CreateModel(MakePlane("Plane", 4.0f, MaterialData{.name = "Gray"}));
    CHECK(a != b); // same name, still two assets
    CHECK(F().assets->CachedCount() == cached);
    CHECK(F().Pump([&] { return Settled(a) && Settled(b); }));

    const Model* plane = F().assets->Get(a);
    CHECK(plane && plane->meshes.size() == 1 && plane->meshes[0].submeshes[0].indexCount == 6);
    F().assets->Release(a);
    F().assets->Release(b);
    CHECK(F().assets->State(a) == AssetState::Invalid && F().assets->State(b) == AssetState::Invalid);
    CHECK(F().assets->CachedCount() == cached);
}

TEST_CASE(Asset_ShutdownWithLoadsInFlight)
{
    // Destroying the manager mid-load must wait for the jobs and free everything.
    {
        AssetManager local(*F().renderer, *F().jobs, F().events);
        for (int i = 0; i < 4; ++i)
            (void)local.LoadModel(kBox);
    }
    F().Pump([] { return false; }, 4);
}

TEST_CASE(Render_PbrFrameAndFrustumCulling)
{
    // Full SceneRenderer path (IBL generation, PBR, sky, tone mapping) under validation.
    const ModelHandle h = F().assets->LoadModel(kSpheres);
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model != nullptr);
    if (!model)
        return;

    Scene scene;
    InstantiateModel(scene, h, *model);
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.shadows.resolution  = 1024; // lavapipe rasterizes on the CPU
    renderer.shadows.maxDistance = 50.0f;
    renderer.culling.gpuDriven   = false; // exact per-submesh draw counts (GPU path: Render_GpuDriven*)

    const glm::vec3 center = (model->boundsMin + model->boundsMax) * 0.5f;
    const float     radius = glm::length(model->boundsMax - model->boundsMin) * 0.5f;
    const glm::vec3 eye    = center + glm::vec3(0.0f, 0.0f, radius * 3.0f);
    const auto renderTowards = [&](glm::vec3 target) {
        const CameraData camera{.view       = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)),
                                .projection = PerspectiveReverseZ(glm::radians(60.0f), 320.0f / 240.0f, 0.01f),
                                .position   = eye};
        SceneRenderStats stats;
        for (int i = 0; i < 3; ++i) { // skipped frames (swapchain out of date) are fine
            if (auto frame = F().renderer->BeginFrame()) {
                renderer.Render(*frame, scene, camera);
                F().renderer->EndFrame(*frame);
                stats = renderer.Stats();
            }
        }
        return stats;
    };

    const SceneRenderStats facing = renderTowards(center);
    CHECK(facing.drawCalls > 0 && facing.culled == 0 && facing.triangles > 0);
    CHECK(facing.shadowDraws >= facing.drawCalls); // at least one cascade sees every caster
    // GPU timestamps of the passes (frames in flight old, collected after the fence wait).
    const auto timings = F().renderer->Profiler().Results();
    CHECK(!F().renderer->Profiler().Supported() || timings.size() >= 6);
    for (const GpuTiming& t : timings)
        CHECK(t.name && t.milliseconds >= 0.0 && t.milliseconds < 60'000.0);
    CHECK(timings.empty() || std::string_view{timings.front().name} == "Frame");

    // Auto exposure (default on) reached the CPU through the per-frame-slot readback.
    CHECK(std::isfinite(facing.exposure) && facing.exposure > 0.0f && facing.averageLuminance > 0.0f);

    // Debug views and AO / auto exposure toggles.
    for (DebugView view : {DebugView::AmbientOcclusion, DebugView::Normals, DebugView::None}) {
        renderer.post.debugView = view;
        CHECK(renderTowards(center).drawCalls == facing.drawCalls);
    }
    renderer.ao.enabled        = false;
    renderer.post.autoExposure = false;
    renderer.post.exposure     = 2.0f;
    CHECK(renderTowards(center).exposure == 2.0f);
    renderer.ao.enabled        = true;
    renderer.post.autoExposure = true;
    renderer.post.exposure     = 1.0f;

    // Feature toggles and runtime resolution changes (map recreation while frames are in flight).
    renderer.post.bloom            = false;
    renderer.shadows.debugCascades = true;
    renderer.shadows.cascadeCount  = 2;
    renderer.shadows.resolution    = 512;
    CHECK(renderTowards(center).drawCalls == facing.drawCalls);
    renderer.shadows.enabled = false;
    CHECK(renderTowards(center).shadowDraws == 0);
    renderer.shadows.enabled = true;
    renderer.post.bloom      = true;
    // Moving the sun regenerates the IBL maps while earlier frames may still sample them.
    for (float angle : {0.3f, 1.2f, 2.5f}) {
        renderer.lighting.sky.sunDirection = glm::vec3(std::sin(angle), -0.6f, std::cos(angle));
        CHECK(renderTowards(center).drawCalls == facing.drawCalls);
    }

    const SceneRenderStats away = renderTowards(eye + (eye - center)); // model behind the camera
    CHECK(away.drawCalls == 0 && away.culled == facing.drawCalls);

    F().assets->Release(h);
}

TEST_CASE(Render_ClusteredLights)
{
    // Point and spot lights through light culling + shading under validation, CPU light culling,
    // cluster list overflow and the cluster debug view.
    MaterialData material{.name = "Floor", .baseColorFactor = glm::vec4(0.8f), .metallic = 0.0f, .roughness = 0.7f};
    const ModelHandle h = F().assets->CreateModel(MakePlane("Floor", 20.0f, material));
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model != nullptr);
    if (!model)
        return;

    Scene        scene;
    const Entity floor    = InstantiateModel(scene, h, *model);
    Registry&    registry = scene.GetRegistry();
    const auto addLight = [&](glm::vec3 position, Light light) {
        const Entity e = scene.CreateEntity("Light");
        scene.EditTransform(e).position = position;
        registry.Emplace<Light>(e, light);
        return e;
    };
    const Entity point = addLight({0.0f, 1.0f, 0.0f}, {.type = LightType::Point, .color = glm::vec3(1.0f, 0.2f, 0.2f),
                                                       .intensity = 5.0f, .range = 4.0f});
    const Entity spot = addLight({2.0f, 2.0f, 0.0f}, {.type = LightType::Spot, .intensity = 20.0f, .range = 6.0f,
                                                      .innerConeAngle = 0.3f, .outerConeAngle = 0.3f}); // hard edge
    scene.EditTransform(spot).rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)); // down
    addLight({0.0f, 1.0f, 60.0f}, {.intensity = 5.0f, .range = 2.0f});   // behind the camera: CPU-culled
    addLight({0.0f, 1.0f, -5.0f}, {.intensity = 0.0f, .range = 2.0f});   // black: skipped
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.shadows.resolution = 512;
    const glm::vec3 eye{0.0f, 3.0f, 8.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 320.0f / 240.0f, 0.05f),
                            .position   = eye,
                            .nearPlane  = 0.05f};
    const auto render = [&] {
        SceneRenderStats stats;
        for (int i = 0; i < 3; ++i)
            if (auto frame = F().renderer->BeginFrame()) {
                renderer.Render(*frame, scene, camera);
                F().renderer->EndFrame(*frame);
                stats = renderer.Stats();
            }
        return stats;
    };

    SceneRenderStats stats = render();
    CHECK(stats.lightsTotal == 4 && stats.lights == 2);
    bool cullScope = false;
    for (const GpuTiming& t : F().renderer->Profiler().Results())
        cullScope |= std::string_view{t.name} == "Light + decal culling";
    CHECK(!F().renderer->Profiler().Supported() || cullScope);

    renderer.post.debugView = DebugView::LightClusters;
    CHECK(render().lights == 2);
    renderer.post.debugView = DebugView::None;

    // Local shadows: spot = 1 atlas tile, point = 6, cached while nothing in range changes.
    CHECK(stats.shadowedLights == 2 && stats.shadowTiles == 7);
    const auto renderOne = [&] {
        for (int attempt = 0; attempt < 10; ++attempt) // skipped frames (swapchain) are retried
            if (auto frame = F().renderer->BeginFrame()) {
                renderer.Render(*frame, scene, camera);
                F().renderer->EndFrame(*frame);
                return renderer.Stats();
            }
        return SceneRenderStats{};
    };
    stats = renderOne();
    CHECK(stats.shadowTiles == 7 && stats.shadowTilesRendered == 0 && stats.localShadowDraws == 0);
    scene.EditTransform(floor).position.y = -0.1f; // a caster in range of both lights
    scene.UpdateTransforms();
    stats = renderOne();
    CHECK(stats.shadowTilesRendered == 7 && stats.localShadowDraws > 0);
    CHECK(renderOne().shadowTilesRendered == 0);
    scene.EditTransform(point).position.x = 0.5f; // only the point light's six views
    scene.UpdateTransforms();
    CHECK(renderOne().shadowTilesRendered == 6);
    const Entity farAway = scene.CreateEntity("Far");
    registry.Emplace<MeshRenderer>(farAway, MeshRenderer{.model = h, .meshIndex = 0});
    scene.EditTransform(farAway).position = glm::vec3(0.0f, 0.0f, -100.0f); // out of every light's range
    scene.UpdateTransforms();
    CHECK(renderOne().shadowTilesRendered == 0);
    renderer.localShadows.depthBias += 0.5f; // baked into the maps
    CHECK(renderOne().shadowTilesRendered == 7);
    renderer.localShadows.depthBias -= 0.5f;

    // Budget, per-light flag, runtime atlas resize, debug view.
    renderer.post.debugView = DebugView::ShadowAtlas;
    CHECK(render().shadowTiles == 7);
    renderer.post.debugView        = DebugView::None;
    renderer.localShadows.maxLights = 1;
    CHECK(render().shadowedLights == 1);
    renderer.localShadows.maxLights = 8;
    renderer.localShadows.atlasSize = 1024; // recreated while earlier frames may still sample the old one
    stats = render();
    CHECK(stats.shadowedLights == 2 && stats.shadowTiles == 7);
    registry.Get<Light>(spot).castShadows = false;
    scene.MarkChanged(spot);
    CHECK(render().shadowTiles == 6);
    registry.Get<Light>(spot).castShadows = true;
    scene.MarkChanged(spot);
    renderer.localShadows.enabled = false;
    stats                         = render();
    CHECK(stats.shadowedLights == 0 && stats.lights == 2);
    renderer.localShadows.enabled = true;

    // More lights than a cluster holds: the list is truncated, nothing breaks.
    for (int i = 0; i < 300; ++i)
        addLight({0.01f * static_cast<float>(i % 17), 0.5f, 0.01f * static_cast<float>(i / 17)},
                 {.intensity = 0.05f, .range = 3.0f});
    scene.UpdateTransforms();
    CHECK(render().lights == 302);

    renderer.lights.enabled = false;
    stats                   = render();
    CHECK(stats.lights == 0 && stats.lightsTotal == 304);

    F().assets->Release(h);
}

TEST_CASE(Scene_SpatialIndexSync)
{
    // Meshes wait for their model, then follow moves and destruction; queries match brute force.
    Scene             scene;
    SpatialIndex      index;
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    std::vector<Entity> boxes;
    for (int x = 0; x < 10; ++x)
        for (int z = 0; z < 10; ++z) {
            const Entity e = scene.CreateEntity("Box");
            scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
            scene.EditTransform(e).position = glm::vec3(static_cast<float>(x) * 3.0f, 0.0f, static_cast<float>(z) * 3.0f);
            boxes.push_back(e);
        }
    const Entity lamp = scene.CreateEntity("Lamp");
    scene.GetRegistry().Emplace<Light>(lamp, Light{.intensity = 1.0f, .range = 2.0f});
    scene.UpdateTransforms();
    index.Sync(scene, *F().assets);
    CHECK(index.LightCount() == 1);
    if (F().assets->State(box) != AssetState::Ready) // usually still loading here
        CHECK(index.MeshCount() == 0 && index.LastSync().pending == 100);
    CHECK(F().Pump([&] { return Settled(box); }));
    index.Sync(scene, *F().assets);
    CHECK(index.MeshCount() == 100 && index.SubmeshCount() == 100 && index.LastSync().pending == 0);
    CHECK(index.MeshTree().Validate() && index.MeshTree().Height() <= 16);

    // Raycast straight down onto box (2, 3) at (6, 0, 9).
    const auto hit = index.Raycast(glm::vec3(6.0f, 10.0f, 9.0f), glm::vec3(0.0f, -1.0f, 0.0f));
    CHECK(hit.has_value() && hit->entity == boxes[2 * 10 + 3] && std::abs(hit->distance - 9.5f) < 1e-3f);
    CHECK(!index.Raycast(glm::vec3(1.5f, 10.0f, 1.5f), glm::vec3(0.0f, -1.0f, 0.0f)).has_value()); // between boxes

    // Frustum query == brute force over the tight bounds.
    const glm::mat4 viewProj = PerspectiveReverseZ(glm::radians(40.0f), 1.0f, 0.1f) *
                               glm::lookAt(glm::vec3(-5.0f, 8.0f, -5.0f), glm::vec3(10.0f, 0.0f, 10.0f), glm::vec3(0, 1, 0));
    const Frustum       frustum = Frustum::FromViewProjection(viewProj);
    std::vector<Entity> found;
    index.QueryMeshes(frustum, [&](const SpatialIndex::MeshProxy& p) { found.push_back(p.entity); });
    std::size_t expected = 0;
    for (Entity e : boxes) {
        const bool inside = frustum.Intersects(*index.Bounds(e));
        expected += inside ? 1 : 0;
        CHECK(inside == (std::ranges::find(found, e) != found.end()));
    }
    CHECK(found.size() == expected && expected > 0 && expected < boxes.size());

    // Move one box far away, destroy another.
    scene.EditTransform(boxes[0]).position = glm::vec3(500.0f, 0.0f, 0.0f);
    scene.DestroyEntity(boxes[1]);
    scene.UpdateTransforms();
    index.Sync(scene, *F().assets);
    CHECK(index.MeshCount() == 99 && !index.Bounds(boxes[1]).has_value());
    CHECK(index.Bounds(boxes[0]).has_value() && index.Bounds(boxes[0])->min.x > 499.0f);
    CHECK(index.ChangedRegions().size() == 3); // old + new bounds of the moved box, the destroyed one
    CHECK(index.MeshTree().Validate());
    F().assets->Release(box);
}

TEST_CASE(Render_PickingAndOutline)
{
    // Entity IDs from the prepass: pick the box in the middle of the image and the sky in a corner.
    const ModelHandle h = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 2.0f});
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model != nullptr);
    if (!model)
        return;
    Scene        scene;
    const Entity root = InstantiateModel(scene, h, *model);
    const Entity box  = scene.GetRegistry().Get<Hierarchy>(root).children.at(0);
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.overlay.picking  = true;
    renderer.overlay.outlined = {box};
    const glm::vec3  eye{0.0f, 0.0f, 6.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 320.0f / 240.0f, 0.05f),
                            .position   = eye,
                            .nearPlane  = 0.05f};
    const auto pick = [&](std::uint32_t x, std::uint32_t y) -> std::optional<Entity> {
        std::optional<Entity> result;
        bool                  requested = false;
        for (int i = 0; i < 8 && !result; ++i)
            if (auto frame = F().renderer->BeginFrame()) {
                if (!requested) { // the output is the swapchain image here (320 x 240)
                    renderer.RequestPick(x * frame->extent.width / 320, y * frame->extent.height / 240);
                    requested = true;
                }
                renderer.Render(*frame, scene, camera);
                F().renderer->EndFrame(*frame);
                result = renderer.TakePickResult();
            }
        return result;
    };
    const auto center = pick(160, 120);
    CHECK(center.has_value() && *center == box);
    const auto corner = pick(2, 2);
    CHECK(corner.has_value() && *corner == NullEntity);

    renderer.overlay.picking = false; // releases the ID target; outline ignored
    CHECK(!pick(160, 120).has_value());
    F().assets->Release(h);
}

TEST_CASE(SceneFile_SaveLoadRoundTrip)
{
    // Files: models by path (relative to the scene) or primitive recipe, lights, settings, camera.
    Scene             scene;
    Registry&         r      = scene.GetRegistry();
    const ModelHandle boxTex = F().assets->LoadModel(kBox);
    const ModelHandle plane  = F().assets->CreatePrimitive({.shape = PrimitiveShape::Plane, .size = 10.0f});
    const Entity      a      = scene.CreateEntity("A");
    r.Emplace<MeshRenderer>(a, MeshRenderer{.model = boxTex, .meshIndex = 0});
    const Entity b = scene.CreateEntity("B", a);
    r.Emplace<MeshRenderer>(b, MeshRenderer{.model = plane, .meshIndex = 0});
    scene.EditTransform(b).position = glm::vec3(1.0f, 2.0f, 3.0f);
    const Entity lamp = scene.CreateEntity("Lamp", b);
    r.Emplace<Light>(lamp, Light{.type = LightType::Spot, .intensity = 9.0f, .outerConeAngle = 0.5f});
    const ModelHandle generated = F().assets->CreateModel(MakePlane("Tmp", 1.0f, MaterialData{}));
    const Entity      skipped   = scene.CreateEntity("Generated");
    r.Emplace<MeshRenderer>(skipped, MeshRenderer{.model = generated, .meshIndex = 0});

    SceneRenderer settings(*F().renderer, *F().context, *F().assets);
    settings.post.tonemapper      = Tonemapper::Aces;
    settings.localShadows.maxLights = 3;
    settings.culling.occlusion      = false;
    FlyCamera camera;
    camera.position = glm::vec3(4.0f, 5.0f, 6.0f);
    camera.yaw      = 1.25f;
    PhysicsSettings physics;
    physics.gravity        = {0.0f, -3.0f, 0.0f};
    physics.collisionSteps = 3;
    physics.interpolate    = false;
    physics.SetLayerCollision(2, 7, false);

    const fs::path file = fs::path(ENGINE_ASSET_DIR) / "test_roundtrip.scene.json"; // next to the models
    SaveSceneFile(file, scene, *F().assets, {.renderer = &settings, .camera = &camera, .physics = &physics});

    Scene         loaded;
    SceneRenderer settings2(*F().renderer, *F().context, *F().assets);
    FlyCamera       camera2;
    PhysicsSettings physics2;
    const auto      handles =
        LoadSceneFile(file, loaded, *F().assets, {.renderer = &settings2, .camera = &camera2, .physics = &physics2});
    fs::remove(file);

    Registry& r2 = loaded.GetRegistry();
    CHECK(r2.AliveCount() == 4 && handles.size() == 2);
    const Entity a2    = loaded.FindByUuid(r.Get<Uuid>(a).value);
    const Entity b2    = loaded.FindByUuid(r.Get<Uuid>(b).value);
    const Entity lamp2 = loaded.FindByUuid(r.Get<Uuid>(lamp).value);
    const Entity gen2  = loaded.FindByUuid(r.Get<Uuid>(skipped).value);
    CHECK(a2 != NullEntity && b2 != NullEntity && lamp2 != NullEntity && gen2 != NullEntity);
    if (a2 == NullEntity || b2 == NullEntity || lamp2 == NullEntity || gen2 == NullEntity)
        return;
    CHECK(r2.Get<Hierarchy>(b2).parent == a2 && r2.Get<Hierarchy>(lamp2).parent == b2);
    CHECK(r2.Get<Transform>(b2).position == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(r2.Get<MeshRenderer>(a2).model == boxTex); // cache hit: same handle, refcount + 1
    CHECK(r2.Get<MeshRenderer>(b2).model == plane);
    CHECK(F().assets->RefCount(boxTex) == 2 && F().assets->RefCount(plane) == 2);
    CHECK(r2.Has<Light>(lamp2) && r2.Get<Light>(lamp2).intensity == 9.0f && r2.Get<Light>(lamp2).outerConeAngle == 0.5f);
    CHECK(!r2.Has<MeshRenderer>(gen2)); // generated models cannot be saved
    CHECK(settings2.post.tonemapper == Tonemapper::Aces && settings2.localShadows.maxLights == 3);
    CHECK(!settings2.culling.occlusion && settings2.culling.gpuDriven);
    CHECK(camera2.position == glm::vec3(4.0f, 5.0f, 6.0f) && camera2.yaw == 1.25f);
    CHECK(physics2.gravity == physics.gravity && physics2.collisionSteps == 3 && !physics2.interpolate);
    CHECK(physics2.layerCollision == physics.layerCollision && !physics2.LayersCollide(7, 2));

    // A file from before 2D does not know the plain background: the one of another scene does not stay.
    const fs::path old = fs::path(ENGINE_ASSET_DIR) / "test_old.scene.json";
    { std::ofstream(old) << R"({"version": 1, "entities": [], "renderer": {"lighting": {"sunIntensity": 2.0}}})"; }
    settings2.lighting.plainBackground = true;
    Scene empty;
    (void)LoadSceneFile(old, empty, *F().assets, {.renderer = &settings2});
    fs::remove(old);
    CHECK(!settings2.lighting.plainBackground && settings2.lighting.sky.sunIntensity == 2.0f);

    // Broken files throw and leave the scene alone.
    const fs::path broken = fs::path(ENGINE_ASSET_DIR) / "test_broken.scene.json";
    { std::ofstream(broken) << R"({"version": 1, "entities": [{"uuid": 5, "name": "X", "mesh": {"model": {}}}]})"; }
    bool threw = false;
    try {
        (void)LoadSceneFile(broken, loaded, *F().assets);
    } catch (const std::exception&) {
        threw = true;
    }
    fs::remove(broken);
    CHECK(threw && r2.AliveCount() == 4);

    for (ModelHandle handle : handles)
        F().assets->Release(handle);
    for (ModelHandle handle : {boxTex, plane, generated})
        F().assets->Release(handle);
}

// The UI scale (display scaling) applies once, however often it changes, and back to 100 % exactly.
TEST_CASE(Editor_UiScale)
{
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context  = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    Ui::ApplyTheme();
    const ImGuiStyle normal = ImGui::GetStyle();
    CHECK(Ui::Px(10.0f) == 10.0f && normal.FontScaleDpi == 1.0f);
    for (const float scale : {1.5f, 2.0f, 1.5f, 1.5f}) {
        Ui::SetScale(scale);
        const ImGuiStyle& s = ImGui::GetStyle();
        CHECK(s.FontScaleDpi == scale && s.FontSizeBase == normal.FontSizeBase);
        CHECK(s.WindowPadding.x == normal.WindowPadding.x * scale && s.ScrollbarSize == normal.ScrollbarSize * scale);
        CHECK(s.Colors[ImGuiCol_WindowBg].x == normal.Colors[ImGuiCol_WindowBg].x);
        CHECK(Ui::Px(10.0f) == 10.0f * scale && Ui::Px(ImVec2(0.0f, -4.0f)).y == -4.0f * scale);
    }
    Ui::SetScale(1.0f);
    CHECK(ImGui::GetStyle().WindowPadding.x == normal.WindowPadding.x && ImGui::GetStyle().FramePadding.y == normal.FramePadding.y);
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
}

TEST_CASE(Editor_FramesSelectionAndToggle)
{
    // Editor frame flow (viewport texture + UI into the swapchain) under validation, recreated
    // like the Sandbox's F1 toggle.
    const ModelHandle h = F().assets->LoadModel(kBox);
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model != nullptr);
    if (!model)
        return;

    Scene         scene;
    const Entity  root = InstantiateModel(scene, h, *model);
    const Entity  spot = scene.CreateEntity("Spot");
    scene.GetRegistry().Emplace<Light>(spot, Light{.type = LightType::Spot, .intensity = 5.0f});
    scene.EditTransform(spot).position = glm::vec3(0.5f, 1.0f, 1.0f);
    const Entity point = scene.CreateEntity("Point");
    scene.GetRegistry().Emplace<Light>(point, Light{.intensity = 5.0f, .range = 2.0f});
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera camera;
    camera.position = glm::vec3(0.0f, 1.0f, 4.0f);

    std::vector<ModelHandle> modelRefs;
    const EditorContext      context{.window        = *F().window,
                                     .renderer      = *F().renderer,
                                     .scene         = scene,
                                     .assets        = *F().assets,
                                     .sceneRenderer = sceneRenderer,
                                     .camera        = camera,
                                     .modelRefs     = modelRefs,
                                     .layoutFile    = {}}; // the default layout, nothing saved
    const auto runFrames = [&](Editor& editor, int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
        }
    };

    for (int round = 0; round < 2; ++round) {
        Editor editor(context);
        editor.Select(root);
        runFrames(editor, 6);
        CHECK(editor.Selected() == root);
        CHECK(editor.ViewportAspect() > 0.0f);
        CHECK(!editor.WantsKeyboard());

        bool uiScope = false;
        for (const GpuTiming& t : F().renderer->Profiler().Results())
            uiScope |= std::string_view{t.name} == "Editor UI";
        CHECK(!F().renderer->Profiler().Supported() || uiScope);
        CHECK(sceneRenderer.Stats().drawCalls > 0); // the scene went into the viewport texture
        CHECK(sceneRenderer.Stats().lightsTotal == 2);

        // Light overlay with a selected spot / point light (cone and range sphere).
        for (Entity light : {spot, point}) {
            editor.Select(light);
            runFrames(editor, 2);
            CHECK(editor.Selected() == light);
        }

        if (round == 1) { // selection of a destroyed entity is dropped
            editor.Select(root);
            scene.DestroyEntity(root);
            runFrames(editor, 2);
            CHECK(editor.Selected() == NullEntity);
        }
    }
    F().assets->Release(h);
}

// The viewport driven like a user: click into it, then keys and mouse move the camera; Play turns
// them into a figure that walks through the scene.
TEST_CASE(Editor_MoveAroundAndPlayAsAFigure)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    glfwSetWindowSize(F().window->Native(), 1280, 800);
    Scene         scene;
    Registry&     r = scene.GetRegistry();
    PhysicsWorld  physics(*F().jobs, F().events);
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    LevelStreamer            streamer(*F().jobs, F().assets.get());
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .streaming     = &streamer,
                   .layoutFile    = {}});
    editor.SetPlayFigure(true);
    // Only simulated input: a real desktop (the Windows CI) also sends focus losses, which release all keys, and
    // moves the real cursor.
    EventBus   inputEvents;
    Input      input(inputEvents);
    glm::vec2  pointer(-1.0f);
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            inputEvents.Flush();
            if (pointer.x >= 0.0f && !camera.IsCaptured())
                editor.SimulateMouse(pointer);
            editor.UpdateCamera(input, 1.0f / 60.0f);
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
            input.NewFrame();
        }
    };
    const auto key = [&](int code, bool down) { inputEvents.Publish(KeyEvent{code, 0, down ? InputAction::Press : InputAction::Release, 0}); };
    const auto button = [&](int code, bool down) {
        inputEvents.Publish(MouseButtonEvent{code, down ? InputAction::Press : InputAction::Release, 0});
    };
    glm::dvec2 cursor(0.0);
    const auto mouse = [&](double dx, double dy) { // motion of a captured cursor
        inputEvents.Publish(MouseMoveEvent{cursor.x, cursor.y}); // the first one after a capture is dropped
        cursor += glm::dvec2(dx, dy);
        inputEvents.Publish(MouseMoveEvent{cursor.x, cursor.y});
    };
    const auto hold = [&](int code, int frames) {
        key(code, true);
        runFrames(frames);
        key(code, false);
        runFrames(1);
    };
    const auto close = [](const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b) < 1e-3f; };

    camera.position = {0.0f, 1.7f, 6.0f};
    camera.LookAt({0.0f, 1.7f, 0.0f});
    runFrames(5);
    const glm::vec4 rect = editor.ViewportRect();
    CHECK(rect.z > 100.0f && rect.w > 100.0f);
    const glm::vec2 center(rect.x + rect.z * 0.5f, rect.y + rect.w * 0.5f);

    pointer = center;

    // --- Editor camera ---
    // A click into the view, then W/A/S/D without a mouse button.
    editor.SimulateMouse(center);
    runFrames(2);
    CHECK(editor.ViewportHovered());
    editor.SimulateMouse(center, 0, true);
    runFrames(1);
    editor.SimulateMouse(center, 0, false);
    runFrames(2);
    hold(Key::W, 30);
    CHECK(camera.position.z < 5.0f && std::abs(camera.position.x) < 1e-3f);
    // Ctrl+D duplicates; it is not a step to the right, also when Ctrl is let go first.
    const glm::vec3 rest = camera.position;
    key(Key::LeftControl, true);
    key(Key::D, true);
    runFrames(3);
    key(Key::LeftControl, false);
    runFrames(3);
    key(Key::D, false);
    runFrames(1);
    CHECK(camera.position == rest);
    hold(Key::D, 3);
    CHECK(camera.position.x > 0.05f);
    // Arrow keys turn (a touchpad has no right button to hold).
    const float yaw = camera.yaw;
    hold(Key::Right, 10);
    CHECK(camera.yaw > yaw + 0.05f);
    // The wheel moves along the view.
    const glm::vec3 beforeWheel = camera.position;
    inputEvents.Publish(MouseScrollEvent{0.0, 1.0});
    runFrames(1);
    CHECK(glm::dot(camera.position - beforeWheel, camera.Forward()) > 0.5f);
    // Right button: look around, with the cursor captured.
    const float beforeLook = camera.yaw;
    button(MouseButton::Right, true);
    runFrames(1);
    CHECK(camera.IsCaptured());
    mouse(-200.0, 0.0);
    runFrames(1);
    button(MouseButton::Right, false);
    runFrames(1);
    CHECK(!camera.IsCaptured() && camera.yaw < beforeLook - 0.1f);

    // New primitives are solid; the plane is the floor of the figure below. (Alt + drag: around it.)
    const Entity floor = editor.CreatePrimitiveEntity(PrimitiveShape::Plane);
    CHECK(r.Get<RigidBody>(floor).type == BodyType::Static && r.Has<Collider>(floor));
    scene.EditTransform(floor) = Transform{.position = glm::vec3(0.0f), .scale = glm::vec3(50.0f, 1.0f, 50.0f)};
    editor.Select(NullEntity);
    const Entity box = editor.CreatePrimitiveEntity(PrimitiveShape::Box);
    CHECK(r.Get<RigidBody>(box).type == BodyType::Static && r.Has<Collider>(box));
    scene.EditTransform(box).position = glm::vec3(0.0f, 0.5f, 0.0f);
    editor.Select(box);
    CHECK(F().Pump([&] {
        return std::ranges::all_of(modelRefs, [](ModelHandle m) { return Settled(m); });
    }));
    camera.position = {0.0f, 1.7f, 6.0f};
    camera.LookAt({0.0f, 1.0f, 0.0f});
    editor.SimulateMouse(center);
    runFrames(3);
    const glm::vec3 pivot(0.0f, 0.5f, 0.0f);
    const float     distance = glm::length(camera.position - pivot);
    key(Key::LeftAlt, true);
    button(MouseButton::Left, true);
    runFrames(1);
    mouse(300.0, 0.0);
    runFrames(1);
    button(MouseButton::Left, false);
    key(Key::LeftAlt, false);
    runFrames(1);
    CHECK(std::abs(camera.position.x) > 1.0f && std::abs(glm::length(camera.position - pivot) - distance) < 0.05f);
    CHECK(editor.Selected() == box); // the drag did not click into the scene

    // --- Play as a figure (the scene has none) ---
    camera.position = {0.0f, 1.7f, 8.0f};
    camera.LookAt({0.0f, 1.7f, 0.0f});
    runFrames(1);
    const glm::vec3   editPosition = camera.position;
    const float       editYaw = camera.yaw, editFov = camera.fovY;
    const std::size_t entities = r.AliveCount();
    editor.Play();
    runFrames(5);
    CHECK(editor.FigureActive() && camera.IsCaptured());
    CHECK(std::abs(camera.position.y - 1.65f) < 0.05f && std::abs(camera.position.z - 8.0f) < 0.1f); // its eyes
    CHECK(camera.Forward().z < -0.99f);                                                              // looks where the camera did
    hold(Key::W, 60);
    const float walked = 8.0f - camera.position.z;
    CHECK(walked > 2.0f && walked < 3.5f && std::abs(camera.position.y - 1.65f) < 0.05f);
    hold(Key::W, 180); // the box (3 m) stops it
    CHECK(camera.position.z > 1.7f && camera.position.z < 1.9f);
    mouse(400.0, 0.0);
    runFrames(1);
    CHECK(camera.Forward().x > 0.5f);
    // The figure has the mouse: Ctrl can be one of its keys and does not stop it.
    const float beforeCtrl = camera.position.x;
    key(Key::LeftControl, true);
    hold(Key::W, 30);
    key(Key::LeftControl, false);
    runFrames(1);
    CHECK(camera.position.x > beforeCtrl + 0.5f);

    // Esc gives the mouse back (the figure stays), a click takes it again.
    hold(Key::Escape, 1);
    CHECK(editor.FigureActive() && !camera.IsCaptured() && editor.GetPlayState() == PlayState::Playing);
    editor.SimulateMouse(center);
    runFrames(2);
    button(MouseButton::Left, true);
    runFrames(1);
    button(MouseButton::Left, false);
    runFrames(1);
    CHECK(camera.IsCaptured());

    // Pause: the camera is free; Play goes on with the figure.
    editor.Pause();
    runFrames(2);
    CHECK(!editor.FigureActive() && !camera.IsCaptured());
    editor.Play();
    runFrames(2);
    CHECK(editor.FigureActive());

    editor.Stop();
    runFrames(2);
    CHECK(!editor.FigureActive() && !camera.IsCaptured());
    CHECK(close(camera.position, editPosition) && std::abs(camera.yaw - editYaw) < 1e-4f && camera.fovY == editFov);
    CHECK(r.AliveCount() == entities); // figure and Player Camera are gone

    // Switched off, and without ground: the camera flies as before.
    editor.SetPlayFigure(false);
    editor.Play();
    runFrames(3);
    CHECK(!editor.FigureActive() && r.AliveCount() == entities);
    editor.Stop();
    editor.SetPlayFigure(true);
    camera.position = {500.0f, 2.0f, 0.0f};
    editor.Play();
    runFrames(3);
    CHECK(!editor.FigureActive() && r.AliveCount() == entities);
    // The ground comes a little later (a streamed level): the figure starts then.
    const Entity late = scene.CreateEntity("Streamed ground");
    scene.EditTransform(late).position = {500.0f, -0.5f, 0.0f};
    r.Emplace<RigidBody>(late, RigidBody{.type = BodyType::Static});
    r.Emplace<Collider>(late, Collider{.halfExtents = glm::vec3(5.0f, 0.5f, 5.0f)});
    runFrames(3);
    CHECK(editor.FigureActive() && std::abs(camera.position.x - 500.0f) < 0.1f);
    editor.Stop();
    CHECK(r.AliveCount() == entities);

    // Not in a scene that a blueprint shows through its own camera. A camera without one is fine.
    const Entity gameCamera = scene.CreateEntity("Game Camera");
    r.Emplace<CameraComponent>(gameCamera);
    const auto findCamera = [&, uuid = r.Get<Uuid>(gameCamera).value] { return scene.FindByUuid(uuid); }; // Stop recreates entities
    scene.EditTransform(gameCamera).position = {0.0f, 20.0f, 0.0f};
    camera.position = {0.0f, 1.7f, 8.0f};
    runFrames(1);
    editor.Play();
    runFrames(3);
    CHECK(editor.FigureActive() && !r.Get<CameraComponent>(findCamera()).primary);
    // A script switches to it while playing: the temporary figure makes room.
    scene.GetRegistry().ViewOf<CameraComponent>().Each([&](Entity, CameraComponent& c) { c.primary = false; });
    r.Get<CameraComponent>(findCamera()).primary = true;
    runFrames(3);
    CHECK(!editor.FigureActive() && !camera.IsCaptured() && r.AliveCount() == entities + 1);
    editor.Stop();
    r.Emplace<ScriptComponent>(findCamera());
    editor.Play();
    runFrames(3);
    CHECK(!editor.FigureActive() && r.Get<CameraComponent>(findCamera()).primary);
    editor.Stop();
    scene.DestroyEntity(findCamera());

    // The scene's own player character is used instead of a temporary one.
    camera.position = {0.0f, 1.7f, 8.0f};
    camera.LookAt({0.0f, 1.0f, 0.0f});
    runFrames(1);
    const Entity player = editor.CreatePlayerEntity();
    CHECK(r.Has<PlayerController>(player) && r.Has<CharacterController>(player));
    scene.EditTransform(player).position = glm::vec3(0.0f, 0.0f, 4.0f);
    const std::uint64_t playerUuid = r.Get<Uuid>(player).value;
    runFrames(1);
    editor.Play();
    runFrames(5);
    CHECK(editor.FigureActive());
    CHECK(std::abs(camera.position.z - 8.0f) < 0.2f); // third person: 4 m behind it
    hold(Key::A, 60);
    CHECK(scene.GetTransform(scene.FindByUuid(playerUuid)).position.x < -1.5f);
    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT"))
        CaptureScreen(shot);
    editor.Stop();
    runFrames(1);
    CHECK(scene.GetTransform(scene.FindByUuid(playerUuid)).position == glm::vec3(0.0f, 0.0f, 4.0f));

    // Play from here: it starts below the camera and looks the same way; Stop puts it back.
    const auto figureAt = [&] { return scene.GetTransform(scene.FindByUuid(playerUuid)).position; };
    camera.position = {6.0f, 5.0f, -3.0f};
    camera.LookAt({9.0f, 5.0f, -3.0f});
    runFrames(1);
    editor.Play(PlayStart::Camera);
    runFrames(5);
    CHECK(editor.FigureActive() && glm::length(figureAt() - glm::vec3(6.0f, 0.0f, -3.0f)) < 0.1f);
    CHECK(camera.Forward().x > 0.99f);
    editor.Stop();
    runFrames(1);
    CHECK(figureAt() == glm::vec3(0.0f, 0.0f, 4.0f));
    // Nothing below the camera: its usual place.
    camera.position = {900.0f, 5.0f, 0.0f};
    runFrames(1);
    editor.Play(PlayStart::Camera);
    runFrames(5);
    CHECK(editor.FigureActive() && glm::length(figureAt() - glm::vec3(0.0f, 0.0f, 4.0f)) < 0.1f);
    editor.Stop();
    // With streamed levels the ground may come later: it waits at the camera, so that they load there.
    const Entity volume = scene.CreateEntity("Volume");
    r.Emplace<LevelStreamingVolume>(volume);
    const std::uint64_t volumeUuid = r.Get<Uuid>(volume).value;
    runFrames(1);
    editor.Play(PlayStart::Camera);
    runFrames(5);
    CHECK(glm::length(figureAt() - glm::vec3(900.0f, 5.0f, 0.0f)) < 0.2f);
    const Entity there = scene.CreateEntity("Streamed ground");
    scene.EditTransform(there).position = {900.0f, -0.5f, 0.0f};
    r.Emplace<RigidBody>(there, RigidBody{.type = BodyType::Static});
    r.Emplace<Collider>(there, Collider{.halfExtents = glm::vec3(5.0f, 0.5f, 5.0f)});
    runFrames(10);
    CHECK(glm::length(figureAt() - glm::vec3(900.0f, 0.0f, 0.0f)) < 0.1f);
    editor.Stop();
    scene.DestroyEntity(scene.FindByUuid(volumeUuid));
    runFrames(1);
    editor.Play(); // and not from there the next time
    runFrames(2);
    CHECK(glm::length(figureAt() - glm::vec3(0.0f, 0.0f, 4.0f)) < 0.1f);
    editor.Stop();
    runFrames(1);
    CHECK(editor.Undo());
    CHECK(scene.FindByUuid(playerUuid) == NullEntity);

    glfwSetWindowSize(F().window->Native(), 320, 240);
    runFrames(3);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_ChangesSinceSaving)
{
    const std::uint32_t         errorsBefore = VulkanContext::ValidationErrorCount();
    const std::filesystem::path dir          = std::filesystem::temp_directory_path() / "ungine_changes_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::filesystem::path file = dir / "Changes.scene.json";
    glfwSetWindowSize(F().window->Native(), 1280, 800);
    {
        Scene         scene;
        SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
        sceneRenderer.shadows.resolution = 512;
        FlyCamera                camera;
        std::vector<ModelHandle> modelRefs;
        const auto               make = [&] {
            return Editor({.window        = *F().window,
                           .renderer      = *F().renderer,
                           .scene         = scene,
                           .assets        = *F().assets,
                           .sceneRenderer = sceneRenderer,
                           .camera        = camera,
                           .modelRefs     = modelRefs,
                           .layoutFile    = {}});
        };
        Editor     editor = make();
        const auto frames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        CHECK(editor.ChangesSinceSaving().empty());
        const Entity box = editor.CreatePrimitiveEntity(PrimitiveShape::Box);
        CHECK(editor.ChangesSinceSaving().size() == 1 && editor.ChangesSinceSaving()[0].kind == SceneChange::Kind::Added); // never saved
        CHECK(editor.SaveScene(file) && editor.ChangesSinceSaving().empty());
        const std::uint64_t boxId = scene.GetRegistry().Get<Uuid>(box).value;

        CHECK(editor.OpenScene(file));
        frames(5); // (its model is there now)
        CHECK(!editor.HasUnsavedChanges() && editor.ChangesSinceSaving().empty());
        editor.Select(scene.FindByUuid(boxId));
        editor.DuplicateSelection();
        const auto& added = editor.ChangesSinceSaving();
        CHECK(added.size() == 1 && added[0].kind == SceneChange::Kind::Added);
        editor.Select(scene.FindByUuid(boxId));
        editor.DeleteSelection();
        const auto& changed = editor.ChangesSinceSaving();
        CHECK(changed.size() == 2 && changed[1].kind == SceneChange::Kind::Removed && changed[1].uuid == boxId);
        CHECK(editor.OpenWindow("changes") == "Changes");
        frames(5);
        if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT"))
            CaptureScreen(shot);
        CHECK(editor.Undo() && editor.ChangesSinceSaving().size() == 1);
        CHECK(editor.Undo() && editor.ChangesSinceSaving().empty());
        CHECK(editor.Redo() && editor.SaveScene(file) && editor.ChangesSinceSaving().empty());
        editor.NewScene();
        CHECK(editor.ChangesSinceSaving().empty());
    }
    glfwSetWindowSize(F().window->Native(), 320, 240);
    std::filesystem::remove_all(dir);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Renderer_SurvivesFailedSwapchains)
{
    // The driver cannot make a swapchain for a moment (display switched, laptop woke up).
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const auto          frames       = [&](int count) {
        int rendered = 0;
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            if (auto frame = F().renderer->BeginFrame()) {
                F().renderer->EndFrame(*frame);
                ++rendered;
            }
        }
        return rendered;
    };
    CHECK(frames(5) > 0);
    for (int round = 0; round < 3; ++round) {
        F().renderer->InjectSwapchainFailuresForTesting(4);
        CHECK(frames(4) == 0);
        CHECK(frames(10) > 5); // it is back
    }
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_UndoRedoDuplicateAndSceneFiles)
{
    const ModelHandle h = F().assets->LoadModel(kBox);
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model != nullptr);
    if (!model)
        return;

    Scene         scene;
    Registry&     r     = scene.GetRegistry();
    const Entity  root  = InstantiateModel(scene, h, *model); // root + 1 mesh node
    const Entity  light = scene.CreateEntity("Light");
    r.Emplace<Light>(light, Light{.intensity = 3.0f});
    const std::uint64_t rootUuid  = r.Get<Uuid>(root).value;
    const std::uint64_t lightUuid = r.Get<Uuid>(light).value;
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .layoutFile    = {}});
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const std::size_t subtree      = 1 + model->nodes.size(); // root + one entity per node
    const std::size_t rootChildren = r.Get<Hierarchy>(root).children.size();
    const std::size_t initial      = r.AliveCount();
    CHECK(initial == subtree + 1);

    // Selection outline covers the meshes below the selected root; picking target is on.
    editor.Select(root);
    runFrames(2);
    CHECK(sceneRenderer.overlay.picking && sceneRenderer.overlay.outlined.size() == 1);

    // Duplicate: subtree copied with new UUIDs and selected; undo / redo recreate the same copy.
    editor.DuplicateSelection();
    CHECK(r.AliveCount() == initial + subtree && editor.Selection().size() == 1 && editor.Selected() != root);
    const std::uint64_t copyUuid = r.Get<Uuid>(editor.Selected()).value;
    CHECK(copyUuid != rootUuid && editor.CanUndo() && editor.HasUnsavedChanges());
    CHECK(editor.Undo() && r.AliveCount() == initial && scene.FindByUuid(copyUuid) == NullEntity);
    CHECK(editor.Redo() && r.AliveCount() == initial + subtree && scene.FindByUuid(copyUuid) != NullEntity);
    CHECK(editor.Undo());

    // Multi-selection delete, undo restores both with their UUIDs and hierarchy.
    editor.Select(root);
    editor.ToggleSelection(light);
    CHECK(editor.Selection().size() == 2);
    editor.DeleteSelection();
    CHECK(r.AliveCount() == 0 && editor.Selection().empty());
    CHECK(editor.Undo() && r.AliveCount() == initial);
    const Entity root2 = scene.FindByUuid(rootUuid);
    CHECK(root2 != NullEntity && scene.FindByUuid(lightUuid) != NullEntity);
    CHECK(root2 != NullEntity && r.Get<Hierarchy>(root2).children.size() == rootChildren);
    CHECK(editor.Redo() && r.AliveCount() == 0);
    CHECK(editor.Undo() && r.AliveCount() == initial);
    runFrames(2); // restored entities render

    // Box selection: meshes whose bounds center and lights whose position project into the box.
    std::size_t meshes = 0;
    r.ViewOf<MeshRenderer>().Each([&](Entity, MeshRenderer&) { ++meshes; });
    editor.SelectInRect({0.0f, 0.0f}, {1e5f, 1e5f}, false);
    CHECK(meshes > 0 && editor.Selection().size() == meshes + 1);
    editor.SelectInRect({0.0f, 0.0f}, {2.0f, 2.0f}, true); // additive, empty corner: unchanged
    CHECK(editor.Selection().size() == meshes + 1);
    editor.SelectInRect({0.0f, 0.0f}, {2.0f, 2.0f}, false);
    CHECK(editor.Selection().empty());

    // Save, new scene, open: same content, clean history, model refs owned by the application.
    const fs::path file = fs::path(ENGINE_ASSET_DIR) / "test_editor.scene.json";
    CHECK(editor.SaveScene(file) && !editor.HasUnsavedChanges() && editor.ScenePath() == file);
    editor.NewScene();
    CHECK(r.AliveCount() == 0 && !editor.CanUndo() && editor.ScenePath().empty());
    CHECK(editor.OpenScene(file));
    CHECK(r.AliveCount() == initial && scene.FindByUuid(rootUuid) != NullEntity && !modelRefs.empty());
    CHECK(!editor.CanUndo() && !editor.HasUnsavedChanges());
    runFrames(3);
    fs::remove(file);

    // A broken file leaves the scene alone.
    const fs::path broken = fs::path(ENGINE_ASSET_DIR) / "test_editor_broken.scene.json";
    { std::ofstream(broken) << "{ not json"; }
    CHECK(!editor.OpenScene(broken) && r.AliveCount() == initial);
    fs::remove(broken);

    // An older file without renderer settings, and a new scene: the sun they start with, not the one of the scene before.
    const glm::vec3 sun = sceneRenderer.lighting.sky.sunDirection;
    const fs::path  old = fs::path(ENGINE_ASSET_DIR) / "test_editor_old.scene.json";
    { std::ofstream(old) << R"({"version": 1, "entities": []})"; }
    for (const bool open : {true, false}) {
        sceneRenderer.lighting.sky.sunDirection = glm::normalize(glm::vec3(0.9f, 0.1f, 0.2f));
        sceneRenderer.fog.enabled               = true;
        if (open)
            CHECK(editor.OpenScene(old));
        else
            editor.NewScene();
        CHECK(glm::distance(sceneRenderer.lighting.sky.sunDirection, sun) < 1e-4f && !sceneRenderer.fog.enabled);
        CHECK(sceneRenderer.shadows.resolution == 512 && !editor.HasUnsavedChanges());
    }
    fs::remove(old);

    for (ModelHandle ref : modelRefs)
        F().assets->Release(ref);
    F().assets->Release(h);
}

TEST_CASE(Physics_MeshColliderAndEditorPlayStop)
{
    Scene        scene;
    Registry&    r = scene.GetRegistry();
    PhysicsWorld physics(*F().jobs, F().events, F().assets.get());

    // Mesh collider on a model that is still loading: pending until it is Ready.
    const ModelHandle h    = F().assets->LoadModel(kBox);
    const Entity      mesh = scene.CreateEntity("Mesh");
    r.Emplace<MeshRenderer>(mesh, MeshRenderer{.model = h, .meshIndex = 0});
    r.Emplace<RigidBody>(mesh, RigidBody{.type = BodyType::Dynamic}); // falls back to static
    r.Emplace<Collider>(mesh, Collider{.shape = ColliderShape::Mesh});
    scene.EditTransform(mesh).scale = {2.0f, 1.0f, 2.0f};
    physics.Sync(scene);
    CHECK(!physics.HasBody(mesh) && physics.Stats().pendingMeshes == 1);
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model != nullptr && !model->collisionPositions.empty());
    if (!model)
        return;
    physics.Sync(scene);
    CHECK(physics.HasBody(mesh) && physics.Activity(mesh) == BodyActivity::Static);

    // The ray hits the scaled triangles (top face of the box mesh).
    Aabb local{glm::vec3(1e30f), glm::vec3(-1e30f)};
    for (const Submesh& sm : model->meshes[0].submeshes) {
        local.min = glm::min(local.min, sm.boundsMin);
        local.max = glm::max(local.max, sm.boundsMax);
    }
    const Aabb world = TransformAabb(local, r.Get<WorldTransform>(mesh).matrix);
    const auto hit   = physics.Raycast({0.25f, 10.0f, 0.25f}, {0.0f, -1.0f, 0.0f}, 100.0f);
    CHECK(hit && hit->entity == mesh && std::abs(hit->point.y - world.max.y) < 1e-3f);
    const auto side = physics.Raycast({10.0f, 0.5f * (world.min.y + world.max.y), 0.0f}, {-1.0f, 0.0f, 0.0f}, 100.0f);
    CHECK(side && std::abs(side->point.x - world.max.x) < 1e-3f && glm::dot(side->normal, glm::vec3(1, 0, 0)) > 0.99f);

    // Editor Play / Pause / Step / Stop.
    const Entity ball = scene.CreateEntity("Ball");
    scene.EditTransform(ball).position = {0.0f, world.max.y + 3.0f, 0.0f};
    r.Emplace<RigidBody>(ball);
    Collider sphere;
    sphere.shape  = ColliderShape::Sphere;
    sphere.radius = 0.25f;
    r.Emplace<Collider>(ball, sphere);
    const std::uint64_t ballUuid = r.Get<Uuid>(ball).value;
    const std::uint64_t meshUuid = r.Get<Uuid>(mesh).value; // entities are recreated by Stop
    const glm::vec3     start    = scene.GetTransform(ball).position;

    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .layoutFile    = {}});
    camera.position = {0.0f, world.max.y + 2.0f, 6.0f};
    camera.LookAt({0.0f, world.max.y, 0.0f});
    const auto runFrames = [&](int count, int stepsPerFrame) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            for (int s = 0; s < stepsPerFrame; ++s)
                editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    editor.Select(ball);
    runFrames(3, 4); // edit mode: FixedUpdate does not simulate, bodies follow the scene
    CHECK(scene.GetTransform(ball).position == start && physics.HasBody(ball));
    const bool couldUndo = editor.CanUndo();

    editor.Play();
    CHECK(editor.GetPlayState() == PlayState::Playing);
    runFrames(20, 6); // 2 s
    const Entity playBall = scene.FindByUuid(ballUuid);
    CHECK(playBall != NullEntity && std::abs(scene.GetTransform(playBall).position.y - (world.max.y + 0.25f)) < 0.03f);
    CHECK(editor.CanUndo() == couldUndo); // no history while playing
    CHECK(!editor.SaveScene(fs::path(ENGINE_ASSET_DIR) / "test_play.scene.json"));
    CHECK(!fs::exists(fs::path(ENGINE_ASSET_DIR) / "test_play.scene.json"));

    // Pause holds, Step advances exactly one fixed step.
    physics.AddImpulse(playBall, {0.0f, 3.0f, 0.0f});
    editor.Pause();
    const glm::vec3 paused = scene.GetTransform(playBall).position;
    runFrames(2, 3);
    CHECK(scene.GetTransform(playBall).position == paused);
    editor.StepOnce();
    runFrames(1, 3);
    CHECK(std::abs(scene.GetTransform(playBall).position.y - paused.y - 3.0f / 60.0f) < 0.02f);

    // Stop restores the scene; the selection follows the UUID.
    editor.Stop();
    CHECK(editor.GetPlayState() == PlayState::Edit);
    const Entity restored = scene.FindByUuid(ballUuid);
    CHECK(restored != NullEntity && scene.GetTransform(restored).position == start);
    CHECK(editor.Selected() == restored);
    runFrames(2, 2);
    CHECK(physics.HasBody(restored) && scene.GetTransform(restored).position == start);
    CHECK(physics.HasBody(scene.FindByUuid(meshUuid)));
    CHECK(scene.CountStaleTransforms() == 0);

    // A second session starts from the restored scene.
    editor.Play();
    runFrames(5, 6);
    CHECK(scene.GetTransform(scene.FindByUuid(ballUuid)).position != start);
    editor.Stop();
    CHECK(scene.GetTransform(scene.FindByUuid(ballUuid)).position == start);

    for (ModelHandle ref : modelRefs)
        F().assets->Release(ref);
    F().assets->Release(h);
}

namespace {
// Renders `frames` frames of `camera` into an offscreen RGBA8 target and returns the last one.
// `overlay` draws on top of the scene (target in COLOR_ATTACHMENT_OPTIMAL).
using OverlayFn = std::function<void(const FrameContext&, VkImageView, VkFormat, VkExtent2D)>;
std::vector<std::uint8_t> RenderImage(SceneRenderer& renderer, Scene& scene, const CameraData& camera, int frames,
                                      const OverlayFn& overlay = {})
{
    constexpr VkExtent2D kExtent{160, 120};
    constexpr VkFormat   kFormat = VK_FORMAT_R8G8B8A8_UNORM;
    Image  target(*F().context, {.extent    = {kExtent.width, kExtent.height, 1},
                                 .format    = kFormat,
                                 .usage     = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                 .debugName = "TestTarget"});
    Buffer readback(*F().context, {.size      = VkDeviceSize{kExtent.width} * kExtent.height * 4,
                                   .usage     = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                   .memory    = MemoryUsage::Readback,
                                   .debugName = "TestReadback"});
    for (int i = 0, attempts = 0; i < frames && attempts < frames * 10; ++attempts) {
        auto frame = F().renderer->BeginFrame();
        if (!frame)
            continue;
        ++i;
        CmdImageBarrier(frame->cmd, {.image     = target.Handle(),
                                     .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     .srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
                                     .srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, // previous frame (WAW)
                                     .dstStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     .dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT});
        renderer.Render(*frame, scene, camera, {.image = target.Handle(), .view = target.View(), .format = kFormat, .extent = kExtent});
        if (overlay)
            overlay(*frame, target.View(), kFormat, kExtent);
        if (i == frames) {
            CmdImageBarrier(frame->cmd, {.image     = target.Handle(),
                                         .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                         .srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                         .srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                         .dstStage  = VK_PIPELINE_STAGE_2_COPY_BIT,
                                         .dstAccess = VK_ACCESS_2_TRANSFER_READ_BIT});
            // The readback buffer may reuse memory a freed buffer was read from in an earlier
            // submission (syncval reports WAR across the reuse): an execution dependency first.
            VkMemoryBarrier2 reuse{};
            reuse.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            reuse.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            reuse.dstStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
            reuse.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            VkDependencyInfo dependency{};
            dependency.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            dependency.memoryBarrierCount = 1;
            dependency.pMemoryBarriers    = &reuse;
            vkCmdPipelineBarrier2(frame->cmd, &dependency);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent      = {kExtent.width, kExtent.height, 1};
            vkCmdCopyImageToBuffer(frame->cmd, target.Handle(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.Handle(), 1, &region);
        }
        F().renderer->EndFrame(*frame);
    }
    F().context->WaitIdle();
    readback.Invalidate(0, VK_WHOLE_SIZE);
    const auto* bytes = static_cast<const std::uint8_t*>(readback.Mapped());
    return {bytes, bytes + readback.Size()};
}
} // namespace

TEST_CASE(Render_WithoutLightOnlyLightAndFastPreview)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const ModelHandle   red = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f, .baseColor = {1.0f, 0.0f, 0.0f, 1.0f}});
    CHECK(F().Pump([&] { return Settled(red); }));
    Scene        scene;
    const Entity box = scene.CreateEntity("Box");
    scene.GetRegistry().Emplace<MeshRenderer>(box, MeshRenderer{.model = red, .meshIndex = 0});
    scene.EditTransform(box).scale = glm::vec3(4.0f);
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled        = false;
    renderer.shadows.resolution = 512;
    renderer.fog.enabled        = true;
    renderer.fog.density        = 0.2f;
    renderer.post.autoExposure  = false;
    const glm::vec3  eye{3.0f, 1.0f, 6.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto pixel = [](const std::vector<std::uint8_t>& image, std::size_t x, std::size_t y) {
        const std::size_t i = (y * 160 + x) * 4;
        return glm::ivec3(image[i], image[i + 1], image[i + 2]);
    };
    const auto lit = pixel(RenderImage(renderer, scene, camera, 3), 80, 60);
    CHECK(lit.r < 250); // light, fog and tone mapping

    renderer.post.exposure  = 0.25f; // no matter here
    renderer.post.debugView = DebugView::Unlit;
    const auto unlit = RenderImage(renderer, scene, camera, 3);
    for (const std::size_t x : {std::size_t{60}, std::size_t{80}, std::size_t{100}}) // two sides of the box: the same color
        CHECK(pixel(unlit, x, 60).r > 250 && pixel(unlit, x, 60).g < 5 && pixel(unlit, x, 60).b < 5);
    CHECK(pixel(unlit, 2, 2) == pixel(unlit, 157, 2) && pixel(unlit, 2, 2).b < 100); // a plain background
    renderer.post.exposure = 1.0f;

    renderer.fog.enabled    = false;
    renderer.post.debugView = DebugView::LightOnly;
    const auto light = pixel(RenderImage(renderer, scene, camera, 3), 80, 60);
    CHECK(light.g > 20 && light.b > 20); // the box is not red
    renderer.post.debugView = DebugView::None;

    // Fast preview: half the resolution and quality Low, whatever was chosen; the settings stay.
    renderer.taa.enabled = true;
    renderer.details[GraphicsTopic::AmbientOcclusion] = DetailLevel::High;
    (void)RenderImage(renderer, scene, camera, 2);
    const std::uint32_t full = renderer.Stats().renderWidth;
    renderer.fastPreview = true;
    (void)RenderImage(renderer, scene, camera, 2);
    CHECK(full == 160 && renderer.Stats().renderWidth == 80);
    CHECK(renderer.taa.renderScale == 1.0f && renderer.quality == GraphicsQuality::High);
    F().assets->Release(red);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_GpuDrivenMatchesCpu)
{
    // Instanced boxes behind a wall (occlusion), a mirrored box (clockwise bucket), the spheres
    // model (many batches): the GPU-driven path must produce the CPU path's image.
    const ModelHandle box     = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    const ModelHandle spheres = F().assets->LoadModel(kSpheres);
    CHECK(F().Pump([&] { return Settled(box) && Settled(spheres); }));
    const Model* spheresModel = F().assets->Get(spheres);
    CHECK(spheresModel != nullptr && F().assets->Get(box) != nullptr);
    if (!spheresModel)
        return;

    Scene     scene;
    Registry& r = scene.GetRegistry();
    const auto addBox = [&](glm::vec3 position, glm::vec3 scale) {
        const Entity e = scene.CreateEntity("Box");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    };
    for (int x = 0; x < 6; ++x)
        for (int z = 0; z < 6; ++z)
            addBox({static_cast<float>(x) * 1.5f - 3.75f, 0.5f, -2.0f - static_cast<float>(z) * 1.5f}, glm::vec3(1.0f));
    addBox({0.0f, 2.0f, 1.0f}, {12.0f, 4.0f, 0.5f});  // wall hiding the grid
    addBox({-4.0f, 0.5f, 4.0f}, {-1.0f, 1.0f, 1.0f}); // mirrored
    const Entity sphereRoot = InstantiateModel(scene, spheres, *spheresModel);
    scene.EditTransform(sphereRoot).position = {5.0f, 1.0f, 3.0f};
    scene.EditTransform(sphereRoot).scale    = glm::vec3(0.3f);
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled = false; // compares frames: TAA jitter differs per frame
    renderer.shadows.resolution = 512;
    renderer.post.autoExposure  = false; // adaptation depends on wall-clock frame times
    const glm::vec3  eye{0.0f, 2.0f, 12.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};

    renderer.culling.gpuDriven       = false;
    const std::vector<std::uint8_t> cpu = RenderImage(renderer, scene, camera, 3);
    const SceneRenderStats          cpuStats = renderer.Stats();
    renderer.culling.gpuDriven       = true;
    // Frame 1 draws everything late (no history), frame 2 early; counters lag two frames.
    const std::vector<std::uint8_t> gpu = RenderImage(renderer, scene, camera, 6);
    const SceneRenderStats          stats = renderer.Stats();

    std::size_t differing = 0;
    for (std::size_t i = 0; i < cpu.size(); ++i)
        differing += std::abs(static_cast<int>(cpu[i]) - static_cast<int>(gpu[i])) > 2 ? 1u : 0u;
    CHECK(differing == 0);
    CHECK(cpuStats.drawCalls > 0 && !cpuStats.gpuDriven);

    // Steady state (counters are two frames old): everything tested, the grid behind the wall
    // occluded, nothing newly visible, instances of one submesh batched.
    const auto meshNodes = static_cast<std::uint32_t>(
        std::ranges::count_if(spheresModel->nodes, [](const ModelNode& n) { return n.mesh >= 0; }));
    CHECK(stats.gpuDriven && stats.instances == 38 + meshNodes);
    CHECK(stats.gpuTested == stats.draws);
    CHECK(stats.gpuOccluded >= 18 && stats.gpuLate == 0);
    CHECK(stats.gpuEarly + stats.gpuOccluded + stats.gpuFrustumCulled == stats.gpuTested);
    CHECK(stats.batches < stats.draws && stats.gpuCommands > 0 && stats.drawCalls > 0);

    // Without occlusion culling everything in the frustum is drawn early.
    renderer.culling.occlusion = false;
    (void)RenderImage(renderer, scene, camera, 3);
    CHECK(renderer.Stats().gpuOccluded == 0 && renderer.Stats().gpuEarly + renderer.Stats().gpuFrustumCulled == stats.draws);
    renderer.culling.occlusion = true;

    // Frozen culling keeps the visible set of the freeze camera while looking elsewhere.
    renderer.culling.freeze = true;
    (void)RenderImage(renderer, scene, camera, 3);
    const std::uint32_t frozenEarly = renderer.Stats().gpuEarly;
    const CameraData    away{.view       = glm::lookAt(eye, eye + glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                             .projection = camera.projection,
                             .position   = eye};
    (void)RenderImage(renderer, scene, away, 3);
    CHECK(frozenEarly > 0 && renderer.Stats().gpuEarly == frozenEarly);
    renderer.culling.freeze = false;
    (void)RenderImage(renderer, scene, away, 3);
    CHECK(renderer.Stats().gpuEarly == 0 && renderer.Stats().gpuLate == 0 && renderer.Stats().gpuFrustumCulled == stats.draws);

    // Debug views of the GPU path.
    for (DebugView view : {DebugView::HiZ, DebugView::Culling}) {
        renderer.post.debugView = view;
        (void)RenderImage(renderer, scene, camera, 2);
    }
    renderer.post.debugView = DebugView::None;

    // A released model's instances leave the GPU scene before its geometry is freed.
    const std::uint32_t before = renderer.Stats().instances;
    F().assets->Release(spheres);
    (void)RenderImage(renderer, scene, camera, 3);
    CHECK(renderer.Stats().instances == 38 && renderer.Stats().instances < before);
    CHECK(renderer.Spatial().MeshCount() == 38); // released: the BVH drops its meshes too
    F().assets->Release(box);
}

namespace {
std::vector<std::byte> EncodePng(const std::vector<std::uint8_t>& rgba, int w, int h)
{
    std::vector<std::byte> out;
    stbi_write_png_to_func(
        [](void* context, void* data, int size) {
            auto* bytes = static_cast<std::vector<std::byte>*>(context);
            bytes->insert(bytes->end(), static_cast<std::byte*>(data), static_cast<std::byte*>(data) + size);
        },
        &out, w, h, 4, rgba.data(), w * 4);
    return out;
}

std::vector<std::byte> SolidPng(std::uint8_t r, std::uint8_t g, std::uint8_t b)
{
    std::vector<std::uint8_t> pixels;
    for (int i = 0; i < 16 * 16; ++i)
        pixels.insert(pixels.end(), {r, g, b, 255});
    return EncodePng(pixels, 16, 16);
}

void WriteFile(const fs::path& path, std::string_view text, int ageSeconds = 0)
{
    std::ofstream(path, std::ios::binary | std::ios::trunc).write(text.data(), static_cast<std::streamsize>(text.size()));
    // Pushed forward: a change must stay visible within the file system's timestamp resolution.
    if (ageSeconds != 0)
        fs::last_write_time(path, fs::last_write_time(path) + std::chrono::seconds(ageSeconds));
}

void WriteFile(const fs::path& path, const std::vector<std::byte>& bytes, int ageSeconds = 0)
{
    WriteFile(path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), ageSeconds);
}

std::string Base64(const std::vector<std::uint8_t>& bytes)
{
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::uint32_t n = (std::uint32_t{bytes[i]} << 16) |
                                (i + 1 < bytes.size() ? std::uint32_t{bytes[i + 1]} << 8 : 0u) |
                                (i + 2 < bytes.size() ? std::uint32_t{bytes[i + 2]} : 0u);
        out += kTable[(n >> 18) & 63];
        out += kTable[(n >> 12) & 63];
        out += i + 1 < bytes.size() ? kTable[(n >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? kTable[n & 63] : '=';
    }
    return out;
}

// Square of half-size `s` in the XY plane facing +Z; base color from `image` (none if empty).
// `otherDiagonal`: split along the other diagonal (same vertices, bounds and index count).
std::string QuadGltf(float s, const std::string& image, bool otherDiagonal = false)
{
    std::vector<std::uint8_t> buffer;
    const auto put = [&](const void* data, std::size_t bytes) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        buffer.insert(buffer.end(), p, p + bytes);
    };
    const float         positions[] = {-s, -s, 0.0f, s, -s, 0.0f, s, s, 0.0f, -s, s, 0.0f};
    const float         normals[]   = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
    const float         uvs[]       = {0, 1, 1, 1, 1, 0, 0, 0};
    const std::uint16_t indices[6]  = {0, 1, otherDiagonal ? std::uint16_t{3} : std::uint16_t{2},
                                       otherDiagonal ? std::uint16_t{1} : std::uint16_t{0}, 2, 3};
    put(positions, sizeof(positions));
    put(normals, sizeof(normals));
    put(uvs, sizeof(uvs));
    put(indices, sizeof(indices));
    const std::string material = image.empty()
                                     ? R"({"pbrMetallicRoughness": {"metallicFactor": 0.0}})"
                                     : R"({"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0}})";
    const std::string textures =
        image.empty() ? std::string{} : std::format(R"("images": [{{"uri": "{}"}}], "textures": [{{"source": 0}}],)", image);
    return std::format(R"({{
  "asset": {{"version": "2.0"}}, "scene": 0, "scenes": [{{"nodes": [0]}}], "nodes": [{{"mesh": 0}}],
  "meshes": [{{"primitives": [{{"attributes": {{"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}}, "indices": 3, "material": 0}}]}}],
  "materials": [{}], {}
  "buffers": [{{"byteLength": {}, "uri": "data:application/octet-stream;base64,{}"}}],
  "bufferViews": [{{"buffer": 0, "byteOffset": 0, "byteLength": 48}}, {{"buffer": 0, "byteOffset": 48, "byteLength": 48}},
                  {{"buffer": 0, "byteOffset": 96, "byteLength": 32}}, {{"buffer": 0, "byteOffset": 128, "byteLength": 12}}],
  "accessors": [
    {{"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [{}, {}, 0], "max": [{}, {}, 0]}},
    {{"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"}},
    {{"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"}},
    {{"bufferView": 3, "componentType": 5123, "count": 6, "type": "SCALAR"}}]
}})",
                       material, textures, buffer.size(), Base64(buffer), -s, -s, s, s);
}

CameraData FrontCamera(float distance)
{
    const glm::vec3 eye{0.0f, 0.0f, distance};
    return {.view       = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
            .position   = eye};
}

glm::ivec3 CenterPixel(const std::vector<std::uint8_t>& image)
{
    const std::size_t i = (60 * 160 + 80) * 4;
    return {image[i], image[i + 1], image[i + 2]};
}
} // namespace

TEST_CASE(Asset_TexturesSharedCompressedAndHotReloaded)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_asset_reload_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    WriteFile(dir / "albedo.png", SolidPng(255, 0, 0));
    WriteFile(dir / "quad.gltf", QuadGltf(1.0f, "albedo.png"));

    AssetManagerDesc desc;
    desc.textures.cacheDirectory = dir / "cache";
    desc.hotReload               = true;
    desc.pollSeconds             = 0.0;
    std::vector<TextureHandle> textureReloads;
    std::vector<ModelHandle>   modelReloads;
    Subscription s1 = F().events.Subscribe<AssetReloadedEvent<Texture>>([&](const auto& e) { textureReloads.push_back(e.handle); });
    Subscription s2 = F().events.Subscribe<AssetReloadedEvent<Model>>([&](const auto& e) { modelReloads.push_back(e.handle); });
    {
        AssetManager assets(*F().renderer, *F().jobs, F().events, desc);
        const auto   pump = [&](const std::function<bool()>& done) {
            return F().Pump([&] {
                assets.Update();
                return done();
            });
        };

        // The model's external image and the same file loaded directly are one texture asset.
        const ModelHandle quad = assets.LoadModel(dir / "quad.gltf");
        CHECK(pump([&] { return assets.State(quad) == AssetState::Ready; }));
        const Model* model = assets.Get(quad);
        CHECK(model && model->textures.size() == 1);
        if (!model || model->textures.empty())
            return;
        const TextureHandle albedo = model->textures[0];
        CHECK(assets.LoadTexture(dir / "albedo.png", TextureKind::Color) == albedo && assets.RefCount(albedo) == 2);
        assets.Release(albedo);
        const Texture* texture = assets.Get(albedo);
        const VkFormat format  = F().context->SupportsBC() ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_R8G8B8A8_SRGB;
        CHECK(texture && texture->format == format && texture->mipLevels == 5 && !texture->cacheHit);
        const std::uint32_t entry = assets.TableEntry(albedo);
        CHECK(texture && entry >= static_cast<std::uint32_t>(DefaultTexture::Count) &&
              F().renderer->TextureEntry(entry) == texture->bindlessSlot);

        Scene scene;
        const Entity root = InstantiateModel(scene, quad, *model);
        scene.UpdateTransforms();
        const Entity  node = scene.GetRegistry().Get<Hierarchy>(root).children.at(0);
        SceneRenderer renderer(*F().renderer, *F().context, assets);
        renderer.post.autoExposure = false;
        glm::ivec3 center = CenterPixel(RenderImage(renderer, scene, FrontCamera(3.0f), 3));
        CHECK(center.r > center.g + 40 && center.r > center.b + 40); // red

        // Texture hot reload: new image under the same table entry; the model is untouched.
        const std::uint32_t modelRevision = assets.Revision(quad), textureRevision = assets.Revision(albedo);
        WriteFile(dir / "albedo.png", SolidPng(0, 255, 0), 5);
        CHECK(pump([&] { return assets.Revision(albedo) != textureRevision; }));
        CHECK(assets.State(albedo) == AssetState::Ready && assets.TableEntry(albedo) == entry);
        CHECK(textureReloads.size() == 1 && textureReloads[0] == albedo && assets.Revision(quad) == modelRevision);
        CHECK(assets.Get(albedo) && F().renderer->TextureEntry(entry) == assets.Get(albedo)->bindlessSlot);
        center = CenterPixel(RenderImage(renderer, scene, FrontCamera(3.0f), 3));
        CHECK(center.g > center.r + 40 && center.g > center.b + 40); // green

        // Model hot reload: a larger quad; the texture asset carries over to the new version.
        WriteFile(dir / "quad.gltf", QuadGltf(2.0f, "albedo.png"), 5);
        CHECK(pump([&] { return assets.Revision(quad) != modelRevision; }));
        model = assets.Get(quad);
        CHECK(model && model->boundsMax.x == 2.0f && model->textures.size() == 1 && model->textures[0] == albedo);
        CHECK(modelReloads.size() == 1 && modelReloads[0] == quad && assets.RefCount(albedo) == 1);
        (void)RenderImage(renderer, scene, FrontCamera(3.0f), 3);
        const auto bounds = renderer.Spatial().Bounds(node);
        CHECK(bounds && std::abs(bounds->max.x - 2.0f) < 1e-4f);
        CHECK(renderer.Stats().instances == 1);

        // A broken file keeps the loaded version and reports the error.
        F().failed.clear();
        WriteFile(dir / "quad.gltf", std::string_view("{ broken"), 10);
        CHECK(pump([&] { return !assets.Error(quad).empty(); }));
        CHECK(assets.State(quad) == AssetState::Ready && assets.Get(quad) == model);
        CHECK(F().failed.size() == 1 && F().failed[0] == quad);

        // A missing image: the model loads, the texture fails (placeholder) and recovers by
        // itself once the file appears (hot reload polls missing files too).
        WriteFile(dir / "quad.gltf", QuadGltf(1.0f, "late.png"), 15);
        CHECK(pump([&] { return assets.Get(quad) && assets.Get(quad)->boundsMax.x == 1.0f; }));
        const TextureHandle late = assets.Get(quad)->textures.at(0);
        CHECK(assets.State(late) == AssetState::Failed && assets.State(albedo) == AssetState::Invalid);
        CHECK(F().renderer->TextureEntry(assets.TableEntry(late)) ==
              F().renderer->DefaultTextureIndex(DefaultTexture::Error));
        center = CenterPixel(RenderImage(renderer, scene, FrontCamera(3.0f), 3));
        WriteFile(dir / "late.png", SolidPng(0, 0, 255));
        CHECK(pump([&] { return assets.State(late) == AssetState::Ready; }));
        center = CenterPixel(RenderImage(renderer, scene, FrontCamera(3.0f), 3));
        CHECK(center.b > center.r + 40 && center.b > center.g + 40); // blue
        CHECK(F().renderer->TextureEntry(assets.TableEntry(late)) == assets.Get(late)->bindlessSlot);
        assets.Release(quad);
    }

    // The cooked images are cached: a new manager does not encode them again.
    {
        AssetManager        assets(*F().renderer, *F().jobs, F().events, desc);
        const TextureHandle t = assets.LoadTexture(dir / "late.png", TextureKind::Color);
        CHECK(F().Pump([&] {
            assets.Update();
            return assets.State(t) == AssetState::Ready;
        }));
        CHECK(assets.Get(t) && assets.Get(t)->cacheHit);
        assets.Release(t);
    }
    F().Pump([] { return false; }, 4);
    fs::remove_all(dir);
}

TEST_CASE(Asset_FailedModelPlaceholderAndRetry)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_asset_retry_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path path = dir / "late.gltf";

    const ModelHandle h = F().assets->LoadModel(path);
    CHECK(F().Pump([&] { return Settled(h); }) && F().assets->State(h) == AssetState::Failed);
    const ResolvedMesh placeholder = F().assets->ResolveMesh(h, 3);
    CHECK(placeholder.placeholder && placeholder.model && placeholder.meshIndex == 0 && !F().assets->Get(h));
    const std::uint32_t failedRevision = F().assets->Revision(h);
    CHECK(failedRevision > 0);

    Scene        scene;
    const Entity e = scene.CreateEntity("Missing");
    scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = h, .meshIndex = 0});
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    glm::ivec3 center = CenterPixel(RenderImage(renderer, scene, FrontCamera(3.0f), 3));
    CHECK(renderer.Stats().instances == 1 && renderer.Spatial().MeshCount() == 1); // the placeholder box
    CHECK(center.r > center.g + 20 && center.b > center.g + 20);                  // magenta checker

    // Retry once the file exists: the real model replaces the placeholder.
    WriteFile(path, QuadGltf(0.25f, ""));
    F().loaded.clear();
    CHECK(F().assets->Reload(h));
    CHECK(F().Pump([&] { return F().assets->State(h) == AssetState::Ready; }));
    CHECK(F().loaded.size() == 1 && F().loaded[0] == h && F().assets->Revision(h) != failedRevision);
    CHECK(!F().assets->ResolveMesh(h, 0).placeholder && F().assets->Error(h).empty());
    (void)RenderImage(renderer, scene, FrontCamera(3.0f), 3);
    const auto bounds = renderer.Spatial().Bounds(e);
    CHECK(bounds && std::abs(bounds->max.x - 0.25f) < 1e-4f && renderer.Stats().instances == 1);
    // Generated models have no source to reload.
    const ModelHandle generated = F().assets->CreateModel(MakeBox("Box", 1.0f, MaterialData{}));
    CHECK(!F().assets->Reload(generated) && F().assets->Reload(h));
    CHECK(F().Pump([&] { return Settled(generated) && Settled(h) && F().assets->Models().size() >= 2; }));
    F().assets->Release(generated);
    F().assets->Release(h);
    F().Pump([] { return false; }, 4);
    fs::remove_all(dir);
}

TEST_CASE(Render_SkinnedMeshLods)
{
    // Skinned meshes pick LODs from their pose bounds like static ones (GPU and CPU culling agree).
    // A capsule skinned to one joint (enough triangles for several LODs).
    ModelData data = MakeCapsule("SkinnedBall", 1.0f, 0.0f, MaterialData{.name = "Ball", .metallic = 0.0f, .roughness = 0.5f}, 128, 64);
    ModelNode bone;
    bone.name = "Bone";
    data.nodes.push_back(bone);
    data.nodes[0].skin   = 0;
    data.nodes[0].parent = -1;
    Skin skin;
    skin.name         = "Skin";
    skin.skeletonRoot = 1;
    skin.joints.push_back(SkinJoint{.node = 1, .inverseBindMatrix = glm::mat4(1.0f)});
    data.skins.push_back(skin);
    data.skinInfluences.assign(data.vertices.size(), VertexSkinInfluence{.joints = glm::u16vec4(0), .weights = {1.0f, 0.0f, 0.0f, 0.0f}});
    const ModelHandle h = F().assets->CreateModel(std::move(data));
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model && !model->skins.empty() && model->meshes.at(0).submeshes.at(0).lodCount > 1);
    if (!model) {
        F().assets->Release(h);
        return;
    }
    const Submesh& sm = model->meshes[0].submeshes[0];
    Scene          scene;
    (void)InstantiateModel(scene, h, *model);
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure  = false;
    renderer.shadows.resolution = 512;
    const auto measure = [&](bool gpu, float distance) { // GPU counters: two frames old
        renderer.culling.gpuDriven = gpu;
        (void)RenderImage(renderer, scene, FrontCamera(distance), gpu ? 5 : 2);
        return std::pair{renderer.Stats().lodDraws, renderer.Stats().triangles};
    };
    const std::uint64_t full = sm.indexCount / 3, coarsest = sm.lods[sm.lodCount - 1].indexCount / 3;
    const auto [nearGpuLods, nearGpu] = measure(true, 1.75f);
    const auto [farGpuLods, farGpu]   = measure(true, 400.0f);
    const auto [nearCpuLods, nearCpu] = measure(false, 1.75f);
    const auto [farCpuLods, farCpu]   = measure(false, 400.0f);
    CHECK(nearGpuLods == 0 && nearGpu == full && nearCpuLods == 0 && nearCpu == full);
    CHECK(farGpuLods == 1 && farCpuLods == 1 && farGpu == coarsest && farCpu == coarsest);
    F().assets->Release(h);
    F().Pump([] { return false; }, 4);
}

TEST_CASE(Render_MorphTargets)
{
    // The Face quad: "Raise" lifts its top edge by 0.5. A pixel just above the edge is sky with the
    // default weights (0.25 -> +0.125) and covered with Raise = 1, on the GPU and the CPU path.
    const fs::path dir = fs::temp_directory_path() / std::format("ungine_gpu_morph_{}", std::random_device{}());
    fs::create_directories(dir);
    std::ofstream(dir / "Face.gltf") << MorphTest::FaceGltf();
    const ModelHandle face = F().assets->LoadModel(dir / "Face.gltf");
    CHECK(F().Pump([&] { return Settled(face); }));
    const Model* model = F().assets->Get(face);
    CHECK(model && model->meshes.size() == 1 && model->meshes[0].morph.TargetCount() == 2 && model->morphs.count == 16 &&
          model->meshes[0].morph.deltas.empty()); // the GPU keeps the only copy
    if (!model) {
        F().assets->Release(face);
        return;
    }
    Scene        scene;
    const Entity root = InstantiateModel(scene, face, *model);
    Entity       mesh = NullEntity;
    scene.GetRegistry().ViewOf<MeshRenderer>().Each([&](Entity e, MeshRenderer&) { mesh = e; });
    CHECK(mesh != NullEntity && root != NullEntity);
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure  = false;
    renderer.shadows.resolution = 512;
    renderer.taa.enabled        = false;
    // World y = 1.25 at distance 4: NDC 1.25 / 4 / tan(30 deg) -> row (0.5 - ndc / 2) * 120.
    const int  row   = static_cast<int>((0.5f - 0.5f * 1.25f / 4.0f / std::tan(glm::radians(30.0f))) * 120.0f);
    const auto pixel = [&](bool gpu) {
        renderer.culling.gpuDriven = gpu;
        const std::vector<std::uint8_t> image = RenderImage(renderer, scene, FrontCamera(4.0f), 4);
        const std::size_t               i     = (static_cast<std::size_t>(row) * 160 + 80) * 4;
        return glm::ivec3(image[i], image[i + 1], image[i + 2]);
    };
    const auto distance = [](glm::ivec3 a, glm::ivec3 b) { return std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b); };
    const glm::ivec3 sky = pixel(true);
    scene.GetRegistry().Emplace<MorphWeights>(mesh, MorphWeights{.weights = {1.0f, 0.0f}});
    const glm::ivec3 raisedGpu = pixel(true), raisedCpu = pixel(false);
    CHECK(distance(sky, raisedGpu) > 60 && distance(raisedGpu, raisedCpu) < 6);
    scene.GetRegistry().Get<MorphWeights>(mesh).weights = {0.0f, 0.0f};
    CHECK(distance(sky, pixel(true)) < 6 && distance(sky, pixel(false)) < 6);

    // Blueprint nodes: by target name on the meshes below the target; unknown names are errors.
    scene.GetRegistry().Remove<MorphWeights>(mesh);
    {
        BlueprintTest::Graph b;
        const auto begin = b.Node("Event.BeginPlay");
        const auto set   = b.Node("Morph.SetWeight");
        b.Set(set, "Morph Target", std::string("Push"));
        b.Set(set, "Weight", 0.75f);
        const auto wrong = b.Node("Morph.SetWeight");
        b.Set(wrong, "Morph Target", std::string("Smile"));
        b.Link(begin, "Out", set, "In");
        b.Link(set, "Then", wrong, "In");
        CHECK(b.Valid());
        ScriptSystem scripts(F().events, nullptr, nullptr, F().assets.get());
        scene.GetRegistry().Emplace<ScriptComponent>(root, ScriptComponent{"morph.ugraph"});
        scripts.Provide("morph.ugraph", b.g);
        scripts.Begin(scene);
        scripts.Update(scene, 0.1f);
        const MorphWeights* weights = scene.GetRegistry().TryGet<MorphWeights>(mesh);
        CHECK(weights && (weights->weights == std::vector<float>{0.25f, 0.75f})); // Raise keeps its default
        CHECK(scripts.Stats().errors >= 1);
        scripts.End(scene);
    }
    F().assets->Release(face);
    F().Pump([] { return false; }, 4);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(Render_MeshLodSelection)
{
    const ModelHandle h = F().assets->CreateModel(
        MakeCapsule("LodBall", 1.0f, 0.0f, MaterialData{.name = "Ball", .metallic = 0.0f, .roughness = 0.5f}, 128, 64));
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model != nullptr);
    if (!model)
        return;
    const Submesh& sm = model->meshes[0].submeshes[0];
    CHECK(sm.lodCount == kMaxLods);

    Scene        scene;
    const Entity e = scene.CreateEntity("Ball");
    scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = h, .meshIndex = 0});
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.shadows.resolution = 512;
    renderer.culling.clusters   = false; // whole levels: triangle and draw counts per LOD (clusters: Render_MeshClusters)

    struct Result {
        std::uint32_t lodDraws  = 0;
        std::uint64_t triangles = 0;
    };
    const auto measure = [&](bool gpu, float distance) { // GPU counters: two frames old
        renderer.culling.gpuDriven = gpu;
        (void)RenderImage(renderer, scene, FrontCamera(distance), gpu ? 5 : 1);
        return Result{renderer.Stats().lodDraws, renderer.Stats().triangles};
    };
    const std::uint64_t full = sm.indexCount / 3, coarsest = sm.lods[sm.lodCount - 1].indexCount / 3;
    const Result nearGpu = measure(true, 1.75f), farGpu = measure(true, 400.0f);
    const Result nearCpu = measure(false, 1.75f), farCpu = measure(false, 400.0f);
    CHECK(nearGpu.lodDraws == 0 && nearGpu.triangles == full);
    CHECK(farGpu.lodDraws == 1 && farGpu.triangles == coarsest && coarsest < full / 4);
    CHECK(nearCpu.lodDraws == 0 && nearCpu.triangles == full);
    CHECK(farCpu.lodDraws == 1 && farCpu.triangles == coarsest);

    // Inside the fade band before LOD 1 takes over: both levels drawn (complementary dithering).
    const float w      = 0.5f * 120.0f / std::tan(glm::radians(30.0f)); // pixels per unit at distance 1, 1 px
    const float inBand = sm.lods[1].error * w * 0.9f + std::sqrt(3.0f);   // + box radius
    const std::uint64_t both = full + sm.lods[1].indexCount / 3;
    CHECK(measure(true, inBand).triangles == both && measure(false, inBand).triangles == both);
    CHECK(renderer.Stats().drawCalls == 2 && renderer.Stats().lodDraws == 2);

    renderer.culling.forceLod = 2;
    CHECK(measure(true, 1.75f).triangles == sm.lods[2].indexCount / 3);
    CHECK(measure(false, 1.75f).triangles == sm.lods[2].indexCount / 3);
    renderer.culling.forceLod = -1;
    renderer.culling.lod      = false;
    CHECK(measure(true, 400.0f).triangles == full && measure(false, 400.0f).lodDraws == 0);
    renderer.culling.lod    = true;
    renderer.post.debugView = DebugView::Lod;
    (void)measure(true, 20.0f);
    (void)measure(false, 20.0f);
    F().assets->Release(h);
}

TEST_CASE(Render_ShaderReloadRebuildsPipelines)
{
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));
    Scene        scene;
    const Entity e = scene.CreateEntity("Box");
    scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled = false; // compares frames: TAA jitter differs per frame
    renderer.post.autoExposure = false;
    const std::vector<std::uint8_t> before = RenderImage(renderer, scene, FrontCamera(3.0f), 3);

    // Every pipeline (scene, IBL, GPU scene, culling) rebuilt from the same SPIR-V: same image.
    const std::uint64_t generation = F().renderer->ShaderGeneration();
    F().renderer->NotifyShadersChanged();
    const std::vector<std::uint8_t> after = RenderImage(renderer, scene, FrontCamera(3.0f), 3);
    std::size_t differing = 0;
    for (std::size_t i = 0; i < before.size(); ++i)
        differing += std::abs(static_cast<int>(before[i]) - static_cast<int>(after[i])) > 2 ? 1u : 0u;
    CHECK(differing == 0 && F().renderer->ShaderGeneration() == generation + 1);

    // A real recompile (same source) goes through the watcher and bumps the generation.
    F().renderer->SetShaderHotReload(true);
    if (ShaderHotReload* reload = F().renderer->ShaderReloader(); reload && reload->Available()) {
        CHECK(reload->Recompile(ShaderPath("sky.frag.spv")));
        (void)RenderImage(renderer, scene, FrontCamera(3.0f), 2);
        CHECK(F().renderer->ShaderGeneration() == generation + 2);
    }
    F().renderer->SetShaderHotReload(false);
    F().assets->Release(box);
}

TEST_CASE(Upload_RingBudgetAndLargeUploads)
{
    // Small ring + budget: uploads wrap / overflow into own staging buffers and batches are
    // held back per Submit(); the data must arrive intact either way.
    constexpr VkDeviceSize kRing = 1u << 20, kBudget = 256u << 10;
    UploadQueue            queue(*F().context, {.stagingRingSize = kRing, .frameBudget = kBudget});
    std::mt19937           rng(7);
    std::vector<std::vector<std::byte>> contents;
    std::vector<Buffer>                 buffers;
    UploadTicket                        ticket = 0;
    for (const std::size_t size : {200u << 10, 200u << 10, 200u << 10, 700u << 10, 200u << 10, 200u << 10, 200u << 10,
                                   200u << 10, 64u, 3u}) {
        std::vector<std::byte> data(size);
        for (std::byte& b : data)
            b = static_cast<std::byte>(rng());
        buffers.push_back(queue.CreateBuffer(data, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, ticket));
        contents.push_back(std::move(data));
    }
    const UploadStats recorded = queue.Stats();
    CHECK(recorded.ringCapacity == kRing && recorded.ringUsed > 0 && recorded.ringUsed <= kRing);
    CHECK(recorded.dedicatedStaging >= 2); // the large one + what no longer fit the ring
    CHECK(recorded.queuedBatches >= 8);    // one 200 KB upload per batch (budget 256 KB)
    queue.Submit();
    const UploadStats submitted = queue.Stats();
    CHECK(submitted.submittedLastFrame > 0 && submitted.submittedLastFrame <= kBudget);
    CHECK(submitted.queuedBatches == recorded.queuedBatches - 1 && !queue.IsReady(ticket));

    queue.Flush();
    CHECK(queue.IsReady(ticket) && queue.Stats().ringUsed == 0 && queue.Stats().queuedBatches == 0);
    VkDeviceSize total = 0;
    for (const auto& c : contents)
        total += c.size();
    Buffer readback(*F().context, {.size = total, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                   .memory = MemoryUsage::Readback, .debugName = "UploadReadback"});
    queue.ImmediateSubmit([&](VkCommandBuffer cmd) {
        VkDeviceSize offset = 0;
        for (std::size_t i = 0; i < buffers.size(); ++i) {
            const VkBufferCopy region{0, offset, contents[i].size()};
            vkCmdCopyBuffer(cmd, buffers[i].Handle(), readback.Handle(), 1, &region);
            offset += contents[i].size();
        }
    });
    readback.Invalidate(0, VK_WHOLE_SIZE);
    const auto*  bytes  = static_cast<const std::byte*>(readback.Mapped());
    bool         intact = true;
    VkDeviceSize offset = 0;
    for (const auto& c : contents) {
        intact = intact && std::memcmp(bytes + offset, c.data(), c.size()) == 0;
        offset += c.size();
    }
    CHECK(intact);
    F().context->WaitIdle();
}

TEST_CASE(Upload_InjectedFailuresKeepTicketsHonest)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    // Own queue: a small ring so a 2 MB upload needs a dedicated staging buffer, a budget that
    // keeps every upload of this test in one batch.
    UploadQueue                  q(*F().context, UploadQueueDesc{.stagingRingSize = 1ull << 20, .frameBudget = 64ull << 20});
    const std::vector<std::byte> small(4096, std::byte{7}), big(2ull << 20, std::byte{9});
    const VkBufferUsageFlags     usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const auto                   fails = [&](std::span<const std::byte> data) {
        try {
            UploadTicket t = 0;
            Buffer       buffer = q.CreateBuffer(data, usage, t);
        } catch (const std::exception&) {
            return true;
        }
        return false;
    };

    // A failed staging allocation records nothing: the batch with the other uploads still runs.
    UploadTicket tA = 0, tB = 0;
    Buffer       a = q.CreateBuffer(small, usage, tA);
    q.InjectFailuresForTesting(1, 0);
    CHECK(fails(big));
    Buffer b = q.CreateBuffer(small, usage, tB);
    CHECK(tA != 0 && tA == tB);
    q.Flush();
    CHECK(q.IsReady(tA) && q.IsReady(tB));

    // A failed recording discards its batch: tickets already handed out for it never become ready,
    // although later batches complete.
    UploadTicket tC = 0, tD = 0;
    Buffer       c = q.CreateBuffer(small, usage, tC);
    q.InjectFailuresForTesting(0, 1);
    CHECK(fails(small));
    Buffer d = q.CreateBuffer(small, usage, tD);
    CHECK(tD > tC);
    q.Flush();
    CHECK(q.IsReady(tD) && !q.IsReady(tC));
    CHECK(q.IsFailed(tC) && q.IsSettled(tC) && !q.IsFailed(tD) && q.IsSettled(tD) && !q.IsFailed(tA));

    // A ticket that covers a discarded batch and a later good one fails as a whole (it was max()-
    // combined before and read as ready, although its first upload never ran).
    UploadTicket tX = 0;
    Buffer       x1 = q.CreateBuffer(small, usage, tX);
    const UploadTicket first = tX;
    q.InjectFailuresForTesting(0, 1);
    CHECK(fails(small)); // discards the batch of x1
    Buffer x2 = q.CreateBuffer(small, usage, tX);
    CHECK(UploadQueue::LastValue(tX) > first && UploadQueue::FirstValue(tX) == first);
    q.Flush();
    CHECK(!q.IsReady(tX) && q.IsFailed(tX) && q.IsSettled(tX) && q.IsFailed(first));
    UploadTicket later = 0;
    Buffer       x3    = q.CreateBuffer(small, usage, later);
    q.Flush();
    CHECK(q.IsReady(later) && !q.IsFailed(later));

    // A failed batch that cannot be discarded yet (a batch is in flight) is not submitted either.
    UploadTicket tE = 0, tF = 0;
    Buffer       e = q.CreateBuffer(small, usage, tE);
    q.Submit(); // tE in flight
    Buffer f = q.CreateBuffer(small, usage, tF); // ring memory in the new batch
    q.InjectFailuresForTesting(0, 1);
    CHECK(fails(small));
    q.Submit();
    CHECK(q.Stats().submittedLastFrame == 0);
    q.Flush();
    CHECK(q.IsReady(tE) && !q.IsReady(tF));
    F().context->WaitIdle();
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// A frame that needs more than kTransientBufferSize continues in extra buffers (it used to throw in
// the middle of recording); the slot's buffer grows to exactly what the frame needed (the alignment
// used to be overcounted: 4 x 4 MB wanted 32 MB) and shrinks again after a while of low use.
TEST_CASE(Renderer_TransientOverflowAndMidFrameTextureEntries)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    Renderer&           renderer     = *F().renderer;
    // Capacity of each slot at its BeginFrame, after `frames` frames (callback per frame).
    const auto run = [&](int frames, const std::function<void(const FrameContext&)>& fn) {
        std::array<VkDeviceSize, kFramesInFlight> capacity{};
        for (int i = 0; i < frames; ++i)
            if (auto frame = renderer.BeginFrame()) {
                capacity[frame->frameIndex] = renderer.TransientCapacity();
                if (fn)
                    fn(*frame);
                renderer.EndFrame(*frame);
            }
        return capacity;
    };
    const int shrinkFrames = static_cast<int>(kFramesInFlight * (TransientSizing::kShrinkAfterFrames + 2));
    for (const VkDeviceSize c : run(shrinkFrames, {})) // earlier tests may have grown the slots
        CHECK(c == kTransientBufferSize);

    std::uint32_t grownSlot  = kFramesInFlight;
    bool         overflowed = false;
    (void)run(1, [&](const FrameContext& frame) {
        std::vector<VkDeviceAddress> addresses;
        try {
            for (int chunk = 0; chunk < 4; ++chunk) {
                const TransientAllocation a = renderer.AllocateTransient(4ull << 20, 256);
                std::memset(a.cpu, chunk, 4ull << 20);
                addresses.push_back(a.gpu);
            }
            overflowed = true;
        } catch (const std::exception& e) {
            std::printf("    %s\n", e.what());
        }
        CHECK(overflowed && addresses.size() == 4 && addresses[0] != 0 && addresses[2] != addresses[3]);
        grownSlot = frame.frameIndex;
    });
    CHECK(overflowed && grownSlot < kFramesInFlight);
    const auto grown = run(static_cast<int>(kFramesInFlight), {});
    CHECK(grownSlot < kFramesInFlight && grown[grownSlot] == (16ull << 20));
    const auto shrunk = run(shrinkFrames, {});
    CHECK(grownSlot < kFramesInFlight && shrunk[grownSlot] == kTransientBufferSize);

    // More entries allocated during one frame than its copy of the texture table has room for (the
    // shader used to read past the copy): the copy grows, every entry is in it.
    if (auto frame = renderer.BeginFrame()) {
        const VkDeviceAddress before = renderer.TextureTableAddress();
        const std::uint32_t   slot   = renderer.DefaultTextureIndex(DefaultTexture::FlatNormal);
        const std::uint32_t   limit  = 2 * renderer.TextureEntryCount() + kTextureTableMidFrameRoom + 64;
        std::vector<std::uint32_t> entries;
        while (renderer.TextureTableAddress() == before && entries.size() < limit)
            entries.push_back(renderer.AllocateTextureEntry(slot));
        CHECK(renderer.TextureTableAddress() != before && entries.size() > kTextureTableMidFrameRoom);
        for (int i = 0; i < 64; ++i)
            entries.push_back(renderer.AllocateTextureEntry(slot));
        bool all = true;
        for (const std::uint32_t entry : entries)
            all = all && renderer.FrameTextureEntry(entry) == slot;
        CHECK(all);
        for (const std::uint32_t entry : entries)
            renderer.FreeTextureEntry(entry);
        renderer.EndFrame(*frame);
    }
    (void)run(static_cast<int>(kFramesInFlight), {});

    // A texture loaded while a frame is recorded: this frame's copy of the table has its entry.
    const fs::path dir = fs::temp_directory_path() / std::format("ungine_midframe_{}", std::random_device{}());
    fs::create_directories(dir);
    WriteFile(dir / "late.png", SolidPng(0, 0, 255));
    TextureHandle late{};
    if (auto frame = renderer.BeginFrame()) {
        // Normal kind: its placeholder is FlatNormal, not slot 0, so stale zeroes do not pass.
        late = F().assets->LoadTexture(dir / "late.png", TextureKind::Normal);
        const std::uint32_t entry = F().assets->TableEntry(late);
        CHECK(entry >= static_cast<std::uint32_t>(DefaultTexture::Count) && renderer.TextureEntry(entry) != 0 &&
              renderer.FrameTextureEntry(entry) == renderer.TextureEntry(entry));
        renderer.EndFrame(*frame);
    }
    CHECK(F().Pump([&] { return F().assets->State(late) != AssetState::Loading; }));
    F().assets->Release(late);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Renderer_ResizeWithoutDeviceWait)
{
    // With swapchain maintenance the old swapchain is retired (no device wait) and destroyed
    // once its presents are done; either way the resize must be clean under validation.
    const VkExtent2D before = F().renderer->GetSwapchain().Extent();
    for (const auto& [w, h] : {std::pair{400, 300}, std::pair{256, 200}, std::pair{static_cast<int>(before.width), static_cast<int>(before.height)}}) {
        glfwSetWindowSize(F().window->Native(), w, h);
        CHECK(F().Pump([&] {
            const VkExtent2D e = F().renderer->GetSwapchain().Extent();
            return e.width == static_cast<std::uint32_t>(w) && e.height == static_cast<std::uint32_t>(h);
        }, 500));
    }
    CHECK(F().Pump([] { return F().renderer->RetiredSwapchains() == 0; }, 50));
}

TEST_CASE(Render_TransparentAndShadowOcclusion)
{
    const ModelHandle box   = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    const ModelHandle glass = F().assets->CreateModel(MakeBox(
        "Glass", 1.0f, MaterialData{.name = "Glass", .baseColorFactor = {0.1f, 0.3f, 1.0f, 0.4f}, .alphaBlend = true}));
    CHECK(F().Pump([&] { return Settled(box) && Settled(glass); }));

    Scene     scene;
    Registry& r   = scene.GetRegistry();
    const auto add = [&](ModelHandle model, glm::vec3 position, glm::vec3 scale) {
        const Entity e = scene.CreateEntity("E");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = model, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    };
    add(box, {0.0f, -0.5f, 0.0f}, {40.0f, 1.0f, 40.0f});  // ground
    add(box, {0.0f, 5.0f, -2.0f}, {60.0f, 20.0f, 0.5f});  // wall filling the view (no sky in the Hi-Z)
    add(box, {0.0f, 0.5f, -8.0f}, {1.0f, 1.0f, 1.0f});    // caster behind the wall, shadow straight down
    add(glass, {0.0f, 1.0f, 2.0f}, {1.0f, 1.0f, 1.0f});   // transparent box in front of the wall
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled = false; // compares frames: TAA jitter differs per frame
    renderer.post.autoExposure       = false;

    renderer.shadows.resolution      = 512;
    renderer.shadows.maxDistance     = 20.0f;
    renderer.shadows.cacheFar        = false; // the caster is in a far cascade; cached ones skip the Hi-Z
    renderer.lighting.sky.sunDirection = glm::normalize(glm::vec3(0.01f, -1.0f, 0.02f));
    const glm::vec3  eye{0.0f, 1.0f, 8.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};

    // Transparent: blended over the wall, sorted CPU pass on both paths, never an indirect command.
    renderer.culling.gpuDriven          = false;
    const std::vector<std::uint8_t> cpu = RenderImage(renderer, scene, camera, 3);
    CHECK(renderer.Stats().transparentDraws == 1);
    renderer.culling.gpuDriven          = true;
    const std::vector<std::uint8_t> gpu = RenderImage(renderer, scene, camera, 6);
    const SceneRenderStats          stats = renderer.Stats();
    CHECK(stats.transparentDraws == 1);
    std::size_t differing = 0;
    for (std::size_t i = 0; i < cpu.size(); ++i)
        differing += std::abs(static_cast<int>(cpu[i]) - static_cast<int>(gpu[i])) > 2 ? 1u : 0u;
    CHECK(differing == 0);
    const glm::ivec3 center = CenterPixel(gpu);
    CHECK(center.b > center.r + 20); // blue glass over the grey wall

    // The hidden caster's shadow falls behind the wall: culled against the Hi-Z; the image is the
    // same without that culling.
    CHECK(stats.shadowOccluded >= 1);
    renderer.culling.shadowOcclusion = false;
    const std::vector<std::uint8_t> reference = RenderImage(renderer, scene, camera, 6);
    CHECK(renderer.Stats().shadowOccluded == 0);
    differing = 0;
    for (std::size_t i = 0; i < gpu.size(); ++i)
        differing += std::abs(static_cast<int>(reference[i]) - static_cast<int>(gpu[i])) > 2 ? 1u : 0u;
    CHECK(differing == 0);
    F().assets->Release(glass);
    F().assets->Release(box);
}

// Sun cascades in two passes: casters hidden from the light behind others are skipped, the image is
// the same as without, also in the very frame in which the occluder moves away.
TEST_CASE(Render_CascadeHiZ)
{
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));
    Scene     scene;
    Registry& r   = scene.GetRegistry();
    const auto add = [&](glm::vec3 position, glm::vec3 scale) {
        const Entity e = scene.CreateEntity("E");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    };
    add({0.0f, -0.5f, 0.0f}, {60.0f, 1.0f, 60.0f});
    const Entity plate = add({0.0f, 6.0f, 0.0f}, {12.0f, 0.2f, 12.0f});
    for (int z = 0; z < 8; ++z)
        for (int x = 0; x < 8; ++x)
            add({static_cast<float>(x) * 1.2f - 4.2f, 2.0f, static_cast<float>(z) * 1.2f - 4.2f}, glm::vec3(0.4f));
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled               = false;
    renderer.post.autoExposure         = false;
    renderer.shadows.resolution        = 510; // not a multiple of the Hi-Z texel
    renderer.shadows.maxDistance       = 40.0f;
    renderer.culling.shadowHiZMinDraws = 1;
    renderer.lighting.sky.sunDirection = glm::normalize(glm::vec3(0.02f, -1.0f, 0.03f));
    const glm::vec3  eye{0.0f, 4.0f, 13.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto differing = [](const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
        std::size_t n = 0;
        for (std::size_t i = 0; i < a.size(); ++i)
            n += std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])) > 2 ? 1u : 0u;
        return n;
    };
    // Every combination with the camera Hi-Z and cached far cascades.
    for (int mode = 0; mode < 4; ++mode) {
        renderer.culling.shadowOcclusion = (mode & 1) != 0;
        renderer.shadows.cacheFar        = (mode & 2) != 0;
        // Cached cascades follow a change within a few frames, the others in the same one.
        const int  frames = renderer.shadows.cacheFar ? 10 : 1;
        const auto move   = [&](float x) {
            scene.EditTransform(plate).position.x = x;
            scene.UpdateTransforms();
        };
        renderer.culling.shadowHiZ = true;
        move(0.0f);
        const auto          covered = RenderImage(renderer, scene, camera, 6);
        const std::uint32_t hidden  = renderer.Stats().shadowHidden;
        if (mode < 2) // (cached cascades are drawn now and then only)
            CHECK(hidden >= 64);
        move(30.0f);
        const auto opened = RenderImage(renderer, scene, camera, frames); // the boxes' shadows appear at once
        move(0.0f);
        const auto again = RenderImage(renderer, scene, camera, frames);

        renderer.culling.shadowHiZ = false;
        const auto coveredReference = RenderImage(renderer, scene, camera, 6);
        CHECK(renderer.Stats().shadowHidden == 0);
        move(30.0f);
        const auto openedReference = RenderImage(renderer, scene, camera, frames);
        std::printf("  mode %d: %u hidden, differing %zu / %zu / %zu (moved: %zu)\n", mode, hidden,
                    differing(covered, coveredReference), differing(opened, openedReference), differing(again, coveredReference),
                    differing(covered, opened));
        CHECK(differing(covered, coveredReference) == 0);
        CHECK(differing(opened, openedReference) == 0);
        CHECK(differing(again, coveredReference) == 0);
        CHECK(differing(covered, opened) > 500);
    }
    // Small scenes skip the extra passes.
    renderer.culling.shadowHiZ         = true;
    renderer.culling.shadowHiZMinDraws = 1024;
    scene.EditTransform(plate).position.x = 0.0f;
    scene.UpdateTransforms();
    (void)RenderImage(renderer, scene, camera, 4);
    CHECK(renderer.Stats().shadowHidden == 0);
    F().assets->Release(box);
}

// Large meshes culled per cluster: every frame of a moving scene looks exactly as with whole meshes
// (mirrored, scaled and double-sided instances, an occluder that moves away), with fewer triangles.
TEST_CASE(Render_MeshClusters)
{
    const auto ball = [](bool doubleSided) {
        return F().assets->CreateModel(MakeCapsule(doubleSided ? "Shell" : "ClusterBall", 1.0f, 0.0f,
                                                   MaterialData{.name = "Ball", .metallic = 0.0f, .roughness = 0.5f, .doubleSided = doubleSided},
                                                   128, 64));
    };
    const ModelHandle single = ball(false), both = ball(true);
    const ModelHandle box    = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(single) && Settled(both) && Settled(box); }));

    Scene      scene;
    Registry&  r   = scene.GetRegistry();
    const auto add = [&](ModelHandle model, glm::vec3 position, glm::vec3 scale) {
        const Entity e = scene.CreateEntity("E");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = model, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    };
    add(box, {0.0f, -1.5f, 0.0f}, {40.0f, 1.0f, 40.0f});
    const Entity wall = add(box, {0.0f, 1.0f, 4.0f}, {6.0f, 4.0f, 0.3f});
    add(single, {-3.0f, 0.5f, 0.0f}, glm::vec3(1.0f));
    add(single, {0.0f, 0.5f, -1.0f}, {-1.2f, 1.2f, 1.2f}); // mirrored
    const Entity mover = add(single, {3.0f, 0.8f, 0.0f}, {1.8f, 0.6f, 1.1f});
    add(single, {9.0f, 1.0f, 2.0f}, glm::vec3(3.0f)); // partly outside the view
    add(both, {0.0f, 0.0f, 9.5f}, glm::vec3(1.5f));   // the camera is inside: its back faces fill the view behind the others
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled        = false;
    renderer.post.autoExposure  = false;
    renderer.shadows.resolution = 512;
    renderer.lighting.sky.sunDirection = glm::normalize(glm::vec3(0.4f, -1.0f, -0.3f));

    struct Run {
        std::vector<std::vector<std::uint8_t>> images;
        std::uint64_t                          triangles = 0;
        std::uint32_t                          clusters = 0, drawn = 0;
    };
    const auto play = [&](bool clusters, bool inside) {
        renderer.culling.clusters = clusters;
        Run run;
        for (int i = 0; i < 14; ++i) {
            const float t = static_cast<float>(i);
            scene.EditTransform(wall).position.x  = i < 8 ? 0.0f : 12.0f; // what it hid appears in the same frame
            scene.EditTransform(mover).position.x = 3.0f - t * 0.35f;
            scene.EditTransform(mover).rotation   = glm::angleAxis(t * 0.3f, glm::vec3(0.0f, 1.0f, 0.0f));
            scene.UpdateTransforms();
            const glm::vec3  eye = inside ? glm::vec3(0.1f * t, 0.3f, 9.5f) : glm::vec3(-1.0f + 0.3f * t, 1.6f, 12.0f - 0.2f * t);
            const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                    .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                                    .position   = eye};
            run.images.push_back(RenderImage(renderer, scene, camera, i == 0 ? 4 : 1));
            run.triangles += renderer.Stats().triangles;
            run.clusters   = std::max(run.clusters, renderer.Stats().meshClusters);
            run.drawn      = std::max(run.drawn, renderer.Stats().meshClustersDrawn);
        }
        return run;
    };
    const auto compare = [&](const Run& a, const Run& b) {
        std::size_t differing = 0;
        for (std::size_t i = 0; i < a.images.size(); ++i)
            for (std::size_t p = 0; p < a.images[i].size(); ++p)
                differing += std::abs(static_cast<int>(a.images[i][p]) - static_cast<int>(b.images[i][p])) > 2 ? 1u : 0u;
        return differing;
    };
    for (int mode = 0; mode < 4; ++mode) {
        renderer.culling.occlusion         = mode != 1;
        renderer.culling.shadowHiZMinDraws = mode == 2 ? 1 : 1024; // two passes per cascade
        const bool inside = mode == 3;
        const Run  with = play(true, inside), without = play(false, inside);
        std::printf("  mode %d: %u of %u clusters, triangles %llu / %llu, differing %zu\n", mode, with.drawn, with.clusters,
                    static_cast<unsigned long long>(with.triangles), static_cast<unsigned long long>(without.triangles),
                    compare(with, without));
        CHECK(compare(with, without) == 0);
        CHECK(with.clusters > 100 && with.drawn > 0 && with.drawn < with.clusters);
        CHECK(without.clusters == 0 && with.triangles * 10 < without.triangles * 8);
    }
    for (const ModelHandle h : {single, both, box})
        F().assets->Release(h);
}

// More clusters than the buffers of a view hold: the draws that no longer fit are drawn whole.
TEST_CASE(Render_MeshClustersOverflow)
{
    const ModelHandle ball = F().assets->CreateModel(
        MakeCapsule("ManyBalls", 0.45f, 0.0f, MaterialData{.name = "Ball", .metallic = 0.0f, .roughness = 0.5f}, 64, 32));
    CHECK(F().Pump([&] { return Settled(ball); }));
    Scene scene;
    for (int z = 0; z < 56; ++z)
        for (int x = 0; x < 56; ++x) {
            const Entity e = scene.CreateEntity("Ball");
            scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = ball, .meshIndex = 0});
            scene.EditTransform(e).position = {static_cast<float>(x) - 27.5f, 0.0f, static_cast<float>(z) - 27.5f};
        }
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled       = false;
    renderer.post.autoExposure = false;
    renderer.shadows.resolution = 256;
    renderer.culling.forceLod  = 0;
    const glm::vec3  eye{0.0f, 40.0f, 30.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(70.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto with = RenderImage(renderer, scene, camera, 4);
    const SceneRenderStats stats = renderer.Stats();
    const Model*           model = F().assets->Get(ball);
    const std::uint32_t    all   = (stats.gpuTested - stats.gpuFrustumCulled) * (model ? model->meshes[0].submeshes[0].lods[0].clusterCount : 0);
    renderer.culling.clusters = false;
    const auto without = RenderImage(renderer, scene, camera, 4);
    std::printf("  %u of %u clusters tested\n", stats.meshClusters, all);
    CHECK(stats.meshClusters > 0 && stats.meshClusters < all);
    CHECK(with == without);
    F().assets->Release(ball);
}

int main(int argc, char** argv)
{
    // Unbuffered: a crash keeps the log up to its last line (piped stdout is fully buffered on Windows).
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Test::InstallCrashReport();
    int result = 1;
    try {
        Fixture fixture;
        g_Fixture = &fixture;
        result    = Test::RunAll(argc > 1 ? argv[1] : "");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Fixture setup failed: %s\n", e.what());
        return 1;
    }
    g_Fixture = nullptr;

    const std::uint32_t errors = VulkanContext::ValidationErrorCount(); // teardown included
    std::printf("Vulkan validation errors: %u\n", errors);
    return errors == 0 ? result : 1;
}

TEST_CASE(Editor_BlueprintPlayAndGraphEditing)
{
    Scene        scene;
    Registry&    r = scene.GetRegistry();
    PhysicsWorld physics(*F().jobs, F().events, F().assets.get());
    ScriptSystem scripts(F().events, nullptr, &physics, F().assets.get());
    const Entity actor = scene.CreateEntity("Spawner");
    scene.EditTransform(actor).position = {0.0f, 1.0f, 0.0f};

    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .scripts       = &scripts,
                   .layoutFile    = {}});
    camera.position = {0.0f, 2.0f, 8.0f};
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const auto countNamed = [&](const std::string& name) {
        int n = 0;
        r.ViewOf<Name>().Each([&](Entity, Name& e) { n += e.value == name ? 1 : 0; });
        return n;
    };

    // A new blueprint from the template (BeginPlay -> Print), extended: For 1..3 spawn a sphere at (0, i, 0).
    const fs::path     file = fs::path(ENGINE_ASSET_DIR) / "test_blueprint.ugraph";
    ScriptGraphEditor& bp   = editor.Blueprints();
    CHECK(bp.New(file) && bp.Count() == 1 && !bp.Dirty() && bp.Graph() && bp.Graph()->nodes.size() == 3);
    if (!bp.Graph())
        return;
    std::uint32_t print = 0, spawn = 0;
    for (const ScriptNode& n : bp.Graph()->nodes)
        if (n.type == "Debug.Print")
            print = n.id;
    bp.Edit("Build", [&](ScriptGraph& g) {
        const std::uint32_t loop = g.AddNode("Flow.ForLoop", {200.0f, 200.0f});
        const std::uint32_t make = g.AddNode("Vector.Make", {200.0f, 360.0f});
        spawn                    = g.AddNode("Entity.SpawnPrimitive", {500.0f, 200.0f}, "sphere");
        g.FindNode(loop)->defaults["First Index"] = std::int32_t{1};
        g.FindNode(loop)->defaults["Last Index"]  = std::int32_t{3};
        g.FindNode(spawn)->defaults["Simulate Physics"] = false;
        CHECK(g.Connect(print, "Then", loop, "In").empty());
        CHECK(g.Connect(loop, "Loop Body", spawn, "In").empty());
        CHECK(g.Connect(loop, "Index", make, "Y").empty());
        CHECK(g.Connect(make, "Vector", spawn, "Location").empty());
    });
    CHECK(bp.Dirty() && bp.CanUndo() && bp.Graph()->nodes.size() == 6);
    CHECK(bp.Undo() && bp.Graph()->nodes.size() == 3 && !bp.Dirty()); // back at the saved state
    CHECK(bp.Redo() && bp.Graph()->nodes.size() == 6 && bp.Dirty());
    bp.Select({spawn});
    bp.DuplicateSelection();
    CHECK(bp.Graph()->nodes.size() == 7 && bp.SelectedNodes().size() == 1 && bp.SelectedNodes()[0] != spawn);
    bp.DeleteSelection();
    CHECK(bp.Graph()->nodes.size() == 6);
    CHECK(std::ranges::none_of(bp.Diagnostics(), [](const ScriptDiagnostic& d) { return d.error; }));

    // Play runs the unsaved graph: three spheres; Stop removes them again.
    r.Emplace<ScriptComponent>(actor, ScriptComponent{file.string()});
    const std::uint64_t actorUuid = r.Get<Uuid>(actor).value; // Stop recreates the entities
    runFrames(2);
    editor.Play();
    runFrames(6);
    CHECK(scripts.Running() && countNamed("sphere") == 3);
    const auto messages = scripts.Messages();
    CHECK(std::ranges::any_of(messages, [](const ScriptMessage& m) { return m.text == "Hello from test_blueprint"; }));
    const ScriptDebugInfo* info = scripts.Debug(file);
    CHECK(info && info->nodeTimes.contains(spawn));
    bp.Focus(); // the Blueprint tab in front: canvas with execution highlight, viewport hidden
    runFrames(3);
    editor.Stop();
    const Entity restored = scene.FindByUuid(actorUuid);
    CHECK(!scripts.Running() && countNamed("sphere") == 0 && restored != NullEntity && r.Has<ScriptComponent>(restored));

    // Save, close, reopen.
    CHECK(bp.Save() && !bp.Dirty());
    bp.Close(0);
    CHECK(bp.Count() == 0 && bp.Open(file) && bp.Graph()->nodes.size() == 6);
    runFrames(2);
    bp.Close(0);
    fs::remove(file);
}

TEST_CASE(Editor_ProjectLauncherAndContent)
{
    const fs::path root = fs::temp_directory_path() / "ungine_tests" / "gpu_project";
    std::error_code ec;
    fs::remove_all(root, ec);
#ifndef _WIN32
    setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1); // the test's own recent-projects list
#endif
    // Project browser: a new project from the physics template.
    std::optional<fs::path> chosen;
    {
        ProjectLauncher launcher(*F().window, *F().renderer);
        const auto&     templates = launcher.Templates();
        const auto      physics   = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Physics"; });
        CHECK(templates.size() >= 3 && physics != templates.end());
        for (int i = 0; i < 2; ++i) {
            F().window->PollEvents();
            launcher.Update();
            if (auto frame = F().renderer->BeginFrame()) {
                launcher.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
        }
        CHECK(!launcher.CreateProject("bad/name", root, 0) && !launcher.Error().empty());
        CHECK(launcher.CreateProject("LauncherGame", root, static_cast<std::size_t>(physics - templates.begin())));
        chosen = launcher.Chosen();
        F().renderer->GetContext().WaitIdle(); // the launcher's ImGui textures
    }
    CHECK(chosen.has_value());
    if (!chosen)
        return;
    const auto recent = LoadRecentProjects();
    CHECK(!recent.empty() && recent.front().name == "LauncherGame");
    std::optional<Project> project = Project::Load(*chosen);
    CHECK(project.has_value());
    if (!project)
        return;

    // Editor on the project: content root, start scene, blueprint and model from the content browser.
    Scene        scene;
    PhysicsWorld physics(*F().jobs, F().events, F().assets.get());
    ScriptSystem scripts(F().events, nullptr, &physics, F().assets.get());
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    {
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .physics       = &physics,
                       .scripts       = &scripts,
                       .project       = &*project,
                       .layoutFile    = project->SavedDirectory() / "EditorLayout.ini"});
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                editor.FixedUpdate(1.0f / 60.0f);
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        CHECK(editor.ContentRoot() == project->ContentDirectory());
        CHECK(editor.OpenScene(project->StartScene()) && scene.GetRegistry().AliveCount() >= 11);
        const std::size_t templateEntities = scene.GetRegistry().AliveCount();
        CHECK(scene.FindPrimaryCamera() != NullEntity);
        editor.OpenAsset(project->ContentDirectory() / "Scripts" / "RainOnSpace.ugraph");
        CHECK(editor.Blueprints().Count() == 1);
        fs::copy_file(fs::path(ENGINE_ASSET_DIR) / "models" / "BoxTextured.glb", project->ContentDirectory() / "Models" / "Box.glb", ec);
        editor.OpenAsset(project->ContentDirectory() / "Models" / "Box.glb");
        CHECK(F().Pump([&] {
            runFrames(1);
            return scene.GetRegistry().AliveCount() > templateEntities;
        }));
        CHECK(editor.HasUnsavedChanges() && !editor.ConfirmQuit()); // asks first
        CHECK(editor.SaveAll() && !editor.HasUnsavedChanges() && editor.ConfirmQuit());
        CHECK(!editor.BuildAndRun()); // no UnginePlayer next to the test executable: reported, no crash
        // Packaging without a player fails the same way; the report window shows why.
        CHECK(!editor.PackageProject(root / "Package") && editor.PackageReport() && !editor.PackageReport()->Ok());
        runFrames(3); // content browser, project menus, package report
        // In the background (Build menu): the progress window until the worker ends, then the report.
        CHECK(editor.StartPackaging(root / "Package2") && !editor.StartPackaging(root / "Package3"));
        CHECK(F().Pump([&] {
            runFrames(1);
            return !editor.PackagingBusy();
        }));
        CHECK(editor.PackageReport() && !editor.PackageReport()->Ok() && editor.Status().starts_with("Packaging failed"));
        editor.NewScene();
    }
    for (ModelHandle h : modelRefs)
        F().assets->Release(h);
    CHECK(fs::exists(project->SavedDirectory() / "EditorLayout.ini"));
    fs::remove_all(root, ec);
}

TEST_CASE(Audio_SoundAssetsAndEditorPlay)
{
    const fs::path  dir = fs::temp_directory_path() / "ungine_gpu_audio";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path toneFile = dir / "tone.wav";
    WriteWav(toneFile, MakeTone(440.0f, 0.5f, 48000, 0.5f));

    // --- Sound assets: async load, cache, stream mode, failure, hot reload, release.
    AssetManager&            assets = *F().assets;
    std::vector<SoundHandle> loadedSounds, reloadedSounds, failedSounds;
    Subscription s1 = F().events.Subscribe<AssetLoadedEvent<SoundData>>([&](const auto& e) { loadedSounds.push_back(e.handle); });
    Subscription s2 = F().events.Subscribe<AssetReloadedEvent<SoundData>>([&](const auto& e) { reloadedSounds.push_back(e.handle); });
    Subscription s3 = F().events.Subscribe<AssetFailedEvent<SoundData>>([&](const auto& e) { failedSounds.push_back(e.handle); });
    const SoundHandle tone = assets.LoadSound(toneFile);
    CHECK(assets.State(tone) == AssetState::Loading);
    CHECK(F().Pump([&] { return assets.State(tone) == AssetState::Ready; }, 2000));
    CHECK(loadedSounds.size() == 1 && loadedSounds[0] == tone);
    const auto data = assets.Get(tone);
    CHECK(data && !data->Streamed() && data->frames == 24000 && data->sampleRate == 48000);
    CHECK(assets.LoadSound(dir / "." / "tone.wav") == tone && assets.RefCount(tone) == 2);
    const SoundHandle streamed = assets.LoadSound(toneFile, SoundLoadMode::Stream);
    CHECK(streamed != tone);
    CHECK(F().Pump([&] { return assets.State(streamed) == AssetState::Ready; }, 2000) && assets.Get(streamed)->Streamed());
    const SoundHandle missing = assets.LoadSound(dir / "missing.wav");
    CHECK(F().Pump([&] { return assets.State(missing) == AssetState::Failed; }, 2000));
    CHECK(failedSounds.size() == 1 && !assets.Error(missing).empty());
    const auto infos = assets.Sounds();
    CHECK(infos.size() == 3 && std::ranges::any_of(infos, [&](const SoundInfo& i) { return i.handle == streamed && i.streamed; }));

    // Hot reload: a changed file replaces the content (voices playing the old one keep it).
    assets.SetHotReload(true);
    WriteWav(toneFile, MakeTone(440.0f, 0.25f, 48000, 0.5f));
    fs::last_write_time(toneFile, fs::file_time_type::clock::now() + std::chrono::seconds(2), ec); // distinct mtime
    CHECK(F().Pump([&] { return !reloadedSounds.empty() && assets.Get(tone) && assets.Get(tone)->frames == 12000; }));
    CHECK(data->frames == 24000); // the old data is still intact
    assets.SetHotReload(false);
    assets.Release(streamed);
    assets.Release(missing);
    assets.Release(tone);
    CHECK(assets.RefCount(tone) == 1);

    // --- Editor: an Audio Source plays while playing, pauses with Pause, stops with Stop.
    Scene        scene;
    Registry&    r = scene.GetRegistry();
    PhysicsWorld physics(*F().jobs, F().events, F().assets.get());
    AudioEngine  engine(AudioEngineDesc{.device = false});
    AudioSystem  audio(engine, F().assets.get(), &physics);
    ScriptSystem scripts(F().events, nullptr, &physics, F().assets.get(), &audio);
    const Entity speaker = scene.CreateEntity("Speaker");
    scene.EditTransform(speaker).position = {0.0f, 1.0f, 0.0f};
    r.Emplace<AudioSource>(speaker, AudioSource{.sound = PathToUtf8(toneFile), .loop = true});
    const Entity zone = scene.CreateEntity("Room");
    // Dry room: a reverb tail would keep sounding while paused.
    r.Emplace<ReverbZone>(zone, ReverbZone{.halfExtents = glm::vec3(20.0f), .reverb = {.wet = 0.0f}});
    r.Emplace<AudioListener>(scene.CreateEntity("Ears"));

    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .scripts       = &scripts,
                   .audio         = &audio,
                   .layoutFile    = {}});
    camera.position = {0.0f, 2.0f, 8.0f};
    std::vector<float> mix(4800 * 2);
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            engine.Render(std::span<float>(mix).first(800 * 2)); // ~1/60 s
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const auto level = [&] {
        engine.Render(mix);
        double sum = 0.0;
        for (float v : mix)
            sum += static_cast<double>(v) * v;
        return std::sqrt(sum / static_cast<double>(mix.size()));
    };

    editor.Select(speaker); // inspector draws the Audio Source section, the viewport its icon and range
    runFrames(3);
    CHECK(!audio.Running() && engine.Stats().voices == 0);
    editor.Play();
    for (int i = 0; i < 200 && !audio.IsPlaying(speaker); ++i)
        runFrames(1);
    runFrames(3);
    CHECK(audio.Running() && audio.IsPlaying(speaker) && engine.Stats().voices == 1 && audio.Stats().zones == 1);
    CHECK(level() > 0.05);
    editor.Pause();
    runFrames(1);
    CHECK(level() < 1e-4 && audio.IsPlaying(speaker));
    editor.Play(); // resume
    runFrames(1);
    CHECK(level() > 0.05);
    editor.Stop();
    runFrames(2);
    CHECK(!audio.Running() && engine.Stats().voices == 0 && level() < 1e-4);

    // Content browser / double-click: preview on the UI bus.
    editor.OpenAsset(toneFile);
    runFrames(2);
    CHECK(audio.Previewing() && engine.Stats().voices == 1);
    audio.StopPreview();
    runFrames(2);
    CHECK(!audio.Previewing());
    fs::remove_all(dir, ec);
}

TEST_CASE(Editor_BlueprintFunctionsDebuggerAndPrefabs)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / ("ungine_gpu_p19_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    Scene        scene;
    Registry&    r = scene.GetRegistry();
    PhysicsWorld physics(*F().jobs, F().events, F().assets.get());
    ScriptSystem scripts(F().events, nullptr, &physics, F().assets.get());
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .scripts       = &scripts,
                   .layoutFile    = {}});
    camera.position = {0.0f, 3.0f, 10.0f};
    TextOverlay text(*F().renderer);
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                text.Add("Overlay text\nsecond line", {4.0f, 4.0f}, glm::vec4(1.0f, 0.8f, 0.2f, 1.0f), 1.0f);
                text.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
        }
    };

    // --- Blueprint: a function, an exposed variable, a breakpoint --------------------------------
    const fs::path     file = dir / "Counter.ugraph";
    ScriptGraphEditor& bp   = editor.Blueprints();
    CHECK(bp.New(file) && bp.Graph());
    if (!bp.Graph())
        return;
    std::uint32_t print = 0, begin = 0;
    for (const ScriptNode& n : bp.Graph()->nodes) {
        if (n.type == "Debug.Print")
            print = n.id;
        if (n.type == "Event.BeginPlay")
            begin = n.id;
    }
    bp.Edit("Build", [&](ScriptGraph& g) {
        g.variables.push_back({"Count", PinType::Int, std::int32_t{0}});
        g.variables.push_back({"Speed", PinType::Float, 1.0f, true});
        CHECK(g.AddFunction("Bump", {0.0f, 0.0f}));
        std::uint32_t entry = 0, ret = 0;
        for (const ScriptNode& n : g.nodes) {
            if (n.type == "Function.Entry" && n.function == "Bump")
                entry = n.id;
            if (n.type == "Function.Return" && n.function == "Bump")
                ret = n.id;
        }
        g.FindFunction("Bump")->inputs.push_back({"Amount", PinType::Int});
        g.FunctionSignatureChanged("Bump");
        const std::uint32_t get = g.AddNode("Variable.Get", {100.0f, 150.0f}, "Count", "Bump");
        const std::uint32_t add = g.AddNode("Math.AddInt", {250.0f, 150.0f}, {}, "Bump");
        const std::uint32_t set = g.AddNode("Variable.Set", {400.0f, 0.0f}, "Count", "Bump");
        CHECK(g.Connect(entry, "Then", set, "In").empty());
        CHECK(g.Connect(set, "Then", ret, "In").empty());
        CHECK(g.Connect(get, "Value", add, "A").empty());
        CHECK(g.Connect(entry, "Amount", add, "B").empty());
        CHECK(g.Connect(add, "Result", set, "Value").empty());
        const std::uint32_t call  = g.AddNode("Function.Call", {200.0f, 0.0f}, "Bump");
        const std::uint32_t count = g.AddNode("Variable.Get", {200.0f, 120.0f}, "Count");
        g.FindNode(call)->defaults["Amount"] = std::int32_t{5};
        CHECK(g.Connect(begin, "Out", call, "In").empty());
        CHECK(g.Connect(call, "Then", print, "In").empty());
        CHECK(g.Connect(count, "Value", print, "Text").empty());
        g.FindNode(print)->defaults["Duration"] = 100.0f;
    });
    CHECK(std::ranges::none_of(bp.Diagnostics(), [](const ScriptDiagnostic& d) { return d.error; }));
    bp.OpenScope("Bump");
    CHECK(bp.Scope() && *bp.Scope() == "Bump");
    bp.Focus();
    runFrames(3); // function scope on the canvas, signature + locals in the sidebar, minimap
    bp.OpenScope({});
    bp.Select({print});
    bp.ToggleBreakpoints();
    CHECK(bp.Graph()->HasBreakpoint(print));
    std::uint32_t a = 0, b = 0;
    for (const ScriptNode& n : bp.Graph()->nodes)
        if (n.function.empty() && n.type == "Variable.Get")
            a = n.id;
    b = begin;
    bp.Select({a, b});
    bp.AlignSelection(ScriptGraphEditor::Align::Left);
    CHECK(bp.Graph()->FindNode(a)->position.x == bp.Graph()->FindNode(b)->position.x);
    CHECK(bp.Save());

    const Entity actor = scene.CreateEntity("Counter");
    ScriptComponent component{file.string()};
    component.variables["Speed"] = {2.5f, 0};
    r.Emplace<ScriptComponent>(actor, component);
    editor.Select(actor); // inspector: exposed variables
    runFrames(2);

    // Play: the breakpoint stops before Print with Count = 5; the graph opens there.
    editor.Play();
    runFrames(4);
    CHECK(scripts.DebugPaused() && scripts.PausedAt() && scripts.PausedAt()->node == print);
    const Entity running = actor;
    const auto   watch   = scripts.Watch(file, running);
    CHECK(watch && std::ranges::any_of(watch->variables, [](const auto& v) {
              return v.first == "Count" && ValuesEqual(v.second, std::int32_t{5});
          }));
    CHECK(watch && std::ranges::any_of(watch->variables, [](const auto& v) {
              return v.first == "Speed" && ValuesEqual(v.second, 2.5f);
          }));
    CHECK(bp.Scope() && bp.Scope()->empty() && bp.SelectedNodes().size() == 1 && bp.SelectedNodes()[0] == print);
    scripts.DebugContinue(scene);
    runFrames(2);
    CHECK(!scripts.DebugPaused() && std::ranges::any_of(scripts.Messages(), [](const ScriptMessage& m) { return m.text == "5"; }));
    editor.Stop();
    runFrames(1);

    // --- Prefabs with meshes: create, place, override, revert, apply (+ undo), scene file ---------
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    modelRefs.push_back(box);
    const Entity crate = scene.CreateEntity("Crate");
    r.Emplace<MeshRenderer>(crate, MeshRenderer{.model = box, .meshIndex = 0});
    const Entity lamp = scene.CreateEntity("Lamp", crate);
    scene.EditTransform(lamp).position = {0.0f, 1.0f, 0.0f};
    r.Emplace<Light>(lamp, Light{.intensity = 3.0f, .range = 4.0f});
    const fs::path prefabFile = dir / "Prefabs" / "Crate.uprefab";
    const std::uint64_t crateUuid = r.Get<Uuid>(crate).value, lampUuid = r.Get<Uuid>(lamp).value;
    CHECK(editor.CreatePrefabFrom(crate, prefabFile) && r.Has<PrefabInstance>(crate) && r.Has<PrefabLink>(lamp));
    const Entity crate2 = editor.PlacePrefab(prefabFile, {3.0f, 0.0f, 0.0f});
    CHECK(crate2 != NullEntity && r.Has<MeshRenderer>(crate2) && r.Get<MeshRenderer>(crate2).model == box);
    const Entity        lamp2     = r.Get<Hierarchy>(crate2).children.at(0);
    const std::uint64_t lamp2Uuid = r.Get<Uuid>(lamp2).value; // handles change when undo restores subtrees
    editor.Select(crate2);
    runFrames(2); // inspector prefab header, hierarchy tint

    r.Get<Light>(lamp2).intensity = 9.0f;
    CHECK(PrefabOverriddenKeys(scene, F().assets.get(), lamp2) == std::vector<std::string>{"light"});
    CHECK(editor.RunPrefabOp(Editor::PrefabOp::Revert, lamp2, "light"));
    const Entity lamp2b = scene.FindByUuid(lamp2Uuid);
    CHECK(lamp2b != NullEntity && r.Get<Light>(lamp2b).intensity == 3.0f);
    CHECK(editor.Undo()); // back to the override (subtree restored)
    const Entity lamp2c = scene.FindByUuid(lamp2Uuid);
    CHECK(lamp2c != NullEntity && r.Get<Light>(lamp2c).intensity == 9.0f);

    r.Get<Light>(scene.FindByUuid(lampUuid)).color = {0.0f, 1.0f, 0.0f};
    CHECK(editor.RunPrefabOp(Editor::PrefabOp::Apply, scene.FindByUuid(crateUuid)));
    const Entity lamp2d = scene.FindByUuid(lamp2Uuid);
    CHECK(lamp2d != NullEntity && r.Get<Light>(lamp2d).color == glm::vec3(0.0f, 1.0f, 0.0f) && r.Get<Light>(lamp2d).intensity == 9.0f);
    runFrames(3);

    const fs::path sceneFile = dir / "Prefabs.scene.json";
    CHECK(editor.SaveScene(sceneFile));
    editor.NewScene();
    CHECK(editor.OpenScene(sceneFile));
    editor.FocusViewport(); // the blueprint tab came to front at the breakpoint
    runFrames(6);
    int instances = 0, meshes = 0;
    r.ViewOf<PrefabInstance>().Each([&](Entity, PrefabInstance&) { ++instances; });
    r.ViewOf<MeshRenderer>().Each([&](Entity, MeshRenderer& m) { meshes += F().assets->State(m.model) == AssetState::Ready ? 1 : 0; });
    CHECK(instances == 2 && meshes == 2);
    CHECK(sceneRenderer.Stats().gpuDriven ? sceneRenderer.Stats().instances >= 2 : true);
    Entity loadedLamp = NullEntity;
    r.ViewOf<Light>().Each([&](Entity e, Light& l) {
        if (l.intensity == 9.0f)
            loadedLamp = e;
    });
    CHECK(loadedLamp != NullEntity && r.Get<Light>(loadedLamp).color == glm::vec3(0.0f, 1.0f, 0.0f));
    CHECK(editor.RunPrefabOp(Editor::PrefabOp::Unlink, loadedLamp) && PrefabInstanceRoot(scene, loadedLamp) == NullEntity);
    runFrames(2);

    editor.NewScene();
    bp.Close(0);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// Phase 20 editor tools: macro / timeline / types / search windows, collapse, construction
// scripts following edits, debugger stepping with a conditional breakpoint.
TEST_CASE(Editor_Blueprint3ToolsAndConstruction)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / ("ungine_gpu_p20_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    ScriptRegistry::Clear();
    ScriptRegistry::SaveEnumFile(dir / "Mood.uenum", {"Mood", {"Calm", "Angry"}, {}});
    ScriptRegistry::SaveInterfaceFile(dir / "Usable.uinterface", {"Usable", {{"Use", {{"Power", PinType::Float}}, {}}}, {}});
    CHECK(ScriptRegistry::LoadDirectory(dir).empty() && ScriptRegistry::FindEnum("Mood") && ScriptRegistry::FindInterface("Usable"));

    Scene        scene;
    Registry&    r = scene.GetRegistry();
    PhysicsWorld physics(*F().jobs, F().events, F().assets.get());
    ScriptSystem scripts(F().events, nullptr, &physics, F().assets.get());
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .scripts       = &scripts,
                   .layoutFile    = {}});
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };

    const bool screenshot = std::getenv("UNGINE_TEST_SCREENSHOT") != nullptr;
    if (screenshot) { // windows placed for a full-size editor
        glfwSetWindowSize(F().window->Native(), 1600, 900);
        runFrames(10);
    }

    // A blueprint with a construction script (Count posts), a macro, a timeline, events.
    const fs::path     file = dir / "Fence.ugraph";
    ScriptGraphEditor& bp   = editor.Blueprints();
    CHECK(bp.New(file) && bp.Graph());
    if (!bp.Graph())
        return;
    std::uint32_t print = 0, begin = 0;
    for (const ScriptNode& n : bp.Graph()->nodes) {
        if (n.type == "Debug.Print")
            print = n.id;
        if (n.type == "Event.BeginPlay")
            begin = n.id;
    }
    std::uint32_t spawn = 0, use = 0, add = 0, get = 0;
    bp.Edit("Build", [&](ScriptGraph& g) {
        g.variables.push_back({"Count", PinType::Int, std::int32_t{2}, true});
        g.variables.push_back({"Mood", PinType::Enum("Mood"), std::int32_t{1}, false});
        const std::uint32_t cons = g.AddNode("Event.Construction", {0.0f, 400.0f});
        const std::uint32_t loop = g.AddNode("Flow.ForLoop", {200.0f, 400.0f});
        const std::uint32_t last = g.AddNode("Math.SubtractInt", {0.0f, 520.0f});
        g.FindNode(last)->defaults["B"] = std::int32_t{1};
        get                             = g.AddNode("Variable.Get", {-150.0f, 520.0f}, "Count");
        spawn                           = g.AddNode("Entity.SpawnEmpty", {450.0f, 400.0f});
        const std::uint32_t self        = g.AddNode("Entity.Self", {300.0f, 520.0f});
        CHECK(g.Connect(cons, "Out", loop, "In").empty() && g.Connect(get, "Value", last, "A").empty() &&
              g.Connect(last, "Result", loop, "Last Index").empty() && g.Connect(loop, "Loop Body", spawn, "In").empty() &&
              g.Connect(self, "Self", spawn, "Parent").empty());
        // Macro AddOne(In, X) -> (Out, Y = X + 1), used between BeginPlay and Print.
        CHECK(g.AddMacro("AddOne", {0.0f, 0.0f}));
        g.FindMacro("AddOne")->inputs.push_back({"X", PinType::Int});
        g.FindMacro("AddOne")->outputs.push_back({"Y", PinType::Int});
        std::uint32_t in = 0, out = 0;
        for (const ScriptNode& n : g.nodes) {
            if (n.type == "Macro.Inputs")
                in = n.id;
            if (n.type == "Macro.Outputs")
                out = n.id;
        }
        add = g.AddNode("Math.AddInt", {200.0f, 100.0f}, {}, "AddOne");
        g.FindNode(add)->defaults["B"] = std::int32_t{1};
        CHECK(g.Connect(in, "X", add, "A").empty() && g.Connect(add, "Result", out, "Y").empty());
        use = g.AddNode("Macro.Use", {150.0f, 0.0f}, "AddOne");
        std::erase_if(g.links, [&](const ScriptLink& l) { return l.fromNode == begin; });
        CHECK(g.Connect(begin, "Out", use, "In").empty() && g.Connect(use, "Out", print, "In").empty() &&
              g.Connect(use, "Y", print, "Text").empty());
        g.FindNode(use)->defaults["X"] = std::int32_t{41};
        // Timeline + custom event with a parameter + dispatcher + interface.
        ScriptTimeline t{"Fade", 1.0f, false, false, {}};
        t.tracks.push_back({"Alpha", ScriptTrackKind::Float, {{0.0f, glm::vec3(0.0f)}, {1.0f, glm::vec3(1.0f)}}});
        t.tracks.push_back({"Ping", ScriptTrackKind::Event, {{0.5f, glm::vec3(0.0f)}}});
        g.timelines.push_back(t);
        g.AddNode("Timeline.Play", {0.0f, 700.0f}, "Fade");
        g.events.push_back({"Hit", {{"Damage", PinType::Float}}});
        g.dispatchers.push_back({"OnHit", {{"Damage", PinType::Float}}});
        g.AddNode("Event.Custom", {0.0f, 900.0f}, "Hit");
    });
    CHECK(std::ranges::none_of(bp.Diagnostics(), [](const ScriptDiagnostic& d) { return d.error; }));
    // Implementing the interface needs its function: Compile reports it.
    bp.Edit("Interface", [&](ScriptGraph& g) { g.interfaces.push_back("Usable"); });
    CHECK(std::ranges::any_of(bp.Diagnostics(), [](const ScriptDiagnostic& d) { return d.error; }));
    bp.Edit("Implement", [&](ScriptGraph& g) {
        g.AddFunction("Use", {0.0f, 1200.0f});
        g.FindFunction("Use")->inputs = {{"Power", PinType::Float}};
        g.FunctionSignatureChanged("Use");
    });
    CHECK(std::ranges::none_of(bp.Diagnostics(), [](const ScriptDiagnostic& d) { return d.error; }));
    CHECK(bp.Save());

    // The windows: macro scope, timeline editor, search, types.
    bp.OpenScope("AddOne");
    bp.OpenTimeline("Fade");
    bp.OpenSearch("Print");
    editor.OpenAsset(dir / "Mood.uenum");
    runFrames(4);
    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT")) { // documentation: the windows as they look
        bp.Focus();
        runFrames(40);
        CaptureScreen(shot);
    }
    CHECK(!bp.Search("Print", false).empty() && bp.Search("Count", true).size() >= 1 && bp.Search("AddOne", true).size() == 3); // Macro node + its Inputs / Outputs
    bp.OpenScope({});

    // Construction script: follows edits of the graph and of the exposed variable.
    const Entity fence = scene.CreateEntity("Fence");
    r.Emplace<ScriptComponent>(fence, ScriptComponent{PathToUtf8(file)});
    editor.RunConstructionScripts();
    runFrames(2);
    const auto posts = [&] {
        int n = 0;
        r.ViewOf<ConstructionOwned>().Each([&](Entity, ConstructionOwned&) { ++n; });
        return n;
    };
    CHECK(posts() == 2);
    r.Get<ScriptComponent>(fence).variables["Count"] = {std::int32_t{4}, 0};
    bp.Edit("Default", [](ScriptGraph& g) { g.variables[0].value = std::int32_t{3}; }); // any graph edit runs them again
    runFrames(2);
    CHECK(posts() == 4);
    const fs::path sceneFile = dir / "Fence.scene.json";
    CHECK(editor.SaveScene(sceneFile));
    {
        Scene loaded;
        (void)LoadSceneFile(sceneFile, loaded, nullptr);
        int count = 0;
        loaded.GetRegistry().ViewOf<Uuid>().Each([&](Entity, Uuid&) { ++count; });
        CHECK(count == 1); // posts are not saved
    }

    // Collapse: the Print node into a function (undoable).
    bp.Select({print});
    CHECK(bp.CollapseSelection(false).empty() && bp.Graph()->FindFunction("NewFunction"));
    CHECK(std::ranges::none_of(bp.Diagnostics(), [](const ScriptDiagnostic& d) { return d.error; }));
    CHECK(bp.Undo() && !bp.Graph()->FindFunction("NewFunction"));

    // Debugger: conditional breakpoint inside the macro's copy, step over, call stack drawn.
    bp.Edit("Breakpoint", [&](ScriptGraph& g) {
        g.SetBreakpoint(print, true);
        g.breakpointOptions[print] = {"Count == 4", 0};
    });
    editor.Play();
    runFrames(2);
    CHECK(scripts.DebugPaused() && scripts.PausedAt() && scripts.PausedAt()->node == print);
    CHECK(posts() == 4); // rebuilt before BeginPlay
    scripts.DebugStepOver(scene);
    runFrames(2);
    CHECK(!scripts.DebugPaused());
    CHECK(std::ranges::any_of(scripts.Messages(), [](const ScriptMessage& m) { return m.text == "42"; }));
    editor.Stop();
    runFrames(2);
    CHECK(posts() == 4);

    editor.NewScene();
    runFrames(1);
    bp.Close(0);
    ScriptRegistry::Clear();
    if (screenshot) {
        glfwSetWindowSize(F().window->Native(), 320, 240);
        runFrames(3);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// The new panels driven like a user: right click on the canvas -> search -> Enter adds a node;
// double click in the timeline curve adds a key, dragging moves it.
TEST_CASE(Editor_Blueprint3MouseInput)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / ("ungine_gpu_mouse_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    ScriptRegistry::Clear();
    glfwSetWindowSize(F().window->Native(), 1280, 800);

    Scene        scene;
    ScriptSystem scripts(F().events, nullptr, nullptr, F().assets.get());
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .scripts       = &scripts,
                   .layoutFile    = {}});
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const auto click = [&](glm::vec2 at, int button) {
        editor.SimulateMouse(at);
        runFrames(1);
        editor.SimulateMouse(at, button, true);
        runFrames(1);
        editor.SimulateMouse(at, button, false);
        runFrames(1);
    };

    runFrames(4); // the default layout brings the viewport to front after its first frames
    ScriptGraphEditor& bp = editor.Blueprints();
    CHECK(bp.New(dir / "Mouse.ugraph") && bp.Graph());
    if (!bp.Graph())
        return;
    bp.Edit("Timeline", [](ScriptGraph& g) {
        ScriptTimeline t{"Fade", 2.0f, false, false, {}};
        t.tracks.push_back({"Alpha", ScriptTrackKind::Float, {{0.0f, glm::vec3(0.0f)}, {2.0f, glm::vec3(1.0f)}}});
        g.timelines.push_back(t);
    });
    bp.Focus();
    runFrames(6);

    // Palette: right click on an empty spot of the canvas, type, Enter.
    const glm::vec4 canvas = bp.CanvasRect();
    CHECK(canvas.z > 100.0f && canvas.w > 100.0f);
    const auto prints = [&] {
        return std::ranges::count_if(bp.Graph()->nodes, [](const ScriptNode& n) { return n.type == "Debug.Print"; });
    };
    const auto before = prints();
    click({canvas.x + canvas.z * 0.92f, canvas.y + canvas.w * 0.08f}, 1); // top right: no nodes, not the minimap
    runFrames(1);
    editor.SimulateText("Print String");
    runFrames(2);
    editor.SimulateKey("Enter", true);
    runFrames(1);
    editor.SimulateKey("Enter", false);
    runFrames(2);
    CHECK(prints() == before + 1);
    CHECK(!bp.RecentNodes().empty() && bp.RecentNodes().front().first == "Debug.Print");
    CHECK(!bp.Palette({}).empty() && bp.Palette({}).front().category == "Recent" && bp.Palette({}).front().type == "Debug.Print");

    // Down arrow: Enter adds the second best match.
    const std::vector<ScriptGraphEditor::PaletteEntry> loops = bp.Palette("loop");
    CHECK(loops.size() >= 2);
    if (loops.size() >= 2) {
        const auto count = [&](const ScriptGraphEditor::PaletteEntry& e) {
            return std::ranges::count_if(bp.Graph()->nodes, [&](const ScriptNode& n) { return n.type == e.type; });
        };
        CHECK(bp.Undo()); // the new Print node sits where the next right click goes
        runFrames(1);
        const auto first = count(loops[0]), second = count(loops[1]);
        click({canvas.x + canvas.z * 0.92f, canvas.y + canvas.w * 0.08f}, 1);
        runFrames(1);
        editor.SimulateText("loop");
        runFrames(2);
        editor.SimulateKey("Down", true);
        runFrames(1);
        editor.SimulateKey("Down", false);
        runFrames(1);
        editor.SimulateKey("Enter", true);
        runFrames(1);
        editor.SimulateKey("Enter", false);
        runFrames(2);
        CHECK(count(loops[1]) == second + 1 && (loops[0].type == loops[1].type || count(loops[0]) == first));
        CHECK(bp.RecentNodes().size() == 2 && bp.RecentNodes().front().first == loops[1].type);
    }

    // Timeline: double click adds a key at the cursor, dragging it moves it in time.
    bp.OpenTimeline("Fade");
    runFrames(4);
    const glm::vec4 curve = bp.TimelineCurveRect();
    CHECK(curve.z > 100.0f && curve.w > 50.0f);
    const auto keys = [&] { return bp.Graph()->FindTimeline("Fade")->tracks[0].keys; };
    const glm::vec2 at{curve.x + curve.z * 0.25f, curve.y + curve.w * 0.5f};
    click(at, 0);
    click(at, 0); // second click: a double click
    runFrames(2);
    CHECK(keys().size() == 3);
    if (keys().size() == 3) {
        CHECK(std::abs(keys()[1].time - 0.5f) < 0.05f); // 25 % of 2 s
        editor.SimulateMouse(at);
        runFrames(1);
        editor.SimulateMouse(at, 0, true);
        runFrames(1);
        for (int i = 1; i <= 5; ++i) {
            editor.SimulateMouse({at.x + curve.z * 0.07f * static_cast<float>(i), at.y});
            runFrames(1);
        }
        for (int i = 0; i < 2; ++i) { // hold still: under Xvfb the warped pointer reaches ImGui a frame later
            editor.SimulateMouse({at.x + curve.z * 0.35f, at.y});
            runFrames(1);
        }
        editor.SimulateMouse({at.x + curve.z * 0.35f, at.y}, 0, false);
        runFrames(2);
        CHECK(keys().size() == 3 && std::abs(keys()[1].time - 1.2f) < 0.08f); // 60 % of 2 s
    }
    CHECK(bp.CanUndo()); // the clicks and drags were edits

    bp.Close(0);
    glfwSetWindowSize(F().window->Native(), 320, 240);
    runFrames(2);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// Simple mode and the node search: advanced nodes hidden, ranking by words, settings in the layout file.
TEST_CASE(Editor_BlueprintSimpleModeAndNodeSearch)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / ("ungine_gpu_simple_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    ScriptRegistry::Clear();
    Scene                    scene;
    PhysicsWorld             physics(*F().jobs, F().events, F().assets.get());
    ScriptSystem             scripts(F().events, nullptr, &physics, F().assets.get());
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .scripts       = &scripts,
                   .layoutFile    = {}});
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    ScriptGraphEditor& bp = editor.Blueprints();
    CHECK(bp.SimpleMode()); // the default
    CHECK(bp.New(dir / "Simple.ugraph") && bp.Graph());
    if (!bp.Graph())
        return;
    bp.Edit("Variable", [](ScriptGraph& g) { g.variables.push_back({"Speed", PinType::Float, 2.0f}); });
    const auto has = [](const std::vector<ScriptGraphEditor::PaletteEntry>& list, std::string_view type) {
        return std::ranges::any_of(list, [&](const ScriptGraphEditor::PaletteEntry& e) { return e.type == type; });
    };

    // Empty query: "Common" first, beginning with BeginPlay; no advanced built-in nodes.
    const std::vector<ScriptGraphEditor::PaletteEntry> start = bp.Palette({});
    CHECK(!start.empty() && start.front().category == "Common" && start.front().type == "Event.BeginPlay");
    CHECK(has(start, "Debug.Print") && has(start, "Variable.Get"));
    CHECK(!has(start, "Struct.Make") && !has(start, "Class.CastTo") && !has(bp.Palette("cast"), "Class.CastTo"));
    // Words in any order and position, the label's start ranks first; every word must match.
    CHECK(!bp.Palette("print").empty() && bp.Palette("print").front().type == "Debug.Print");
    CHECK(!bp.Palette("loop for").empty() && bp.Palette("loop for").front().type == "Flow.ForLoop");
    const auto speed = bp.Palette("set speed");
    CHECK(!speed.empty() && speed.front().type == "Variable.Set" && speed.front().param == "Speed");
    CHECK(bp.Palette("print zzzz").empty());
    CHECK(!bp.Palette("delay").empty() && !bp.Palette("delay").front().tooltip.empty());
    // Full mode: everything.
    bp.SetSimpleMode(false);
    CHECK(has(bp.Palette({}), "Struct.Make") && has(bp.Palette("cast"), "Class.CastTo"));
    CHECK(bp.Palette({}).front().category == "Common");

    // The layout file keeps the mode and the recent nodes; unknown node types are dropped.
    runFrames(2);
    std::string ini = ImGui::SaveIniSettingsToMemory();
    CHECK(ini.find("[Blueprint][Editor]\nSimple=0\n") != std::string::npos);
    bp.SetSimpleMode(true);
    ImGui::LoadIniSettingsFromMemory("[Blueprint][Editor]\nSimple=0\nRecent=Debug.Print\t\nRecent=Nope.Node\t\nRecent=Variable.Get\tSpeed\n");
    CHECK(!bp.SimpleMode() && bp.RecentNodes().size() == 2);
    if (bp.RecentNodes().size() == 2)
        CHECK(bp.RecentNodes()[0].first == "Debug.Print" && bp.RecentNodes()[1].first == "Variable.Get" &&
              bp.RecentNodes()[1].second == "Speed");
    const auto recent = bp.Palette({});
    CHECK(recent.size() >= 2 && recent[0].category == "Recent" && recent[1].category == "Recent" && recent[1].param == "Speed");
    ini = ImGui::SaveIniSettingsToMemory();
    CHECK(ini.find("Recent=Variable.Get\tSpeed\n") != std::string::npos);

    // Drawn in both modes (toolbar icons, "+ More...", the node search open).
    const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT");
    if (shot) { // documentation: simple mode with the node search open
        glfwSetWindowSize(F().window->Native(), 1600, 900);
        runFrames(10);
    }
    for (const bool simple : {false, true}) {
        bp.SetSimpleMode(simple);
        bp.Focus();
        runFrames(4);
        const glm::vec4 canvas = bp.CanvasRect();
        const glm::vec2 at{canvas.x + canvas.z * 0.7f, canvas.y + canvas.w * 0.15f};
        editor.SimulateMouse(at);
        runFrames(1);
        editor.SimulateMouse(at, 1, true);
        runFrames(1);
        editor.SimulateMouse(at, 1, false);
        runFrames(3);
    }
    if (shot) {
        runFrames(30);
        CaptureScreen(shot);
        glfwSetWindowSize(F().window->Native(), 320, 240);
    }
    editor.SimulateKey("Escape", true);
    runFrames(1);
    editor.SimulateKey("Escape", false);
    runFrames(1);
    bp.Close(0);
    runFrames(1);
    ScriptRegistry::Clear();
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

namespace {
// Pixels whose color differs noticeably between two images of the same size.
std::size_t DifferentPixels(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b)
{
    std::size_t count = 0;
    for (std::size_t i = 0; i + 3 < a.size() && i + 3 < b.size(); i += 4)
        if (std::abs(int{a[i]} - int{b[i]}) + std::abs(int{a[i + 1]} - int{b[i + 1]}) +
                std::abs(int{a[i + 2]} - int{b[i + 2]}) > 24)
            ++count;
    return count;
}
} // namespace

namespace {
// An open yard of white boxes: the sun meets only the red wall on the left, the floor lies in its
// light alone. Everything else is dark: no sky light.
struct GiYard {
    Scene              scene;
    ModelHandle        white, red;
    Entity             wall = NullEntity;
    CameraData         camera;

    GiYard()
    {
        white = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f, .baseColor = {0.8f, 0.8f, 0.8f, 1.0f}, .roughness = 1.0f});
        red   = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f, .baseColor = {0.9f, 0.05f, 0.05f, 1.0f}, .roughness = 1.0f});
        CHECK(F().Pump([&] { return Settled(white) && Settled(red); }));
        Add(white, {0.0f, -0.5f, 0.0f}, {12.0f, 1.0f, 12.0f});
        wall = Add(red, {-3.0f, 2.0f, 0.0f}, {1.0f, 4.0f, 12.0f});
        scene.UpdateTransforms();
        const glm::vec3 eye{1.5f, 5.0f, 5.0f};
        camera = {.view       = glm::lookAt(eye, glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                  .projection = PerspectiveReverseZ(glm::radians(50.0f), 160.0f / 120.0f, 0.05f),
                  .position   = eye};
    }
    ~GiYard()
    {
        F().assets->Release(white);
        F().assets->Release(red);
    }
    Entity Add(ModelHandle model, glm::vec3 position, glm::vec3 scale)
    {
        const Entity e = scene.CreateEntity("Box");
        scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = model, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    }
    static void Setup(SceneRenderer& renderer, GiMethod method)
    {
        renderer.taa.enabled               = false;
        renderer.ao.enabled                = false;
        renderer.ssr.enabled               = false;
        renderer.post.autoExposure         = false;
        renderer.post.bloom                = false;
        renderer.post.tonemapper           = Tonemapper::None;
        renderer.shadows.resolution        = 512;
        renderer.lighting.iblIntensity     = 0.0f;
        renderer.lighting.sky.sunDirection = glm::normalize(glm::vec3(-1.0f, -0.02f, 0.0f)); // nearly level: meets the wall
        renderer.lighting.sky.sunColor     = glm::vec3(1.0f);
        renderer.lighting.sky.sunIntensity = 6.0f;
        renderer.gi = {.method = method, .intensity = 1.0f, .spacing = 1.0f, .distance = 6.0f, .probesPerFrame = 1024};
    }
};

// Mean color of the floor in front of the wall.
glm::vec3 Floor(const std::vector<std::uint8_t>& image)
{
    glm::vec3 sum{0.0f};
    for (std::size_t y = 55; y < 75; ++y)
        for (std::size_t x = 70; x < 90; ++x) {
            const std::size_t i = (y * 160 + x) * 4;
            sum += glm::vec3(image[i], image[i + 1], image[i + 2]);
        }
    return sum / 400.0f;
}
void KeepPicture(const char* name, const std::vector<std::uint8_t>& image)
{
    if (const char* out = std::getenv("UNGINE_TEST_IMAGES")) {
        const std::vector<std::byte> png = EncodePng(image, 160, 120);
        std::ofstream(fs::path(out) / name, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    }
}
} // namespace

TEST_CASE(Render_BouncedLight)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    GiYard              yard;
    SceneRenderer       renderer(*F().renderer, *F().context, *F().assets);
    GiYard::Setup(renderer, GiMethod::Off);
    const auto      image = [&](const char* name, int frames) {
        const auto pixels = RenderImage(renderer, yard.scene, yard.camera, frames);
        KeepPicture(name, pixels);
        return pixels;
    };
    const auto      offImage = image("gi_off.png", 4);
    const glm::vec3 off      = Floor(offImage);

    renderer.gi.method      = GiMethod::Live;
    const glm::vec3 live    = Floor(image("gi_live.png", 60));
    CHECK(live.r > off.r + 15.0f);                   // the wall lights the floor
    CHECK(live.r - off.r > 3.0f * (live.b - off.b)); // in its own color
    CHECK(renderer.Stats().gi.probes > 0 && renderer.Stats().gi.instances == 2);

    // The same through the graphics card's ray tracing.
    if (renderer.SupportsRayTracing()) {
        renderer.gi.method   = GiMethod::RayTracing;
        const glm::vec3 rays = Floor(image("gi_rays.png", 60));
        CHECK(renderer.Stats().gi.method == GiMethod::RayTracing);
        CHECK(glm::distance(rays, live) < 8.0f);
    } else {
        std::printf("    (no ray tracing here)\n");
    }

    // Computed beforehand: the same light without any ray in the game.
    renderer.gi.method = GiMethod::Baked;
    CHECK(Floor(RenderImage(renderer, yard.scene, yard.camera, 2)) == off && renderer.Stats().gi.method == GiMethod::Off); // nothing computed yet
    renderer.StartGiBake();
    std::optional<BakedGi> baked;
    for (int i = 0; i < 400 && !baked; ++i) {
        (void)RenderImage(renderer, yard.scene, yard.camera, 1);
        baked = renderer.TakeGiBake();
    }
    CHECK(baked && !renderer.GiBaking() && renderer.GiBakeError().empty());
    if (baked) {
        baked = DecodeBakedGi(EncodeBakedGi(*baked));
        renderer.SetBakedGi(std::make_shared<const BakedGi>(std::move(*baked)));
        const glm::vec3 stored = Floor(image("gi_baked.png", 3));
        CHECK(renderer.Stats().gi.method == GiMethod::Baked && renderer.Stats().gi.updated == 0);
        CHECK(glm::distance(stored, live) < 8.0f);
    }

    // Live follows: without the wall nothing bounces.
    renderer.gi.method = GiMethod::Live;
    (void)RenderImage(renderer, yard.scene, yard.camera, 40);
    yard.scene.EditTransform(yard.wall).position.y = -50.0f;
    yard.scene.UpdateTransforms();
    const glm::vec3 gone = Floor(image("gi_gone.png", 120));
    CHECK(gone.r < off.r + 4.0f);

    // Off is exactly the picture from before.
    yard.scene.EditTransform(yard.wall).position.y = 2.0f;
    yard.scene.UpdateTransforms();
    renderer.gi.method = GiMethod::Off;
    CHECK(DifferentPixels(RenderImage(renderer, yard.scene, yard.camera, 4), offImage) == 0);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_BouncedLightIndoors)
{
    // A closed room under a bright sky: without bounced light the sky shines through the walls.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir          = fs::temp_directory_path() / std::format("ungine_gpu_gi_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    MaterialGraph       glow = MakeDefaultMaterialGraph();
    for (const MaterialNode& node : glow.nodes)
        if (node.type == kMaterialOutputNode) {
            glow.SetInputValue(node.id, "Emissive", glm::vec4(0.0f, 8.0f, 0.0f, 0.0f));
            break;
        }
    CHECK(SaveMaterialGraph(dir / "Glow.umat", glow));
    for (const GiMethod method : {GiMethod::Live, GiMethod::RayTracing}) {
        GiYard        yard;
        SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
        GiYard::Setup(renderer, GiMethod::Off);
        renderer.lighting.iblIntensity     = 1.0f;
        renderer.lighting.sky.sunIntensity = 0.0f;
        yard.scene.EditTransform(yard.wall).position.y = -50.0f;
        for (const float side : {-1.0f, 1.0f}) {
            yard.Add(yard.white, {side * 6.0f, 3.0f, 0.0f}, {1.0f, 8.0f, 13.0f});
            yard.Add(yard.white, {0.0f, 3.0f, side * 6.0f}, {13.0f, 8.0f, 1.0f});
        }
        yard.Add(yard.white, {0.0f, 6.5f, 0.0f}, {13.0f, 1.0f, 13.0f});
        yard.scene.UpdateTransforms();
        const glm::vec3 through = Floor(RenderImage(renderer, yard.scene, yard.camera, 3));
        renderer.gi.method      = method;
        const auto      room    = RenderImage(renderer, yard.scene, yard.camera, 60);
        KeepPicture("gi_room.png", room);
        const glm::vec3 dark = Floor(room);
        CHECK(through.g > 60.0f && dark.g < 0.1f * through.g);

        // A glowing custom material is a lamp.
        const Entity lamp = yard.Add(yard.white, {-2.0f, 1.5f, 0.0f}, {0.5f, 2.0f, 2.0f});
        yard.scene.GetRegistry().Emplace<MaterialOverrides>(lamp).materials = {PathToUtf8(dir / "Glow.umat")};
        yard.scene.UpdateTransforms();
        const MaterialHandle material = F().assets->LoadMaterial(dir / "Glow.umat");
        CHECK(F().Pump([&] { return Settled(material); }));
        const auto lit = RenderImage(renderer, yard.scene, yard.camera, 120);
        KeepPicture("gi_glow.png", lit);
        CHECK(Floor(lit).g > dark.g + 15.0f && Floor(lit).r < 0.3f * Floor(lit).g);
        F().assets->Release(material);
        if (!renderer.SupportsRayTracing())
            break;
    }
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_SkinnedAnimationInstancesAndPrefabs)
{
    // The banner's mesh node is not animated - only its pivot joint (0° at t = 0, 30° about Z at
    // t = 1): its pixels move through GPU skinning alone. Every way of making an instance (model,
    // duplicate, prefab rebuilt from JSON) must keep the skin bound to its joints.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_skin_{}", std::random_device{}());
    fs::create_directories(dir);
    const ModelHandle handle = F().assets->LoadModel(TemplateDirectory() / "Basic" / "Content" / "Models" / "AnimatedBanner.gltf");
    CHECK(F().Pump([&] { return Settled(handle); }));
    const Model* model = F().assets->Get(handle);
    CHECK(model && model->skins.size() == 1 && model->animations.size() == 1);
    if (!model) {
        F().assets->Release(handle);
        return;
    }

    Scene         scene;
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled = false; // compares frames: TAA jitter differs per frame
    const glm::vec3  eye{0.55f, 0.8f, 2.2f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.55f, 0.8f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto pose = [&](Entity root, float time) {
        Animator& animator   = scene.GetRegistry().Get<Animator>(root);
        animator.playing     = false;
        animator.timeSeconds = time;
        UpdateAnimations(scene, *F().assets, 0.0f);
        scene.UpdateTransforms();
        return RenderImage(renderer, scene, camera, 3);
    };
    const auto checkSkinned = [&](Entity root, const char* label) {
        CHECK(root != NullEntity && scene.GetRegistry().Has<Animator>(root));
        if (root == NullEntity || !scene.GetRegistry().Has<Animator>(root))
            return;
        const auto rest    = pose(root, 0.0f);
        const auto swung   = pose(root, 1.0f);
        const auto back    = pose(root, 2.0f);
        const std::size_t moved = DifferentPixels(rest, swung);
        std::printf("    %s: %zu pixels moved, %zu differ after the cycle\n", label, moved, DifferentPixels(rest, back));
        CHECK(moved > 150);
        CHECK(DifferentPixels(rest, back) < 20);
        // A stopped clip writes no transforms (no BVH / shadow cache churn).
        UpdateAnimations(scene, *F().assets, 0.5f);
        scene.UpdateTransforms();
        CHECK(scene.LastTransformUpdate().updated == 0);
    };

    Entity root = InstantiateModel(scene, handle, *model);
    checkSkinned(root, "model instance");

    // Duplicate (as Ctrl+D / undo): new entities, the node references follow the new root.
    const std::string snapshot = SnapshotEntities(scene, std::span<const Entity>(&root, 1));
    scene.DestroyEntity(root);
    const auto copies = RestoreEntities(scene, snapshot, RestoreMode::Duplicate);
    CHECK(copies.size() == 1);
    root = copies.empty() ? NullEntity : copies.front();
    checkSkinned(root, "duplicate");

    // Prefab: members are rebuilt from the prefab's JSON.
    std::vector<ModelHandle> models;
    const fs::path           prefab = dir / "Banner.uprefab";
    CreatePrefab(prefab, scene, F().assets.get(), root);
    scene.DestroyEntity(root);
    root = InstantiatePrefab(scene, F().assets.get(), prefab, NullEntity, Transform{}, models);
    checkSkinned(root, "prefab instance");
    // Reverting overrides rebuilds the members in place.
    RevertPrefabOverrides(scene, F().assets.get(), root, {}, models);
    checkSkinned(root, "reverted prefab instance");

    // A node reference past the model (damaged scene file) is ignored instead of growing the node
    // table to the index (used to request ~32 GB per frame).
    const Entity stray = scene.CreateEntity("Stray", root);
    scene.GetRegistry().Emplace<ModelNodeRef>(stray, ModelNodeRef{.node = 0xFFFFFFF0u});
    checkSkinned(root, "with a stray node reference");

    // Cached shadows follow the pose although no mesh entity moves (they used to freeze).
    const Entity lamp = scene.CreateEntity("Lamp");
    scene.GetRegistry().Emplace<Light>(lamp, Light{.type = LightType::Point, .intensity = 50.0f, .range = 10.0f});
    scene.EditTransform(lamp).position = {0.5f, 1.0f, 2.0f};
    (void)pose(root, 0.0f);
    (void)RenderImage(renderer, scene, camera, 1);
    CHECK(renderer.Stats().shadowTiles == 6 && renderer.Stats().shadowTilesRendered == 0);
    Animator& animator   = scene.GetRegistry().Get<Animator>(root);
    animator.timeSeconds = 1.0f;
    UpdateAnimations(scene, *F().assets, 0.0f);
    scene.UpdateTransforms();
    (void)RenderImage(renderer, scene, camera, 1);
    CHECK(renderer.Stats().shadowTilesRendered == 6);
    int farDrawn = static_cast<int>(renderer.Stats().cascadesDrawn) - 2;
    for (int i = 0; i < 4; ++i) { // sun cascades: the cached ones within 4 frames
        (void)RenderImage(renderer, scene, camera, 1);
        farDrawn += static_cast<int>(renderer.Stats().cascadesDrawn) - 2;
    }
    CHECK(farDrawn >= 1 && renderer.Stats().shadowTilesRendered == 0);

    scene.Clear();
    for (ModelHandle h : models)
        F().assets->Release(h);
    F().assets->Release(handle);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

namespace {
Entity AddUiWidget(Scene& scene, const char* name, Entity parent, const UiWidget& widget)
{
    const Entity e = scene.CreateEntity(name, parent);
    scene.GetRegistry().Emplace<UiWidget>(e, widget);
    return e;
}

glm::ivec3 PixelAt(const std::vector<std::uint8_t>& image, int x, int y)
{
    const std::size_t i = (static_cast<std::size_t>(y) * 160 + static_cast<std::size_t>(x)) * 4;
    return {image[i], image[i + 1], image[i + 2]};
}
} // namespace

TEST_CASE(Render_RuntimeUiOverlay)
{
    // Panel, image (texture asset from a widget path) and progress bar drawn by the UI system over
    // the scene, at the layout's positions.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_ui_{}", std::random_device{}());
    fs::create_directories(dir);
    WriteFile(dir / "green.png", SolidPng(0, 255, 0));

    Scene        scene;
    const Entity canvas = scene.CreateEntity("Canvas");
    scene.GetRegistry().Emplace<UiCanvas>(canvas, UiCanvas{.designSize = {160.0f, 120.0f}});
    AddUiWidget(scene, "Panel", canvas,
                {.type = UiWidgetType::Panel, .offsetMin = {10.0f, 10.0f}, .offsetMax = {60.0f, 50.0f},
                 .background = {1.0f, 0.0f, 0.0f, 1.0f}});
    AddUiWidget(scene, "Image", canvas,
                {.type = UiWidgetType::Image, .offsetMin = {100.0f, 10.0f}, .offsetMax = {150.0f, 50.0f},
                 .background = {0.0f, 0.0f, 0.0f, 1.0f}, .image = PathToUtf8(dir / "green.png")});
    AddUiWidget(scene, "Progress", canvas,
                {.type = UiWidgetType::ProgressBar, .offsetMin = {10.0f, 80.0f}, .offsetMax = {150.0f, 100.0f},
                 .color = {1.0f, 1.0f, 0.0f, 1.0f}, .background = {0.0f, 0.0f, 1.0f, 1.0f}, .value = 0.5f});
    AddUiWidget(scene, "Hidden", canvas,
                {.type = UiWidgetType::Panel, .offsetMin = {0.0f, 0.0f}, .offsetMax = {160.0f, 120.0f},
                 .background = {1.0f, 1.0f, 1.0f, 1.0f}, .visible = false});

    // The UI system acquires the image itself (same cached asset): wait for it to be ready.
    const TextureHandle texture = F().assets->LoadTexture(dir / "green.png", TextureKind::Color);
    CHECK(F().Pump([&] { return F().assets->State(texture) == AssetState::Ready; }));

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    UiSystem      ui;
    TextOverlay   overlay(*F().renderer);
    const auto image = RenderImage(renderer, scene, FrontCamera(3.0f), 3,
                                   [&](const FrameContext& frame, VkImageView view, VkFormat format, VkExtent2D extent) {
                                       ui.PrepareLayout(scene, {static_cast<float>(extent.width), static_cast<float>(extent.height)});
                                       ui.SyncAssets(scene, *F().assets);
                                       ui.Draw(scene, overlay);
                                       overlay.Render(frame, view, format, extent);
                                   });
    const glm::ivec3 panel = PixelAt(image, 35, 30), picture = PixelAt(image, 125, 30);
    const glm::ivec3 filled = PixelAt(image, 40, 90), empty = PixelAt(image, 120, 90);
    CHECK(panel.r > 200 && panel.g < 60 && panel.b < 60);
    CHECK(picture.g > 200 && picture.r < 60 && picture.b < 60);
    CHECK(filled.r > 200 && filled.g > 200 && filled.b < 60);
    CHECK(empty.b > 200 && empty.r < 60 && empty.g < 60);

    F().context->WaitIdle();
    F().assets->Release(texture);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// The rotation rings: taken from beside them and from the edge, turned about the right axis by as much as the pointer moves.
TEST_CASE(Editor_RotateGizmo)
{
    using Ring = RotateGizmo::Ring;
    const glm::vec4 rect{100.0f, 50.0f, 1000.0f, 800.0f};
    const glm::vec2 middle{600.0f, 450.0f};
    constexpr float kRadius = 120.0f; // of the rings in this viewport
    const auto turnAt = [&](FlyCamera camera, glm::vec2 from, glm::vec2 to, bool local, glm::mat4 matrix, float* degrees, int steps = 20) {
        const CameraData view = camera.GetData(rect.z / rect.w);
        RotateGizmo      gizmo;
        int              count = 0;
        const auto       frame = [&](glm::vec2 at, bool pressed, bool down) {
            gizmo.Begin(++count);
            (void)gizmo.Update(view.view, view.projection, rect, 1.0f, local, {.position = at, .pressed = pressed, .down = down}, matrix);
        };
        const glm::mat4 before = matrix;
        frame(from, false, false);
        frame(from, true, true);
        const Ring ring = gizmo.ActiveRing();
        for (int i = 1; i <= steps; ++i)
            frame(glm::mix(from, to, static_cast<float>(i) / static_cast<float>(steps)), false, true);
        frame(to, false, false);
        CHECK(!gizmo.Active() && glm::vec3(matrix[3]) == glm::vec3(before[3]));
        const glm::quat turned = glm::normalize(glm::quat_cast(glm::mat3(matrix) * glm::inverse(glm::mat3(before))));
        const glm::vec3 axis   = ring == Ring::X ? glm::vec3(1, 0, 0) : ring == Ring::Y ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1);
        *degrees = glm::degrees(2.0f * std::atan2(glm::dot(glm::vec3(turned.x, turned.y, turned.z), axis), turned.w));
        return ring;
    };
    float degrees = 0.0f;
    for (const float viewHeight : {0.0f, 6.0f}) { // with and without perspective
        FlyCamera camera;
        camera.position   = {0.0f, 0.0f, 10.0f}; // looks along -Z: Z is a circle, X and Y are lines
        camera.viewHeight = viewHeight;
        const glm::mat4 cube(1.0f);
        // Z: 14 pixels beside the ring, a quarter around the center (counterclockwise on the screen).
        CHECK(turnAt(camera, middle + glm::vec2(0.7071f, 0.7071f) * (kRadius - 14.0f), middle + glm::vec2(0.7071f, -0.7071f) * kRadius, false,
                     cube, &degrees) == Ring::Z);
        CHECK(std::abs(degrees - 90.0f) < 1.0f);
        // Y, seen from its edge: 12 pixels above it, along it to the right: the front follows the pointer.
        CHECK(turnAt(camera, middle + glm::vec2(40.0f, -12.0f), middle + glm::vec2(40.0f + kRadius, -60.0f), false, cube, &degrees) == Ring::Y);
        CHECK(degrees > 45.0f && degrees < 65.0f);
        CHECK(turnAt(camera, middle + glm::vec2(12.0f, 40.0f), middle + glm::vec2(12.0f, 40.0f + kRadius), false, cube, &degrees) == Ring::X);
        CHECK(degrees > 45.0f && degrees < 65.0f);
        // Inside the rings and far outside: nothing (a click selects).
        CHECK(turnAt(camera, middle + glm::vec2(55.0f, 50.0f), middle, false, cube, &degrees) == Ring::None && degrees == 0.0f);
        CHECK(turnAt(camera, middle + glm::vec2(230.0f, 0.0f), middle, false, cube, &degrees) == Ring::None);
        CHECK(turnAt(camera, middle + glm::vec2(kRadius * 0.9f, kRadius * 0.9f), middle + glm::vec2(0.0f, -150.0f), false, cube, &degrees) == Ring::Screen);
        CHECK(degrees > 100.0f);
    }
    // Around and back again; a pointer that leaves the window, rings that were not shown, and objects behind the camera.
    FlyCamera camera;
    camera.position       = {0.0f, 0.0f, 10.0f};
    const CameraData view = camera.GetData(rect.z / rect.w);
    RotateGizmo      gizmo;
    glm::mat4        matrix = glm::scale(glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, 0.0f}), {2.0f, 0.5f, 1.0f});
    int              count  = 0;
    const auto       step   = [&](glm::vec2 at, bool pressed, bool down) {
        gizmo.Begin(++count);
        (void)gizmo.Update(view.view, view.projection, rect, 1.0f, true, {.position = at, .pressed = pressed, .down = down}, matrix);
    };
    const auto on = [&](float angle) { return middle + glm::vec2(std::cos(glm::radians(angle)), -std::sin(glm::radians(angle))) * kRadius; };
    step(on(45.0f), false, false);
    step(on(45.0f), true, true);
    CHECK(gizmo.ActiveRing() == Ring::Z);
    for (int a = 45; a <= 45 + 270; a += 10)
        step(on(static_cast<float>(a)), false, true);
    for (int a = 45 + 270; a >= 45 + 120; a -= 10)
        step(on(static_cast<float>(a)), false, true);
    step(on(45.0f + 120.0f), false, true);
    const glm::mat4 turned120 = glm::rotate(glm::mat4(1.0f), glm::radians(120.0f), {0.0f, 0.0f, 1.0f}) * glm::scale(glm::mat4(1.0f), {2.0f, 0.5f, 1.0f});
    const auto      near      = [](const glm::mat4& a, const glm::mat4& b) {
        float worst = 0.0f;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                worst = std::max(worst, std::abs(a[c][r] - b[c][r]));
        return worst < 0.03f;
    };
    CHECK(near(matrix, turned120));
    step(glm::vec2(-std::numeric_limits<float>::max()), false, true);
    CHECK(gizmo.Active());
    step(glm::vec2(-std::numeric_limits<float>::max()), false, false); // the window lost the focus
    CHECK(!gizmo.Active() && near(matrix, turned120));
    step(on(45.0f), true, true);
    CHECK(gizmo.Active());
    ++count; // a frame without the rings
    gizmo.Begin(++count);
    CHECK(!gizmo.Active() && gizmo.RingAt(on(45.0f)) == Ring::None);
    camera.position       = {0.0f, 0.0f, -10.0f};
    const CameraData away = camera.GetData(1.0f);
    CHECK(!gizmo.Update(away.view, away.projection, rect, 1.0f, false, {.position = middle, .pressed = true, .down = true}, matrix) && !gizmo.Active());

    // In the editor: from beside the ring, one undo step, and the selection stays.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    glfwSetWindowSize(F().window->Native(), 1280, 800);
    Scene         scene;
    const Entity  object = scene.CreateEntity("Object");
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera editorCamera;
    editorCamera.position = {0.0f, 0.0f, 10.0f};
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window = *F().window, .renderer = *F().renderer, .scene = scene, .assets = *F().assets, .sceneRenderer = sceneRenderer,
                   .camera = editorCamera, .modelRefs = modelRefs, .layoutFile = {}});
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const auto mouse = [&](glm::vec2 at, int button = -1, bool down = false) {
        for (int i = 0; i < 2; ++i) {
            editor.SimulateMouse(at);
            runFrames(1);
        }
        if (button >= 0) {
            editor.SimulateMouse(at, button, down);
            runFrames(2);
        }
    };
    runFrames(3);
    editor.Select(object);
    const glm::vec4 area   = editor.ViewportRect();
    const glm::vec2 center = glm::vec2(area) + 0.5f * glm::vec2(area.z, area.w);
    const float     radius = std::clamp(0.16f * std::min(area.z, area.w), 70.0f, 120.0f);
    mouse(center);
    editor.SimulateKey("2", true);
    runFrames(2);
    editor.SimulateKey("2", false);
    const glm::vec2 from = center + glm::vec2(0.7071f) * (radius - 10.0f);
    mouse(from, 0, true);
    mouse(center + glm::vec2(radius, 0.0f));
    mouse(center + glm::vec2(0.7071f, -0.7071f) * radius);
    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT"))
        CaptureScreen(shot);
    mouse(center + glm::vec2(0.7071f, -0.7071f) * radius, 0, false);
    const glm::quat turned = scene.GetTransform(object).rotation;
    CHECK(std::abs(std::abs(glm::degrees(2.0f * std::atan2(turned.z, turned.w))) - 90.0f) < 3.0f);
    CHECK(editor.Selected() == object && editor.UndoLabel() == "Rotate");
    editor.Undo();
    CHECK(std::abs(scene.GetTransform(object).rotation.z) < 1e-4f);

    // "Keep the frame rate": the 0 of older layout files was never a choice.
    sceneRenderer.dynamicResolution.enabled = true;
    ImGui::LoadIniSettingsFromMemory("[Performance][Viewport]\nDynamicResolution=0\n");
    CHECK(sceneRenderer.dynamicResolution.enabled);
    ImGui::LoadIniSettingsFromMemory("[Performance][Viewport]\nKeepFps=0\n");
    CHECK(!sceneRenderer.dynamicResolution.enabled);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_RuntimeUiInPlayMode)
{
    // While playing, the viewport is the game's screen: clicks reach button / checkbox / slider
    // widgets (not picking) and their Blueprint UI events fire.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_ui_play_{}", std::random_device{}());
    fs::create_directories(dir);
    ScriptRegistry::Clear();
    glfwSetWindowSize(F().window->Native(), 1280, 800);

    ScriptGraph graph;
    const auto  print = [&](const char* text) {
        const std::uint32_t n = graph.AddNode("Debug.Print", {});
        graph.FindNode(n)->defaults["Text"] = std::string(text);
        return n;
    };
    const std::uint32_t clicked = graph.AddNode("Event.UIClicked", {});
    CHECK(graph.Connect(clicked, "Out", print("ui clicked"), "In").empty());
    const std::uint32_t changed = graph.AddNode("Event.UIValueChanged", {});
    CHECK(graph.Connect(changed, "Out", print("slider moved"), "In").empty());
    const std::uint32_t checked = graph.AddNode("Event.UICheckedChanged", {});
    const std::uint32_t branch  = graph.AddNode("Flow.Branch", {});
    CHECK(graph.Connect(checked, "Out", branch, "In").empty());
    CHECK(graph.Connect(checked, "Checked", branch, "Condition").empty());
    CHECK(graph.Connect(branch, "True", print("box checked"), "In").empty());
    SaveScriptGraph(dir / "Ui.ugraph", graph);

    Scene        scene;
    Registry&    r      = scene.GetRegistry();
    const Entity canvas = scene.CreateEntity("Canvas");
    r.Emplace<UiCanvas>(canvas, UiCanvas{.designSize = {1280.0f, 720.0f}});
    const auto widget = [&](const char* name, UiWidgetType type, glm::vec2 anchor, glm::vec2 halfSize) {
        const Entity e = AddUiWidget(scene, name, canvas,
                                     {.type = type, .anchorMin = anchor, .anchorMax = anchor, .offsetMin = -halfSize,
                                      .offsetMax = halfSize, .text = name});
        r.Emplace<ScriptComponent>(e, PathToUtf8(dir / "Ui.ugraph"));
        return e;
    };
    widget("Button", UiWidgetType::Button, {0.5f, 0.3f}, {160.0f, 50.0f});
    const std::uint64_t checkbox = r.Get<Uuid>(widget("Checkbox", UiWidgetType::Checkbox, {0.5f, 0.5f}, {160.0f, 40.0f})).value;
    const std::uint64_t slider   = r.Get<Uuid>(widget("Slider", UiWidgetType::Slider, {0.5f, 0.7f}, {300.0f, 30.0f})).value;

    ScriptSystem  scripts(F().events, nullptr, nullptr, F().assets.get());
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .scripts       = &scripts,
                   .layoutFile    = {}});
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const auto printed = [&](std::string_view text) {
        return std::ranges::count_if(scripts.Messages(), [&](const ScriptMessage& m) { return m.text == text; });
    };
    runFrames(4);
    editor.Play();
    runFrames(3);
    CHECK(editor.GetPlayState() == PlayState::Playing);

    // Widget centers in window pixels: the layout of the viewport's image, offset by its rect.
    const glm::vec4 rect = editor.ViewportRect();
    CHECK(rect.z > 200.0f && rect.w > 200.0f);
    const auto layout = BuildUiLayout(scene, canvas, {rect.z, rect.w});
    const auto at = [&](const char* name, float u) {
        for (const UiLayoutItem& item : layout)
            if (r.Get<Name>(item.entity).value == name)
                return glm::vec2(rect.x, rect.y) + item.rect.position + item.rect.size * glm::vec2(u, 0.5f);
        return glm::vec2(-1.0f);
    };
    const auto press = [&](glm::vec2 position, bool down) {
        for (int i = 0; i < 2; ++i) { // under Xvfb the warped pointer reaches ImGui a frame later
            editor.SimulateMouse(position);
            runFrames(1);
        }
        editor.SimulateMouse(position, 0, down);
        runFrames(2);
    };
    press(at("Button", 0.5f), true);
    press(at("Button", 0.5f), false);
    CHECK(printed("ui clicked") == 1);
    CHECK(editor.Selection().empty()); // the click went to the UI, not to picking

    press(at("Checkbox", 0.1f), true);
    press(at("Checkbox", 0.1f), false);
    const Entity playCheckbox = scene.FindByUuid(checkbox);
    CHECK(playCheckbox != NullEntity && r.Get<UiWidget>(playCheckbox).checked);
    CHECK(printed("box checked") == 1);

    press(at("Slider", 0.25f), true);
    for (int i = 1; i <= 4; ++i) {
        editor.SimulateMouse(at("Slider", 0.25f + 0.125f * static_cast<float>(i)));
        runFrames(1);
    }
    press(at("Slider", 0.75f), false);
    const Entity playSlider = scene.FindByUuid(slider);
    CHECK(playSlider != NullEntity && std::abs(r.Get<UiWidget>(playSlider).value - 0.75f) < 0.05f);
    CHECK(printed("slider moved") >= 1);

    editor.Stop(); // widget values come back from the snapshot
    runFrames(2);
    CHECK(scene.FindByUuid(checkbox) != NullEntity && !r.Get<UiWidget>(scene.FindByUuid(checkbox)).checked);
    glfwSetWindowSize(F().window->Native(), 320, 240);
    runFrames(2);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_ContentDeleteGoesToTrashAndUndoes)
{
    // Content browser delete: the scene and its baked navmesh move to Saved/Trash, the start scene
    // and the open scene's file are forgotten; Undo / Redo move them back and forth; a name that is
    // taken again blocks the restore; old trash folders are purged when an editor opens the project.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      root = fs::temp_directory_path() / std::format("ungine_trash_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(root, ec);
    const auto templates = ProjectTemplates();
    const auto blank     = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Blank"; });
    CHECK(blank != templates.end());
    if (blank == templates.end())
        return;
    std::optional<Project> project = Project::Create(root / "Game", "TrashGame", *blank);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = project->ContentDirectory();
    const fs::path trash   = project->SavedDirectory() / "Trash";
    fs::create_directories(trash / "20000101-000000-1", ec); // stale: purged on open
    WriteFile(trash / "20000101-000000-1" / "old.txt", std::string_view("old"));
    fs::last_write_time(trash / "20000101-000000-1", fs::file_time_type::clock::now() - std::chrono::hours(24 * 30), ec);
    fs::create_directories(content / "Stuff", ec);
    WriteFile(content / "Stuff" / "notes.txt", std::string_view("notes"));
    const auto trashEntries = [&] {
        std::size_t count = 0;
        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(trash, ec))
            count += entry.is_regular_file() ? 1 : 0;
        return count;
    };

    Scene                    scene;
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    {
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .project       = &*project,
                       .layoutFile    = {}});
        CHECK(!fs::exists(trash / "20000101-000000-1"));
        const fs::path level = content / "Scenes" / "Level.scene.json";
        fs::create_directories(level.parent_path(), ec);
        CHECK(editor.SaveScene(level));
        WriteFile(NavMeshFileFor(level), std::string_view("baked"));
        project->settings.startScene = "Content/Scenes/Level.scene.json";
        CHECK(project->Save());

        CHECK(!editor.DeleteContent(root / "elsewhere.txt"));
        CHECK(!editor.DeleteContent(content));
        CHECK(editor.DeleteContent(level));
        CHECK(!fs::exists(level) && !fs::exists(NavMeshFileFor(level)) && trashEntries() == 2);
        CHECK(project->settings.startScene.empty() && editor.ScenePath().empty());
        CHECK(editor.UndoLabel() == "Delete Level.scene.json");
        CHECK(editor.Undo());
        CHECK(fs::exists(level) && fs::exists(NavMeshFileFor(level)) && trashEntries() == 0);
        CHECK(project->settings.startScene == "Content/Scenes/Level.scene.json" && editor.ScenePath() == level);
        CHECK(Project::Load(project->File()).value().settings.startScene == "Content/Scenes/Level.scene.json");
        CHECK(editor.Redo());
        CHECK(!fs::exists(level) && trashEntries() == 2 && project->settings.startScene.empty());
        CHECK(editor.Undo());
        CHECK(fs::exists(level));

        // A folder; its name is taken again before the undo, so the restore refuses to overwrite.
        CHECK(editor.DeleteContent(content / "Stuff"));
        CHECK(!fs::exists(content / "Stuff") && trashEntries() == 1);
        fs::create_directories(content / "Stuff", ec);
        CHECK(!editor.Undo());
        CHECK(editor.Status().starts_with("Cannot restore") && trashEntries() == 1);
        CHECK(fs::is_empty(content / "Stuff") && editor.UndoLabel() == "Delete Stuff" && !editor.CanRedo());
        fs::remove(content / "Stuff", ec);
        CHECK(editor.Undo()); // the same step, once the name is free
        CHECK(fs::exists(content / "Stuff" / "notes.txt") && editor.Redo() && editor.Undo());

        // Two files in one step: both come back or none. The same for a rename whose old name is taken.
        CHECK(editor.DeleteContent(level) && trashEntries() == 2);
        WriteFile(level, std::string_view("somebody else's"));
        CHECK(!editor.Undo() && trashEntries() == 2 && !fs::exists(NavMeshFileFor(level)));
        fs::remove(level, ec);
        CHECK(editor.Undo() && fs::exists(level) && fs::exists(NavMeshFileFor(level)) && trashEntries() == 0);
        const fs::path notes = content / "Stuff" / "notes.txt";
        CHECK(editor.RenameContent(notes, "renamed.txt") && !fs::exists(notes));
        WriteFile(notes, std::string_view("in the way"));
        CHECK(!editor.Undo() && editor.Status().starts_with("Cannot move") && !editor.CanRedo());
        fs::remove(notes, ec);
        CHECK(editor.Undo() && fs::exists(notes) && !fs::exists(content / "Stuff" / "renamed.txt"));
    }
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
    fs::remove_all(root, ec);
}

// Every "Show me" of the learning book finds its place, every "Do it for me" works and can be taken back.
static void WalkThroughBook(const char* name, std::size_t first, std::size_t last)
{
    using Kind = Automation::BookBlock::Kind;
    glfwSetWindowSize(F().window->Native(), 1024, 700); // as large as the screen of the Windows CI allows
    const fs::path  root = fs::temp_directory_path() / "ungine_tests" / name;
    std::error_code ec;
    fs::remove_all(root, ec);
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const auto templates = ProjectTemplates();
    const auto basic     = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Basic"; });
    std::optional<Project> project = basic != templates.end() ? Project::Create(root, "BookGame", *basic) : std::nullopt;
    CHECK(project.has_value());
    if (!project)
        return;
    fs::create_directories(root / "config", ec);
    std::string shown; // the last chapter
    {
        Scene         scene;
        PhysicsWorld  physics(*F().jobs, F().events);
        SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
        sceneRenderer.shadows.resolution = 512;
        sceneRenderer.quality            = GraphicsQuality::Low;
        NavigationWorld navigation(F().jobs.get(), F().assets.get(), &physics);
        LevelStreamer streamer(*F().jobs, F().assets.get(), &F().events);
        FlyCamera                camera;
        std::vector<ModelHandle> modelRefs;
        LoadMonitor              load;
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .physics       = &physics,
                       .project       = &*project,
                       .streaming     = &streamer,
                       .navigation    = &navigation,
                       .load          = &load,
                       .layoutFile    = {},
                       .remoteControl = root / "config",
                       .backup        = true});
        CHECK(editor.OpenScene(project->StartScene()));
        int        drawn = 0;
        const auto run = [&](int frames) {
            for (int i = 0; i < frames; ++i) {
                F().window->PollEvents();
                if (GLFWwindow* native = F().window->Native(); ++drawn % 3 == 0) // other programs take the focus meanwhile (CI)
                    if (const auto focus = glfwSetWindowFocusCallback(native, nullptr)) {
                        glfwSetWindowFocusCallback(native, focus);
                        focus(native, GLFW_FALSE);
                    }
                F().events.Flush();
                editor.FixedUpdate(1.0f / 60.0f);
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        const auto click = [&](const Ui::Mark& mark) {
            const glm::vec2 at{0.5f * (mark.min.x + mark.max.x), 0.5f * (mark.min.y + mark.max.y)};
            editor.SimulateMouse(at);
            run(1);
            editor.SimulateMouse(at, 0, true);
            run(1);
            editor.SimulateMouse(at, 0, false);
            run(2);
        };
        BookWindow& window = editor.LearningBook();
        CHECK(editor.ShowWindow("book"));
        run(3);
        window.SetLanguage("de");
        run(2);
        window.SetLanguage("en"); // both are drawn once
        run(2);
        window.Open("figure");
        run(2);
        const Automation::Book book = window.Content(); // a copy: the steps stay valid
        CHECK(book.chapters.size() >= 26);

        // Something to see in the Inspector; stop builds the scene anew, so by its id.
        const std::uint64_t cube = scene.GetRegistry().Get<Uuid>(editor.CreatePrimitiveEntity(PrimitiveShape::Box)).value;
        const auto          selectCube = [&] {
            if (const Entity e = scene.FindByUuid(cube); editor.Selected() != e)
                editor.Select(e);
        };
        selectCube();
        run(2);
        for (std::size_t c = first; c < std::min(last, book.chapters.size()); ++c) {
            const Automation::BookChapter& chapter = book.chapters[c];
            window.Open(chapter.id);
            run(1);
            for (const Automation::BookBlock& b : chapter.blocks) {
                for (const Automation::BookText& t : b.text) // the key in the text is the one of the Ungine set
                    if (t.style == Automation::BookText::Style::Key) {
                        const char* label = Keys::LabelOf(t.command);
                        if (!label || t.text != label)
                            std::fprintf(stderr, "  %s: {key:%s|%s} is %s\n", chapter.id.c_str(), t.command.c_str(), t.text.c_str(), label ? label : "unknown");
                        CHECK(label && t.text == label);
                    }
                if (b.kind == Kind::Show) {
                    CHECK(window.Show(b));
                    const std::size_t wanted = b.path.size() - 1;
                    run(6); // a hidden tab comes to the front, the window scrolls
                    auto        mark = Ui::PointerMark();
                    std::size_t found = mark ? mark->found : 0;
                    for (; mark && found > 0 && found < wanted; found = mark ? mark->found : 0) { // open menu after menu
                        const std::size_t before = found;
                        click(*mark);
                        mark = Ui::PointerMark();
                        if (!mark || mark->found <= before)
                            break;
                    }
                    if (!mark || found != wanted) {
                        std::string path;
                        for (const std::string& p : b.path)
                            path += p + " / ";
                        std::fprintf(stderr, "  %s: %s found %zu of %zu%s\n", chapter.id.c_str(), path.c_str(), found, wanted, mark ? "" : ", no window");
                    }
                    CHECK(mark && found == wanted);
                    Ui::StopPointing();
                    if (GImGui->OpenPopupStack.Size > 0) // the user's next click closes it
                        ImGui::ClosePopupToLevel(0, false);
                    run(1);
                    selectCube();
                } else if (b.kind == Kind::Do) {
                    const std::size_t before = scene.GetRegistry().AliveCount();
                    CHECK(window.Do(b));
                    for (int i = 0; i < 300 && window.Busy(); ++i)
                        run(1);
                    if (!window.Problem().empty() || window.Busy())
                        std::fprintf(stderr, "  %s: %s: %s\n", chapter.id.c_str(), b.commands.front().name.c_str(), window.Problem().c_str());
                    CHECK(!window.Busy() && window.Problem().empty());
                    run(2);
                    if (window.CanTakeBack())
                        window.TakeBack();
                    run(1);
                    const std::string& command = b.commands.front().name;
                    const std::size_t  after = scene.GetRegistry().AliveCount();
                    if (command != "play" && command != "stop" && after != before) // playing streams levels in
                        std::fprintf(stderr, "  %s: %s leaves %zu entities, %zu before\n", chapter.id.c_str(), command.c_str(), after, before);
                    CHECK(command == "play" || command == "stop" || after == before);
                    selectCube();
                }
            }
        }
        CHECK(editor.GetPlayState() == PlayState::Edit);
        shown = '"' + book.chapters[std::min(last, book.chapters.size()) - 1].id + '"';
        // Undo in the book never takes back what the user did after the step, nor works while playing.
        Automation::BookBlock create{.kind = Kind::Do, .commands = {{"entity_create", {{"kind", "cube"}}}}};
        const auto            make = [&] {
            CHECK(window.Do(create));
            for (int i = 0; i < 300 && window.Busy(); ++i)
                run(1);
            CHECK(window.CanTakeBack());
        };
        make();
        const std::size_t made = scene.GetRegistry().AliveCount();
        editor.Play();
        window.TakeBack();
        CHECK(!window.CanTakeBack());
        editor.Stop();
        run(1);
        CHECK(scene.GetRegistry().AliveCount() == made);
        CHECK(editor.Undo());
        editor.DuplicateSelection(); // as many steps as after the book's
        selectCube();
        editor.DuplicateSelection();
        const std::size_t own = scene.GetRegistry().AliveCount();
        window.TakeBack();
        CHECK(!window.CanTakeBack() && scene.GetRegistry().AliveCount() == own);
        // A click into a window that is only shown ends the pointing, too.
        CHECK(window.Show({.kind = Kind::Show, .path = {"hierarchy"}}));
        run(3);
        if (auto mark = Ui::PointerMark()) {
            mark->max.x = mark->min.x + 20.0f; // at the edge: the book may lie on the middle
            mark->min.y = mark->max.y - 20.0f;
            click(*mark);
        }
        CHECK(!Ui::Pointing());
        // A click on the last place ends the pointing; a step that fails says why.
        Automation::BookBlock step{.kind = Kind::Show, .path = {"toolbar", "undo"}};
        CHECK(window.Show(step));
        run(2);
        if (const auto mark = Ui::PointerMark())
            click(*mark);
        CHECK(!Ui::Pointing());
        step = {.kind = Kind::Do, .commands = {{"entity_get", {{"entity", "Nobody"}}}}};
        CHECK(window.Do(step));
        run(3);
        CHECK(!window.Busy() && window.Problem().find("Nobody") != std::string::npos);
        glfwSetWindowSize(F().window->Native(), 320, 240); // the next tests count on it
        run(2);
    }
    // Language and chapter are kept.
    const auto kept = Vfs::ReadText(root / "config" / "book.json");
    CHECK(kept && kept->find(shown) != std::string::npos && kept->find("\"en\"") != std::string::npos);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_LearningBook) { WalkThroughBook("learning_book", 0, 13); }
TEST_CASE(Editor_LearningBook2) { WalkThroughBook("learning_book_2", 13, 1000); }

TEST_CASE(Editor_RemoteControl)
{
    // Commands of another program (UngineCli, an AI assistant's MCP server), once the user switched it on:
    // every change is an undo step, the game can be played, and pictures show the viewport.
    using Automation::Json;
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    glfwSetWindowSize(F().window->Native(), 1280, 800);
    const fs::path  root = fs::temp_directory_path() / std::format("ungine_remote_{}", std::random_device{}());
    const fs::path  sessions = root / "config" / "editors";
    std::error_code ec;
    fs::create_directories(sessions, ec);
    CHECK(Automation::SetRemoteControlEnabled(true, root / "config" / "remote_control.json")); // Edit > Remote control
    const auto templates = ProjectTemplates();
    const auto blank     = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Blank"; });
    CHECK(blank != templates.end());
    if (blank == templates.end())
        return;
    std::optional<Project> project = Project::Create(root, "RemoteGame", *blank);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path main = project->StartScene();
    {
        Scene         scene;
        PhysicsWorld  physics(*F().jobs, F().events);
        SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
        sceneRenderer.shadows.resolution = 512;
        FlyCamera                camera;
        std::vector<ModelHandle> modelRefs;
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .physics       = &physics,
                       .project       = &*project,
                       .layoutFile    = {},
                       .remoteControl = root / "config"});
        CHECK(editor.OpenScene(main));
        // Sends one command from another thread while the editor runs; {"refused": why} when it fails.
        const auto send = [&](const char* command, const Json& arguments = Json::object()) {
            Json              answer;
            std::atomic<bool> done{false};
            std::jthread      program([&] {
                try {
                    Automation::Router router({.project = project->File(), .scene = {}, .sessions = sessions, .workingDirectory = root});
                    answer = router.Run(command, arguments);
                } catch (const std::exception& e) {
                    answer = {{"refused", e.what()}};
                }
                done.store(true, std::memory_order_release);
            });
            while (!done.load(std::memory_order_acquire)) {
                F().window->PollEvents();
                F().events.Flush();
                editor.FixedUpdate(1.0f / 60.0f);
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame);
                    F().renderer->EndFrame(*frame);
                }
            }
            return answer;
        };
        const auto refused = [&](const Json& answer, const char* why) {
            const bool ok = answer.contains("refused") && answer["refused"].get<std::string>().find(why) != std::string::npos;
            if (!ok)
                std::fprintf(stderr, "  expected '%s': %s\n", why, answer.dump().substr(0, 400).c_str());
            return ok;
        };
        const auto total = [&] { return send("entity_list").value("total", -1); };

        const Json status = send("status");
        CHECK(status.value("mode", "") == "editor" && status.value("play", "") == "stopped" && !status.value("unsavedChanges", true));
        const int before = total();

        // Each edit is one undo step, a tree of entities too; the file changes with scene_save only.
        const Json box = send("entity_create", {{"name", "Falling"},
                                                {"kind", "cube"},
                                                {"position", {0, 5, 0}},
                                                {"components", {{"rigidBody", {{"type", "dynamic"}}}}},
                                                {"children", {{{"name", "Below"}, {"kind", "point_light"}}}}});
        CHECK(box.contains("id") && editor.UndoLabel() == "Create Falling");
        const std::string id = box.value("id", std::string("0"));
        const Entity      e  = scene.FindByUuid(std::stoull(id));
        CHECK(e != NullEntity && editor.HasUnsavedChanges() && total() == before + 2);
        CHECK(send("entity_set", {{"entity", id}, {"components", {{"transform", {{"position", {0, 8, 0}}}}}}}).contains("components"));
        CHECK(scene.GetTransform(e).position.y == 8.0f);
        CHECK(send("undo")["undone"][0] == "Edit Falling");
        CHECK(scene.GetTransform(scene.FindByUuid(std::stoull(id))).position.y == 5.0f);
        CHECK(send("undo").contains("undone") && total() == before);
        CHECK(send("redo").contains("redone") && total() == before + 2);
        // A refused change leaves no trace, not even an undo step.
        CHECK(refused(send("entity_set", {{"entity", id}, {"components", {{"collider", {{"shape", "blob"}}}}}}), "blob"));
        CHECK(editor.UndoLabel() == "Create Falling");
        CHECK(send("entity_delete", {{"entities", {id, "Below"}}}).contains("deleted") && total() == before);
        CHECK(send("undo").contains("undone") && total() == before + 2);

        // Settings, tracked like changes in the Renderer window.
        const float exposure = sceneRenderer.post.exposure;
        CHECK(send("scene_set", {{"renderer", {{"post", {{"exposure", exposure + 1.0}}}}}}).contains("renderer"));
        CHECK(std::abs(sceneRenderer.post.exposure - exposure - 1.0f) < 1e-4f);
        CHECK(refused(send("scene_set", {{"renderer", {{"post", {{"exposure", exposure}}}, {"nope", 1}}}}), "nope"));
        CHECK(std::abs(sceneRenderer.post.exposure - exposure - 1.0f) < 1e-4f);
        CHECK(send("undo").contains("undone") && std::abs(sceneRenderer.post.exposure - exposure) < 1e-4f);

        // Unsaved changes are not thrown away unasked.
        CHECK(refused(send("scene_new"), "unsaved"));
        CHECK(send("scene_save")["saved"] == project->Relative(main) && !editor.HasUnsavedChanges());

        // Play: the box falls; after stop everything is as before.
        const Json playing = send("play", {{"seconds", 0.3}});
        CHECK(playing.value("play", "") == "playing");
        CHECK(scene.GetTransform(scene.FindByUuid(std::stoull(id))).position.y < 5.0f);
        CHECK(refused(send("undo"), "running") && refused(send("scene_save"), "running"));
        CHECK(send("pause", {{"steps", 2}}).value("play", "") == "paused");
        CHECK(send("stop").value("play", "") == "stopped");
        CHECK(scene.GetTransform(scene.FindByUuid(std::stoull(id))).position.y == 5.0f && !editor.HasUnsavedChanges());

        // The camera is moved without an undo step; the picture shows the viewport, not one color.
        const Json view = send("camera", {{"focus", id}, {"position", {4, 7, 6}}});
        CHECK(view.contains("position") && glm::dot(camera.Forward(), glm::normalize(glm::vec3(0.0f, 5.0f, 0.0f) - camera.position)) > 0.95f);
        CHECK(!editor.HasUnsavedChanges());
        const Json shot = send("screenshot", {{"width", 320}, {"file", "Saved/view.png"}});
        CHECK(shot.value("width", 0) == 320 && fs::file_size(project->Root() / "Saved" / "view.png", ec) > 2000);
        const Json window = send("screenshot", {{"window", true}, {"width", 4096}});
        CHECK(window.value("width", 0) == static_cast<int>(F().renderer->GetSwapchain().Extent().width));
        CHECK(refused(send("screenshot", {{"file", "Saved/view.jpg"}}), ".png"));

        // Files of the project: import (with undoable delete), and the log.
        const Json imported = send("asset_import", {{"source", PathToUtf8(fs::path(ENGINE_ASSET_DIR) / "models" / "BoxTextured.glb")}, {"folder", "Content/Models"}});
        CHECK(imported.value("file", "") == "Content/Models/BoxTextured.glb");
        const Json placed = send("entity_create", {{"model", "Content/Models/BoxTextured.glb"}, {"name", "Placed"}, {"position", {3, 0, 0}}});
        CHECK(placed.value("name", "") == "Placed" && editor.UndoLabel() == "Place Placed");
        CHECK(send("asset_move", {{"file", "Content/Models/BoxTextured.glb"}, {"target", "Content/Things/Box.glb"}}).value("moved", "") == "Content/Things/Box.glb");
        CHECK(send("asset_delete", {{"file", "Content/Things/Box.glb"}}).contains("deleted") && !fs::exists(project->Root() / "Content/Things/Box.glb"));
        CHECK(send("undo").contains("undone") && fs::exists(project->Root() / "Content/Things/Box.glb"));
        const Json written = send("blueprint_edit", {{"file", "Content/Scripts/Hi.ugraph"},
                                                     {"create", true},
                                                     {"operations", {{{"op", "add_node"}, {"type", "Event.BeginPlay"}}}}});
        CHECK(written.contains("newNodes") && fs::exists(project->Root() / "Content/Scripts/Hi.ugraph"));
        // A Blueprint in its window shows the new content afterwards; one with unsaved changes is left alone.
        const fs::path hi = project->Root() / "Content/Scripts/Hi.ugraph";
        editor.OpenAsset(hi);
        CHECK(send("asset_open", {{"file", "Content/Scripts/Hi.ugraph"}}).value("opened", "") == "Content/Scripts/Hi.ugraph" && editor.Blueprints().Count() == 1);
        CHECK(refused(send("asset_open", {{"file", project->Relative(main)}}), "scene_open") && refused(send("asset_open", {{"file", "Content/No.umat"}}), "no file"));
        CHECK(WriteFileAtomic(project->Root() / "Content/Note.txt", std::string_view("x")) && refused(send("asset_open", {{"file", "Content/Note.txt"}}), "no window"));
        const Json print = {{{"op", "add_node"}, {"type", "Debug.Print"}}};
        CHECK(send("blueprint_edit", {{"file", "Content/Scripts/Hi.ugraph"}, {"operations", print}}).contains("newNodes"));
        CHECK(editor.Blueprints().Count() == 1 && editor.Blueprints().DocumentPath(0).filename() == hi.filename());
        // Pictures do not replace files of the game.
        CHECK(refused(send("screenshot", {{"file", "Content/Texture.png"}}), "Saved/"));
        ENGINE_WARN("Remote control test message");
        const Json log = send("log", {{"level", "warning"}, {"limit", 5}});
        CHECK(log.dump().find("Remote control test message") != std::string::npos);
        CHECK(send("scene_open", {{"file", project->Relative(main)}, {"discard", true}}).contains("file") && total() == before + 2);
        glfwSetWindowSize(F().window->Native(), 320, 240); // the next tests count on it
        CHECK(send("status").contains("play"));
    }
    CHECK(Automation::EditorSessions(sessions).empty()); // the editor signed off
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
    fs::remove_all(root, ec);
}

// Every theme can be read, whatever the accent color; the choices are kept, damaged ones ignored.
TEST_CASE(Editor_Keys)
{
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context  = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    using enum Keys::Command;
    using Keys::Area, Keys::Chord;
    // Every key of the sets can be read, and no set has two commands on one key.
    for (const Keys::Set set : {Keys::Set::Ungine, Keys::Set::Unreal, Keys::Set::Unity}) {
        Keys::UseSet(set);
        for (std::size_t i = 0; i < Keys::kCommandCount; ++i) {
            const auto command = static_cast<Keys::Command>(i);
            CHECK(Keys::Get(command, 0).key != 0 && *Keys::Label(command) && !Keys::Changed(command));
            for (std::size_t slot = 0; slot < Keys::kSlots; ++slot) {
                CHECK(Keys::Conflicts(command, slot).empty());
                if (const Chord chord = Keys::Get(command, slot); chord.key != 0)
                    CHECK(Keys::FromText(Keys::ToText(chord, Keys::AreaOf(command)), Keys::AreaOf(command)) == chord);
            }
        }
    }
    Keys::UseSet(Keys::Set::Ungine);
    CHECK(std::string(Keys::Label(Redo)) == "Ctrl+Y" && std::string(Keys::Label(Delete)) == "Del" && Keys::WithKey("Save", Save) == "Save (Ctrl+S)");
    for (const char* text : {"", "Ctrl+", "Escape", "LeftShift", "Ctrl+Ctrl+S", "MouseLeft", "Pink"})
        CHECK(!Keys::FromText(text, Area::Scene));
    for (const char* text : {"", "Escape", "Up", "LeftShift", "Ctrl+W", "GamepadA"})
        CHECK(!Keys::FromText(text, Area::Camera));

    // Conflicts: only where both can be meant. The camera and the tools share keys when the camera needs the mouse.
    Keys::Change(ToolMove, 0, *Keys::FromText("W", Area::Tools));
    CHECK(Keys::Conflicts(ToolMove, 0) == std::vector{MoveForward} && Keys::Conflicts(MoveForward, 0) == std::vector{ToolMove});
    Keys::SetMoveOnlyWithMouse(true);
    CHECK(Keys::Conflicts(ToolMove, 0).empty());
    Keys::Change(Comment, 0, *Keys::FromText("Ctrl+N", Area::Blueprint)); // another window
    CHECK(Keys::Conflicts(Comment, 0).empty());
    Keys::Change(Comment, 1, *Keys::FromText("Ctrl+S", Area::Blueprint));
    CHECK(Keys::Conflicts(Comment, 1) == std::vector{Save});
    // Removing the first key moves the second one up; the same key twice is one.
    Keys::Change(Redo, 0, {});
    CHECK(std::string(Keys::Label(Redo)) == "Ctrl+Shift+Z" && Keys::Get(Redo, 1).key == 0);
    Keys::Change(Redo, 1, Keys::Get(Redo, 0));
    CHECK(Keys::Get(Redo, 1).key == 0);
    Keys::Change(Duplicate, 0, {});
    CHECK(*Keys::Label(Duplicate) == 0 && Keys::WithKey("Duplicate", Duplicate) == "Duplicate");

    // The file keeps the set and the changes, removed keys too.
    const fs::path dir = fs::temp_directory_path() / "ungine_tests" / "keys";
    fs::remove_all(dir);
    fs::create_directories(dir);
    CHECK(Keys::Save(dir));
    Keys::UseSet(Keys::Set::Unity);
    Keys::Load(dir);
    CHECK(Keys::CurrentSet() == Keys::Set::Ungine && Keys::MoveOnlyWithMouse() && Keys::Get(Duplicate, 0).key == 0);
    CHECK(std::string(Keys::Label(ToolMove)) == "W" && std::string(Keys::Label(Redo)) == "Ctrl+Shift+Z" && Keys::Conflicts(Comment, 1) == std::vector{Save});
    Keys::Reset(ToolMove);
    CHECK(std::string(Keys::Label(ToolMove)) == "1" && !Keys::Changed(ToolMove));
    // Damaged: what can be read counts.
    WriteFile(dir / "keys.json", std::string_view(R"({"set":"unreal","moveOnlyWithMouse":3,"changes":{"save":["Pink"],"undo":[4,"Ctrl+U"],"redo":"x","new":["A"]}})"));
    Keys::Load(dir);
    CHECK(Keys::CurrentSet() == Keys::Set::Unreal && Keys::MoveOnlyWithMouse() && !Keys::Changed(Save) && !Keys::Changed(Redo));
    CHECK(std::string(Keys::Label(Undo)) == "Ctrl+U" && std::string(Keys::Label(Play)) == "Alt+P");
    WriteFile(dir / "keys.json", std::string_view("{"));
    Keys::Load(dir);
    CHECK(Keys::CurrentSet() == Keys::Set::Ungine && !Keys::MoveOnlyWithMouse() && !Keys::Changed(Undo));

    Keys::UseSet(Keys::Set::Ungine);
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
}

// Unreal's keys in the viewport: W is the move tool, and the camera's forward only with the right mouse button. A key
// chosen in the window works at once and does nothing while it is chosen.
TEST_CASE(Editor_KeysInTheViewport)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    glfwSetWindowSize(F().window->Native(), 1280, 800);
    Scene         scene;
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .layoutFile    = {}});
    EventBus   inputEvents;
    Input      input(inputEvents);
    glm::vec2  pointer(-1.0f);
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            inputEvents.Flush();
            if (pointer.x >= 0.0f && !camera.IsCaptured())
                editor.SimulateMouse(pointer);
            editor.UpdateCamera(input, 1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
            input.NewFrame();
        }
    };
    // A key of the keyboard: for the camera and for the shortcuts.
    const auto press = [&](int code, const char* name, int frames = 3) {
        inputEvents.Publish(KeyEvent{code, 0, InputAction::Press, 0});
        editor.SimulateKey(name, true);
        runFrames(frames);
        inputEvents.Publish(KeyEvent{code, 0, InputAction::Release, 0});
        editor.SimulateKey(name, false);
        runFrames(2);
    };
    constexpr int kKeyI = 73;
    Keys::UseSet(Keys::Set::Unreal);
    camera.position = {0.0f, 1.7f, 6.0f};
    camera.LookAt({0.0f, 1.7f, 0.0f});
    runFrames(5);
    const glm::vec4 rect = editor.ViewportRect();
    pointer              = {rect.x + rect.z * 0.5f, rect.y + rect.w * 0.5f};
    runFrames(2);
    editor.SimulateMouse(pointer, 0, true);
    runFrames(1);
    editor.SimulateMouse(pointer, 0, false);
    runFrames(2);
    const glm::vec3 rest = camera.position;
    press(Key::E, "E");
    CHECK(editor.CurrentTool() == 1);
    press(Key::W, "W");
    CHECK(editor.CurrentTool() == 0 && camera.position == rest);
    press(Key::E, "E");
    inputEvents.Publish(MouseButtonEvent{MouseButton::Right, InputAction::Press, 0});
    runFrames(1);
    press(Key::W, "W", 10);
    inputEvents.Publish(MouseButtonEvent{MouseButton::Right, InputAction::Release, 0});
    runFrames(2);
    CHECK(editor.CurrentTool() == 1 && camera.position.z < rest.z - 0.1f);

    // Choose T for the move tool (with the window open the viewport keeps its keys, too).
    editor.ChooseKey(Keys::Command::ToolMove, 0);
    runFrames(2);
    press(Key::T, "T");
    CHECK(std::string(Keys::Label(Keys::Command::ToolMove)) == "T" && editor.CurrentTool() == 1);
    // A key of the camera; Escape chooses nothing.
    editor.ChooseKey(Keys::Command::MoveForward, 0);
    runFrames(2);
    press(Key::Escape, "Escape");
    CHECK(Keys::Get(Keys::Command::MoveForward, 0).key == Key::W);
    editor.ChooseKey(Keys::Command::MoveForward, 0);
    runFrames(2);
    press(kKeyI, "I");
    CHECK(Keys::Get(Keys::Command::MoveForward, 0).key == kKeyI);

    // Going on elsewhere gives the choice up: the key does what it does.
    editor.ChooseKey(Keys::Command::ToolScale, 0);
    runFrames(2);
    pointer = {rect.x * 0.25f, rect.y + rect.w * 0.5f}; // the hierarchy: on a small screen the window covers most of the view
    editor.SimulateMouse(pointer, 0, true);
    runFrames(1);
    editor.SimulateMouse(pointer, 0, false);
    runFrames(2);
    press(Key::T, "T");
    CHECK(std::string(Keys::Label(Keys::Command::ToolScale)) == "R");

    Keys::UseSet(Keys::Set::Ungine);
    F().context->WaitIdle();
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_Appearance)
{
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context  = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    const Ui::Look before = Ui::CurrentLook();
    Ui::SetLook({});
    Ui::ApplyTheme();
    const auto light    = [](const ImVec4& c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; };
    const auto contrast = [&](const ImVec4& a, const ImVec4& b) {
        const float x = light(a), y = light(b);
        return (std::max(x, y) + 0.05f) / (std::min(x, y) + 0.05f);
    };
    const ImVec4* c    = ImGui::GetStyle().Colors;
    const ImVec4  dark = c[ImGuiCol_WindowBg];
    for (const Ui::Theme theme : {Ui::Theme::Dark, Ui::Theme::Light, Ui::Theme::Contrast})
        for (const std::uint32_t accent : {0x0070E0u, 0xFFFFFFu, 0x000000u, 0xFFE000u, 0x00FF40u, 0x300060u}) {
            Ui::SetLook({.theme = theme, .accent = accent});
            Ui::SetScale(1.0f);
            const float needed = theme == Ui::Theme::Dark ? 2.95f : 4.4f;
            for (const ImGuiCol ground : {ImGuiCol_WindowBg, ImGuiCol_PopupBg, ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_MenuBarBg, ImGuiCol_Button, ImGuiCol_ButtonHovered,
                                          ImGuiCol_ButtonActive, ImGuiCol_Header, ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive, ImGuiCol_Tab, ImGuiCol_TabSelected, ImGuiCol_TableHeaderBg})
                CHECK(contrast(c[ImGuiCol_Text], c[ground]) >= needed);
            CHECK(contrast(c[ImGuiCol_TextDisabled], c[ImGuiCol_WindowBg]) >= needed);
            CHECK(contrast(c[ImGuiCol_CheckMark], c[ImGuiCol_CheckboxSelectedBg]) >= 4.4f);
            for (const ImVec4& text : {ImVec4(1.0f, 0.8f, 0.3f, 1.0f), ImVec4(0.4f, 1.0f, 0.4f, 1.0f), ImVec4(0.95f, 0.3f, 0.25f, 1.0f)})
                CHECK(contrast(Ui::Readable(text), c[ImGuiCol_WindowBg]) >= needed);
            const ImVec4 panel = c[ImGuiCol_WindowBg];
            {
                const Ui::DarkArea area;
                CHECK(light(c[ImGuiCol_WindowBg]) <= light(dark) && Ui::Readable(ImVec4(1.0f, 0.8f, 0.3f, 1.0f)).x == 1.0f);
            }
            CHECK(c[ImGuiCol_WindowBg].x == panel.x);
        }
    // The text size scales everything, together with the display scaling.
    Ui::SetLook({.fontSize = 24.0f});
    Ui::SetScale(2.0f);
    CHECK(Ui::Px(10.0f) == 30.0f);
    Ui::SetLook({.accent = 0xFF123456, .fontSize = 1000.0f});
    CHECK(Ui::CurrentLook().fontSize == Ui::kLargestFont && Ui::CurrentLook().accent == 0x123456);

    const fs::path dir = fs::temp_directory_path() / "ungine_tests" / "look";
    fs::remove_all(dir);
    fs::create_directories(dir);
    CHECK(!Ui::LoadLook(dir));
    const Ui::Look look{.theme = Ui::Theme::Light, .accent = 0xABCDEF, .fontSize = 20.0f, .ownTitleBar = false};
    CHECK(Ui::SaveLook(dir, look) && Ui::LoadLook(dir) == look);
    WriteFile(dir / "look.json", std::string_view(R"({"theme":"pink","accent":-5,"fontSize":"big","ownTitleBar":3})"));
    CHECK(Ui::LoadLook(dir) == Ui::Look{});
    WriteFile(dir / "look.json", std::string_view("{"));
    CHECK(!Ui::LoadLook(dir));

    Ui::SetLook(before);
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
}

// The editor's own title bar: three buttons, moving, double-click, edges; nobody else gets these clicks.
// The Load window in a window of the system of its own: both show, its mouse and keys count as the main window's, and
// closing and docking leaves nothing behind. (Under Wayland windows cannot leave: then only the first part.)
TEST_CASE(Editor_LoadWindowLeaves)
{
    const fs::path  root = fs::temp_directory_path() / std::format("ungine-load-{}", std::random_device{}());
    std::error_code ec;
    fs::create_directories(root / "config", ec);
    LoadRecording::RegisterThread("Main");
    LoadMonitor load;
    Input       input(F().events);
    {
        Scene         scene;
        SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
        sceneRenderer.shadows.resolution = 512;
        FlyCamera                camera;
        std::vector<ModelHandle> modelRefs;
        std::string              error;
        const auto templates = ProjectTemplates();
        const auto blank     = std::ranges::find(templates, "Blank", &ProjectTemplate::id);
        auto       project   = blank != templates.end() ? Project::Create(root / "game", "LoadGame", *blank) : std::nullopt;
        CHECK(project.has_value());
        if (!project)
            return;
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .project       = &*project,
                       .load          = &load,
                       .layoutFile    = {},
                       .remoteControl = root / "config"});
        ImGuiLayer::SetWindowsLeave(true); // (off without a layout file)
        const auto frames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                input.NewFrame();
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                {
                    PROFILE_ZONE("Update");
                    editor.Update(1.0f / 60.0f);
                }
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame);
                    F().renderer->EndFrame(*frame);
                }
                load.EndFrame(&F().renderer->Profiler(), F().context->MemoryInUse());
            }
        };
        frames(5);
        CHECK(!load.Recording() && load.Frames().empty()); // measures only for the window
        CHECK(editor.OpenWindow("load").has_value());
        frames(12);
        CHECK(load.Recording() && load.Frames().size() >= 10);
        const auto steps = load.SummarizeThread("Main", 5);
        CHECK(std::ranges::any_of(steps, [](const LoadSummaryRow& r) { return std::string_view(r.name) == "UI pass"; }));
        if (F().renderer->Profiler().Supported()) { // the passes arrive later, at the frame they belong to
            const auto passes = load.SummarizePasses(10);
            CHECK(!passes.empty() && std::string_view(passes.front().name) == "Frame");
            CHECK(load.Frames()[5].gpuMs >= 0.0f && load.Frames().back().gpuMs < 0.0f);
        }

        ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
        const int        main     = 1;
        CHECK(platform.Viewports.Size == main);
        if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) {
            editor.LoadPanel().LeaveMainWindow();
            frames(6);
            const ImGuiWindow* window = ImGui::FindWindowByName("Load");
            CHECK(window && window->ViewportOwned && !window->DockIsActive && platform.Viewports.Size == main + 1);
            CHECK(!F().window->IsMinimized());
            if (window && window->ViewportOwned) {
                auto* native = static_cast<GLFWwindow*>(window->Viewport->PlatformHandle);
                CHECK(native && native != F().window->Native() && !glfwGetWindowAttrib(native, GLFW_MAXIMIZED));
                // Keys and mouse there: the engine's input gets them, in coordinates of the main window.
                int left = 0, top = 0, mainLeft = 0, mainTop = 0;
                glfwGetWindowPos(native, &left, &top);
                glfwGetWindowPos(F().window->Native(), &mainLeft, &mainTop);
                input.NewFrame();
                const auto key = glfwSetKeyCallback(native, nullptr); // as GLFW would call them
                glfwSetKeyCallback(native, key);
                const auto move = glfwSetCursorPosCallback(native, nullptr);
                glfwSetCursorPosCallback(native, move);
                key(native, GLFW_KEY_K, 0, GLFW_PRESS, 0);
                move(native, 30.0, 40.0);
                CHECK(input.IsKeyDown(GLFW_KEY_K));
                CHECK(input.MousePosition() == glm::vec2(static_cast<float>(30 + left - mainLeft), static_cast<float>(40 + top - mainTop)));
                key(native, GLFW_KEY_K, 0, GLFW_RELEASE, 0);
                CHECK(!input.IsKeyDown(GLFW_KEY_K));
                // A frame that is never drawn (the main window's image is out of date).
                editor.Update(1.0f / 60.0f);
                frames(2);
                // Another size: its images are made again while the editor's pictures are in use.
                ImGui::SetWindowSize("Load", ImVec2(500.0f, 420.0f));
                frames(4);
                // One frame, and a table of all.
                editor.LoadPanel().Pause(true);
                editor.LoadPanel().Select(load.Frames().back());
                const std::size_t kept = load.Frames().size();
                frames(3);
                CHECK(editor.LoadPanel().Selected() && load.Frames().size() == kept);
                editor.LoadPanel().Pause(false);
                frames(2);
                editor.LoadPanel().Select(load.Frames().back()); // its times of the graphics card are still to come
                CHECK(editor.LoadPanel().Selected()->gpuMs < 0.0f);
                frames(6);
                CHECK(!F().renderer->Profiler().Supported() || editor.LoadPanel().Selected()->gpuMs >= 0.0f);
                editor.LoadPanel().SelectNone();
                frames(2);
                CHECK(load.Frames().size() > kept);
            }
            // The window goes, its native one with it.
            CHECK(editor.CloseWindow("load"));
            frames(6);
            CHECK(platform.Viewports.Size == main && !load.Recording());
            CHECK(editor.OpenWindow("load").has_value());
            editor.LoadPanel().LeaveMainWindow();
            frames(5);
        }
        CHECK(load.SaveCsv(root / "load.csv", &error) && fs::file_size(root / "load.csv", ec) > 500);
    } // the editor ends with the window outside
    CHECK(!load.Recording());

    // The display in games.
    load.SetRecording(true);
    TextOverlay overlay(*F().renderer);
    for (int i = 0; i < 4; ++i) {
        AddLoadDisplay(load, overlay, F().context->DeviceName(), F().renderer->GetSwapchain().Extent(), 1.0f);
        CHECK(!overlay.Empty());
        if (auto frame = F().renderer->BeginFrame()) {
            overlay.Render(*frame);
            F().renderer->EndFrame(*frame);
        }
        load.EndFrame(&F().renderer->Profiler());
    }
    load.SetRecording(false);
    fs::remove_all(root, ec);
}

TEST_CASE(Editor_WindowBar)
{
    using Action = WindowBar::Action;
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context  = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io    = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Ui::ApplyTheme();
    Ui::SetScale(1.0f);

    WindowBar        bar;
    WindowBar::State state{.shown = true};
    bool             dialog = false;
    int              clicks = 0; // of a button that fills the window below the row
    const auto       frame  = [&](float dt = 0.016f) {
        io.DeltaTime = dt;
        ImGui::NewFrame();
        const Action action = bar.TakeMouse(state);
        if (ImGui::BeginMainMenuBar()) {
            if (ImGui::BeginMenu("File"))
                ImGui::EndMenu();
            bar.Row("Game - Level - Ungine Editor");
            ImGui::EndMainMenuBar();
        }
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("All", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
        clicks += ImGui::Button("content", io.DisplaySize);
        if (dialog)
            ImGui::OpenPopup("Ask");
        if (ImGui::BeginPopupModal("Ask"))
            ImGui::EndPopup();
        ImGui::End();
        bar.Draw();
        ImGui::Render();
        for (ImTextureData* texture : ImGui::GetPlatformIO().Textures) // as a renderer would
            if (texture->Status != ImTextureStatus_Destroyed)
                texture->SetStatus(texture->Status == ImTextureStatus_WantDestroy ? ImTextureStatus_Destroyed : ImTextureStatus_OK);
        return action;
    };
    // Everything that comes out of these frames.
    const auto run = [&](auto&&... steps) {
        std::vector<Action> out;
        const auto          keep = [&](Action a) {
            if (a != Action::None)
                out.push_back(a);
        };
        (([&] {
             steps();
             keep(frame());
         }()),
         ...);
        keep(frame());
        return out;
    };
    const auto at    = [&](float x, float y) { return [&io, x, y] { io.AddMousePosEvent(x, y); }; };
    const auto press = [&] { io.AddMouseButtonEvent(0, true); };
    const auto let   = [&] { io.AddMouseButtonEvent(0, false); };
    const auto click = [&](float x, float y) {
        (void)frame(1.0f); // no double-click with the one before
        return run(at(x, y), press, let);
    };
    using Actions = std::vector<Action>;
    (void)frame();
    (void)frame();
    const auto buttons = bar.Buttons();
    CHECK(buttons.has_value());
    if (!buttons)
        return;
    const float middle = 0.5f * (*buttons)[0].max.y;
    for (const WindowBar::Button& b : *buttons)
        CHECK(click(0.5f * (b.min.x + b.max.x), middle) == Actions{b.action});
    // Close up to the corner, where the window's edge is, too.
    CHECK(click(999.5f, 0.5f) == Actions{Action::Close} && click(999.5f, middle) == Actions{Action::Close});
    // Pressed and let go somewhere else: nothing. The press is not seen by what lies below.
    const float closeX = (*buttons)[2].min.x + 5.0f;
    (void)frame(1.0f);
    CHECK(run(at(closeX, middle), press, at(500.0f, 400.0f), let).empty() && clicks == 0);
    (void)frame(1.0f);
    CHECK(run(at(500.0f, 400.0f), press, at(closeX, middle), let).empty());

    // The edges, at once with the press; the content gets the rest.
    clicks = 0;
    CHECK(click(1.0f, 300.0f) == Actions{Action::Left} && click(998.0f, 300.0f) == Actions{Action::Right} && click(500.0f, 698.0f) == Actions{Action::Bottom} &&
          click(500.0f, 0.5f) == Actions{Action::Top});
    CHECK(click(2.0f, 1.0f) == Actions{Action::TopLeft} && click(998.0f, 690.0f) == Actions{Action::BottomRight} && click(8.0f, 698.0f) == Actions{Action::BottomLeft});
    CHECK(clicks == 0 && click(500.0f, 400.0f).empty() && clicks == 1);

    // The row: a click does nothing, a longer way moves, two clicks change the size. The menu stays a menu.
    CHECK(click(400.0f, middle).empty());
    (void)frame(1.0f);
    CHECK(run(at(400.0f, middle), press, at(430.0f, middle), at(460.0f, middle), let) == Actions{Action::Move});
    (void)frame(1.0f);
    CHECK(run(at(400.0f, middle), press, let, press, let) == Actions{Action::Maximize});
    (void)frame(1.0f);
    CHECK(run(at(15.0f, middle), press, at(430.0f, middle), at(460.0f, middle), let).empty());
    (void)click(500.0f, 400.0f);

    // Full size: no edges. A dialog blocks neither moving nor closing.
    state.maximized = true;
    CHECK(click(1.0f, 300.0f).empty() && click(999.5f, 0.5f) == Actions{Action::Close});
    dialog = true;
    (void)frame();
    CHECK(click(closeX, middle) == Actions{Action::Close});
    (void)frame(1.0f);
    CHECK(run(at(400.0f, middle), press, at(460.0f, middle), let) == Actions{Action::Move});

    // The system's title bar: nothing is drawn or taken.
    state.shown = false;
    (void)frame();
    CHECK(!bar.Buttons() && click(closeX, middle).empty() && click(400.0f, middle).empty());
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
}

// Ready-made window layouts, own ones by name; the other choices in the layout file stay as they are.
TEST_CASE(Editor_WindowLayouts)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir          = fs::temp_directory_path() / "ungine_tests" / "layouts";
    fs::remove_all(dir);
    fs::create_directories(dir);
    Scene                    scene;
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    const Ui::Look           look = Ui::CurrentLook();
    {
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .layoutFile    = {},
                       .remoteControl = dir});
        const auto frames = [&] {
            for (int i = 0; i < 6; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto f = F().renderer->BeginFrame()) {
                    editor.Render(*f);
                    F().renderer->EndFrame(*f);
                }
            }
        };
        const auto rect = [](const char* title) { // where a window is; no width: not shown
            const ImGuiWindow* w = ImGui::FindWindowByName(title);
            return w && w->WasActive && !w->Hidden ? ImVec4(w->Pos.x, w->Pos.y, w->Size.x, w->Size.y) : ImVec4();
        };
        const auto same = [](const ImVec4& a, const ImVec4& b) { return std::abs(a.x - b.x) < 2.0f && std::abs(a.y - b.y) < 2.0f && std::abs(a.z - b.z) < 2.0f && std::abs(a.w - b.w) < 2.0f; };
        glfwSetWindowSize(F().window->Native(), 1280, 800);
        frames();
        editor.SetLayout(Editor::WindowLayout::Standard); // the first one was made for the small window
        frames();
        const ImVec4 standard = rect("Viewport");
        CHECK(standard.z > 100.0f && rect("Hierarchy").z > 0.0f && rect("Renderer").z > 0.0f);

        editor.SetLayout(Editor::WindowLayout::Blueprint);
        frames();
        const ImVec4 blueprint = rect("Blueprint"), view = rect("Viewport");
        CHECK(blueprint.z > view.z && view.x > blueprint.x && view.z > 0.0f && ImGui::FindWindowByName("Terrain")->WasActive == false);
        editor.SetLayout(Editor::WindowLayout::Landscape);
        frames();
        CHECK(rect("Terrain").z > 0.0f && rect("Viewport").z > view.z);
        CHECK(rect("Inspector").z == 0.0f); // a tab behind the terrain
        editor.SetLayout(Editor::WindowLayout::Landscape);
        CHECK(editor.ShowWindow("inspector")); // wins over the layout's own choice
        frames();
        CHECK(rect("Inspector").z > 0.0f && rect("Terrain").z == 0.0f);

        editor.SetLayout(Editor::WindowLayout::Blueprint);
        frames();
        editor.SetBackupMinutes(10);
        CHECK(!editor.SaveLayout("  ") && !editor.SaveLayout(std::string(100, 'x')) && editor.SaveLayout(" Mein Büro "));
        CHECK(editor.SavedLayouts() == std::vector<std::string>{"Mein Büro"});
        editor.SetBackupMinutes(20);
        editor.SetLayout(Editor::WindowLayout::Standard);
        frames();
        CHECK(same(rect("Viewport"), standard) && rect("Hierarchy").z > 0.0f);
        CHECK(editor.LoadLayout("Mein Büro") && !editor.LoadLayout("Other"));
        frames();
        CHECK(same(rect("Viewport"), view) && same(rect("Blueprint"), blueprint) && ImGui::FindWindowByName("Terrain")->WasActive == false);
        CHECK(editor.BackupMinutes() == 20);
        CHECK(editor.DeleteLayout("Mein Büro") && !editor.DeleteLayout("Mein Büro") && editor.SavedLayouts().empty());
        WriteFile(dir / "layouts.json", std::string_view(R"({"layouts":{"a":5,"b":{"ini":7},"c":{"ini":"nonsense"},"d":{"ini":"[Docking][Data]\nrubbish\n","windows":[1,"Terrain"]}}})"));
        CHECK(!editor.LoadLayout("a") && !editor.LoadLayout("b") && !editor.LoadLayout("c") && editor.LoadLayout("d"));
        frames(); // no docking in it: the standard one
        CHECK(rect("Viewport").z > 100.0f);
        CHECK(editor.SaveLayout("e") && editor.SavedLayouts().size() == 5);
        WriteFile(dir / "layouts.json", std::string_view(R"({"layouts":{"mine":)")); // damaged: kept aside, not overwritten
        CHECK(editor.SaveLayout("new") && editor.SavedLayouts() == std::vector<std::string>{"new"});
        CHECK(Vfs::ReadText(dir / "layouts.damaged.json") == R"({"layouts":{"mine":)");

        editor.ChangeLook({.theme = Ui::Theme::Light, .accent = 0x2E9E46, .fontSize = 20.0f});
        editor.SetLayout(Editor::WindowLayout::TwoD);
        frames();
        CHECK(Ui::LoadLook(dir) == Ui::CurrentLook() && ImGui::GetStyle().Colors[ImGuiCol_WindowBg].x > 0.5f);
        glfwSetWindowSize(F().window->Native(), 320, 240);
        frames();
    }
    Ui::SetLook(look);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_BackupAfterACrash)
{
    // Unsaved work of an editor that ended without being closed is offered by the next one and comes back; closing
    // properly leaves nothing behind.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      root         = fs::absolute(fs::temp_directory_path() / std::format("ungine_backup_{}", std::random_device{}())).lexically_normal();
    std::error_code     ec;
    fs::create_directories(root, ec);
    const auto templates = ProjectTemplates();
    const auto blank     = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Blank"; });
    if (blank == templates.end())
        return;
    std::optional<Project> project = Project::Create(root / "Game", "BackupGame", *blank);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path level  = project->ContentDirectory() / "Scenes" / "Level.scene.json";
    const fs::path script = project->ContentDirectory() / "Scripts" / "Hello.ugraph";
    const fs::path backup = project->SavedDirectory() / "Backup";
    fs::create_directories(level.parent_path(), ec);
    fs::create_directories(script.parent_path(), ec);

    Scene                    scene;
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    PhysicsWorld             physics(*F().jobs, F().events);
    const auto               context = [&] {
        return EditorContext{.window        = *F().window,
                             .renderer      = *F().renderer,
                             .scene         = scene,
                             .assets        = *F().assets,
                             .sceneRenderer = sceneRenderer,
                             .camera        = camera,
                             .modelRefs     = modelRefs,
                             .physics       = &physics,
                             .project       = &*project,
                             .layoutFile    = {},
                             .backup        = true};
    };
    const auto frame = [&](Editor& editor, float dt = 1.0f / 60.0f) {
        F().window->PollEvents();
        F().events.Flush();
        F().assets->Update();
        editor.Update(dt);
        if (auto f = F().renderer->BeginFrame()) {
            editor.Render(*f);
            F().renderer->EndFrame(*f);
        }
    };
    const auto crash = [&] { // the folder of a program that is gone
        for (const auto& entry : fs::directory_iterator(backup))
            if (entry.path().filename() != "Replaced") {
                const fs::path from = entry.path();
                fs::rename(from, backup / ("4000000000-" + PathToUtf8(from.filename())));
                return true;
            }
        return false;
    };
    const auto text   = [](const fs::path& file) { return Vfs::ReadText(file).value_or(""); };
    const auto add = [&](Editor& editor, const char* name) { // an edit with an undo step
        CHECK(editor.CreateSpriteEntity(project->ContentDirectory() / (std::string(name) + ".png"), {}) != NullEntity);
    };
    const auto has = [&](std::string_view name) {
        bool found = false;
        scene.GetRegistry().ViewOf<Name>().Each([&](Entity, Name& n) { found |= n.value == name; });
        return found;
    };

    std::string savedScene, savedScript;
    {
        Editor editor(context());
        CHECK(!editor.BackupFound() && editor.BackupMinutes() == 5);
        (void)scene.CreateEntity("Old name");
        CHECK(editor.SaveScene(level) && editor.Blueprints().New(script));
        savedScene  = text(level);
        savedScript = text(script);
        frame(editor);
        CHECK(!editor.AnythingUnsaved());
        add(editor, "New name");
        frame(editor, 299.0f);
        CHECK(!fs::exists(backup)); // not yet
        frame(editor, 2.0f);
        CHECK(fs::exists(backup) && text(level) == savedScene && editor.AnythingUnsaved()); // the files themselves stay
        CHECK(editor.SaveScene(level));
        frame(editor);
        CHECK(fs::is_empty(backup)); // everything is saved
        savedScene = text(level);

        // Saving one of two things takes its old copy out of the backup at once.
        add(editor, "Saved at once");
        editor.Blueprints().Edit("Add node", [](ScriptGraph& g) { g.AddNode("Debug.Print", {}); });
        CHECK(editor.BackUpNow());
        add(editor, "Newer");
        CHECK(editor.SaveScene(level));
        frame(editor);
        for (const auto& entry : fs::recursive_directory_iterator(backup))
            if (entry.path().filename() == "backup.json")
                CHECK(text(entry.path()).find("Hello.ugraph") != std::string::npos && text(entry.path()).find("Level.scene") == std::string::npos);
        CHECK(!fs::is_empty(backup) && editor.Blueprints().Undo());
        savedScene = text(level);

        // Play backs up before the game runs; the running scene is never taken.
        add(editor, "Before the game");
        editor.Play();
        scene.CreateEntity("Of the game");
        CHECK(editor.ChangesSinceSaving().size() == 1 && editor.ChangesSinceSaving()[0].name == "Before the game"); // first asked while playing
        editor.Blueprints().Edit("Add node", [](ScriptGraph& g) { g.AddNode("Debug.Print", {}); });
        CHECK(editor.BackUpNow());
        frame(editor);
    } // gone without ConfirmQuit
    CHECK(text(level) == savedScene && text(script) == savedScript && crash());
    {
        Editor editor(context());
        CHECK(editor.BackupFound() && editor.OpenScene(level) && has("New name"));
        frame(editor);
        if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT")) {
            glfwSetWindowSize(F().window->Native(), 1280, 800);
            for (int i = 0; i < 6; ++i)
                frame(editor);
            CaptureScreen(shot);
            glfwSetWindowSize(F().window->Native(), 320, 240);
        }
        CHECK(editor.RestoreBackup());
        CHECK(!editor.BackupFound() && editor.ScenePath() == level && has("Before the game") && !has("Of the game") && text(level) != savedScene && text(script) != savedScript);
        CHECK(!editor.AnythingUnsaved());
        frame(editor);

        // A scene that was never saved gets a name; what is thrown away does not come back.
        editor.NewScene();
        (void)scene.CreateEntity("Nameless");
        add(editor, "Untitled work");
        CHECK(editor.BackUpNow() && !fs::exists(level.parent_path() / "Restored.scene.json"));
    }
    CHECK(crash());
    {
        Editor editor(context());
        CHECK(editor.BackupFound() && editor.RestoreBackup());
        CHECK(editor.ScenePath().filename() == "Restored.scene.json" && has("Untitled work"));
        CHECK(!editor.ShowWindow("nothing") && editor.ShowWindow("terrain") && editor.ShowWindow("project-settings"));
        frame(editor);
        add(editor, "Unwanted");
        CHECK(editor.BackUpNow());
    }
    CHECK(crash());
    {
        Editor editor(context());
        CHECK(editor.BackupFound());
        editor.DiscardBackup();
        editor.NewScene();
        (void)scene.CreateEntity("x");
        add(editor, "y");
        CHECK(!editor.BackupFound() && editor.BackUpNow());
        CHECK(!editor.ConfirmQuit()); // asks; then the user saves
        CHECK(editor.SaveScene(level) && editor.ConfirmQuit());
        CHECK(!crash());
    }
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
    fs::remove_all(root, ec);
}

TEST_CASE(Editor_ContentImportAndReferenceRepair)
{
    // Content browser: background import (unique names, glTF with its external files, target
    // outside Content refused), then moves that repair stored and open-scene references.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      real = fs::temp_directory_path() / std::format("ungine_import_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(real / "source", ec);
    // The project is opened through a symlink (on the Windows runner the temp folder comes with an
    // 8.3 short name): the AssetManager keeps canonical paths, moves must still match them.
    fs::path root = real;
#ifndef _WIN32
    const fs::path link = real.string() + "_link";
    fs::create_directory_symlink(real, link, ec);
    if (!ec)
        root = link;
#endif
    const auto templates = ProjectTemplates();
    const auto blank     = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Blank"; });
    CHECK(blank != templates.end());
    if (blank == templates.end())
        return;
    std::optional<Project> project = Project::Create(root, "ImportGame", *blank);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = project->ContentDirectory();
    WriteFile(root / "source" / "tex.png", SolidPng(0, 200, 255));
    WriteFile(root / "source" / "quad.gltf", QuadGltf(0.5f, "tex.png"));

    Scene                    scene;
    ScriptSystem             scripts(F().events, nullptr, nullptr, F().assets.get()); // Play needs a simulation
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    {
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .scripts       = &scripts,
                       .project       = &*project,
                       .layoutFile    = {}});
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        const auto importFile = [&](const fs::path& source, const fs::path& directory) {
            if (!editor.ImportContent(source, directory))
                return false;
            return F().Pump([&] {
                runFrames(1);
                return !editor.ContentImportBusy();
            });
        };
        runFrames(3);
        const fs::path glb = fs::path(ENGINE_ASSET_DIR) / "models" / "BoxTextured.glb";
        CHECK(importFile(glb, content / "Models") && fs::exists(content / "Models" / "BoxTextured.glb"));
        CHECK(editor.Status().starts_with("Imported"));
        CHECK(importFile(glb, content / "Models") && fs::exists(content / "Models" / "BoxTextured1.glb")); // no overwrite
        CHECK(!editor.ImportContent(glb, root / "source"));                                           // outside Content
        CHECK(importFile(root / "source" / "quad.gltf", content / "Models"));
        CHECK(fs::exists(content / "Models" / "quad" / "quad.gltf") && fs::exists(content / "Models" / "quad" / "tex.png"));

        // Two placed models: one stays in the scene file, the other becomes a prefab.
        const auto meshes = [&] {
            std::vector<Entity> found;
            scene.GetRegistry().ViewOf<MeshRenderer>().Each([&](Entity e, const MeshRenderer&) { found.push_back(e); });
            return found;
        };
        for (std::size_t count = 1; count <= 2; ++count) {
            editor.OpenAsset(content / "Models" / "BoxTextured.glb");
            CHECK(F().Pump([&] {
                runFrames(1);
                return meshes().size() == count;
            }));
        }
        CHECK(meshes().size() == 2);
        if (meshes().size() != 2)
            return;
        Entity              box     = meshes()[0];
        const std::uint64_t boxUuid = scene.GetRegistry().Get<Uuid>(box).value;
        fs::create_directories(content / "Prefabs", ec);
        CHECK(editor.CreatePrefabFrom(FindModelInstanceRoot(scene.GetRegistry(), meshes()[1]), content / "Prefabs" / "Box.uprefab"));
        CHECK(editor.SaveScene(content / "Scenes" / "Main.scene.json"));
        const auto fileText = [](const fs::path& file) {
            std::ifstream in(file, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };

        // Move the model: stored files, the open scene (and the renderer) follow.
        fs::create_directories(content / "Models" / "Moved", ec);
        const fs::path moved = content / "Models" / "Moved" / "Box.glb";
        CHECK(editor.MoveContent(content / "Models" / "BoxTextured.glb", moved));
        CHECK(fs::exists(moved) && !fs::exists(content / "Models" / "BoxTextured.glb"));
        CHECK(fileText(content / "Scenes" / "Main.scene.json").find("Moved/Box.glb") != std::string::npos);
        CHECK(fileText(content / "Scenes" / "Main.scene.json").find("BoxTextured.glb") == std::string::npos);
        CHECK(fileText(content / "Prefabs" / "Box.uprefab").find("Moved/Box.glb") != std::string::npos);
        box = scene.FindByUuid(boxUuid);
        CHECK(box != NullEntity);
        if (box != NullEntity) {
            const ModelHandle model = scene.GetRegistry().Get<MeshRenderer>(box).model;
            CHECK(fs::equivalent(F().assets->Source(model).file, moved, ec));
            CHECK(F().Pump([&] {
                runFrames(1);
                const auto* proxy = sceneRenderer.Spatial().FindMesh(box);
                return proxy && proxy->model == model;
            }));
            CHECK(editor.CanUndo()); // the reference repair is one undo step
        }

        // Blueprint class paths (Is A / Cast To, relative to the project root) and parent paths follow.
        {
            fs::create_directories(content / "Scripts", ec);
            ScriptGraph enemy;
            SaveScriptGraph(content / "Scripts" / "Enemy.ugraph", enemy);
            ScriptGraph user;
            user.parent = "Enemy.ugraph";
            user.AddNode("Class.IsA", {}, "Content/Scripts/Enemy.ugraph");
            SaveScriptGraph(content / "Scripts" / "User.ugraph", user);
            fs::create_directories(content / "Scripts" / "AI", ec);
            CHECK(editor.MoveContent(content / "Scripts" / "Enemy.ugraph", content / "Scripts" / "AI" / "Enemy.ugraph"));
            const ScriptGraph back = LoadScriptGraph(content / "Scripts" / "User.ugraph");
            CHECK(back.parent == "AI/Enemy.ugraph");
            CHECK(!back.nodes.empty() && back.nodes[0].param == "Content/Scripts/AI/Enemy.ugraph");
        }

        // Folder move keeps relative glTF dependencies; moving the .gltf alone rewrites its URIs.
        CHECK(editor.MoveContent(content / "Models" / "quad", content / "Models" / "QuadFolder"));
        CHECK(editor.MoveContent(content / "Models" / "QuadFolder" / "quad.gltf", content / "Models" / "quad.gltf"));
        CHECK(fileText(content / "Models" / "quad.gltf").find("QuadFolder/tex.png") != std::string::npos);
        const ModelHandle quad = F().assets->LoadModel(content / "Models" / "quad.gltf");
        CHECK(F().Pump([&] { return Settled(quad); }) && F().assets->State(quad) == AssetState::Ready);
        const Model* quadModel = F().assets->Get(quad);
        CHECK(quadModel && !quadModel->textures.empty());
        if (quadModel)
            for (TextureHandle t : quadModel->textures)
                CHECK(F().assets->State(t) == AssetState::Ready); // the dependency was found
        F().assets->Release(quad);

        // A folder move: relative paths from inside the moved folder to files outside it follow
        // (the scene one folder deeper needs one more "../").
        fs::create_directories(content / "Levels", ec);
        CHECK(editor.MoveContent(content / "Scenes", content / "Levels" / "Scenes"));
        CHECK(fileText(content / "Levels" / "Scenes" / "Main.scene.json").find("../../Models/Moved/Box.glb") != std::string::npos);

        // Rename takes plain names only and goes through the full move (play guard, references).
        CHECK(!editor.RenameContent(moved, "../Box.glb") && fs::exists(moved));
        CHECK(!editor.RenameContent(moved, "Sub/Box.glb") && fs::exists(moved));
        CHECK(!editor.RenameContent(moved, "..") && fs::exists(moved));
        CHECK(editor.RenameContent(moved, "Crate.glb") && fs::exists(content / "Models" / "Moved" / "Crate.glb"));
        CHECK(fileText(content / "Prefabs" / "Box.uprefab").find("Moved/Crate.glb") != std::string::npos);
        CHECK(editor.RenameContent(content / "Models" / "Moved" / "Crate.glb", "Box.glb") && fs::exists(moved));

        // Documents open in the asset editors follow a rename (with their edits); one with unsaved
        // edits blocks a delete (saving it later would recreate the file).
        {
            fs::create_directories(content / "Effects", ec);
            const fs::path effect = content / "Effects" / "Fire.uparticle";
            ParticleEffect fire;
            fire.emitters.push_back(MakeDefaultParticleEmitter("Flame"));
            CHECK(SaveParticleEffect(effect, fire));
            editor.Particles().Open(effect);
            CHECK(editor.RenameContent(effect, "Smoke.uparticle"));
            CHECK(editor.Particles().IsOpen() && editor.Particles().File().filename() == "Smoke.uparticle");
            CHECK(editor.DeleteContent(content / "Effects" / "Smoke.uparticle") && !editor.Particles().IsOpen());

            const fs::path graph = content / "Scripts" / "Door.ugraph";
            CHECK(editor.Blueprints().New(graph));
            CHECK(editor.RenameContent(graph, "Gate.ugraph")); // clean or not, the tab follows
            CHECK(editor.Blueprints().Path() && editor.Blueprints().Path()->filename() == "Gate.ugraph");
            editor.Blueprints().Edit("Add node", [](ScriptGraph& g) { g.AddNode("Debug.Print", {}); });
            CHECK(editor.Blueprints().Dirty());
            const fs::path gate = content / "Scripts" / "Gate.ugraph";
            CHECK(!editor.DeleteContent(gate) && fs::exists(gate) && editor.Status().find("unsaved changes") != std::string::npos);
            CHECK(editor.Blueprints().Save() && editor.DeleteContent(gate) && editor.Blueprints().Count() == 0);
        }

        // Sound paths typed into Blueprint pins (project-root relative, like the player resolves
        // them) follow a rename of the sound.
        {
            fs::create_directories(content / "Audio", ec);
            WriteFile(content / "Audio" / "Beep.wav", std::vector<std::byte>(64));
            ScriptGraph         sfx;
            const std::uint32_t play = sfx.AddNode("Audio.PlaySound", {});
            sfx.FindNode(play)->defaults["Sound"] = std::string("Content/Audio/Beep.wav");
            const fs::path sfxFile = content / "Scripts" / "Sfx.ugraph";
            SaveScriptGraph(sfxFile, sfx);
            CHECK(editor.RenameContent(content / "Audio" / "Beep.wav", "Boop.wav"));
            CHECK(fileText(sfxFile).find("Content/Audio/Boop.wav") != std::string::npos &&
                  fileText(sfxFile).find("Beep.wav") == std::string::npos);
        }

        // Moves are refused while playing (Stop would restore the old paths).
        editor.Play();
        runFrames(2);
        CHECK(!editor.MoveContent(moved, content / "Models" / "Box.glb") && fs::exists(moved));
        editor.Stop();
        runFrames(2);
        editor.NewScene();
        runFrames(2);
    }
    for (ModelHandle h : modelRefs)
        F().assets->Release(h);
    F().context->WaitIdle();
    if (root != real)
        fs::remove(root, ec); // the symlink
    fs::remove_all(real, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_ContentRelocationRepairsEverything)
{
    // Rename / move through the content browser: blueprint pin defaults holding asset paths, outward
    // references of files inside a moved folder (another depth), open documents (their file follows,
    // unsaved edits stay unsaved, Save writes the new place), entities (particle systems), name
    // checks, case-only renames, one undo step that moves the file back and reverts the repairs, and
    // deletes that close clean documents but refuse dirty ones.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      root = fs::temp_directory_path() / std::format("ungine_relocate_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(root, ec);
    const auto templates = ProjectTemplates();
    const auto blank     = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Blank"; });
    CHECK(blank != templates.end());
    if (blank == templates.end())
        return;
    std::optional<Project> project = Project::Create(root / "Game", "RelocateGame", *blank);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = fs::absolute(project->ContentDirectory()).lexically_normal();
    const auto     text    = [](const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    for (const char* folder : {"Textures", "Sounds", "Scripts", "Effects", "Materials", "Pack"})
        fs::create_directories(content / folder, ec);
    const fs::path wood = content / "Textures" / "wood.png";
    WriteFile(wood, SolidPng(120, 80, 40));
    fs::copy_file(fs::path(ENGINE_ASSET_DIR) / "sounds" / "chime.wav", content / "Sounds" / "impact.wav", ec);
    // A blueprint playing a sound by its project-relative path (like the Physics template's ImpactSound).
    const fs::path impact = content / "Scripts" / "Impact.ugraph";
    {
        ScriptGraph         graph;
        const std::uint32_t play = graph.AddNode("Audio.PlaySoundAt", {0.0f, 0.0f}, "world");
        graph.FindNode(play)->defaults["Sound"] = std::string("Content/Sounds/impact.wav");
        SaveScriptGraph(impact, graph);
    }
    const fs::path spark = content / "Effects" / "Spark.uparticle";
    {
        ParticleEffect effect                = MakeDefaultParticleEffect();
        effect.emitters.front().render.texture = PathToUtf8(wood);
        CHECK(SaveParticleEffect(spark, effect));
    }
    const fs::path paint = content / "Materials" / "Paint.umat";
    {
        MaterialGraph graph = MakeDefaultMaterialGraph();
        graph.parameters.push_back({.name = "Grain", .type = MaterialParameterType::Texture, .texture = PathToUtf8(wood)});
        CHECK(SaveMaterialGraph(paint, graph));
    }
    WriteFile(content / "Pack" / "quad.gltf", QuadGltf(0.5f, "../Textures/wood.png")); // outward reference

    Scene                    scene;
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    {
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .project       = &*project,
                       .layoutFile    = {}});
        const Entity fx = scene.CreateEntity("FX");
        ParticleSystem system;
        system.effect = PathToUtf8(spark);
        scene.GetRegistry().Emplace<ParticleSystem>(fx, system);
        const std::uint64_t fxUuid = scene.GetRegistry().Get<Uuid>(fx).value;
        const auto          fxEffect = [&] { return scene.GetRegistry().Get<ParticleSystem>(scene.FindByUuid(fxUuid)).effect; };

        // Names: separators, "..", "." and targets outside Content/ are refused; nothing changes.
        const fs::path sound = content / "Sounds" / "impact.wav";
        for (const char* bad : {"../impact.wav", "sub/impact.wav", "..", ".", "a\\b.wav", "c:x.wav"})
            CHECK(!editor.RenameContent(sound, bad) && fs::exists(sound));
        CHECK(!editor.MoveContent(sound, root / "impact.wav") && fs::exists(sound) && !fs::exists(root / "impact.wav"));
        CHECK(!editor.MoveContent(content / "Pack", content / "Pack" / "Inner"));
        CHECK(!editor.CanUndo());

        // A blueprint pin default holding a project-relative sound path follows a rename.
        CHECK(editor.RenameContent(sound, "hit.wav"));
        CHECK(editor.UndoLabel() == "Rename impact.wav");
        CHECK(LoadScriptGraph(impact).nodes.front().defaults.at("Sound") == ScriptValue(std::string("Content/Sounds/hit.wav")));
        // Undo moves the file back and reverts the repair; Redo does both again.
        CHECK(editor.Undo());
        CHECK(fs::exists(sound) && !fs::exists(content / "Sounds" / "hit.wav"));
        CHECK(LoadScriptGraph(impact).nodes.front().defaults.at("Sound") == ScriptValue(std::string("Content/Sounds/impact.wav")));
        CHECK(editor.Redo());
        CHECK(!fs::exists(sound) && fs::exists(content / "Sounds" / "hit.wav"));
        CHECK(LoadScriptGraph(impact).nodes.front().defaults.at("Sound") == ScriptValue(std::string("Content/Sounds/hit.wav")));

        // A rename reaches entities (particle systems were skipped by the old rename path) and undoes.
        CHECK(editor.RenameContent(spark, "Sparks.uparticle"));
        CHECK(PathFromUtf8(fxEffect()) == content / "Effects" / "Sparks.uparticle");
        CHECK(editor.Undo() && PathFromUtf8(fxEffect()) == spark && fs::exists(spark));
        CHECK(editor.Redo() && PathFromUtf8(fxEffect()) == content / "Effects" / "Sparks.uparticle");
        const fs::path sparks = content / "Effects" / "Sparks.uparticle";

        // A case-only rename (a temporary name on case-insensitive file systems).
        CHECK(editor.RenameContent(wood, "Wood.png"));
        const fs::path woodUpper = content / "Textures" / "Wood.png";
        CHECK(fs::exists(woodUpper));
        CHECK(text(sparks).find("../Textures/Wood.png") != std::string::npos);
        CHECK(text(content / "Pack" / "quad.gltf").find("../Textures/Wood.png") != std::string::npos);

        // A folder moved to another depth: outward references inside it are rebased.
        fs::create_directories(content / "Deep" / "Er", ec);
        CHECK(editor.MoveContent(content / "Pack", content / "Deep" / "Er" / "Pack"));
        CHECK(editor.UndoLabel() == "Move Pack");
        const fs::path movedGltf = content / "Deep" / "Er" / "Pack" / "quad.gltf";
        CHECK(text(movedGltf).find("\"../../../Textures/Wood.png\"") != std::string::npos);
        const ModelHandle quad = F().assets->LoadModel(movedGltf);
        CHECK(F().Pump([&] { return Settled(quad); }) && F().assets->State(quad) == AssetState::Ready);
        if (const Model* model = F().assets->Get(quad); model && !model->textures.empty())
            CHECK(F().Pump([&] { return Settled(model->textures.front()); }) &&
                  F().assets->State(model->textures.front()) == AssetState::Ready); // the texture is found
        F().assets->Release(quad);
        CHECK(editor.Undo() && fs::exists(content / "Pack" / "quad.gltf"));
        CHECK(text(content / "Pack" / "quad.gltf").find("\"../Textures/Wood.png\"") != std::string::npos);
        CHECK(editor.Redo() && fs::exists(movedGltf));

        // Open documents: a dirty particle effect whose folder moves keeps its edits and saves there.
        ParticleEditor& particles = editor.Particles();
        particles.Open(sparks);
        particles.Effect().warmup = 1.5f;
        particles.Commit();
        CHECK(particles.Dirty());
        fs::create_directories(content / "Fx", ec);
        CHECK(editor.MoveContent(content / "Effects", content / "Fx" / "Effects"));
        const fs::path movedSparks = content / "Fx" / "Effects" / "Sparks.uparticle";
        CHECK(particles.File() == movedSparks && particles.Dirty());
        CHECK(PathFromUtf8(particles.Effect().emitters.front().render.texture) == woodUpper);
        CHECK(particles.Save() && !fs::exists(sparks) && LoadParticleEffect(movedSparks).value().warmup == 1.5f);
        CHECK(text(movedSparks).find("../../Textures/Wood.png") != std::string::npos);
        CHECK(PathFromUtf8(fxEffect()) == movedSparks);

        // A dirty material using a texture that is renamed: the edit stays, the reference follows.
        MaterialEditor& material = editor.MaterialWindow();
        material.Open(paint);
        material.Graph().FindParameter("BaseColor")->value = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
        material.Commit();
        CHECK(editor.RenameContent(woodUpper, "Oak.png"));
        const fs::path oak = content / "Textures" / "Oak.png";
        CHECK(material.Dirty() && PathFromUtf8(material.Graph().FindParameter("Grain")->texture) == oak);
        CHECK(material.Save());
        CHECK(PathFromUtf8(LoadMaterialGraph(paint).value().FindParameter("Grain")->texture) == oak);
        CHECK(LoadMaterialGraph(paint).value().FindParameter("BaseColor")->value == glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
        CHECK(editor.Undo() && PathFromUtf8(material.Graph().FindParameter("Grain")->texture) == woodUpper);
        CHECK(editor.Redo());

        // A dirty blueprint: a renamed sound reaches its pin default in memory, Save keeps it.
        ScriptGraphEditor& blueprints = editor.Blueprints();
        CHECK(blueprints.Open(impact));
        blueprints.Edit("Add", [](ScriptGraph& g) { (void)g.AddNode("Debug.Print", {300.0f, 0.0f}); });
        CHECK(blueprints.Dirty());
        CHECK(editor.RenameContent(content / "Sounds" / "hit.wav", "boom.wav"));
        CHECK(blueprints.Dirty() && blueprints.Graph()->nodes.front().defaults.at("Sound") ==
                                        ScriptValue(std::string("Content/Sounds/boom.wav")));

        // Moved files are no changes since saving: their references follow in the scene and in its file.
        const fs::path changesScene = content / "Scenes" / "Changes.scene.json";
        CHECK(editor.SaveScene(changesScene) && editor.ChangesSinceSaving().empty());
        CHECK(editor.RenameContent(movedSparks, "Glow.uparticle") && PathFromUtf8(fxEffect()).filename() == "Glow.uparticle");
        CHECK(editor.ChangesSinceSaving().empty());
        CHECK(editor.MoveContent(changesScene, content / "Changes.scene.json") && editor.ChangesSinceSaving().empty());
        CHECK(editor.Undo() && editor.Undo() && PathFromUtf8(fxEffect()) == movedSparks && editor.ChangesSinceSaving().empty());

        // Delete: a dirty open document refuses, a clean one is closed.
        CHECK(!editor.DeleteContent(content / "Scripts") && fs::exists(impact) && blueprints.Count() == 1);
        CHECK(blueprints.Save());
        CHECK(LoadScriptGraph(impact).nodes.size() == 2);
        CHECK(editor.DeleteContent(content / "Scripts") && !fs::exists(impact) && blueprints.Count() == 0);
        CHECK(editor.Undo() && fs::exists(impact));
        material.Close();
        particles.Close();
    }
    for (ModelHandle h : modelRefs)
        F().assets->Release(h);
    F().context->WaitIdle();
    fs::remove_all(root, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_ContentMovesKeepDocumentsModelsAndNames)
{
    // Content browser regressions: an open document moved together with the files it uses is read
    // again from its new folder (its stored values do not change); moving a model back and forth
    // keeps one keep-alive reference per old model instead of one per undo / redo; redoing a delete
    // closes a document reopened after the undo; names Windows cannot store are refused; terrain
    // files (binary, JSON settings inside) have their layer paths repaired.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      root = fs::temp_directory_path() / std::format("ungine_moves_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(root, ec);
    const auto templates = ProjectTemplates();
    const auto blank     = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Blank"; });
    CHECK(blank != templates.end());
    if (blank == templates.end())
        return;
    std::optional<Project> project = Project::Create(root / "Game", "MovesGame", *blank);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = fs::absolute(project->ContentDirectory()).lexically_normal();
    for (const char* folder : {"Effects", "Models", "Textures", "Terrains", "Moved"})
        fs::create_directories(content / folder, ec);
    WriteFile(content / "Effects" / "fire.png", SolidPng(250, 120, 20));
    const fs::path fire = content / "Effects" / "Fire.uparticle";
    {
        ParticleEffect effect                  = MakeDefaultParticleEffect();
        effect.emitters.front().render.texture = PathToUtf8(content / "Effects" / "fire.png");
        CHECK(SaveParticleEffect(fire, effect));
    }
    const fs::path paint = content / "Effects" / "Paint.umat";
    {
        MaterialGraph graph = MakeDefaultMaterialGraph();
        graph.parameters.push_back(
            {.name = "Grain", .type = MaterialParameterType::Texture, .texture = PathToUtf8(content / "Effects" / "fire.png")});
        CHECK(SaveMaterialGraph(paint, graph));
    }
    fs::copy_file(fs::path(ENGINE_ASSET_DIR) / "models" / "BoxTextured.glb", content / "Models" / "Box.glb", ec);
    WriteFile(content / "Textures" / "grass.png", SolidPng(40, 160, 40));
    const fs::path land = content / "Terrains" / "Land.uterrain";
    TerrainData    terrain = MakeFlatTerrain(17, 16.0f);
    for (std::size_t i = 0; i < terrain.heights.size(); ++i)
        terrain.heights[i] = static_cast<std::uint16_t>(i * 131);
    terrain.layers.front().albedo = PathToUtf8(content / "Textures" / "grass.png");
    CHECK(SaveTerrain(land, terrain));
    const auto text = [](const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };

    Scene                    scene;
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    {
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .project       = &*project,
                       .layoutFile    = {}});

        // Open documents moved together with their texture: the paths follow the folder.
        ParticleEditor& particles = editor.Particles();
        MaterialEditor& material  = editor.MaterialWindow();
        particles.Open(fire);
        material.Open(paint);
        CHECK(editor.MoveContent(content / "Effects", content / "Moved" / "Effects"));
        const fs::path movedTexture = content / "Moved" / "Effects" / "fire.png";
        CHECK(particles.File() == content / "Moved" / "Effects" / "Fire.uparticle");
        CHECK(PathFromUtf8(particles.Effect().emitters.front().render.texture) == movedTexture);
        CHECK(PathFromUtf8(material.Graph().FindParameter("Grain")->texture) == movedTexture);
        particles.Effect().warmup = 2.0f;
        particles.Commit();
        CHECK(particles.Save());
        CHECK(material.Save());
        CHECK(PathFromUtf8(LoadParticleEffect(particles.File()).value().emitters.front().render.texture) == movedTexture);
        CHECK(PathFromUtf8(LoadMaterialGraph(material.File()).value().FindParameter("Grain")->texture) == movedTexture);
        CHECK(text(particles.File()).find("\"fire.png\"") != std::string::npos);
        CHECK(editor.Undo() && particles.File() == fire);
        CHECK(PathFromUtf8(particles.Effect().emitters.front().render.texture) == content / "Effects" / "fire.png");
        material.Close();
        particles.Close();

        // A placed model renamed, then undone / redone: modelRefs stops growing after the first round.
        const ModelHandle box = F().assets->LoadModel(content / "Models" / "Box.glb");
        modelRefs.push_back(box);
        const Entity crate = scene.CreateEntity("Crate");
        scene.GetRegistry().Emplace<MeshRenderer>(crate, MeshRenderer{.model = box, .meshIndex = 0});
        const auto crateFile = [&] {
            return F().assets->Source(scene.GetRegistry().Get<MeshRenderer>(crate).model).file.filename();
        };
        CHECK(editor.RenameContent(content / "Models" / "Box.glb", "Crate.glb") && crateFile() == "Crate.glb");
        CHECK(editor.Undo() && crateFile() == "Box.glb");
        const std::size_t refs = modelRefs.size();
        for (int i = 0; i < 4; ++i) {
            CHECK(editor.Redo() && crateFile() == "Crate.glb");
            CHECK(editor.Undo() && crateFile() == "Box.glb");
            CHECK(modelRefs.size() == refs);
        }
        for (const ModelHandle handle : modelRefs)
            CHECK(F().assets->State(handle) != AssetState::Invalid);

        // Redo of a delete closes a document opened again after the undo (Save would recreate it).
        const fs::path smoke = content / "Effects" / "Smoke.uparticle";
        CHECK(SaveParticleEffect(smoke, MakeDefaultParticleEffect()));
        CHECK(editor.DeleteContent(smoke) && !fs::exists(smoke));
        CHECK(editor.Undo() && fs::exists(smoke));
        particles.Open(smoke);
        CHECK(particles.IsOpen());
        CHECK(editor.Redo());
        CHECK(!particles.IsOpen() && !fs::exists(smoke));
        CHECK(editor.Undo() && fs::exists(smoke)); // the restore still works
        particles.Open(smoke);
        particles.Effect().warmup = 3.0f;
        particles.Commit();
        CHECK(!editor.Redo()); // refused: the edits stay, the file stays, the step stays undone
        CHECK(particles.IsOpen() && fs::exists(smoke) && editor.Status().find("unsaved changes") != std::string::npos);
        particles.Close();

        // Names every platform can store.
        for (const char* bad : {"con", "CON.txt", "nul.wav", "Aux .png", "com1", "LPT9.ugraph", "name.", "name ", "a<b", "a|b",
                                "what?", "star*", "quote\"", ""})
            CHECK(!ContentNameProblem(bad).empty());
        for (const char* good : {"console.txt", "com10.wav", "COM0", "lpt", "a.b.c", " lead", "nulls.png", "Con-1.txt"})
            CHECK(ContentNameProblem(good).empty());
        const fs::path grass = content / "Textures" / "grass.png";
        for (const char* bad : {"con.png", "grass.png.", "LPT1"})
            CHECK(!editor.RenameContent(grass, bad) && fs::exists(grass));

        // Terrain layer textures follow a rename and a move of the terrain; the payload stays.
        CHECK(editor.RenameContent(grass, "turf.png"));
        const auto loaded = LoadTerrain(land);
        CHECK(loaded && PathFromUtf8(loaded->layers.front().albedo) == content / "Textures" / "turf.png");
        CHECK(loaded && loaded->heights == terrain.heights);
        fs::create_directories(content / "Deep", ec);
        CHECK(editor.MoveContent(content / "Terrains", content / "Deep" / "Terrains"));
        const fs::path deepLand = content / "Deep" / "Terrains" / "Land.uterrain";
        const auto     settings = TerrainFileSettings(Vfs::Read(deepLand).value_or(std::vector<std::byte>{}));
        CHECK(settings && settings->find("\"../../Textures/turf.png\"") != std::string::npos);
        CHECK(editor.Undo() && editor.Undo());
        const auto restored = LoadTerrain(land);
        CHECK(restored && PathFromUtf8(restored->layers.front().albedo) == grass && restored->heights == terrain.heights);

        // A terrain with unsaved edits follows a move of its folder and of its texture: the edits
        // stay unsaved and go to the new file; a delete is refused while they exist.
        TerrainStore& store  = TerrainStore::Instance();
        const Entity  ground = editor.PlaceTerrain(land, glm::vec3(0.0f));
        const auto    stored = [&] { return scene.GetRegistry().Get<Terrain>(ground).data; };
        CHECK(ground != NullEntity && store.Get(stored()) != nullptr);
        if (const auto live = store.Get(stored())) {
            live->heights.front() = 4321;
            store.MarkDirty(stored(), TerrainChangeHeights);
        }
        CHECK(!editor.DeleteContent(land) && fs::exists(land) && editor.Status().find("unsaved changes") != std::string::npos);
        CHECK(editor.MoveContent(content / "Terrains", content / "Deep" / "Terrains") && editor.RenameContent(grass, "turf.png"));
        CHECK(PathFromUtf8(stored()) == deepLand && store.Dirty(stored()));
        CHECK(store.Get(stored()) && store.Get(stored())->heights.front() == 4321);
        CHECK(store.Get(stored()) && PathFromUtf8(store.Get(stored())->layers.front().albedo) == content / "Textures" / "turf.png");
        CHECK(LoadTerrain(deepLand).value().heights.front() == 0); // still unsaved
        CHECK(store.Save(stored()));
        CHECK(LoadTerrain(deepLand).value().heights.front() == 4321);
        CHECK(PathFromUtf8(LoadTerrain(deepLand).value().layers.front().albedo) == content / "Textures" / "turf.png");
        CHECK(editor.Undo() && editor.Undo() && PathFromUtf8(stored()) == land);
        CHECK(LoadTerrain(land).value().heights.front() == 4321);
        CHECK(store.Get(stored()) && PathFromUtf8(store.Get(stored())->layers.front().albedo) == grass);
        editor.NewScene();
    }
    for (ModelHandle h : modelRefs)
        F().assets->Release(h);
    F().context->WaitIdle();
    fs::remove_all(root, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_MoveContentPathKeepsDataOnErrors)
{
    // Trash moves: a rename that fails for another reason than a different volume (here: the target
    // is a non-empty folder) leaves both sides alone instead of copying into the target and deleting
    // the source.
    const fs::path  dir = fs::temp_directory_path() / std::format("ungine_movepath_{}", std::random_device{}());
    std::error_code ec;
    fs::create_directories(dir / "from", ec);
    fs::create_directories(dir / "to", ec);
    WriteFile(dir / "from" / "a.txt", std::string_view("a"));
    WriteFile(dir / "to" / "b.txt", std::string_view("b"));
    CHECK(!MoveContentPath(dir / "from", dir / "to", ec) && ec);
    CHECK(fs::exists(dir / "from" / "a.txt") && !fs::exists(dir / "to" / "a.txt") && fs::exists(dir / "to" / "b.txt"));
    // An existing empty folder is no target either (a POSIX rename would silently replace it).
    fs::create_directories(dir / "empty", ec);
    CHECK(!MoveContentPath(dir / "from", dir / "empty", ec) && ec && fs::exists(dir / "from" / "a.txt") &&
          fs::is_empty(dir / "empty"));
    // A plain move works (and creates the parent folders).
    CHECK(MoveContentPath(dir / "from", dir / "x" / "y" / "from", ec) && fs::exists(dir / "x" / "y" / "from" / "a.txt"));
    // Across volumes (when the temp folder and /dev/shm differ): copy + remove.
    const fs::path shm = "/dev/shm";
    if (fs::is_directory(shm, ec)) {
        const fs::path other = shm / std::format("ungine_movepath_{}", std::random_device{}());
        CHECK(MoveContentPath(dir / "x" / "y" / "from", other, ec));
        CHECK(fs::exists(other / "a.txt") && !fs::exists(dir / "x" / "y" / "from"));
        fs::remove_all(other, ec);
    }
    fs::remove_all(dir, ec);
}

TEST_CASE(Editor_AssetWindowsUndoAndFollowMoves)
{
    // The small asset windows (sound cue, physics material, Blueprint types): deleting a variant,
    // value or field is undoable; unsaved edits survive moves and are never dropped by opening
    // another file; a delete is refused while they exist and closes the window afterwards.
    const fs::path  root = fs::temp_directory_path() / std::format("ungine_assetwindows_{}", std::random_device{}());
    std::error_code ec;
    fs::create_directories(root, ec);
    const auto templates = ProjectTemplates();
    const auto blank     = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Blank"; });
    CHECK(blank != templates.end());
    if (blank == templates.end())
        return;
    std::optional<Project> project = Project::Create(root / "Game", "WindowsGame", *blank);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = fs::absolute(project->ContentDirectory()).lexically_normal();
    for (const char* folder : {"Audio", "Types", "Moved"})
        fs::create_directories(content / folder, ec);
    const fs::path blip = content / "Audio" / "Blip.ucue", other = content / "Audio" / "Other.ucue";
    WriteWav(content / "Audio" / "low.wav", MakeTone(300.0f, 0.1f, 22050, 0.5f));
    WriteWav(content / "Audio" / "high.wav", MakeTone(900.0f, 0.1f, 22050, 0.5f));
    SoundCue cue;
    cue.variants = {{.sound = PathToUtf8(content / "Audio" / "low.wav")}, {.sound = PathToUtf8(content / "Audio" / "high.wav")}};
    CHECK(SaveSoundCue(blip, cue) && SaveSoundCue(other, cue));
    const fs::path felt = content / "Audio" / "Felt.uphysmat", color = content / "Types" / "Color.uenum",
                   item = content / "Types" / "Item.ustruct";
    CHECK(SavePhysicsMaterial(felt, {.surface = "Felt"}));
    ScriptRegistry::SaveEnumFile(color, {.name = "Color", .values = {"Red", "Green", "Blue"}, .file = {}});
    ScriptRegistry::SaveStructFile(item, {.name = "Item", .fields = {{"Count", PinType::Int, 3}, {"Price", PinType::Float, 2.5f}}, .file = {}});

    Scene                    scene;
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    {
        Editor     editor({.window        = *F().window,
                           .renderer      = *F().renderer,
                           .scene         = scene,
                           .assets        = *F().assets,
                           .sceneRenderer = sceneRenderer,
                           .camera        = camera,
                           .modelRefs     = modelRefs,
                           .project       = &*project,
                           .layoutFile    = {}});
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame, 0.5f);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        auto& sound = editor.SoundCueWindow();
        editor.OpenAsset(blip);
        CHECK(sound.IsOpen() && !sound.Dirty() && !sound.CanUndo());
        sound.state.variants.erase(sound.state.variants.begin()); // the window's "x"
        runFrames(2);                                             // it commits the step itself
        CHECK(sound.Dirty() && sound.CanUndo());
        CHECK(sound.Undo() && sound.state == cue && !sound.Dirty());
        CHECK(sound.Redo() && sound.state.variants.size() == 1);
        editor.OpenAsset(other); // keeps the edits
        CHECK(sound.File() == blip && sound.state.variants.size() == 1 && editor.Status().starts_with("Save or revert Blip.ucue"));
        CHECK(!editor.DeleteContent(blip) && fs::exists(blip));

        // The folder moves: file, variants and every undo state follow; nothing is saved by it.
        const fs::path moved = content / "Moved" / "Audio";
        CHECK(editor.MoveContent(content / "Audio", moved));
        CHECK(sound.File() == moved / "Blip.ucue" && sound.Dirty());
        CHECK(PathFromUtf8(sound.state.variants.front().sound) == moved / "high.wav");
        CHECK(sound.Undo() && PathFromUtf8(sound.state.variants.front().sound) == moved / "low.wav" && !sound.Dirty());
        CHECK(sound.Redo() && editor.SaveAll() && !sound.Dirty());
        CHECK(LoadSoundCue(moved / "Blip.ucue").value().variants.size() == 1 && !fs::exists(blip));
        CHECK(editor.DeleteContent(moved / "Blip.ucue") && !sound.IsOpen());
        runFrames(2);
        CHECK(editor.SaveAll() && !fs::exists(moved / "Blip.ucue")); // nothing writes it back

        auto& material = editor.PhysicsMaterialWindow();
        editor.OpenAsset(moved / "Felt.uphysmat");
        material.state.friction = 0.9f;
        runFrames(2);
        material.Revert();
        CHECK(!material.Dirty() && material.Undo() && material.state.friction == 0.9f);
        CHECK(editor.SaveAll() && LoadPhysicsMaterial(moved / "Felt.uphysmat").value().friction == 0.9f);

        auto& type = editor.BlueprintTypeWindow();
        editor.OpenAsset(color);
        std::get<ScriptEnum>(type.state).values.erase(std::get<ScriptEnum>(type.state).values.begin());
        runFrames(2);
        CHECK(type.Dirty() && type.Undo() && !type.Dirty() && std::get<ScriptEnum>(type.state).values.size() == 3);
        editor.OpenAsset(item);
        std::get<ScriptStructDef>(type.state).fields.pop_back();
        runFrames(2);
        CHECK(type.Dirty() && editor.RenameContent(item, "Loot.ustruct") && type.File() == content / "Types" / "Loot.ustruct");
        CHECK(type.Undo() && !type.Dirty());
        const auto& fields = std::get<ScriptStructDef>(type.state).fields;
        CHECK(fields.size() == 2 && ValuesEqual(fields.back().value, ScriptValue(2.5f)));
    }
    F().context->WaitIdle();
    fs::remove_all(root, ec);
}

TEST_CASE(Editor_DocumentWindowsOwnTheirShortcuts)
{
    // Ctrl+Z in a focused material window undoes the material edit only: the scene's undo step
    // (here: the material assignment) stays.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_shortcuts_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    const fs::path file = dir / "Paint.umat";
    CHECK(SaveMaterialGraph(file, MakeDefaultMaterialGraph()));
    int width = 0, height = 0;
    glfwGetWindowSize(F().window->Native(), &width, &height);
    glfwSetWindowSize(F().window->Native(), 1280, 800);

    Scene                    scene;
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    {
        Editor     editor({.window        = *F().window,
                           .renderer      = *F().renderer,
                           .scene         = scene,
                           .assets        = *F().assets,
                           .sceneRenderer = sceneRenderer,
                           .camera        = camera,
                           .modelRefs     = modelRefs,
                           .layoutFile    = {}});
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame, 0.5f);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
        modelRefs.push_back(box);
        CHECK(F().Pump([&] { return Settled(box); }));
        const Entity e = scene.CreateEntity("Box");
        scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = box});
        runFrames(2);
        CHECK(editor.AssignMaterial(e, file)); // the scene's undo step
        MaterialEditor& material = editor.MaterialWindow();
        material.Open(file);
        runFrames(6);
        const glm::vec4 canvas = material.CanvasRect();
        CHECK(canvas.z > 100.0f && canvas.w > 100.0f);
        const glm::vec2 inside(canvas.x + canvas.z * 0.85f, canvas.y + canvas.w * 0.15f);
        for (int i = 0; i < 2; ++i) { // under Xvfb the pointer reaches ImGui a frame later
            editor.SimulateMouse(inside);
            runFrames(1);
        }
        editor.SimulateMouse(inside, 0, true);
        runFrames(1);
        editor.SimulateMouse(inside, 0, false);
        runFrames(2);
        CHECK(material.Focused());
        material.Graph().FindParameter("BaseColor")->value = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        material.Commit();
        CHECK(material.Dirty());
        editor.SimulateKey("Ctrl", true);
        editor.SimulateKey("Z", true);
        runFrames(1);
        editor.SimulateKey("Z", false);
        editor.SimulateKey("Ctrl", false);
        runFrames(2);
        CHECK(!material.Dirty());                                  // the window's own undo
        CHECK(scene.GetRegistry().Has<MaterialOverrides>(e));      // the scene's step is untouched
        CHECK(editor.CanUndo());
        material.Close();
        runFrames(2);
    }
    glfwSetWindowSize(F().window->Native(), width, height);
    for (ModelHandle h : modelRefs)
        F().assets->Release(h);
    F().context->WaitIdle();
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(GameSystems_WiringAndTeardown)
{
    // One owner builds physics, audio, scripts, streaming, particles, navigation and animation,
    // hands the particles to the scene renderer and takes everything back in reverse order. The
    // scene keeps every system busy when the systems go (still playing): a looping audio source,
    // the Fox with an animation graph, a particle effect, a script waiting in a Delay and a
    // navigation agent driving a character controller (navigation stops it in the physics when
    // it goes, so physics must outlive it).
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir          = fs::temp_directory_path() / std::format("ungine_gamesystems_{}", std::random_device{}());
    fs::create_directories(dir);
    WriteWav(dir / "hum.wav", MakeTone(220.0f, 0.5f, 22050, 0.3f));
    const auto soundsBefore = F().assets->Sounds().size(), texturesBefore = F().assets->Textures().size();
    const ModelHandle fox = F().assets->LoadModel(fs::path(ENGINE_ASSET_DIR) / "models" / "Fox.glb");
    CHECK(F().Pump([&] { return Settled(fox); }));
    const Model* foxModel = F().assets->Get(fox);
    CHECK(foxModel != nullptr);
    if (!foxModel) {
        F().assets->Release(fox);
        return;
    }

    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    AudioEngine   engine(AudioEngineDesc{.device = false});
    Scene         scene;
    Registry&     r = scene.GetRegistry();
    const Entity  ground = scene.CreateEntity("Ground");
    scene.EditTransform(ground).position = {0.0f, -0.5f, 0.0f};
    r.Emplace<Collider>(ground, Collider{.shape = ColliderShape::Box, .halfExtents = {10.0f, 0.5f, 10.0f}});
    r.Emplace<RigidBody>(ground, RigidBody{.type = BodyType::Static});
    r.Emplace<NavMeshBounds>(scene.CreateEntity("Bounds"), NavMeshBounds{.halfExtents = {12.0f, 4.0f, 12.0f}});
    const Entity walker = scene.CreateEntity("Walker");
    scene.EditTransform(walker).position = {-5.0f, 0.0f, 0.0f};
    r.Emplace<CharacterController>(walker, CharacterController{.radius = 0.3f, .height = 1.8f});
    r.Emplace<NavAgent>(walker);
    const Entity speaker = scene.CreateEntity("Speaker");
    r.Emplace<AudioSource>(speaker, AudioSource{.sound = PathToUtf8(dir / "hum.wav"), .loop = true, .spatial = false});
    const Entity foxRoot = InstantiateModel(scene, fox, *foxModel);
    scene.EditTransform(foxRoot).scale = glm::vec3(0.01f);
    r.Emplace<AnimationController>(
        foxRoot, AnimationController{.graph = PathToUtf8(TemplateDirectory() / "Physics" / "Content" / "Animations" / "Fox.uanim")});
    const Entity sparks = scene.CreateEntity("Sparks");
    r.Emplace<ParticleSystem>(
        sparks, ParticleSystem{.effect = PathToUtf8(TemplateDirectory() / "Physics" / "Content" / "Effects" / "SparkFountain.uparticle")});
    ScriptGraph         waiter;
    const std::uint32_t begin = waiter.AddNode("Event.BeginPlay", {0.0f, 0.0f});
    const std::uint32_t delay = waiter.AddNode("Flow.Delay", {200.0f, 0.0f});
    CHECK(waiter.Connect(begin, "Out", delay, "In").empty());
    waiter.FindNode(delay)->defaults["Duration"] = 100.0f;
    r.Emplace<ScriptComponent>(scene.CreateEntity("Waiter"), ScriptComponent{"waiter.ugraph"});
    scene.UpdateTransforms();
    {
        GameSystems systems({.jobs = *F().jobs, .events = F().events, .assets = *F().assets, .audio = engine,
                             .sceneRenderer = &sceneRenderer});
        CHECK(sceneRenderer.particles == &systems.Particles());
        systems.Scripts().Provide("waiter.ugraph", waiter);
        systems.Physics().Sync(scene);
        systems.Navigation().Build(scene);
        systems.Audio().Begin(scene);
        systems.Scripts().Begin(scene);
        const auto busy = [&] {
            return systems.Audio().Stats().playing == 1 && systems.Animation().Stats().instances == 1 &&
                   systems.Particles().Stats().instances == 1 && systems.Navigation().Stats().agents == 1 &&
                   systems.Scripts().Stats().waiting == 1 && engine.Stats().voices == 1;
        };
        bool moving = false;
        CHECK(F().Pump([&] {
            constexpr float dt = 1.0f / 60.0f;
            systems.Scripts().Update(scene, dt);
            systems.Animation().Update(scene, dt);
            systems.Particles().Update(scene, dt);
            systems.Navigation().Update(scene, dt);
            systems.Streamer().Update(scene, glm::vec3(0.0f));
            systems.Physics().Step(scene, dt);
            systems.Audio().Update(scene, dt);
            engine.Update();
            if (!moving && systems.Navigation().Stats().tiles > 0) {
                systems.Navigation().MoveTo(walker, {5.0f, 0.0f, 0.0f});
                moving = true;
            }
            return moving && busy();
        }, 600));
        CHECK(busy());
    } // still playing: every system stops what it runs on its way out
    CHECK(sceneRenderer.particles == nullptr);
    engine.Update();
    CHECK(engine.Stats().voices == 0);
    F().Pump([] { return false; }, 3); // releases take effect in the asset manager's update
    CHECK(F().assets->Sounds().size() == soundsBefore && F().assets->Textures().size() <= texturesBefore + foxModel->textures.size());
    scene.Clear();
    F().assets->Release(fox);
    F().context->WaitIdle();
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// A system constructor that throws part-way: what was built is torn down in reverse order and
// the scene renderer never points to particles that are gone.
TEST_CASE(GameSystems_ConstructorFailureLeavesNothingDangling)
{
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    AudioEngine   engine(AudioEngineDesc{.device = false});
    for (std::uint32_t failAfter = 1; failAfter <= 7; ++failAfter) {
        bool threw = false;
        try {
            GameSystems systems({.jobs = *F().jobs, .events = F().events, .assets = *F().assets, .audio = engine,
                                 .sceneRenderer = &sceneRenderer, .failAfterForTesting = failAfter});
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw && sceneRenderer.particles == nullptr);
    }
    GameSystems systems({.jobs = *F().jobs, .events = F().events, .assets = *F().assets, .audio = engine,
                         .sceneRenderer = &sceneRenderer});
    CHECK(sceneRenderer.particles == &systems.Particles());
}

TEST_CASE(Asset_LifecycleStress)
{
    // Random loads, releases (also while scene entities still use the handle), reloads, retries,
    // texture rewrites and frames in between: nothing may crash, leak or upset the validation layer,
    // and once everything is released the asset lists are back where they started.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_asset_stress_{}", std::random_device{}());
    fs::create_directories(dir);
    WriteFile(dir / "tex.png", SolidPng(255, 0, 0));
    WriteFile(dir / "quad.gltf", QuadGltf(0.5f, "tex.png"));
    const auto modelsBefore = F().assets->Models().size(), texturesBefore = F().assets->Textures().size(),
               soundsBefore = F().assets->Sounds().size();
    const std::vector<fs::path> modelFiles{kBox, kSpheres, dir / "quad.gltf", dir / "missing.glb"};

    Scene                      scene;
    SceneRenderer              renderer(*F().renderer, *F().context, *F().assets);
    std::vector<ModelHandle>   models;
    std::vector<TextureHandle> textures;
    std::vector<SoundHandle>   sounds;
    std::mt19937               rng(42);
    const auto                 index = [&](std::size_t size) { return std::uniform_int_distribution<std::size_t>(0, size - 1)(rng); };
    const auto take = [&](auto& handles) {
        const std::size_t i = index(handles.size());
        const auto        h = handles[i];
        handles.erase(handles.begin() + static_cast<std::ptrdiff_t>(i));
        return h;
    };
    const CameraData camera = FrontCamera(4.0f);
    for (int step = 0; step < 300; ++step) {
        const int op = std::uniform_int_distribution<int>(0, 99)(rng);
        if (op < 25) {
            const ModelHandle h = F().assets->LoadModel(modelFiles[index(modelFiles.size())]);
            models.push_back(h);
            const Entity e = scene.CreateEntity("Mesh");
            scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = h, .meshIndex = 0});
            scene.EditTransform(e).position = glm::vec3(static_cast<float>(step % 5) - 2.0f, 0.0f, 0.0f);
        } else if (op < 35) {
            models.push_back(F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 0.5f + 0.1f * static_cast<float>(step % 3)}));
        } else if (op < 55 && !models.empty()) {
            F().assets->Release(take(models)); // entities may still reference it: they draw nothing
        } else if (op < 63 && !models.empty()) {
            (void)F().assets->Reload(models[index(models.size())]); // reload or retry
        } else if (op < 70) {
            textures.push_back(F().assets->LoadTexture(dir / "tex.png", TextureKind::Color));
        } else if (op < 76 && !textures.empty()) {
            F().assets->Release(take(textures));
        } else if (op < 80) {
            WriteFile(dir / "tex.png", SolidPng(static_cast<std::uint8_t>(step), 128, 0), step);
            if (!textures.empty())
                (void)F().assets->Reload(textures[index(textures.size())]);
        } else if (op < 85) {
            sounds.push_back(F().assets->LoadSound(fs::path(ENGINE_ASSET_DIR) / "sounds" / "chime.wav"));
        } else if (op < 88 && !sounds.empty()) {
            F().assets->Release(take(sounds));
        } else if (op < 92) {
            std::vector<Entity> meshes;
            scene.GetRegistry().ViewOf<MeshRenderer>().Each([&](Entity e, const MeshRenderer&) { meshes.push_back(e); });
            if (!meshes.empty())
                scene.DestroyEntity(meshes[index(meshes.size())]);
        }
        scene.UpdateTransforms();
        F().window->PollEvents();
        F().events.Flush();
        F().assets->Update();
        if (step % 3 == 0)
            (void)RenderImage(renderer, scene, camera, 1);
    }
    scene.Clear();
    for (ModelHandle h : models)
        F().assets->Release(h);
    for (TextureHandle h : textures)
        F().assets->Release(h);
    for (SoundHandle h : sounds)
        F().assets->Release(h);
    (void)RenderImage(renderer, scene, camera, 2);
    CHECK(F().Pump([&] {
        return F().assets->Models().size() == modelsBefore && F().assets->Textures().size() == texturesBefore &&
               F().assets->Sounds().size() == soundsBefore;
    }, 600));
    std::printf("    models %zu/%zu, textures %zu/%zu, sounds %zu/%zu\n", F().assets->Models().size(), modelsBefore,
                F().assets->Textures().size(), texturesBefore, F().assets->Sounds().size(), soundsBefore);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

namespace {
Entity FindNamed(Scene& scene, std::string_view name)
{
    Entity found = NullEntity;
    scene.GetRegistry().ViewOf<Name>().Each([&](Entity e, Name& n) {
        if (n.value == name)
            found = e;
    });
    return found;
}

std::string ReadText(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Level file with one entity `name` drawing `model` (the handle stays with the caller).
void WriteModelLevel(const fs::path& file, const char* name, ModelHandle model, const std::string& script = {})
{
    Scene        level;
    const Entity e = level.CreateEntity(name);
    level.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = model, .meshIndex = 0});
    if (!script.empty())
        level.GetRegistry().Emplace<ScriptComponent>(e, script);
    SaveSceneFile(file, level, *F().assets);
}
} // namespace

TEST_CASE(Streaming_SubLevelModelsAndRendering)
{
    // A streamed sub-level with a model: prepared and its model loaded in the background, its
    // entities created only once the model is ready (no pop-in), drawn, and on unload its model
    // is released again. A missing level fails with an event.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_stream_gpu_{}", std::random_device{}());
    fs::create_directories(dir);
    const std::size_t modelsBefore = F().assets->Models().size();
    {
        const ModelHandle box = F().assets->LoadModel(kBox);
        WriteModelLevel(dir / "Sub.scene.json", "LevelBox", box);
        F().assets->Release(box);
    }
    CHECK(F().Pump([&] { return F().assets->Models().size() == modelsBefore; }, 600));

    Scene                           scene;
    SceneRenderer                   renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled = false; // compares frames: TAA jitter differs per frame
    const CameraData                camera = FrontCamera(4.0f);
    const std::vector<std::uint8_t> empty  = RenderImage(renderer, scene, camera, 3);
    LevelStreamer                   streamer(*F().jobs, F().assets.get(), &F().events);
    std::vector<LevelStreamedEvent> events;
    Subscription sub = F().events.Subscribe<LevelStreamedEvent>([&](const LevelStreamedEvent& e) { events.push_back(e); });

    const fs::path level = dir / "Sub.scene.json";
    streamer.Load(level);
    bool readyWhenCreated = false;
    CHECK(F().Pump([&] {
        streamer.Update(scene);
        const Entity e = FindNamed(scene, "LevelBox");
        if (e == NullEntity)
            return false;
        readyWhenCreated = F().assets->State(scene.GetRegistry().Get<MeshRenderer>(e).model) == AssetState::Ready;
        return true;
    }, 3000));
    CHECK(readyWhenCreated);
    CHECK(streamer.IsLoaded(level) && !streamer.Busy());
    CHECK(scene.GetRegistry().Has<StreamedLevel>(FindNamed(scene, "LevelBox")));
    CHECK(events.size() == 1 && events[0].loaded && !events[0].failed);
    CHECK(F().assets->Models().size() == modelsBefore + 1);
    const std::vector<std::uint8_t> loaded = RenderImage(renderer, scene, camera, 3);
    CHECK(DifferentPixels(loaded, empty) > 500);

    streamer.Unload(level);
    streamer.Update(scene);
    CHECK(FindNamed(scene, "LevelBox") == NullEntity && streamer.State(level) == LevelState::Unloaded);
    CHECK(events.size() == 2 && !events[1].loaded && !events[1].failed);
    const std::vector<std::uint8_t> unloaded = RenderImage(renderer, scene, camera, 3);
    std::printf("    loaded %zu, unloaded %zu different pixels\n", DifferentPixels(loaded, empty), DifferentPixels(unloaded, empty));
    CHECK(DifferentPixels(unloaded, empty) < 50);
    CHECK(F().Pump([&] { return F().assets->Models().size() == modelsBefore; }, 600));

    const fs::path missing = dir / "Missing.scene.json";
    streamer.Load(missing);
    CHECK(F().Pump([&] {
        streamer.Update(scene);
        return streamer.State(missing) == LevelState::Failed;
    }, 600));
    CHECK(events.size() == 3 && events[2].failed && !events[2].error.empty());
    streamer.Reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_LevelStreamingPreviewAndPlay)
{
    // Editor: in edit mode volumes do not stream; a preview from the Levels panel is read-only (no
    // duplicate / delete, no undo step) and not saved. While playing, the volume streams the level
    // around the camera with BeginPlay / EndPlay of its scripts; Stop removes it.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_stream_editor_{}", std::random_device{}());
    fs::create_directories(dir);
    ScriptRegistry::Clear();
    const std::size_t modelsBefore = F().assets->Models().size();

    ScriptGraph graph;
    const auto  print = [&](const char* text) {
        const std::uint32_t n = graph.AddNode("Debug.Print", {});
        graph.FindNode(n)->defaults["Text"] = std::string(text);
        return n;
    };
    CHECK(graph.Connect(graph.AddNode("Event.BeginPlay", {}), "Out", print("sub begin"), "In").empty());
    CHECK(graph.Connect(graph.AddNode("Event.EndPlay", {}), "Out", print("sub end"), "In").empty());
    SaveScriptGraph(dir / "Sub.ugraph", graph);
    const fs::path level = dir / "Sub.scene.json";
    {
        const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
        WriteModelLevel(level, "SubBox", box, PathToUtf8(dir / "Sub.ugraph"));
        F().assets->Release(box);
        Scene        mainScene;
        const Entity volume = mainScene.CreateEntity("Volume");
        mainScene.GetRegistry().Emplace<LevelStreamingVolume>(
            volume, LevelStreamingVolume{.level = PathToUtf8(level), .halfExtents = glm::vec3(5.0f), .unloadMargin = 2.0f});
        SaveSceneFile(dir / "Main.scene.json", mainScene, *F().assets);
    }

    Scene         scene;
    ScriptSystem  scripts(F().events, nullptr, nullptr, F().assets.get());
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera camera;
    camera.position = glm::vec3(0.0f, 1.0f, 3.0f); // inside the volume
    std::vector<ModelHandle> modelRefs;
    LevelStreamer            streamer(*F().jobs, F().assets.get(), &F().events);
    // Wired like GameSystems does (the editor leaves that to the owner).
    streamer.SetUnloadHook([&](Scene& s, std::span<const Entity> roots) { scripts.EndPlayFor(s, roots); });
    scripts.SetLevelStreamer(&streamer);
    {
        Editor     editor({.window        = *F().window,
                           .renderer      = *F().renderer,
                           .scene         = scene,
                           .assets        = *F().assets,
                           .sceneRenderer = sceneRenderer,
                           .camera        = camera,
                           .modelRefs     = modelRefs,
                           .scripts       = &scripts,
                           .streaming     = &streamer,
                           .layoutFile    = {}});
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame, 0.5f);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        const auto runUntil = [&](const std::function<bool()>& done) {
            for (int i = 0; i < 1200; ++i) {
                if (done())
                    return true;
                runFrames(1);
            }
            return done();
        };
        const auto printed = [&](std::string_view text) {
            return std::ranges::count_if(scripts.Messages(), [&](const ScriptMessage& m) { return m.text == text; });
        };

        CHECK(editor.OpenScene(dir / "Main.scene.json"));
        runFrames(20);
        CHECK(!streamer.IsLoaded(level)); // edit mode: volumes do not stream
        const std::size_t entities = scene.GetRegistry().AliveCount();

        // Preview (Levels panel / inspector): read-only, not saved, no undo step, no scripts.
        streamer.Load(level);
        CHECK(runUntil([&] { return streamer.IsLoaded(level); }));
        const Entity preview = FindNamed(scene, "SubBox");
        CHECK(preview != NullEntity && editor.IsStreamed(preview) && !editor.IsStreamed(FindNamed(scene, "Volume")));
        CHECK(!editor.CanUndo() && !editor.HasUnsavedChanges());
        editor.Select(preview);
        editor.DuplicateSelection();
        editor.DeleteSelection();
        runFrames(2);
        CHECK(FindNamed(scene, "SubBox") == preview && scene.GetRegistry().AliveCount() == entities + 1);
        editor.ToggleSelection(FindNamed(scene, "Volume")); // mixed selection: only the scene's entity goes
        editor.DeleteSelection();
        runFrames(2);
        CHECK(FindNamed(scene, "Volume") == NullEntity && FindNamed(scene, "SubBox") == preview);
        editor.Undo();
        runFrames(2);
        CHECK(FindNamed(scene, "Volume") != NullEntity && !editor.CanUndo());
        CHECK(editor.SaveScene(dir / "Saved.scene.json"));
        const std::string saved = ReadText(dir / "Saved.scene.json");
        CHECK(saved.find("SubBox") == std::string::npos && saved.find("Volume") != std::string::npos &&
              saved.find("Sub.scene.json") != std::string::npos);
        streamer.UnloadAll(scene);
        CHECK(FindNamed(scene, "SubBox") == NullEntity && scene.GetRegistry().AliveCount() == entities);
        CHECK(printed("sub begin") == 0 && printed("sub end") == 0);

        // Play: the volume streams around the camera, scripts begin and end with the level.
        editor.Play();
        CHECK(runUntil([&] { return streamer.IsLoaded(level) && printed("sub begin") == 1; }));
        camera.position = glm::vec3(0.0f, 1.0f, 6.0f); // outside the box, inside the unload margin: stays
        runFrames(5);
        CHECK(streamer.IsLoaded(level));
        camera.position = glm::vec3(0.0f, 1.0f, 40.0f);
        CHECK(runUntil([&] { return !streamer.IsLoaded(level) && printed("sub end") == 1; }));
        CHECK(FindNamed(scene, "SubBox") == NullEntity);
        camera.position = glm::vec3(0.0f, 1.0f, 3.0f);
        CHECK(runUntil([&] { return streamer.IsLoaded(level) && printed("sub begin") == 2; }));
        editor.Stop();
        runFrames(3);
        CHECK(!streamer.IsLoaded(level) && FindNamed(scene, "SubBox") == NullEntity && FindNamed(scene, "Volume") != NullEntity);
        CHECK(scene.GetRegistry().AliveCount() == entities);
    }
    scripts.SetLevelStreamer(nullptr);
    streamer.SetUnloadHook({});
    scene.Clear();
    for (ModelHandle h : modelRefs)
        F().assets->Release(h);
    CHECK(F().Pump([&] { return F().assets->Models().size() == modelsBefore; }, 600));
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Streaming_LevelLoaderSwitch)
{
    // Open Level with a loading screen: the next level is prepared and its models loaded in the
    // background (progress rises to 1), then created in one step; cancelling releases the models,
    // a missing file fails.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_loader_{}", std::random_device{}());
    fs::create_directories(dir);
    const std::size_t modelsBefore = F().assets->Models().size();
    const fs::path    next         = dir / "Next.scene.json";
    {
        const ModelHandle box = F().assets->LoadModel(kBox);
        WriteModelLevel(next, "NextBox", box);
        F().assets->Release(box);
    }

    LevelLoader loader(*F().jobs, F().assets.get());
    CHECK(loader.Begin(next));
    CHECK(!loader.Begin(next)); // busy
    float last = 0.0f;
    bool  rising = true;
    CHECK(F().Pump([&] {
        loader.Update();
        const float p = loader.Progress();
        rising        = rising && p >= last;
        last          = p;
        return loader.State() == LevelState::Ready;
    }, 3000));
    CHECK(rising && last == 1.0f);
    std::optional<LevelLoader::Result> result = loader.Take();
    CHECK(result.has_value() && loader.State() == LevelState::Unloaded && result->models.size() == 1);
    for (const auto& [key, handle] : result->models)
        CHECK(F().assets->State(handle) == AssetState::Ready);

    Scene                     scene;
    SceneRenderer             renderer(*F().renderer, *F().context, *F().assets);
    const CameraData          camera = FrontCamera(4.0f);
    const std::vector<Entity> roots  = InstantiatePreparedScene(*result->scene, scene, F().assets.get(), result->models);
    CHECK(roots.size() == 1 && FindNamed(scene, "NextBox") == roots[0]);
    scene.UpdateTransforms();
    const std::vector<std::uint8_t> image = RenderImage(renderer, scene, camera, 3);
    scene.Clear();
    CHECK(DifferentPixels(image, RenderImage(renderer, scene, camera, 3)) > 500);
    for (const auto& [key, handle] : result->models)
        F().assets->Release(handle);

    CHECK(loader.Begin(next));
    loader.Update();
    loader.Cancel();
    CHECK(loader.State() == LevelState::Unloaded && !loader.Take());
    CHECK(F().Pump([&] {
        loader.Update();
        return F().assets->Models().size() == modelsBefore;
    }, 600));

    CHECK(loader.Begin(dir / "Missing.scene.json"));
    CHECK(F().Pump([&] {
        loader.Update();
        return loader.State() == LevelState::Failed;
    }, 600));
    CHECK(!loader.Error().empty());
    loader.Cancel();
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Physics_TriangleMaterialsAndEditorTools)
{
    // A two-material mesh (Grass at x = 0, Rock at x = 4): the mesh collider maps each glTF
    // material to its physics material, raycasts report the surface per triangle.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_physmat_{}", std::random_device{}());
    fs::create_directories(dir);
    CHECK(SavePhysicsMaterial(dir / "Grass.uphysmat", PhysicsMaterialData{.friction = 0.8f, .restitution = 0.0f, .surface = "Grass"}));
    CHECK(SavePhysicsMaterial(dir / "Rock.uphysmat", PhysicsMaterialData{.friction = 0.6f, .restitution = 0.2f, .surface = "Rock"}));

    ModelData       data = MakePlane("Terrain", 4.0f, MaterialData{.name = "Grass"});
    const ModelData rock = MakePlane("Rock", 4.0f, MaterialData{.name = "Rock"});
    Submesh         second = rock.meshes[0].submeshes[0];
    second.vertexOffset    = static_cast<std::int32_t>(data.vertices.size());
    second.firstIndex      = static_cast<std::uint32_t>(data.indices.size());
    second.material        = 1;
    second.lods[0]         = {.firstIndex = second.firstIndex, .indexCount = second.indexCount};
    second.boundsMin.x += 4.0f;
    second.boundsMax.x += 4.0f;
    for (Vertex v : rock.vertices) {
        v.position.x += 4.0f;
        data.vertices.push_back(v);
    }
    data.indices.insert(data.indices.end(), rock.indices.begin(), rock.indices.end());
    data.materials.push_back(rock.materials[0]);
    data.meshes[0].submeshes.push_back(second);
    data.boundsMax.x += 4.0f;
    const ModelHandle terrain = F().assets->CreateModel(std::move(data));
    CHECK(F().Pump([&] { return Settled(terrain); }));

    Scene        scene;
    Registry&    r = scene.GetRegistry();
    PhysicsWorld physics(*F().jobs, F().events, F().assets.get());
    const Entity ground = scene.CreateEntity("Terrain");
    r.Emplace<MeshRenderer>(ground, MeshRenderer{.model = terrain, .meshIndex = 0});
    r.Emplace<RigidBody>(ground, RigidBody{.type = BodyType::Static});
    Collider meshCollider{.shape = ColliderShape::Mesh};
    meshCollider.meshMaterials.insert_or_assign("Grass", PathToUtf8(dir / "Grass.uphysmat"));
    meshCollider.meshMaterials.insert_or_assign("Rock", PathToUtf8(dir / "Rock.uphysmat"));
    r.Emplace<Collider>(ground, meshCollider);
    physics.Sync(scene);
    CHECK(physics.HasBody(ground));
    const auto grass = physics.Raycast({0.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 20.0f);
    const auto rockHit = physics.Raycast({4.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 20.0f);
    CHECK(grass && grass->entity == ground && grass->surface == "Grass");
    CHECK(rockHit && rockHit->entity == ground && rockHit->surface == "Rock");

    // Unassigned glTF material -> the collider's material, else none ("").
    r.Get<Collider>(ground).meshMaterials.erase("Rock");
    physics.Sync(scene);
    const auto plain = physics.Raycast({4.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 20.0f);
    CHECK(plain && plain->surface.empty());

    // Contacts on the mesh carry the triangle's surface.
    const Entity ball = scene.CreateEntity("Ball");
    scene.EditTransform(ball).position = {0.0f, 1.0f, 0.0f};
    r.Emplace<RigidBody>(ball);
    r.Emplace<Collider>(ball, Collider{.shape = ColliderShape::Sphere, .radius = 0.25f});
    std::string        groundSurface;
    const Subscription sub = F().events.Subscribe<CollisionEvent>([&](const CollisionEvent& e) {
        if (e.begin && (e.a == ground || e.b == ground))
            groundSurface = e.a == ground ? e.contact.surfaceA : e.contact.surfaceB;
        return false;
    });
    for (int i = 0; i < 90 && groundSurface.empty(); ++i) {
        physics.Step(scene, 1.0f / 60.0f);
        F().events.Flush();
    }
    CHECK(groundSurface == "Grass");

    // Editor: inspector with collider materials, joint, character and ragdoll; joint overlay;
    // the physics material window; a simulated ragdoll in Play.
    const ModelHandle banner = F().assets->LoadModel(TemplateDirectory() / "Basic" / "Content" / "Models" / "AnimatedBanner.gltf");
    CHECK(F().Pump([&] { return Settled(banner); }));
    const Model* bannerModel = F().assets->Get(banner);
    CHECK(bannerModel != nullptr);
    if (!bannerModel) {
        F().assets->Release(terrain);
        F().assets->Release(banner);
        return;
    }
    const Entity bannerRoot = InstantiateModel(scene, banner, *bannerModel);
    scene.EditTransform(bannerRoot).position = {2.0f, 2.0f, 0.0f};
    CHECK(CreateRagdoll(scene, bannerRoot, *bannerModel) == 2);
    SetRagdollSimulating(scene, bannerRoot, true);
    const std::vector<Entity> bones = RagdollBones(scene, bannerRoot);
    CHECK(bones.size() == 2);

    const Entity door = scene.CreateEntity("Door");
    scene.EditTransform(door).position = {-2.0f, 1.0f, 0.0f};
    r.Emplace<RigidBody>(door);
    r.Emplace<Collider>(door, Collider{.shape = ColliderShape::Box, .halfExtents = {0.5f, 1.0f, 0.05f}});
    Joint hinge;
    hinge.type    = JointType::Hinge;
    hinge.anchor  = {-0.5f, 0.0f, 0.0f};
    hinge.limits  = true;
    hinge.minLimit = -1.0f;
    hinge.maxLimit = 1.0f;
    hinge.motor.mode   = JointMotorMode::Velocity;
    hinge.motor.target = 1.0f;
    r.Emplace<Joint>(door, hinge);
    const Entity hero = scene.CreateEntity("Hero");
    scene.EditTransform(hero).position = {0.0f, 0.1f, 1.5f};
    r.Emplace<CharacterController>(hero, CharacterController{.rotation = CharacterRotation::Movement});

    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .layoutFile    = {}});
    camera.position = {0.0f, 3.0f, 8.0f};
    camera.LookAt({0.0f, 1.0f, 0.0f});
    const auto runFrames = [&](int count, int stepsPerFrame) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            for (int s = 0; s < stepsPerFrame; ++s)
                editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    for (const Entity e : {ground, door, hero, bannerRoot, bones[0], bones[1]}) {
        editor.Select(e);
        runFrames(2, 1);
    }
    CHECK(physics.Stats().joints == 2); // door hinge + ragdoll swing-twist (edit mode syncs)
    editor.OpenAsset(dir / "Rock.uphysmat");
    runFrames(2, 1);

    const std::uint64_t boneUuid = r.Get<Uuid>(bones[0]).value;
    const glm::vec3     bonePos  = glm::vec3(r.Get<WorldTransform>(bones[0]).matrix[3]);
    editor.Play();
    runFrames(15, 4); // 1 s: the dynamic ragdoll falls, the animation is paused
    const Entity playBone = scene.FindByUuid(boneUuid);
    CHECK(playBone != NullEntity && glm::vec3(r.Get<WorldTransform>(playBone).matrix[3]).y < bonePos.y - 0.5f);
    editor.Stop();
    runFrames(2, 1);
    const Entity restored = scene.FindByUuid(boneUuid);
    CHECK(restored != NullEntity && glm::distance(glm::vec3(r.Get<WorldTransform>(restored).matrix[3]), bonePos) < 1e-4f);
    CHECK(scene.CountStaleTransforms() == 0);

    for (ModelHandle ref : modelRefs)
        F().assets->Release(ref);
    F().assets->Release(banner);
    F().assets->Release(terrain);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_AudioCuesMixerUi)
{
    // Sound cue window, mixer sections (snapshots, ducking, voice limits), Audio Source with a cue
    // and its occlusion readout, physics material absorption - drawn in edit and play mode.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_cues_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    WriteWav(dir / "low.wav", MakeTone(300.0f, 0.5f, 48000, 0.5f));
    WriteWav(dir / "high.wav", MakeTone(900.0f, 0.5f, 48000, 0.5f));
    SoundCue cue;
    cue.variants = {{.sound = PathToUtf8(dir / "low.wav")}, {.sound = PathToUtf8(dir / "high.wav"), .weight = 2.0f}};
    cue.maxInstances = 4;
    CHECK(SaveSoundCue(dir / "Blip.ucue", cue));
    CHECK(SavePhysicsMaterial(dir / "Felt.uphysmat", {.surface = "Felt", .absorption = 0.8f}));

    Scene        scene;
    Registry&    r = scene.GetRegistry();
    PhysicsWorld physics(*F().jobs, F().events, F().assets.get());
    AudioEngine  engine(AudioEngineDesc{.device = false});
    AudioSystem  audio(engine, F().assets.get(), &physics);
    AudioSettings settings;
    settings.snapshots.push_back({.name = "Pause", .volume = {1.0f, 0.3f, 0.5f, 1.0f, 0.3f}});
    settings.ducking.push_back({});
    settings.voiceLimit[static_cast<std::size_t>(AudioBus::World)] = 16;
    audio.Apply(settings);
    const Entity speaker = scene.CreateEntity("Speaker");
    scene.EditTransform(speaker).position = {0.0f, 1.0f, -4.0f};
    r.Emplace<AudioSource>(speaker, AudioSource{.sound = PathToUtf8(dir / "Blip.ucue"), .loop = true});
    r.Emplace<AudioListener>(scene.CreateEntity("Ears"));
    const Entity wall = scene.CreateEntity("Wall");
    scene.EditTransform(wall).position = {0.0f, 1.0f, -2.0f};
    r.Emplace<RigidBody>(wall, RigidBody{.type = BodyType::Static});
    Collider felt{.halfExtents = {3.0f, 3.0f, 0.1f}};
    felt.material = PathToUtf8(dir / "Felt.uphysmat");
    r.Emplace<Collider>(wall, felt);

    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .audio         = &audio,
                   .layoutFile    = {}});
    camera.position = {0.0f, 2.0f, 6.0f};
    std::vector<float> mix(800 * 2);
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            engine.Render(mix);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    editor.Select(speaker);
    editor.ExpandAudioMixer();
    editor.OpenAsset(dir / "Blip.ucue");
    runFrames(3);
    editor.OpenAsset(dir / "Felt.uphysmat");
    runFrames(2);

    editor.Play();
    for (int i = 0; i < 200 && !audio.IsPlaying(speaker); ++i)
        runFrames(1);
    runFrames(4);
    CHECK(audio.IsPlaying(speaker) && audio.Stats().cues == 1);
    CHECK(audio.Occlusion(speaker) > 0.7f && audio.Occlusion(speaker) < 0.85f); // felt absorbs 0.8
    CHECK(audio.ActivateSnapshot("Pause", 0.0f) && engine.BusMix(AudioBus::Music) == 0.5f);
    editor.ExpandAudioMixer(); // snapshot weights / duck gains drawn live
    runFrames(2);
    editor.Stop();
    runFrames(2);
    CHECK(!audio.Running() && engine.BusMix(AudioBus::Music) == 1.0f && engine.Stats().voices == 0);
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

namespace {
template <class M>
void AddModule(ParticleEmitter& e, M module)
{
    ParticleModule m;
    m.params = std::move(module);
    e.modules.push_back(std::move(m));
}
} // namespace

TEST_CASE(Render_ParticlesSpritesRibbonsMeshes)
{
    // Additive red sprites left, a green ribbon right, blue box meshes at the bottom, a soft alpha
    // cloud intersecting a wall in the middle: each shows up where it is, against a render without.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const ModelHandle   wall = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f, .baseColor = {0.1f, 0.1f, 0.1f, 1.0f}});
    const ModelHandle   box  = F().assets->LoadModel(kBox); // mesh particles: through the particle world's own reference
    CHECK(F().Pump([&] { return Settled(wall) && Settled(box); }));

    ParticleEffect  effect;
    ParticleEmitter sprites;
    sprites.name = "Sprites";
    sprites.render.blend = ParticleBlend::Additive;
    AddModule(sprites, SpawnBurstModule{.time = 0.0f, .count = 40});
    AddModule(sprites, ShapeModule{.shape = ParticleShape::Sphere, .radius = 0.08f, .offset = {-1.2f, 0.0f, 0.0f}});
    AddModule(sprites, LifetimeModule{.seconds = {100.0f, 100.0f}});
    AddModule(sprites, SizeModule{.size = {0.3f, 0.3f}});
    AddModule(sprites, ColorModule{.colorA = {1.0f, 0.02f, 0.02f, 1.0f}, .colorB = {1.0f, 0.02f, 0.02f, 1.0f}, .intensity = 0.08f});
    effect.emitters.push_back(sprites);
    ParticleEmitter ribbon;
    ribbon.name = "Ribbon";
    ribbon.render.type = ParticleRenderType::Ribbon;
    ribbon.render.blend = ParticleBlend::Alpha;
    AddModule(ribbon, SpawnRateModule{.rate = 60.0f});
    AddModule(ribbon, ShapeModule{.shape = ParticleShape::Point, .offset = {1.2f, -1.0f, 0.0f}});
    AddModule(ribbon, VelocityModule{.direction = {0.0f, 1.0f, 0.0f}, .spread = 0.0f, .speed = {1.0f, 1.0f}});
    AddModule(ribbon, LifetimeModule{.seconds = {2.0f, 2.0f}});
    AddModule(ribbon, SizeModule{.size = {0.25f, 0.25f}});
    AddModule(ribbon, ColorModule{.colorA = {0.05f, 1.0f, 0.05f, 1.0f}, .colorB = {0.05f, 1.0f, 0.05f, 1.0f}, .intensity = 3.0f});
    effect.emitters.push_back(ribbon);
    ParticleEmitter meshes;
    meshes.name = "Meshes";
    meshes.render.type = ParticleRenderType::Mesh;
    meshes.render.mesh = PathToUtf8(kBox);
    meshes.render.shade = false;
    AddModule(meshes, SpawnBurstModule{.time = 0.0f, .count = 3});
    AddModule(meshes, ShapeModule{.shape = ParticleShape::Box, .halfExtents = {0.3f, 0.0f, 0.0f}, .offset = {0.0f, -1.1f, 0.0f}});
    AddModule(meshes, LifetimeModule{.seconds = {100.0f, 100.0f}});
    AddModule(meshes, SizeModule{.size = {0.4f, 0.4f}});
    AddModule(meshes, ColorModule{.colorA = {0.1f, 0.2f, 3.0f, 1.0f}, .colorB = {0.1f, 0.2f, 3.0f, 1.0f}});
    effect.emitters.push_back(meshes);
    ParticleEmitter cloud;
    cloud.name = "Cloud";
    cloud.render.softness = 0.5f;
    AddModule(cloud, SpawnBurstModule{.time = 0.0f, .count = 30});
    AddModule(cloud, ShapeModule{.shape = ParticleShape::Sphere, .radius = 0.1f, .offset = {0.0f, 0.6f, -0.5f}});
    AddModule(cloud, LifetimeModule{.seconds = {100.0f, 100.0f}});
    AddModule(cloud, SizeModule{.size = {0.8f, 0.8f}});
    AddModule(cloud, ColorModule{.colorA = {0.9f, 0.9f, 0.9f, 0.5f}, .colorB = {0.9f, 0.9f, 0.9f, 0.5f}});
    effect.emitters.push_back(cloud);
    CHECK(ValidateParticleEffect(effect).empty());

    Scene         scene;
    ParticleWorld world(F().jobs.get(), F().assets.get());
    world.Provide("test.uparticle", std::make_shared<const ParticleEffect>(effect));
    const Entity backdrop = scene.CreateEntity("Wall");
    scene.EditTransform(backdrop).position = {0.0f, 0.6f, -0.5f};
    scene.EditTransform(backdrop).scale    = {0.6f, 0.6f, 0.05f};
    scene.GetRegistry().Emplace<MeshRenderer>(backdrop, MeshRenderer{.model = wall});
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.shadows.resolution = 512;
    const CameraData camera  = FrontCamera(3.0f);
    const auto       without = RenderImage(renderer, scene, camera, 3);

    const Entity fx = scene.CreateEntity("Effect");
    scene.GetRegistry().Emplace<ParticleSystem>(fx, ParticleSystem{.effect = "test.uparticle", .seed = 3});
    scene.UpdateTransforms();
    for (int i = 0; i < 90; ++i) // 1.5 s: the ribbon reaches the middle
        world.Update(scene, 1.0f / 60.0f);
    // The mesh model is the world's own reference: wait until it is ready.
    CHECK(F().Pump([&] { return F().assets->Get(world.RenderData().batches.empty() ? ModelHandle{} : [&] {
        for (const ParticleBatch& b : world.RenderData().batches)
            if (b.mesh)
                return b.mesh;
        return ModelHandle{};
    }()) != nullptr; }, 2000));
    renderer.particles = &world;
    const auto with = RenderImage(renderer, scene, camera, 3);
    const SceneRenderStats& stats = renderer.Stats();
    CHECK(stats.particleBatches == 4 && stats.particleDrawCalls >= 4 && stats.particlesDrawn > 100);

    const auto at = [](const std::vector<std::uint8_t>& image, glm::vec3 p) { // world -> pixel
        const glm::vec4 clip = FrontCamera(3.0f).projection * FrontCamera(3.0f).view * glm::vec4(p, 1.0f);
        const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
        return PixelAt(image, static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f));
    };
    const glm::ivec3 red = at(with, {-1.2f, 0.0f, 0.0f}), redBefore = at(without, {-1.2f, 0.0f, 0.0f});
    CHECK(red.r - redBefore.r > 40 && red.r - redBefore.r > red.g - redBefore.g + 30);
    const glm::ivec3 green = at(with, {1.2f, 0.0f, 0.0f}), greenBefore = at(without, {1.2f, 0.0f, 0.0f});
    CHECK(green.g > greenBefore.g + 60 && green.g > green.r + 40);
    const glm::ivec3 blue = at(with, {0.0f, -1.1f, 0.2f}), blueBefore = at(without, {0.0f, -1.1f, 0.2f});
    CHECK(blue.b > blueBefore.b + 60 && blue.b > blue.r + 40);
    // The cloud is in front of the wall's center (lighter) but fades into it at the intersection.
    const glm::ivec3 cloudCenter = at(with, {0.0f, 0.6f, -0.2f}), wallBefore = at(without, {0.0f, 0.6f, -0.2f});
    CHECK(cloudCenter.r > wallBefore.r + 20);

    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT")) {
        const auto png = EncodePng(with, 160, 120);
        std::ofstream(std::string(shot) + ".particles.png", std::ios::binary).write(reinterpret_cast<const char*>(png.data()),
                                                                                      static_cast<std::streamsize>(png.size()));
    }
    renderer.particles = nullptr;

    // Assets the world loaded for its emitters are released once no emitter used them for a while
    // (they used to stay until the world was destroyed: every texture/mesh any effect ever showed).
    const std::uint32_t held = F().assets->RefCount(box);
    CHECK(held >= 2); // the test's + the world's
    scene.DestroyEntity(fx);
    for (int i = 0; i < 320; ++i)
        world.Update(scene, 1.0f / 60.0f);
    CHECK(world.Stats().instances == 0 && F().assets->RefCount(box) == held - 1);

    F().context->WaitIdle();
    F().assets->Release(wall);
    F().assets->Release(box);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

namespace {
double MeanDifference(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) // per channel, 0..255
{
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
        sum += std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
    return sum / static_cast<double>(a.size());
}
} // namespace

TEST_CASE(Render_GpuParticles)
{
    // Emitters simulated on the GPU look like the same emitters on the CPU: same spawns (CPU, same
    // random numbers), forces, curves, kill volumes, sorting, sprite and mesh drawing.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const ModelHandle   box = F().assets->LoadModel(kBox);
    CHECK(F().Pump([&] { return Settled(box); }));

    ParticleEffect  effect;
    ParticleEmitter fountain; // sorted alpha: red near, green far overlap
    fountain.name         = "Fountain";
    fountain.maxParticles = 3000;
    fountain.render.softness = 0.0f;
    AddModule(fountain, SpawnRateModule{.rate = 700.0f});
    AddModule(fountain, ShapeModule{.shape = ParticleShape::Sphere, .radius = 0.3f, .offset = {-0.9f, -0.6f, 0.0f}});
    AddModule(fountain, VelocityModule{.direction = {0.0f, 1.0f, 0.0f}, .spread = 20.0f, .speed = {1.5f, 2.5f}});
    AddModule(fountain, LifetimeModule{.seconds = {0.5f, 1.2f}});
    AddModule(fountain, SizeModule{.size = {0.15f, 0.3f}});
    AddModule(fountain, ColorModule{.colorA = {1.0f, 0.1f, 0.1f, 0.9f}, .colorB = {0.1f, 1.0f, 0.1f, 0.9f}});
    AddModule(fountain, GravityModule{.acceleration = {0.0f, -3.0f, 0.0f}});
    AddModule(fountain, DragModule{.coefficient = 0.8f});
    AddModule(fountain, CurlNoiseModule{.strength = 3.0f, .frequency = 1.5f});
    AddModule(fountain, SizeOverLifeModule{});
    AddModule(fountain, ColorOverLifeModule{});
    effect.emitters.push_back(fountain);
    ParticleEmitter glow; // unsorted additive in the entity's space, with attractor and kill volume
    glow.name         = "Glow";
    glow.localSpace   = true;
    glow.render.blend = ParticleBlend::Additive;
    glow.render.facing = ParticleFacing::Velocity;
    AddModule(glow, SpawnRateModule{.rate = 200.0f});
    AddModule(glow, ShapeModule{.shape = ParticleShape::Circle, .radius = 0.6f, .offset = {0.9f, 0.0f, 0.0f}});
    AddModule(glow, LifetimeModule{.seconds = {1.0f, 1.0f}});
    AddModule(glow, SizeModule{.size = {0.1f, 0.1f}});
    AddModule(glow, ColorModule{.colorA = {0.2f, 0.3f, 1.0f, 1.0f}, .colorB = {0.2f, 0.3f, 1.0f, 1.0f}, .intensity = 0.4f});
    AddModule(glow, AttractorModule{.position = {0.9f, 0.8f, 0.0f}, .strength = 4.0f, .killRadius = 0.1f});
    AddModule(glow, SpeedLimitModule{.maxSpeed = 1.5f});
    AddModule(glow, KillVolumeModule{.center = {0.9f, -1.0f, 0.0f}, .halfExtents = {0.2f, 5.0f, 5.0f}});
    effect.emitters.push_back(glow);
    ParticleEmitter meshes;
    meshes.name = "Meshes";
    meshes.render.type  = ParticleRenderType::Mesh;
    meshes.render.mesh  = PathToUtf8(kBox);
    meshes.render.shade = false;
    AddModule(meshes, SpawnBurstModule{.time = 0.0f, .count = 5});
    AddModule(meshes, ShapeModule{.shape = ParticleShape::Box, .halfExtents = {0.8f, 0.0f, 0.0f}, .offset = {0.0f, -1.1f, 0.0f}});
    AddModule(meshes, LifetimeModule{.seconds = {100.0f, 100.0f}});
    AddModule(meshes, RotationModule{.angle = {0.0f, 90.0f}, .rate = {60.0f, 60.0f}});
    AddModule(meshes, SizeModule{.size = {0.25f, 0.25f}});
    AddModule(meshes, ColorModule{.colorA = {0.1f, 0.2f, 3.0f, 1.0f}, .colorB = {0.1f, 0.2f, 3.0f, 1.0f}});
    effect.emitters.push_back(meshes);
    CHECK(ValidateParticleEffect(effect).empty());

    const CameraData camera = FrontCamera(3.0f);
    const auto       render = [&](const ParticleEffect& fx, int updatesPerFrame, const std::vector<std::uint8_t>* reference) {
        Scene         scene;
        ParticleWorld world(F().jobs.get(), F().assets.get());
        world.Provide("gpu.uparticle", std::make_shared<const ParticleEffect>(fx));
        const Entity e = scene.CreateEntity("Effect");
        scene.EditTransform(e).position.y = -0.1f;
        scene.GetRegistry().Emplace<ParticleSystem>(e, ParticleSystem{.effect = "gpu.uparticle", .seed = 5});
        scene.UpdateTransforms();
        SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
        renderer.post.autoExposure = false;
        renderer.post.bloom        = false;
        renderer.shadows.resolution = 512;
        renderer.particles = &world;
        for (int i = 0; i < 90; ++i) {
            world.Update(scene, 1.0f / 60.0f);
            if (i % updatesPerFrame == 0)
                (void)RenderImage(renderer, scene, camera, 1);
        }
        CHECK(F().Pump([&] { return world.RenderData().batches.size() == 3 && F().assets->Get(world.RenderData().batches[2].mesh) != nullptr; }, 2000));
        auto image = RenderImage(renderer, scene, camera, 3); // the world stands still: drawn, not simulated again
        CHECK(renderer.Stats().particleBatches == 3 && renderer.Stats().particlesDrawn > 500);
        CHECK((renderer.Stats().gpuParticles > 500) == fx.emitters[0].gpu);
        if (reference) { // a second view of the same world draws the same particles
            SceneRenderer second(*F().renderer, *F().context, *F().assets);
            second.post.autoExposure = false;
            second.post.bloom        = false;
            second.shadows.resolution = 512;
            second.particles = &world;
            second.taa.enabled = renderer.taa.enabled = false; // no history of how the particles moved
            const double views = MeanDifference(RenderImage(second, scene, camera, 3), RenderImage(renderer, scene, camera, 3));
            std::printf("GPU particles: mean difference between two views %.3f\n", views);
            CHECK(views < 0.05 && second.Stats().gpuParticles == renderer.Stats().gpuParticles);
        }
        F().context->WaitIdle();
        return image;
    };
    const auto cpu = render(effect, 1, nullptr);
    ParticleEffect onGpu = effect;
    for (ParticleEmitter& e : onGpu.emitters)
        e.gpu = true;
    const auto gpu      = render(onGpu, 1, &cpu);
    const auto skipping = render(onGpu, 7, nullptr); // drawn every 7th update: catches up
    const double same = MeanDifference(cpu, gpu), late = MeanDifference(cpu, skipping);
    std::printf("GPU particles: mean difference to the CPU %.3f, drawn every 7th update %.3f\n", same, late);
    CHECK(same < 0.1 && late < 1.5);
    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT"))
        for (const auto& [name, image] : {std::pair{".cpu.png", &cpu}, std::pair{".gpu.png", &gpu}, std::pair{".late.png", &skipping}}) {
            const auto png = EncodePng(*image, 160, 120);
            std::ofstream(std::string(shot) + name, std::ios::binary).write(reinterpret_cast<const char*>(png.data()),
                                                                                static_cast<std::streamsize>(png.size()));
        }

    // Many particles: buffers that grow while they are in use, and released in flight.
    {
        ParticleEffect  crowd;
        ParticleEmitter many;
        many.name         = "Many";
        many.gpu          = true;
        many.maxParticles = 20000;
        AddModule(many, SpawnBurstModule{.time = 0.0f, .count = 300});
        AddModule(many, SpawnRateModule{.rate = 60000.0f});
        AddModule(many, ShapeModule{.shape = ParticleShape::Box, .halfExtents = {1.0f, 1.0f, 1.0f}});
        AddModule(many, LifetimeModule{.seconds = {100.0f, 100.0f}});
        AddModule(many, SizeModule{.size = {0.02f, 0.02f}});
        crowd.emitters.push_back(many);
        Scene         scene;
        ParticleWorld world(F().jobs.get(), F().assets.get());
        world.Provide("crowd.uparticle", std::make_shared<const ParticleEffect>(crowd));
        const Entity e = scene.CreateEntity("Effect");
        scene.GetRegistry().Emplace<ParticleSystem>(e, ParticleSystem{.effect = "crowd.uparticle", .seed = 5});
        scene.UpdateTransforms();
        SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
        renderer.shadows.resolution = 512;
        renderer.particles = &world;
        for (int i = 0; i < 30; ++i) {
            world.Update(scene, 1.0f / 60.0f);
            if (i % 5 == 0)
                (void)RenderImage(renderer, scene, camera, 1);
        }
        (void)RenderImage(renderer, scene, camera, 1);
        CHECK(renderer.Stats().gpuParticles == 20000);
        world.Reset(); // releases the buffers while frames are in flight
        (void)RenderImage(renderer, scene, camera, 2);
        CHECK(renderer.Stats().gpuParticles == 0);
        F().context->WaitIdle();
    }
    F().assets->Release(box);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_ParticleEditorAndPreview)
{
    // The effect window with its preview, live edits reaching the scene, undo / redo, save; the
    // inspector, stats and FX icons drawn; Play / Stop restart the effects.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_particles_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    const fs::path file = dir / "Fire.uparticle";
    CHECK(SaveParticleEffect(file, MakeDefaultParticleEffect()));

    Scene         scene;
    PhysicsWorld  physics(*F().jobs, F().events, F().assets.get());
    ParticleWorld particles(F().jobs.get(), F().assets.get(), &physics);
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    sceneRenderer.particles          = &particles;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .particles     = &particles,
                   .layoutFile    = {}});
    camera.position = {0.0f, 1.5f, 5.0f};
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const bool screenshot = std::getenv("UNGINE_TEST_SCREENSHOT") != nullptr;
    if (screenshot) {
        glfwSetWindowSize(F().window->Native(), 1600, 900);
        runFrames(10);
    }
    const Entity fx = scene.CreateEntity("Fire");
    scene.GetRegistry().Emplace<ParticleSystem>(fx, ParticleSystem{.effect = PathToUtf8(file)});
    editor.Select(fx);
    runFrames(30); // edit mode simulates
    CHECK(particles.IsActive(fx) && particles.ParticleCount(fx) > 0);

    // The window + preview.
    editor.OpenAsset(file);
    ParticleEditor& pe = editor.Particles();
    CHECK(pe.IsOpen() && !pe.Dirty() && pe.Problems().empty());
    runFrames(30);
    CHECK(pe.Preview().Stats().particles > 0);

    // A live edit: no spawning -> the scene's instance restarts with the unsaved effect.
    std::get<SpawnRateModule>(pe.Effect().emitters[0].modules[0].params).rate = 0.0f;
    pe.Effect().emitters[0].modules.push_back(MakeParticleModule(ParticleModuleType::SpawnBurst));
    pe.Commit();
    CHECK(pe.Dirty());
    runFrames(5);
    CHECK(particles.ParticleCount(fx) == 10); // the default burst
    // A second emitter + a broken sub emitter: reported.
    pe.Effect().emitters.push_back(MakeDefaultParticleEmitter("Smoke"));
    ParticleModule sub = MakeParticleModule(ParticleModuleType::SubEmitter);
    std::get<SubEmitterModule>(sub.params).emitter = "Nobody";
    pe.Effect().emitters[1].modules.push_back(sub);
    pe.SelectEmitter(1);
    pe.Commit();
    runFrames(3);
    CHECK(pe.Problems().size() == 1);
    CHECK(pe.Undo() && pe.Effect().emitters.size() == 1 && pe.Redo() && pe.Effect().emitters.size() == 2);
    CHECK(pe.Undo());
    CHECK(pe.Save() && !pe.Dirty());
    const auto saved = LoadParticleEffect(file);
    CHECK(saved && saved->emitters.size() == 1 && saved->emitters[0].modules.size() == 9);
    if (screenshot) {
        runFrames(40);
        CaptureScreen(std::getenv("UNGINE_TEST_SCREENSHOT"));
    }

    // Play / Stop: effects restart (one-shots from scripts would go).
    const std::uint32_t oneShot = particles.SpawnAt(PathToUtf8(file), glm::vec3(2.0f, 0.0f, 0.0f));
    CHECK(oneShot != 0);
    editor.Play();
    runFrames(3);
    CHECK(!particles.IsOneShotActive(oneShot) && particles.IsActive(fx));
    editor.Pause();
    const std::uint32_t paused = particles.ParticleCount(fx);
    runFrames(5);
    CHECK(particles.ParticleCount(fx) == paused);
    const std::uint64_t uuid = scene.GetRegistry().Get<Uuid>(fx).value;
    editor.Stop(); // the scene is restored: new entity handles
    runFrames(3);
    CHECK(particles.IsActive(scene.FindByUuid(uuid)) && sceneRenderer.Stats().particleBatches >= 1);

    pe.Close();
    runFrames(2);
    if (screenshot) {
        glfwSetWindowSize(F().window->Native(), 320, 240);
        runFrames(3);
    }
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_AnimationGraphWindowAndPlay)
{
    // The Fox with the Physics template's graph: assigned from the editor (undo), not animated in
    // edit mode; the graph window with its preview, live edits reaching the scene, problems,
    // undo / redo, save; Play runs the blend space (skinned pose changes, Step notifies), Stop
    // restores the rest pose.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_animation_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    const fs::path templateGraph = TemplateDirectory() / "Physics" / "Content" / "Animations" / "Fox.uanim";
    auto           graph         = LoadAnimGraph(templateGraph);
    CHECK(graph.has_value());
    if (!graph)
        return;
    graph->ik.push_back(AnimIk{.name = "Hand", .kind = AnimIkKind::TwoBone, .endBone = "b_RightHand_08"}); // the IK gizmo's goal
    const fs::path file = dir / "Fox.uanim";
    CHECK(SaveAnimGraph(file, *graph)); // previewModel stays the template's Fox (relative path)

    Scene           scene;
    PhysicsWorld    physics(*F().jobs, F().events, F().assets.get());
    AnimationSystem animation(F().assets.get(), &physics, &F().events);
    SceneRenderer   sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .animation     = &animation,
                   .layoutFile    = {}});
    camera.position = {0.0f, 0.8f, 2.5f};
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const bool screenshot = std::getenv("UNGINE_TEST_SCREENSHOT") != nullptr;
    if (screenshot) {
        glfwSetWindowSize(F().window->Native(), 1600, 900);
        runFrames(10);
    }
    const ModelHandle fox = F().assets->LoadModel(fs::path(ENGINE_ASSET_DIR) / "models" / "Fox.glb");
    CHECK(F().Pump([&] { return Settled(fox); }));
    const Model* foxModel = F().assets->Get(fox);
    CHECK(foxModel != nullptr && foxModel->animations.size() == 3);
    if (!foxModel) {
        F().assets->Release(fox);
        return;
    }
    modelRefs.push_back(fox);
    Registry&    r    = scene.GetRegistry();
    const Entity root = InstantiateModel(scene, fox, *foxModel);
    scene.EditTransform(root).scale = glm::vec3(0.01f);
    std::vector<Entity> bones;
    r.ViewOf<ModelNodeRef>().Each([&](Entity e, ModelNodeRef& ref) {
        if (ref.instanceRoot == root)
            bones.push_back(e);
    });
    CHECK(bones.size() >= 20);
    const auto pose = [&] {
        std::vector<glm::quat> rotations;
        for (const Entity bone : bones)
            rotations.push_back(r.Get<Transform>(bone).rotation);
        return rotations;
    };
    const auto poseDifference = [&](const std::vector<glm::quat>& a, const std::vector<glm::quat>& b) {
        float most = 0.0f;
        for (std::size_t i = 0; i < a.size() && i < b.size(); ++i)
            most = std::max(most, 1.0f - std::abs(glm::dot(a[i], b[i])));
        return most;
    };
    // This check failed once on CI and never again: say which bones differ.
    const auto atRest = [&](const std::vector<glm::quat>& rest) {
        const std::vector<glm::quat> now = pose();
        bool                         ok  = now.size() == rest.size();
        if (!ok)
            std::fprintf(stderr, "  %zu bones instead of %zu\n", now.size(), rest.size());
        for (std::size_t i = 0; i < rest.size() && i < now.size(); ++i)
            if (const float difference = 1.0f - std::abs(glm::dot(rest[i], now[i])); !(difference < 1e-5f)) {
                std::fprintf(stderr, "  bone %zu '%s' is off by %g\n", i, r.Get<Name>(bones[i]).value.c_str(), static_cast<double>(difference));
                ok = false;
            }
        return ok;
    };

    // Assigned to a bone: lands on the model root; undoable.
    CHECK(!editor.AssignAnimGraph(scene.CreateEntity("Loose"), file));
    CHECK(editor.AssignAnimGraph(bones.back(), file));
    CHECK(r.Has<AnimationController>(root) && r.Get<AnimationController>(root).graph == PathToUtf8(file));
    CHECK(editor.Undo() && !r.Has<AnimationController>(root) && editor.Redo() && r.Has<AnimationController>(root));
    editor.Select(root);
    runFrames(5);
    const std::vector<glm::quat> rest = pose();
    runFrames(20);
    CHECK(poseDifference(rest, pose()) < 1e-6f && !animation.HasInstance(root)); // edit mode: no animation

    // Bone overlay: every joint of the selected instance; a click on one selects its node entity.
    const auto boneNamed = [&](std::string_view name) {
        Entity found = NullEntity;
        r.ViewOf<Name>().Each([&](Entity e, Name& n) { found = n.value == name ? e : found; });
        return found;
    };
    const Entity head = boneNamed("b_Head_05");
    editor.Select(boneNamed("b_LeftFoot02_018")); // the gizmo sits at the foot, away from the head
    editor.SetShowBones(true);
    int windowWidth = 0, windowHeight = 0;
    glfwGetWindowSize(F().window->Native(), &windowWidth, &windowHeight);
    glfwSetWindowSize(F().window->Native(), 1600, 900); // a viewport large enough to aim at one joint
    runFrames(10);
    CHECK(editor.DrawnBones() == foxModel->skins.at(0).joints.size());
    {
        const glm::vec3  headAt(r.Get<WorldTransform>(head).matrix[3]);
        const glm::vec4  rect = editor.ViewportRect();
        const CameraData view = camera.GetData(rect.z / std::max(rect.w, 1.0f));
        const glm::vec4  clip = view.projection * view.view * glm::vec4(glm::vec3(r.Get<WorldTransform>(head).matrix[3]), 1.0f);
        const glm::vec2  ndc  = glm::vec2(clip) / clip.w;
        const glm::vec2  at{rect.x + (ndc.x * 0.5f + 0.5f) * rect.z, rect.y + (0.5f - ndc.y * 0.5f) * rect.w};
        for (const bool down : {true, false}) {
            for (int i = 0; i < 2; ++i) { // under Xvfb the warped pointer reaches ImGui a frame later
                editor.SimulateMouse(at);
                runFrames(1);
            }
            editor.SimulateMouse(at, 0, down);
            runFrames(2);
        }
        CHECK(editor.Selected() == head);
        CHECK(atRest(rest));

        // The click that selects does not drag what it selected, and a pointer that is nowhere (it left the window)
        // never reaches the bone: it once became NaN.
        editor.Select(boneNamed("b_LeftFoot02_018"));
        runFrames(2);
        editor.SimulateMouse(at);
        runFrames(2);
        editor.SimulateMouse(at, 0, true);
        runFrames(2);
        CHECK(editor.Selected() == head);
        editor.SimulateMouse(at + glm::vec2(30.0f, -20.0f));
        runFrames(2);
        CHECK(atRest(rest) && glm::distance(headAt, glm::vec3(r.Get<WorldTransform>(head).matrix[3])) < 1e-5f);
        editor.SimulateMouse(at, 0, false);
        runFrames(2);
        editor.SimulateMouse(at); // now it is the gizmo's
        runFrames(2);
        editor.SimulateMouse(at, 0, true);
        runFrames(2);
        editor.SimulateMouse(glm::vec2(-std::numeric_limits<float>::max()));
        runFrames(2);
        CHECK(atRest(rest));
        editor.SimulateMouse(at, 0, false);
        runFrames(3);
        CHECK(atRest(rest));
        while (glm::distance(headAt, glm::vec3(r.Get<WorldTransform>(head).matrix[3])) > 1e-5f && editor.Undo())
            runFrames(1);
        editor.Select(head);
    }
    editor.SetShowBones(false);
    if (!screenshot)
        glfwSetWindowSize(F().window->Native(), windowWidth, windowHeight);
    runFrames(3);
    CHECK(editor.DrawnBones() == 0);
    editor.Select(root);

    // The window + preview (the template's Fox).
    editor.OpenAsset(file);
    AnimGraphEditor& ag = editor.AnimGraphs();
    CHECK(ag.IsOpen() && !ag.Dirty() && ag.Problems().empty());
    for (int i = 0; i < 600 && !ag.PreviewModel(); ++i)
        runFrames(1);
    CHECK(ag.PreviewModel() != nullptr);
    ag.SetPreviewParameter("Speed", 2.5f);
    runFrames(10);
    CHECK(ag.Preview().HasInstance(ag.PreviewEntity()));
    CHECK(ag.Preview().CurrentState(ag.PreviewEntity()) == "Locomotion");
    CHECK(ag.Preview().Parameter(ag.PreviewEntity(), "Speed").value_or(0.0f) == 2.5f);

    // Bone overlay of the preview: every joint; a layer mask dims the bones it leaves out.
    CHECK(ag.DrawnBones() == 0);
    ag.SetShowBones(true);
    runFrames(2);
    const std::size_t previewJoints = ag.PreviewModel()->skins.at(0).joints.size();
    CHECK(ag.DrawnBones() == previewJoints && ag.MaskedBones() == 0);
    ag.Graph().layers.at(0).mask = {AnimBoneMask{.bone = "b_Head_05", .includeChildren = false}};
    ag.Commit();
    runFrames(2);
    CHECK(ag.DrawnBones() == previewJoints && ag.MaskedBones() == previewJoints - 1);
    CHECK(ag.Undo());
    ag.SetShowBones(false);
    runFrames(2);
    CHECK(ag.DrawnBones() == 0 && !ag.Dirty());

    // Live edits: a second state + a transition on a trigger; a broken clip is reported.
    AnimLayer& base = ag.Graph().layers[0];
    base.states.push_back(AnimState{.name = "Look", .clip = "Survey", .loop = false, .position = {260.0f, 60.0f}});
    ag.Graph().parameters.push_back(AnimParameter{.name = "Look", .type = AnimParamType::Trigger});
    base.transitions.push_back(AnimTransition{.from = "Locomotion", .to = "Look", .duration = 0.1f,
                                              .conditions = {AnimCondition{.parameter = "Look", .op = AnimCompare::Triggered}}});
    ag.SelectState(1);
    ag.Commit();
    CHECK(ag.Dirty() && ag.Problems().empty());
    runFrames(3);
    base.states[1].clip = "Sleep";
    ag.Commit();
    runFrames(2);
    CHECK(!ag.Problems().empty());
    CHECK(ag.Undo() && ag.Problems().empty() && ag.Graph().layers[0].states[1].clip == "Survey");
    CHECK(ag.Redo() && ag.Undo());
    if (screenshot) {
        runFrames(40);
        CaptureScreen(std::getenv("UNGINE_TEST_SCREENSHOT"));
    }

    // Play: the unsaved graph runs on the scene's Fox; notifies fire, the trigger switches states.
    int         steps = 0;
    Subscription stepSub = F().events.Subscribe<AnimNotifyEvent>([&](const AnimNotifyEvent& e) {
        steps += e.name == "Step" ? 1 : 0;
        return false;
    });
    CHECK(atRest(rest)); // nothing above moved a bone of the scene
    editor.Play();
    CHECK(animation.SetFloat(root, "Speed", 2.5f));
    runFrames(90);
    CHECK(animation.HasInstance(root) && animation.CurrentState(root) == "Locomotion");
    CHECK(poseDifference(rest, pose()) > 1e-3f);
    CHECK(steps >= 2);
    CHECK(animation.SetTrigger(root, "Look"));
    runFrames(15);
    CHECK(animation.CurrentState(root) == "Look");
    CHECK(animation.Stats().instances == 1);

    // IK gizmo: starts at the goal's end bone, drags its target (the hand follows), Stop forgets it.
    editor.Select(root);
    editor.SetGizmoTarget(Editor::GizmoTarget::IkGoal, "Hand");
    Entity hand = NullEntity;
    r.ViewOf<Name>().Each([&](Entity e, Name& n) { hand = n.value == "b_RightHand_08" ? e : hand; });
    const std::optional<glm::vec3> handStart = editor.GizmoTargetPosition();
    CHECK(hand != NullEntity && handStart && glm::distance(*handStart, glm::vec3(r.Get<WorldTransform>(hand).matrix[3])) < 1e-4f);
    const glm::vec3 ikTarget = handStart.value_or(glm::vec3(0.0f)) + glm::vec3(0.0f, 0.15f, 0.1f);
    CHECK(editor.MoveGizmoTarget(ikTarget));
    runFrames(10); // the target gizmo draws; the hand reaches
    CHECK(editor.GizmoTargetPosition() == std::optional<glm::vec3>(ikTarget));
    const float reached = glm::distance(glm::vec3(r.Get<WorldTransform>(hand).matrix[3]), ikTarget);
    ENGINE_INFO("IK gizmo: hand {:.4f} from the target (started {:.4f})", reached, glm::distance(*handStart, ikTarget));
    CHECK(reached < 0.5f * glm::distance(*handStart, ikTarget));
    const std::uint64_t uuid = r.Get<Uuid>(root).value;
    editor.Stop();
    CHECK(editor.CurrentGizmoTarget() == Editor::GizmoTarget::Transform && !editor.GizmoTargetPosition());
    runFrames(3);
    const Entity restored = scene.FindByUuid(uuid);
    CHECK(restored != NullEntity && !animation.HasInstance(restored));
    bones.clear();
    r.ViewOf<ModelNodeRef>().Each([&](Entity e, ModelNodeRef& ref) {
        if (ref.instanceRoot == restored)
            bones.push_back(e);
    });
    CHECK(atRest(rest));

    // Save writes the edited graph.
    CHECK(ag.Save() && !ag.Dirty());
    const auto saved = LoadAnimGraph(file);
    CHECK(saved && saved->layers[0].states.size() == 2 && saved->layers[0].transitions.size() == 1);
    ag.Close();
    runFrames(2);
    if (screenshot) {
        glfwSetWindowSize(F().window->Native(), 320, 240);
        runFrames(3);
    }
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_NavigationBakeOverlayAndPlay)
{
    // A mesh-collider floor (primitive plane) and a wall inside a Nav Mesh Bounds: the editor keeps
    // the navmesh up to date, draws it, finds the test path, bakes it next to the saved scene and
    // loads it with the scene; playing moves a Nav Agent, Stop puts it back.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_navigation_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);

    Scene           scene;
    PhysicsWorld    physics(*F().jobs, F().events, F().assets.get());
    NavigationWorld navigation(F().jobs.get(), F().assets.get(), &physics);
    SceneRenderer   sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .navigation    = &navigation,
                   .layoutFile    = {}});
    camera.position = {0.0f, 12.0f, 14.0f};
    camera.pitch    = -0.75f;
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const bool screenshot = std::getenv("UNGINE_TEST_SCREENSHOT") != nullptr;
    if (screenshot) {
        glfwSetWindowSize(F().window->Native(), 1600, 900);
        runFrames(10);
    }
    const ModelHandle plane = F().assets->CreatePrimitive(PrimitiveDesc{.shape = PrimitiveShape::Plane, .size = 20.0f});
    modelRefs.push_back(plane);
    const Entity floor = scene.CreateEntity("Floor");
    scene.GetRegistry().Emplace<MeshRenderer>(floor, MeshRenderer{.model = plane, .meshIndex = 0});
    scene.GetRegistry().Emplace<RigidBody>(floor, RigidBody{.type = BodyType::Static});
    scene.GetRegistry().Emplace<Collider>(floor, Collider{.shape = ColliderShape::Mesh});
    const Entity wall = scene.CreateEntity("Wall");
    scene.EditTransform(wall).position = {0.0f, 1.0f, 0.0f};
    scene.GetRegistry().Emplace<Collider>(wall, Collider{.shape = ColliderShape::Box, .halfExtents = {0.3f, 1.0f, 6.0f}});
    const Entity bounds = scene.CreateEntity("Bounds");
    scene.GetRegistry().Emplace<NavMeshBounds>(bounds, NavMeshBounds{.halfExtents = {11.0f, 3.0f, 11.0f}});
    const std::uint64_t boundsUuid = scene.GetRegistry().Get<Uuid>(bounds).value;
    const Entity link = scene.CreateEntity("Jump");
    scene.GetRegistry().Emplace<NavLink>(link, NavLink{.start = {-3.0f, 0.0f, 8.0f}, .end = {-1.0f, 0.0f, 8.5f}});
    const Entity crate = scene.CreateEntity("Crate");
    scene.EditTransform(crate).position = {4.0f, 0.0f, -4.0f};
    scene.GetRegistry().Emplace<NavObstacle>(crate);
    const Entity agent = scene.CreateEntity("Agent");
    scene.EditTransform(agent).position = {-5.0f, 0.0f, 0.0f};
    scene.GetRegistry().Emplace<NavAgent>(agent, NavAgent{.maxSpeed = 6.0f});

    // Link gizmo: moves the end point (entity space), one undo step.
    const std::uint64_t linkUuid = scene.GetRegistry().Get<Uuid>(link).value;
    const auto          linkEnd  = [&] { return scene.GetRegistry().Get<NavLink>(scene.FindByUuid(linkUuid)).end; };
    editor.Select(link);
    editor.SetGizmoTarget(Editor::GizmoTarget::LinkEnd);
    CHECK(editor.GizmoTargetPosition() == std::optional<glm::vec3>(glm::vec3(-1.0f, 0.0f, 8.5f)));
    runFrames(2); // the target gizmo draws
    CHECK(editor.MoveGizmoTarget({-1.0f, 0.0f, 9.0f}) && linkEnd() == glm::vec3(-1.0f, 0.0f, 9.0f));
    CHECK(editor.UndoLabel() == "Move link end");
    CHECK(editor.Undo() && linkEnd() == glm::vec3(-1.0f, 0.0f, 8.5f));
    CHECK(editor.Redo() && linkEnd() == glm::vec3(-1.0f, 0.0f, 9.0f));
    CHECK(editor.Undo() && linkEnd() == glm::vec3(-1.0f, 0.0f, 8.5f));
    editor.SetGizmoTarget(Editor::GizmoTarget::Transform);
    editor.Select(agent);
    for (int i = 0; i < 300 && (navigation.Stats().sources < 2 || navigation.IsBuilding()); ++i)
        runFrames(1); // the plane loads, then its tiles build in the background
    CHECK(navigation.Stats().sources == 2 && navigation.Stats().tiles > 0 && !navigation.IsBuilding());
    editor.SetNavigationTestPath({-5.0f, 0.0f, 0.0f}, {5.0f, 0.0f, 0.0f});
    CHECK(editor.NavigationTestPath().status == NavPathStatus::Complete && editor.NavigationTestPath().Length() > 14.0f);
    runFrames(5); // window, overlay (navmesh, link, obstacle, path), inspector of the agent
    if (screenshot) {
        runFrames(30);
        CaptureScreen(std::getenv("UNGINE_TEST_SCREENSHOT"));
    }

    // Save: the navmesh goes next to the scene; New forgets it; Open loads it without rebuilding.
    const fs::path sceneFile = dir / "Nav.scene.json";
    CHECK(editor.SaveScene(sceneFile));
    CHECK(fs::exists(dir / "Nav.unav"));
    editor.NewScene();
    runFrames(2);
    CHECK(navigation.Stats().tiles == 0);
    CHECK(editor.OpenScene(sceneFile));
    CHECK(navigation.Stats().tiles > 0 && navigation.Stats().tilesBuilt == 0);
    runFrames(60);
    CHECK(navigation.Stats().tilesBuilt == 0); // same sources as baked (the plane loaded meanwhile)
    editor.SetNavigationTestPath({-5.0f, 0.0f, 0.0f}, {5.0f, 0.0f, 0.0f});
    CHECK(editor.NavigationTestPath().Length() > 14.0f);

    // Play: the agent walks around the wall; Stop restores it and leaves the crowd.
    Entity actor = NullEntity;
    scene.GetRegistry().ViewOf<NavAgent>().Each([&](Entity e, NavAgent&) { actor = e; });
    const std::uint64_t uuid = scene.GetRegistry().Get<Uuid>(actor).value;
    editor.Play();
    navigation.MoveTo(actor, {5.0f, 0.0f, 0.0f});
    for (int i = 0; i < 400 && navigation.MoveStatus(actor) == NavMoveStatus::Moving; ++i)
        runFrames(1);
    CHECK(navigation.MoveStatus(actor) == NavMoveStatus::Arrived);
    CHECK(glm::distance(scene.GetRegistry().Get<Transform>(actor).position, glm::vec3(5.0f, 0.0f, 0.0f)) < 0.5f);
    editor.Stop();
    runFrames(2);
    const Entity restored = scene.FindByUuid(uuid);
    CHECK(restored != NullEntity && !navigation.HasAgent(restored));
    CHECK(glm::distance(scene.GetRegistry().Get<Transform>(restored).position, glm::vec3(-5.0f, 0.0f, 0.0f)) < 0.01f);

    // Bake without a navmesh volume removes a stale file.
    scene.DestroyEntity(scene.FindByUuid(boundsUuid));
    CHECK(editor.SaveScene(sceneFile));
    CHECK(!fs::exists(dir / "Nav.unav"));
    if (screenshot) {
        glfwSetWindowSize(F().window->Native(), 320, 240);
        runFrames(3);
    }
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_BehaviorWindowGuardAndPlay)
{
    // Add > Guard, its behavior as a list and as boxes (added, wrapped and dragged with the mouse,
    // undone), playing it with the live state, an unsaved edit that runs at once, renaming the file.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_ai_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    const std::vector<ProjectTemplate> templates = ProjectTemplates();
    CHECK(!templates.empty());
    auto project = Project::Create(dir, "AiGame", templates.at(0));
    CHECK(project.has_value());
    if (!project)
        return;

    Scene           scene;
    Registry&       r = scene.GetRegistry();
    PhysicsWorld    physics(*F().jobs, F().events, F().assets.get());
    NavigationWorld navigation(F().jobs.get(), F().assets.get(), &physics);
    AiSystem        ai(&F().events, &physics, &navigation);
    ai.SetRandomSeed(5);
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .project       = &*project,
                   .navigation    = &navigation,
                   .ai            = &ai,
                   .layoutFile    = {}});
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    glfwSetWindowSize(F().window->Native(), 1600, 900);
    camera.position = {0.0f, 9.0f, 11.0f};
    camera.LookAt({0.0f, 0.0f, 0.0f});
    const Entity floor = editor.CreatePrimitiveEntity(PrimitiveShape::Plane);
    scene.EditTransform(floor) = Transform{.position = glm::vec3(0.0f), .scale = glm::vec3(30.0f, 1.0f, 30.0f)};
    runFrames(5);

    // --- The guard: one undo step, with its route, walkable ground and the file. ---
    const std::size_t before = r.AliveCount();
    const Entity      guard  = editor.CreateGuardEntity();
    const fs::path    file   = project->ContentDirectory() / "AI" / "Guard.ubt";
    CHECK(guard != NullEntity && fs::exists(file) && r.Has<AiController>(guard) && r.Has<NavAgent>(guard) && r.Has<Health>(guard));
    if (guard == NullEntity)
        return;
    const std::uint64_t uuid  = r.Get<Uuid>(guard).value;
    const std::size_t   after = r.AliveCount();
    CHECK(after == before + 9); // bounds, route + 4 points, guard + 2 parts
    CHECK(r.Get<Hierarchy>(scene.FindByUuid(r.Get<AiController>(guard).patrolRoute)).children.size() == 4);
    CHECK(editor.Undo() && r.AliveCount() == before);
    CHECK(editor.Redo() && r.AliveCount() == after && scene.FindByUuid(uuid) != NullEntity);
    editor.Select(scene.FindByUuid(uuid));
    runFrames(3); // inspector, overlay (sight, route)

    // --- The window ---
    editor.OpenAsset(file);
    BehaviorEditor& window = editor.Behaviors();
    CHECK(window.IsOpen() && !window.Dirty() && window.Tree() == MakeBehaviorTree(BehaviorPreset::Guard));
    ImGui::SetWindowPos("###behavioreditor", ImVec2(60.0f, 60.0f));
    ImGui::SetWindowSize("###behavioreditor", ImVec2(1480.0f, 780.0f));
    ImGui::SetWindowCollapsed("###behavioreditor", false);
    window.ShowAllBoxes();
    runFrames(4);
    const auto boxes = LayoutBehaviorTree(window.Tree());
    CHECK(boxes.size() == window.Tree().Count());
    for (std::size_t i = 0; i < boxes.size(); ++i) // no box covers another
        for (std::size_t k = i + 1; k < boxes.size(); ++k)
            CHECK(std::abs(boxes[i].position.x - boxes[k].position.x) >= kBehaviorBoxSize.x ||
                  std::abs(boxes[i].position.y - boxes[k].position.y) >= kBehaviorBoxSize.y);

    // Boxes: click selects, a drag moves the last branch (Patrol) before the first one, Ctrl+Z.
    const std::uint32_t patrol = window.Tree().root.children.back().id, fight = window.Tree().root.children.front().id;
    const auto          press  = [&](glm::vec2 at, bool down) {
        editor.SimulateMouse(at, 0, down);
        runFrames(1);
    };
    const auto drag = [&](glm::vec2 from, glm::vec2 to) {
        editor.SimulateMouse(from);
        runFrames(2);
        press(from, true);
        editor.SimulateMouse(glm::mix(from, to, 0.5f));
        runFrames(1);
        editor.SimulateMouse(to);
        runFrames(2);
        press(to, false);
        runFrames(1);
    };
    const auto at = [&](std::uint32_t id) { return window.BoxOnScreen(id).value_or(glm::vec2(0.0f)); };
    CHECK(at(patrol).x > 0.0f);
    const float edge = 0.42f * std::abs(at(window.Tree().root.children[0].children[1].id).y - at(window.Tree().root.children[0].children[0].id).y);
    drag(at(patrol), at(fight) - glm::vec2(0.0f, 0.8f * edge));
    CHECK(window.Selected() == patrol && window.Tree().root.children.front().id == patrol && window.Dirty());
    CHECK(window.Undo() && window.Tree().root.children.back().id == patrol && !window.Dirty());
    runFrames(2);
    drag(at(patrol), at(fight)); // into the middle: becomes its last child
    CHECK(window.Tree().Parent(patrol) && window.Tree().Parent(patrol)->id == fight);
    CHECK(window.Undo() && !window.Dirty());
    runFrames(2);
    drag(at(fight), at(window.Tree().root.children[0].children[0].id)); // never into itself
    CHECK(!window.Dirty());

    // Edits of the menus.
    window.Select(patrol);
    const std::uint32_t wait = window.AddBox(BehaviorNodeType::Wait); // an action holds none: goes after it
    CHECK(wait && window.Tree().root.children.back().id == wait && window.Selected() == wait);
    const std::uint32_t copy = window.Duplicate(wait);
    CHECK(copy && window.Tree().root.children.back().id == copy && window.Remove(copy) && !window.Remove(1));
    CHECK(window.MoveBox(wait, fight, BehaviorEditor::Drop::Into) && window.Tree().Parent(wait)->id == fight);
    CHECK(!window.MoveBox(fight, wait, BehaviorEditor::Drop::After));
    window.Tree().values.push_back({.name = "Ammo", .value = 3.0f});
    window.Tree().Find(wait)->type = BehaviorNodeType::SetValue;
    window.Tree().Find(wait)->Set("value", std::string("Ammo"));
    window.Commit();
    CHECK(!window.RenameValue(0, "") && window.RenameValue(0, "Shots") && window.Tree().Find(wait)->Text("value") == "Shots");
    window.Commit();
    window.ShowViews(true, false);
    runFrames(2);
    window.ShowViews(false, true);
    runFrames(2);
    window.ShowViews(true, true);
    while (window.Undo()) {
    }
    CHECK(!window.Dirty());

    // --- Play: it walks its route; the window follows the selected guard. ---
    CHECK(F().Pump([&] { return std::ranges::all_of(modelRefs, [](ModelHandle m) { return Settled(m); }); }));
    for (int i = 0; i < 300 && (navigation.Stats().sources < 1 || navigation.IsBuilding()); ++i)
        runFrames(1);
    editor.SetPlayFigure(false);
    const Entity figure = scene.CreateEntity("Figure"); // far behind: nobody to see yet
    scene.EditTransform(figure).position = {0.0f, 0.0f, 60.0f};
    r.Emplace<AiTarget>(figure);
    const std::uint64_t figureUuid = r.Get<Uuid>(figure).value;
    editor.Play();
    editor.Select(scene.FindByUuid(uuid));
    runFrames(60);
    auto info = ai.Inspect(scene.FindByUuid(uuid));
    CHECK(info && info->action == "Patrol" && info->problem.empty());
    CHECK(window.Watched() == scene.FindByUuid(uuid));
    const auto status = [&](std::uint32_t node) {
        info = ai.Inspect(scene.FindByUuid(uuid));
        for (const auto& [id, result] : info->nodes)
            if (id == node)
                return result;
        return BehaviorStatus::Idle;
    };
    CHECK(status(patrol) == BehaviorStatus::Running);
    // Somebody in front of it: it goes for them.
    scene.EditTransform(scene.FindByUuid(figureUuid)).position =
        glm::vec3(r.Get<WorldTransform>(scene.FindByUuid(uuid)).matrix[3]) + info->forward * 7.0f;
    for (int i = 0; i < 180 && ai.Inspect(scene.FindByUuid(uuid))->action != "Chase the target"; ++i)
        runFrames(1);
    CHECK(ai.Inspect(scene.FindByUuid(uuid))->action == "Chase the target" && status(fight) == BehaviorStatus::Running);
    runFrames(2);
    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT"))
        CaptureScreen(shot);
    // An unsaved edit runs at once: the fight is switched off.
    window.Tree().Find(fight)->enabled = false;
    runFrames(30);
    CHECK(window.Dirty() && ai.Inspect(scene.FindByUuid(uuid))->action != "Chase the target");
    editor.Stop();
    runFrames(2);
    CHECK(!ai.Inspect(scene.FindByUuid(uuid)) && window.Watched() == NullEntity);

    // --- File: save, rename (the window and the guard follow), delete is refused while unsaved. ---
    CHECK(editor.SaveAll() && !window.Dirty());
    CHECK(!LoadBehaviorTree(file)->Find(fight)->enabled);
    window.Tree().Find(fight)->enabled = true;
    window.Commit();
    CHECK(!editor.DeleteContent(file));
    CHECK(editor.RenameContent(file, "Soldier.ubt"));
    const fs::path renamed = file.parent_path() / "Soldier.ubt";
    CHECK(fs::exists(renamed) && window.IsOpen() && window.File() == renamed && window.Dirty());
    CHECK(fs::equivalent(PathFromUtf8(r.Get<AiController>(scene.FindByUuid(uuid)).behavior), renamed, ec));
    CHECK(window.Save() && LoadBehaviorTree(renamed)->Find(fight)->enabled);
    window.Close();
    runFrames(2);
    WriteFile(renamed, std::string("not a tree")); // damaged: nothing opens, nothing is overwritten
    editor.OpenAsset(renamed);
    CHECK(!window.IsOpen());

    glfwSetWindowSize(F().window->Native(), 320, 240);
    runFrames(3);
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_TemporalAntiAliasing)
{
    // A box rotated 30 degrees against the sky: TAA turns its stair-stepped edges into partial
    // coverage, converges for a still image, follows a moving box without leaving a trail
    // (motion vectors), and the motion vector debug view shows only the moving object.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));
    Scene        scene;
    const Entity e = scene.CreateEntity("Box");
    scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
    scene.EditTransform(e).rotation = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.taa.sharpness     = 0.0f;
    const CameraData camera = FrontCamera(3.0f);

    // Edge energy: sum of squared brightness steps between neighbors. Anti-aliasing splits the
    // hard steps of the edges into smaller ones (same total change, smaller squares).
    const auto energy = [](const std::vector<std::uint8_t>& image) {
        const auto lum = [&](int x, int y) {
            const std::size_t i = (static_cast<std::size_t>(y) * 160 + static_cast<std::size_t>(x)) * 4;
            return static_cast<double>(image[i] + image[i + 1] + image[i + 2]);
        };
        double sum = 0.0;
        for (int y = 0; y < 119; ++y)
            for (int x = 0; x < 159; ++x)
                sum += std::pow(lum(x + 1, y) - lum(x, y), 2.0) + std::pow(lum(x, y + 1) - lum(x, y), 2.0);
        return sum;
    };
    renderer.taa.enabled = false;
    const auto aliased   = RenderImage(renderer, scene, camera, 3);
    renderer.taa.enabled = true;
    const auto smooth    = RenderImage(renderer, scene, camera, 24);
    const auto next      = RenderImage(renderer, scene, camera, 1);
    std::printf("    edge energy: aliased %.0f, TAA %.0f; converged frames differ in %zu\n", energy(aliased),
                energy(smooth), DifferentPixels(smooth, next));
    CHECK(energy(smooth) < energy(aliased) * 0.8);
    CHECK(DifferentPixels(smooth, next) < 10); // still image: stable

    // Moving box: 12 frames to the right, then compared with a still render at the end position.
    for (int i = 1; i <= 12; ++i) {
        scene.EditTransform(e).position.x = 0.05f * static_cast<float>(i);
        scene.UpdateTransforms();
        (void)RenderImage(renderer, scene, camera, 1);
    }
    renderer.post.debugView = DebugView::Velocity;
    scene.EditTransform(e).position.x = 0.05f * 13.0f;
    scene.UpdateTransforms();
    const auto motion = RenderImage(renderer, scene, camera, 1);
    renderer.post.debugView = DebugView::None;
    std::size_t moving = 0, still = 0;
    for (std::size_t i = 0; i + 3 < motion.size(); i += 4)
        (motion[i] > 20 ? moving : still) += 1;
    scene.EditTransform(e).position.x = 0.05f * 14.0f;
    scene.UpdateTransforms();
    const auto moved = RenderImage(renderer, scene, camera, 1);
    SceneRenderer reference(*F().renderer, *F().context, *F().assets);
    reference.post.autoExposure = false;
    reference.post.bloom        = false;
    reference.taa.enabled       = false;
    const auto target = RenderImage(reference, scene, camera, 3);
    // A still TAA image differs from an aliased one along the edges: the moving one should not more.
    const std::size_t edges = DifferentPixels(smooth, aliased);
    std::printf("    moving: %zu pixels with motion, %zu without; %zu differ from a still render (edges %zu)\n", moving,
                still, DifferentPixels(moved, target), edges);
    CHECK(moving > 300 && moving < 3000 && still > 15000);
    CHECK(DifferentPixels(moved, target) < edges * 3); // softer edges while moving, no trail
    F().assets->Release(box);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_ClusteredDecals)
{
    // A ground plane and a wall; decals projected straight down onto the ground: a red texture,
    // a green one with a higher sort order overlapping it, an emissive one. The wall (90 degrees
    // to the projection) stays untouched, a decal with a lifetime fades and is removed.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_decals_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    WriteFile(dir / "red.png", SolidPng(255, 0, 0));
    WriteFile(dir / "green.png", SolidPng(0, 255, 0));

    const ModelHandle plane = F().assets->CreatePrimitive({.shape = PrimitiveShape::Plane, .size = 10.0f});
    const ModelHandle box   = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(plane) && Settled(box); }));
    Scene        scene;
    Registry&    r      = scene.GetRegistry();
    const Entity ground = scene.CreateEntity("Ground");
    r.Emplace<MeshRenderer>(ground, MeshRenderer{.model = plane, .meshIndex = 0});
    const Entity wall = scene.CreateEntity("Wall");
    r.Emplace<MeshRenderer>(wall, MeshRenderer{.model = box, .meshIndex = 0});
    scene.EditTransform(wall).position = {1.6f, 0.5f, 0.0f};
    scene.EditTransform(wall).scale    = {0.2f, 1.0f, 2.0f};
    const glm::quat down = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)); // -Z projects down
    const auto addDecal = [&](const char* name, glm::vec3 position, Decal decal) {
        const Entity e = scene.CreateEntity(name);
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).rotation = down;
        r.Emplace<Decal>(e, std::move(decal));
        return e;
    };
    const Entity red = addDecal("Red", {-0.6f, 0.0f, 0.0f}, Decal{.halfExtents = {0.5f, 0.5f, 0.5f}, .albedo = PathToUtf8(dir / "red.png")});
    // Covers the right half of the red one, drawn on top (higher order) although created later only by chance.
    addDecal("Green", {-0.1f, 0.0f, 0.0f}, Decal{.halfExtents = {0.3f, 0.3f, 0.5f}, .albedo = PathToUtf8(dir / "green.png"), .sortOrder = 1});
    // Reaches into the wall: the wall's sides face sideways (no decal), only the ground below it.
    addDecal("Glow", {1.0f, 0.0f, 0.0f}, Decal{.halfExtents = {0.9f, 0.3f, 1.2f}, .color = {1.0f, 1.0f, 1.0f, 0.0f},
                                              .emissiveColor = {0.0f, 0.0f, 4.0f}});
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled       = false;
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    const glm::vec3  eye{0.0f, 4.0f, 3.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto project = [&](glm::vec3 p) {
        const glm::vec4 clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
        return glm::ivec2(static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f));
    };
    const auto pixel = [](const std::vector<std::uint8_t>& image, glm::ivec2 p) {
        const std::size_t i = (static_cast<std::size_t>(p.y) * 160 + static_cast<std::size_t>(p.x)) * 4;
        return glm::ivec3(image[i], image[i + 1], image[i + 2]);
    };
    // Textures load in the background: render until the red one shows.
    std::vector<std::uint8_t> image;
    for (int i = 0; i < 60; ++i) {
        image = RenderImage(renderer, scene, camera, 2);
        F().assets->Update();
        const glm::ivec3 c = pixel(image, project({-0.85f, 0.0f, 0.0f}));
        if (c.r > 2 * c.g + 20 && c.r > 2 * c.b + 20)
            break;
    }
    const glm::ivec3 redPixel   = pixel(image, project({-0.85f, 0.0f, 0.0f}));
    const glm::ivec3 greenPixel = pixel(image, project({-0.1f, 0.0f, 0.0f}));
    const glm::ivec3 glowPixel  = pixel(image, project({0.8f, 0.0f, 0.0f}));
    const glm::ivec3 plain      = pixel(image, project({-0.6f, 0.0f, 1.5f}));
    const glm::ivec3 wallSide   = pixel(image, project({1.5f, 0.6f, 0.4f}));
    std::printf("    red %d %d %d, green %d %d %d, glow %d %d %d, ground %d %d %d, wall %d %d %d (decals %u)\n", redPixel.r,
                redPixel.g, redPixel.b, greenPixel.r, greenPixel.g, greenPixel.b, glowPixel.r, glowPixel.g, glowPixel.b,
                plain.r, plain.g, plain.b, wallSide.r, wallSide.g, wallSide.b, renderer.Stats().decals);
    CHECK(renderer.Stats().decals == 3);
    CHECK(redPixel.r > 2 * redPixel.g + 20 && redPixel.r > 2 * redPixel.b + 20);
    CHECK(greenPixel.g > 2 * greenPixel.r + 20); // sort order: on top of the red one
    CHECK(glowPixel.b > plain.b + 20);

    // Off: the ground under the decals is plain again; outside them and on the wall side (90
    // degrees to the projection: faded out) nothing changed.
    renderer.decals.enabled = false;
    const auto       offImage = RenderImage(renderer, scene, camera, 1);
    const glm::ivec3 off      = pixel(offImage, project({-0.85f, 0.0f, 0.0f}));
    const auto       same     = [](glm::ivec3 a, glm::ivec3 b) { return glm::all(glm::lessThan(glm::abs(a - b), glm::ivec3(6))); };
    CHECK(std::abs(off.r - off.g) < 30 && off.r < redPixel.r);
    CHECK(same(plain, pixel(offImage, project({-0.6f, 0.0f, 1.5f}))));
    CHECK(same(wallSide, pixel(offImage, project({1.5f, 0.6f, 0.4f}))));
    const glm::ivec3 noGlow = pixel(offImage, project({0.8f, 0.0f, 0.0f}));
    CHECK(glowPixel.b - glowPixel.r > noGlow.b - noGlow.r + 40); // bluer than without the emissive decal
    renderer.decals.enabled = true;
    r.Get<Decal>(red).lifetime = 1.0f;
    r.Get<Decal>(red).fadeOut  = 0.5f;
    UpdateDecals(scene, 0.75f); // half faded
    const glm::ivec3 half = pixel(RenderImage(renderer, scene, camera, 1), project({-0.85f, 0.0f, 0.0f}));
    CHECK(half.r < redPixel.r && half.r > off.r);
    UpdateDecals(scene, 0.5f);
    CHECK(!r.Valid(red));
    F().assets->Release(plane);
    F().assets->Release(box);
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_ScreenSpaceReflections)
{
    // A mirror-like floor in front of a red box: with SSR the floor shows the box (red), without
    // it only the IBL (sky). Rough floors keep the IBL; the debug view shows the reflection buffer.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const ModelHandle mirror = F().assets->CreatePrimitive({.shape = PrimitiveShape::Plane, .size = 10.0f,
                                                             .baseColor = {0.9f, 0.9f, 0.9f, 1.0f}, .metallic = 1.0f,
                                                             .roughness = 0.05f});
    const ModelHandle redBox = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f,
                                                             .baseColor = {1.0f, 0.05f, 0.05f, 1.0f}, .metallic = 0.0f,
                                                             .roughness = 0.8f});
    CHECK(F().Pump([&] { return Settled(mirror) && Settled(redBox); }));
    Scene        scene;
    Registry&    r     = scene.GetRegistry();
    const Entity floor = scene.CreateEntity("Floor");
    r.Emplace<MeshRenderer>(floor, MeshRenderer{.model = mirror, .meshIndex = 0});
    const Entity box = scene.CreateEntity("Box");
    r.Emplace<MeshRenderer>(box, MeshRenderer{.model = redBox, .meshIndex = 0});
    scene.EditTransform(box).position = {0.0f, 0.5f, 0.0f};
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    const glm::vec3  eye{0.0f, 1.5f, 4.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 0.3f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto project = [&](glm::vec3 p) {
        const glm::vec4 clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
        return glm::ivec2(static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f));
    };
    const auto pixel = [](const std::vector<std::uint8_t>& image, glm::ivec2 p) {
        const std::size_t i = (static_cast<std::size_t>(p.y) * 160 + static_cast<std::size_t>(p.x)) * 4;
        return glm::ivec3(image[i], image[i + 1], image[i + 2]);
    };
    const glm::ivec2 reflection = project({0.0f, 0.0f, 0.9f}); // the floor point that mirrors the box front

    renderer.ssr.enabled = false;
    const glm::ivec3 ibl = pixel(RenderImage(renderer, scene, camera, 8), reflection);
    renderer.ssr.enabled = true;
    const glm::ivec3 ssr = pixel(RenderImage(renderer, scene, camera, 12), reflection);
    renderer.post.debugView = DebugView::Reflections;
    const glm::ivec3 buffer = pixel(RenderImage(renderer, scene, camera, 1), reflection);
    renderer.post.debugView = DebugView::None;
    std::printf("    floor mirror: IBL %d %d %d, SSR %d %d %d, buffer %d %d %d\n", ibl.r, ibl.g, ibl.b, ssr.r, ssr.g, ssr.b,
                buffer.r, buffer.g, buffer.b);
    CHECK(ssr.r > ssr.b + 40 && ssr.r > ibl.r);   // the red box in the floor
    CHECK(ibl.b >= ibl.r);                        // without SSR: the sky
    CHECK(buffer.r > buffer.g + 30);

    // A rough floor (beyond maxRoughness) keeps the IBL only.
    renderer.ssr.maxRoughness = 0.02f;
    const glm::ivec3 rough = pixel(RenderImage(renderer, scene, camera, 8), reflection);
    CHECK(std::abs(rough.r - ibl.r) < 12 && std::abs(rough.b - ibl.b) < 12);
    F().assets->Release(mirror);
    F().assets->Release(redBox);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_HeightAndVolumetricFog)
{
    // A red box 14 m away on a grey floor: height fog pulls it towards the fog color (analytic and
    // volumetric agree), a FogVolume glows with its emission, a point light inside a fog volume
    // lights the fog around it (froxels read the light clusters), the sky gets fogged at the horizon.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const ModelHandle floorModel = F().assets->CreatePrimitive({.shape = PrimitiveShape::Plane, .size = 60.0f,
                                                                 .baseColor = {0.5f, 0.5f, 0.5f, 1.0f}, .metallic = 0.0f,
                                                                 .roughness = 0.9f});
    const ModelHandle redBox = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 3.0f,
                                                             .baseColor = {1.0f, 0.05f, 0.05f, 1.0f}, .metallic = 0.0f,
                                                             .roughness = 0.8f});
    CHECK(F().Pump([&] { return Settled(floorModel) && Settled(redBox); }));
    Scene        scene;
    Registry&    r     = scene.GetRegistry();
    const Entity floor = scene.CreateEntity("Floor");
    r.Emplace<MeshRenderer>(floor, MeshRenderer{.model = floorModel, .meshIndex = 0});
    const Entity box = scene.CreateEntity("Box");
    r.Emplace<MeshRenderer>(box, MeshRenderer{.model = redBox, .meshIndex = 0});
    scene.EditTransform(box).position = {0.0f, 1.5f, -10.0f};
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.taa.enabled       = false;
    renderer.ssr.enabled       = false;
    const glm::vec3  eye{0.0f, 1.5f, 4.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 1.5f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto project = [&](glm::vec3 p) {
        const glm::vec4 clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
        return glm::ivec2(static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f));
    };
    const auto pixel = [](const std::vector<std::uint8_t>& image, glm::ivec2 p) {
        const std::size_t i = (static_cast<std::size_t>(p.y) * 160 + static_cast<std::size_t>(p.x)) * 4;
        return glm::ivec3(image[i], image[i + 1], image[i + 2]);
    };
    const glm::ivec2 boxPixel = project({0.0f, 1.5f, -8.5f});
    const glm::ivec2 nearFloor = project({0.0f, 0.0f, -1.0f});
    const glm::ivec2 horizon{10, 57}; // sky just above the horizon

    const auto dump = [](const std::vector<std::uint8_t>& image, const char* name) { // UNGINE_TEST_DUMP=<dir>
        if (const char* dir = std::getenv("UNGINE_TEST_DUMP")) {
            const std::vector<std::byte> png = EncodePng(image, 160, 120);
            std::ofstream(std::filesystem::path(dir) / name, std::ios::binary)
                .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        }
    };
    const auto plain       = RenderImage(renderer, scene, camera, 4);
    const glm::ivec3 box0  = pixel(plain, boxPixel);
    const glm::ivec3 near0 = pixel(plain, nearFloor);

    renderer.fog.enabled       = true;
    renderer.fog.volumetric    = false;
    renderer.fog.density       = 0.12f;
    renderer.fog.heightFalloff = 0.0f;
    const auto       analytic = RenderImage(renderer, scene, camera, 4);
    const glm::ivec3 box1     = pixel(analytic, boxPixel);
    const glm::ivec3 near1    = pixel(analytic, nearFloor);
    CHECK(renderer.Stats().fogGrid == glm::uvec3(0u));

    renderer.fog.volumetric = true;
    const auto       volumetric = RenderImage(renderer, scene, camera, 24);
    const glm::ivec3 box2       = pixel(volumetric, boxPixel);
    dump(plain, "fog_plain.png");
    dump(analytic, "fog_analytic.png");
    dump(volumetric, "fog_volumetric.png");
    CHECK(renderer.Stats().fogGrid == glm::uvec3(10u, 8u, 64u));
    std::printf("    box: plain %d %d %d, analytic %d %d %d, volumetric %d %d %d; near floor %d %d %d -> %d %d %d\n",
                box0.r, box0.g, box0.b, box1.r, box1.g, box1.b, box2.r, box2.g, box2.b, near0.r, near0.g, near0.b,
                near1.r, near1.g, near1.b);
    // Fog: the red box loses most of its saturation, the floor close by much less.
    CHECK(box1.r - box1.b < (box0.r - box0.b) / 2);
    CHECK(box2.r - box2.b < (box0.r - box0.b) / 2);
    CHECK(std::abs(near1.r - near0.r) < std::abs(box1.b - box0.b) + 10);
    // Analytic and volumetric (shadowed sun, same density) end up close.
    CHECK(std::abs(box2.r - box1.r) < 40 && std::abs(box2.g - box1.g) < 40 && std::abs(box2.b - box1.b) < 40);

    // Height falloff: thin fog high up, the sky far above the horizon stays untouched; the horizon fogs.
    renderer.fog.heightFalloff = 1.0f;
    renderer.fog.maxOpacity    = 0.8f;
    const auto       layered = RenderImage(renderer, scene, camera, 8);
    const auto       change  = [&](glm::ivec2 p) {
        const glm::ivec3 d = glm::abs(pixel(layered, p) - pixel(plain, p));
        return d.r + d.g + d.b;
    };
    std::printf("    height fog: sky change %d (up), %d (horizon)\n", change({20, 5}), change(horizon));
    CHECK(change({20, 5}) * 3 < change(horizon));

    // A glowing fog volume in front of the camera (no height fog).
    renderer.fog.density       = 0.0f;
    renderer.fog.heightFalloff = 0.0f;
    const Entity glow = scene.CreateEntity("Glow");
    r.Emplace<FogVolume>(glow, FogVolume{.halfExtents = {1.0f, 1.0f, 1.0f}, .density = 0.3f, .albedo = glm::vec3(1.0f),
                                         .emissive = {0.0f, 0.6f, 0.0f}, .edgeFade = 0.2f});
    scene.EditTransform(glow).position = {-2.0f, 1.5f, -2.0f};
    scene.UpdateTransforms();
    const glm::ivec2 glowPixel = project({-2.0f, 1.5f, -2.0f});
    const glm::ivec3 before    = pixel(plain, glowPixel);
    const auto       glowImage = RenderImage(renderer, scene, camera, 24);
    const glm::ivec3 glowing   = pixel(glowImage, glowPixel);
    dump(glowImage, "fog_glow.png");
    CHECK(renderer.Stats().fogVolumes == 1u);
    std::printf("    glow volume: %d %d %d -> %d %d %d\n", before.r, before.g, before.b, glowing.r, glowing.g, glowing.b);
    CHECK(glowing.g > before.g + 30 && glowing.g > glowing.r + 30);

    // A point light inside a non-emissive fog volume scatters (darker sun so the light dominates).
    r.Get<FogVolume>(glow).emissive = glm::vec3(0.0f);
    r.Get<FogVolume>(glow).density  = 0.6f;
    scene.MarkChanged(glow);
    renderer.lighting.sky.sunIntensity = 0.3f;
    renderer.lighting.sky.skyIntensity = 0.2f;
    const glm::ivec3 unlit = pixel(RenderImage(renderer, scene, camera, 24), glowPixel);
    const Entity lamp = scene.CreateEntity("Lamp");
    r.Emplace<Light>(lamp, Light{.type = LightType::Point, .color = {1.0f, 0.8f, 0.4f}, .intensity = 8.0f, .range = 4.0f,
                                 .castShadows = false});
    scene.EditTransform(lamp).position = {-2.0f, 1.5f, -2.0f};
    scene.UpdateTransforms();
    const auto       litImage = RenderImage(renderer, scene, camera, 24);
    const glm::ivec3 lit      = pixel(litImage, glowPixel);
    dump(litImage, "fog_lamp.png");
    std::printf("    lamp in fog: %d %d %d -> %d %d %d\n", unlit.r, unlit.g, unlit.b, lit.r, lit.g, lit.b);
    CHECK(lit.r > unlit.r + 40);
    renderer.lighting.sky = {};

    // Particles / transparent pipelines and the sky still render valid images with fog (no NaN black).
    renderer.fog.density = 0.05f;
    const auto fogged = RenderImage(renderer, scene, camera, 4);
    CHECK(pixel(fogged, {20, 20}).b > 20);
    F().assets->Release(floorModel);
    F().assets->Release(redBox);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_DecalsAndFogUi)
{
    // Decal / Fog Volume inspectors, the Renderer panel's TAA / SSR / decal / fog sections (with
    // volumetric fog on), "+ Add" style creation through components, play: a timed decal fades and
    // goes, stop brings it back.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    Scene        scene;
    Registry&    r     = scene.GetRegistry();
    const Entity splat = scene.CreateEntity("Splat");
    scene.EditTransform(splat).rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    r.Emplace<Decal>(splat, Decal{.emissiveColor = {0.0f, 1.0f, 0.0f}, .lifetime = 0.3f, .fadeOut = 0.2f});
    const Entity mist = scene.CreateEntity("Mist");
    r.Emplace<FogVolume>(mist, FogVolume{.density = 0.3f});
    const std::uint64_t splatUuid = r.Get<Uuid>(splat).value;

    PhysicsWorld  physics(*F().jobs, F().events, F().assets.get()); // Play needs a simulation
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    sceneRenderer.fog.enabled        = true;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .layoutFile    = {}});
    camera.position = {0.0f, 2.0f, 6.0f};
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 30.0f);
            F().assets->Update();
            editor.Update(1.0f / 30.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    editor.Select(splat);
    editor.ExpandRenderingSections();
    runFrames(4);
    editor.Select(mist);
    runFrames(3);
    CHECK(sceneRenderer.Stats().fogGrid.z == kFogSlices);
    CHECK(sceneRenderer.Stats().fogVolumes == 1u);

    // Edit mode keeps the timed decal; play ages and removes it; stop restores it.
    runFrames(15);
    CHECK(scene.FindByUuid(splatUuid) != NullEntity);
    editor.Play();
    runFrames(20);
    CHECK(scene.FindByUuid(splatUuid) == NullEntity);
    editor.Stop();
    runFrames(2);
    CHECK(scene.FindByUuid(splatUuid) != NullEntity);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_TerrainCdlodLayersAndEdits)
{
    // A 64 m terrain (129^2 samples): red layer on the left half, green on the right, a hill in the
    // middle, a hole near the front. CDLOD patches change with the LOD distance; a height edit through
    // the store shows up; picking finds the terrain entity.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const std::string   path = PathToUtf8(fs::temp_directory_path() / "ungine_gpu_terrain" / "Test.uterrain");
    auto data = std::make_shared<TerrainData>(MakeFlatTerrain(129, 64.0f, 20.0f, 0.0f));
    data->layers = {TerrainLayer{.name = "Red", .tint = {0.8f, 0.1f, 0.1f}, .roughness = 0.9f},
                    TerrainLayer{.name = "Green", .tint = {0.1f, 0.7f, 0.1f}, .roughness = 0.9f}};
    const std::uint32_t n = data->splatResolution;
    for (std::uint32_t y = 0; y < n; ++y)
        for (std::uint32_t x = 0; x < n; ++x) {
            std::uint8_t* w = &data->splat[(static_cast<std::size_t>(y) * n + x) * kMaxTerrainLayers];
            w[0] = x < n / 2 ? 255 : 0;
            w[1] = x < n / 2 ? 0 : 255;
        }
    const auto heightAt = [&](float meters) { return static_cast<std::uint16_t>(meters / data->heightScale * 65535.0f); };
    for (std::uint32_t z = 0; z < 129; ++z)
        for (std::uint32_t x = 0; x < 129; ++x) {
            const float d = glm::length(glm::vec2(static_cast<float>(x) - 64.0f, static_cast<float>(z) - 64.0f)) * 0.5f;
            data->heights[z * 129 + x] = heightAt(6.0f * std::exp(-d * d / 40.0f));
        }
    data->holes.assign(129u * 129u, 0);
    for (std::uint32_t z = 100; z < 108; ++z)
        for (std::uint32_t x = 60; x < 68; ++x)
            data->holes[z * 129 + x] = 1;
    TerrainStore::Instance().Provide(path, data);

    Scene        scene;
    const Entity ground = scene.CreateEntity("Terrain");
    scene.GetRegistry().Emplace<Terrain>(ground, Terrain{.data = path, .lodDistance = 8.0f});
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.taa.enabled       = false;
    renderer.ssr.enabled       = false;
    const glm::vec3  eye{0.0f, 18.0f, 34.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto project = [&](glm::vec3 p) {
        const glm::vec4 clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
        return glm::ivec2(static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f));
    };
    const auto pixel = [](const std::vector<std::uint8_t>& image, glm::ivec2 p) {
        const std::size_t i = (static_cast<std::size_t>(p.y) * 160 + static_cast<std::size_t>(p.x)) * 4;
        return glm::ivec3(image[i], image[i + 1], image[i + 2]);
    };
    const auto       image = RenderImage(renderer, scene, camera, 4);
    if (const char* dir = std::getenv("UNGINE_TEST_DUMP")) { // screenshot for inspection
        const std::vector<std::byte> png = EncodePng(image, 160, 120);
        std::ofstream(fs::path(dir) / "terrain.png", std::ios::binary)
            .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    }
    const glm::ivec3 left  = pixel(image, project({-12.0f, 0.0f, 12.0f}));
    const glm::ivec3 right = pixel(image, project({12.0f, 0.0f, 12.0f}));
    const glm::ivec3 hole  = pixel(image, project({0.0f, 0.0f, 20.0f})); // sample 64 + 40 -> in the hole
    const glm::ivec3 hill  = pixel(image, project({0.0f, 6.0f, 0.0f}));
    std::printf("    terrain: left %d %d %d, right %d %d %d, hole %d %d %d, hill %d %d %d, nodes %u, tris %u\n", left.r, left.g,
                left.b, right.r, right.g, right.b, hole.r, hole.g, hole.b, hill.r, hill.g, hill.b, renderer.Stats().terrainNodes,
                renderer.Stats().terrainTriangles);
    CHECK(renderer.Stats().terrains == 1u && renderer.Stats().terrainNodes > 0u);
    CHECK(left.r > left.g + 30 && right.g > right.r + 30);
    CHECK(std::abs(hole.r - left.r) > 40 || std::abs(hole.g - left.g) > 40); // not the red ground: the hole
    const std::uint32_t nearNodes = renderer.Stats().terrainNodes;

    // A longer finest-LOD range: more (smaller) patches.
    scene.GetRegistry().Get<Terrain>(ground).lodDistance = 200.0f;
    (void)RenderImage(renderer, scene, camera, 1);
    std::printf("    nodes: lodDistance 8 -> %u, 200 -> %u\n", nearNodes, renderer.Stats().terrainNodes);
    CHECK(renderer.Stats().terrainNodes > nearNodes);
    scene.GetRegistry().Get<Terrain>(ground).lodDistance = 8.0f;

    // A height edit through the store: a tall bump at the left lifts the red ground into view.
    const glm::ivec2 bumpPixel = project({-12.0f, 10.0f, -8.0f});
    const glm::ivec3 beforeBump = pixel(RenderImage(renderer, scene, camera, 1), bumpPixel);
    for (std::uint32_t z = 40; z < 56; ++z)
        for (std::uint32_t x = 32; x < 48; ++x)
            data->heights[z * 129 + x] = heightAt(14.0f);
    TerrainStore::Instance().MarkDirty(path, TerrainChangeHeights, {32.0f / 128.0f, 40.0f / 128.0f, 48.0f / 128.0f, 56.0f / 128.0f});
    const glm::ivec3 afterBump = pixel(RenderImage(renderer, scene, camera, 2), bumpPixel);
    std::printf("    bump: %d %d %d -> %d %d %d\n", beforeBump.r, beforeBump.g, beforeBump.b, afterBump.r, afterBump.g, afterBump.b);
    CHECK(afterBump.r > afterBump.b + 20 && afterBump.r > beforeBump.r + 50);

    // Picking hits the terrain entity.
    renderer.overlay.picking = true;
    std::optional<Entity> picked;
    bool                  requested = false;
    for (int i = 0; i < 8 && !picked; ++i)
        if (auto frame = F().renderer->BeginFrame()) {
            if (!requested) {
                renderer.RequestPick(frame->extent.width / 2, frame->extent.height * 3 / 4);
                requested = true;
            }
            renderer.Render(*frame, scene, camera);
            F().renderer->EndFrame(*frame);
            picked = renderer.TakePickResult();
        }
    CHECK(picked.has_value() && *picked == ground);
    TerrainStore::Instance().Clear();
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_TerrainFoliage)
{
    // A 32 m gray terrain seen from above: yellow procedural blades painted on the left half (with a
    // hole in them), textured box meshes on the right front quarter. Instances come and go with the
    // view distance and density map edits; blades cast sun shadows.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const std::string   path = PathToUtf8(fs::temp_directory_path() / "ungine_gpu_terrain" / "Foliage.uterrain");
    auto data = std::make_shared<TerrainData>(MakeFlatTerrain(65, 32.0f, 10.0f, 0.0f));
    data->layers[0].tint = glm::vec3(0.35f);
    const std::uint32_t n = data->splatResolution;
    FoliageLayer grass;
    grass.name         = "Grass";
    grass.density      = 40.0f;
    grass.width        = 0.12f;
    grass.height       = 0.6f;
    grass.baseColor    = glm::vec3(0.9f, 0.75f, 0.05f);
    grass.tipColor     = glm::vec3(1.0f, 0.85f, 0.1f);
    grass.wind         = 0.0f;
    grass.viewDistance = 80.0f;
    grass.castShadows  = true;
    grass.densityMap.assign(static_cast<std::size_t>(n) * n, 0);
    FoliageLayer boxes = grass;
    boxes.name        = "Boxes";
    boxes.kind        = FoliageKind::Mesh;
    boxes.mesh        = PathToUtf8(kBox);
    boxes.density     = 0.6f;
    boxes.minScale    = 0.8f;
    boxes.maxScale    = 0.8f;
    boxes.castShadows = false;
    for (std::uint32_t y = 0; y < n; ++y)
        for (std::uint32_t x = 0; x < n; ++x) {
            grass.densityMap[static_cast<std::size_t>(y) * n + x] = x < n / 2 ? 255 : 0;
            boxes.densityMap[static_cast<std::size_t>(y) * n + x] = x >= n / 2 && y >= n / 2 ? 255 : 0;
        }
    data->foliage = {grass, boxes};
    data->holes.assign(65u * 65u, 0);
    for (std::uint32_t z = 12; z < 20; ++z) // 6..10 m from the corner: x, z in [-10, -6]
        for (std::uint32_t x = 12; x < 20; ++x)
            data->holes[z * 65 + x] = 1;
    TerrainStore::Instance().Provide(path, data);

    Scene        scene;
    const Entity ground = scene.CreateEntity("Terrain");
    scene.GetRegistry().Emplace<Terrain>(ground, Terrain{.data = path});
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.taa.enabled       = false;
    renderer.ssr.enabled       = false;
    const glm::vec3  eye{0.0f, 26.0f, 14.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto project = [&](glm::vec3 p) {
        const glm::vec4 clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
        return glm::ivec2(static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f));
    };
    const auto pixel = [](const std::vector<std::uint8_t>& image, glm::ivec2 p) {
        const std::size_t i = (static_cast<std::size_t>(p.y) * 160 + static_cast<std::size_t>(p.x)) * 4;
        return glm::ivec3(image[i], image[i + 1], image[i + 2]);
    };
    // Average over a few pixels around a point (blades are thin).
    const auto area = [&](const std::vector<std::uint8_t>& image, glm::vec3 p) {
        const glm::ivec2 c = project(p);
        glm::ivec3       sum(0);
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx)
                sum += pixel(image, glm::clamp(c + glm::ivec2(dx, dy), glm::ivec2(0), glm::ivec2(159, 119)));
        return sum / 25;
    };
    std::vector<std::uint8_t> image;
    for (int i = 0; i < 200; ++i) { // until the box mesh has loaded (it adds its own draws)
        F().assets->Update();
        image = RenderImage(renderer, scene, camera, 1);
        if (renderer.Stats().foliageDrawCalls > 6)
            break;
    }
    image = RenderImage(renderer, scene, camera, 3);
    if (const char* dir = std::getenv("UNGINE_TEST_DUMP")) {
        const std::vector<std::byte> png = EncodePng(image, 160, 120);
        std::ofstream(fs::path(dir) / "foliage.png", std::ios::binary)
            .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    }
    const SceneRenderStats stats      = renderer.Stats();
    const glm::ivec3       grassPixel = area(image, {-8.0f, 0.0f, 6.0f});
    const glm::ivec3       bare       = area(image, {8.0f, 0.0f, -6.0f});
    const glm::ivec3       holePixel  = area(image, {-8.0f, 0.0f, -8.0f});
    std::printf("    foliage: grass %d %d %d, bare %d %d %d, hole %d %d %d, instances %u (shadow %u), draws %u\n", grassPixel.r,
                grassPixel.g, grassPixel.b, bare.r, bare.g, bare.b, holePixel.r, holePixel.g, holePixel.b, stats.foliageInstances,
                stats.foliageShadowInstances, stats.foliageDrawCalls);
    CHECK(stats.foliageInstances > 5000u && stats.foliageShadowInstances > 0u);
    CHECK(grassPixel.r > grassPixel.b + 20 && grassPixel.g > grassPixel.b + 20); // yellow blades
    CHECK(bare.b >= bare.r);                                                      // bluish-gray lit ground
    CHECK(holePixel.r < 40 && holePixel.g < 40);                                  // no blades over the hole
    // Boxes: the textured mesh changes the right front quarter.
    int        changed = 0;
    glm::ivec3 boxColor(0);
    for (float x = 3.0f; x < 15.0f; x += 1.0f)
        for (float z = 3.0f; z < 15.0f; z += 1.0f) {
            const glm::ivec3 c = pixel(image, project({x, 0.4f, z}));
            if (std::abs(c.r - bare.r) + std::abs(c.g - bare.g) + std::abs(c.b - bare.b) > 40) {
                ++changed;
                boxColor += c;
            }
        }
    boxColor /= std::max(changed, 1);
    std::printf("    boxes: %d of 144 samples changed (avg %d %d %d)\n", changed, boxColor.r, boxColor.g, boxColor.b);
    CHECK(changed > 10);

    // View distance: nothing beyond it.
    scene.GetRegistry().Get<Terrain>(ground).foliageDistance = 0.05f; // 4 m: the camera is ~26 m away
    (void)RenderImage(renderer, scene, camera, 1);
    CHECK(renderer.Stats().foliageInstances == 0u && renderer.Stats().foliageDrawCalls == 0u);
    scene.GetRegistry().Get<Terrain>(ground).foliageDistance = 1.0f;

    // Density map edit (only its chunks rescatter): the left half is cleared.
    std::ranges::fill(data->foliage[0].densityMap, std::uint8_t{0});
    TerrainStore::Instance().MarkDirty(path, TerrainChangeFoliage, {0.0f, 0.0f, 0.5f, 1.0f});
    image = RenderImage(renderer, scene, camera, 2);
    const glm::ivec3 cleared = area(image, {-8.0f, 0.0f, 6.0f});
    std::printf("    cleared: %d %d %d, instances %u\n", cleared.r, cleared.g, cleared.b, renderer.Stats().foliageInstances);
    CHECK(cleared.b >= cleared.r);
    TerrainStore::Instance().Clear();
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_TerrainAndFoliageMaterials)
{
    // Custom materials on terrain and foliage: the graph reads the painted layers (their mix and one
    // layer's weight), a masked terrain material cuts holes, blades take a material (their color
    // multiplies it); a missing material leaves the built-in look.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_terrainmat_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    MaterialGraph swapped; // base color = the layers' mix with red and blue swapped
    {
        const std::uint32_t out    = swapped.AddNode(kMaterialOutputNode, {600.0f, 0.0f});
        const std::uint32_t layers = swapped.AddNode("Terrain.Layers", {0.0f, 0.0f});
        const std::uint32_t weight = swapped.AddNode("Terrain.LayerWeight", {0.0f, 200.0f});
        const std::uint32_t blue   = swapped.AddNode("Constant3", {0.0f, 300.0f});
        const std::uint32_t mix    = swapped.AddNode("Math.Lerp", {300.0f, 0.0f});
        swapped.FindNode(weight)->value = glm::vec4(0.0f);
        swapped.FindNode(blue)->value   = glm::vec4(0.02f, 0.02f, 0.9f, 0.0f);
        CHECK(swapped.Connect(layers, "BaseColor", mix, "A") && swapped.Connect(blue, "Value", mix, "B") &&
              swapped.Connect(weight, "Weight", mix, "Alpha") && swapped.Connect(mix, "Result", out, "BaseColor") &&
              swapped.Connect(layers, "Roughness", out, "Roughness") && swapped.Connect(layers, "Normal", out, "Normal"));
    }
    CHECK(SaveMaterialGraph(dir / "Layers.umat", swapped));
    MaterialGraph masked; // visible only where layer 1 is painted
    masked.settings.blendMode = MaterialBlendMode::Masked;
    {
        const std::uint32_t out    = masked.AddNode(kMaterialOutputNode, {300.0f, 0.0f});
        const std::uint32_t weight = masked.AddNode("Terrain.LayerWeight", {0.0f, 0.0f});
        masked.FindNode(weight)->value = glm::vec4(1.0f);
        CHECK(masked.Connect(weight, "Weight", out, "OpacityMask"));
    }
    CHECK(SaveMaterialGraph(dir / "Masked.umat", masked));
    MaterialGraph blades; // white: the layer's color shows
    {
        const std::uint32_t out   = blades.AddNode(kMaterialOutputNode, {300.0f, 0.0f});
        const std::uint32_t white = blades.AddNode("Constant3", {0.0f, 0.0f});
        blades.FindNode(white)->value = glm::vec4(1.0f, 0.05f, 1.0f, 0.0f);
        CHECK(blades.Connect(white, "Value", out, "BaseColor"));
    }
    CHECK(SaveMaterialGraph(dir / "Blades.umat", blades));

    const std::string path = PathToUtf8(dir / "Materials.uterrain");
    auto data = std::make_shared<TerrainData>(MakeFlatTerrain(65, 32.0f, 10.0f, 0.0f));
    data->layers = {TerrainLayer{.name = "Red", .tint = {0.8f, 0.05f, 0.05f}, .roughness = 0.9f},
                    TerrainLayer{.name = "Green", .tint = {0.05f, 0.7f, 0.05f}, .roughness = 0.9f}};
    const std::uint32_t n = data->splatResolution;
    FoliageLayer grass;
    grass.name         = "Grass";
    grass.density      = 60.0f;
    grass.width        = 0.2f;
    grass.height       = 0.5f;
    grass.baseColor    = glm::vec3(0.9f, 0.9f, 0.05f); // with the material: red
    grass.tipColor     = glm::vec3(0.9f, 0.9f, 0.05f);
    grass.wind         = 0.0f;
    grass.viewDistance = 80.0f;
    grass.castShadows  = true;
    grass.material     = PathToUtf8(dir / "Blades.umat");
    grass.densityMap.assign(static_cast<std::size_t>(n) * n, 0);
    for (std::uint32_t y = 0; y < n; ++y)
        for (std::uint32_t x = 0; x < n; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * n + x;
            data->splat[i * kMaxTerrainLayers]     = x < n / 2 ? 255 : 0;
            data->splat[i * kMaxTerrainLayers + 1] = x < n / 2 ? 0 : 255;
            grass.densityMap[i]                    = x >= n / 2 && y < n / 2 ? 255 : 0; // right back quarter
        }
    data->foliage  = {grass};
    data->material = PathToUtf8(dir / "Layers.umat");
    TerrainStore::Instance().Provide(path, data);

    Scene        scene;
    const Entity ground = scene.CreateEntity("Terrain");
    scene.GetRegistry().Emplace<Terrain>(ground, Terrain{.data = path});
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.taa.enabled       = false;
    renderer.ssr.enabled       = false;
    const glm::vec3  eye{0.0f, 26.0f, 14.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto area = [&](const std::vector<std::uint8_t>& image, glm::vec3 p) { // 5x5 average
        const glm::vec4  clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        const glm::vec2  ndc  = glm::vec2(clip) / clip.w;
        const glm::ivec2 c(static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f));
        glm::ivec3       sum(0);
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) {
                const glm::ivec2  q = glm::clamp(c + glm::ivec2(dx, dy), glm::ivec2(0), glm::ivec2(159, 119));
                const std::size_t i = (static_cast<std::size_t>(q.y) * 160 + static_cast<std::size_t>(q.x)) * 4;
                sum += glm::ivec3(image[i], image[i + 1], image[i + 2]);
            }
        return sum / 25;
    };
    const glm::vec3 left{-8.0f, 0.0f, 6.0f}, right{8.0f, 0.0f, 6.0f}, back{8.0f, 0.2f, -6.0f};
    AssetManager&   assets = *F().assets;
    const auto      ready  = [&](const std::string& file, MaterialUses use, MaterialShader shader) {
        const MaterialHandle h    = assets.LoadMaterial(PathFromUtf8(file), use);
        const MaterialAsset* m    = assets.Get(h);
        const bool           done = m && m->shaders && m->shaders->Has(shader);
        assets.Release(h);
        return done;
    };
    std::uint32_t shadowInstances = 0; // the most in a frame: unchanged cascades are not drawn again
    const auto    settle          = [&](const std::string& file, MaterialUses use, MaterialShader shader) {
        bool done = false;
        for (int i = 0; i < 6000 && !done; ++i) {
            assets.Update();
            (void)RenderImage(renderer, scene, camera, 1);
            shadowInstances = std::max(shadowInstances, renderer.Stats().foliageShadowInstances);
            done            = ready(file, use, shader);
            if (!done)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(done);
    };
    const auto print = [](const char* what, glm::ivec3 a, glm::ivec3 b, glm::ivec3 c) {
        std::printf("    %s: left %d %d %d, right %d %d %d, grass %d %d %d\n", what, a.r, a.g, a.b, b.r, b.g, b.b, c.r, c.g, c.b);
    };
    settle(data->material, kMaterialOnTerrain, MaterialShader::TerrainLit);
    settle(grass.material, kMaterialOnFoliage, MaterialShader::FoliageLit);
    std::vector<std::uint8_t> image = RenderImage(renderer, scene, camera, 3);
    if (const char* out = std::getenv("UNGINE_TEST_DUMP")) {
        const std::vector<std::byte> png = EncodePng(image, 160, 120);
        std::ofstream(fs::path(out) / "terrain_materials.png", std::ios::binary)
            .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    }
    glm::ivec3 l = area(image, left), r = area(image, right), g = area(image, back);
    print("custom", l, r, g);
    CHECK(l.b > l.r + 40 && l.b > l.g + 40); // layer 0's weight: blue instead of red
    CHECK(r.g > r.r + 40 && r.g > r.b + 40); // the layers' own mix
    CHECK(g.r > g.g + 40 && g.r > g.b + 40); // yellow blades x magenta
    CHECK(shadowInstances > 0u);

    // Masked: the left half (no layer 1) is gone, also from the depth prepass (picking, sky behind).
    data->material = PathToUtf8(dir / "Masked.umat");
    settle(data->material, kMaterialOnTerrain, MaterialShader::TerrainLit);
    image = RenderImage(renderer, scene, camera, 3);
    const glm::ivec3 cut = area(image, left), kept = area(image, right);
    print("masked", cut, kept, area(image, back));
    CHECK(glm::length(glm::vec3(cut - kept)) > 30.0f);
    const auto pick = [&](std::uint32_t quarter) {
        renderer.overlay.picking = true;
        std::optional<Entity> picked;
        bool                  requested = false;
        for (int i = 0; i < 8 && !picked; ++i)
            if (auto frame = F().renderer->BeginFrame()) {
                if (!requested) {
                    renderer.RequestPick(frame->extent.width * quarter / 4, frame->extent.height * 3 / 5);
                    requested = true;
                }
                renderer.Render(*frame, scene, camera);
                F().renderer->EndFrame(*frame);
                picked = renderer.TakePickResult();
            }
        renderer.overlay.picking = false;
        return picked;
    };
    CHECK(pick(1) == std::optional<Entity>(NullEntity));
    CHECK(pick(3) == std::optional<Entity>(ground));

    // A missing file: the built-in look.
    data->material            = PathToUtf8(dir / "Missing.umat");
    data->foliage[0].material = data->material;
    image = RenderImage(renderer, scene, camera, 4);
    l = area(image, left), r = area(image, right), g = area(image, back);
    print("missing", l, r, g);
    CHECK(l.r > l.b + 40 && r.g > r.r + 40 && g.r > g.b + 20 && g.g > g.b + 20);
    TerrainStore::Instance().Clear();
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// The Inspector and the windows beside it at the width they have in a normal editor: nothing may lie beyond the right
// edge, where nobody can click it.
TEST_CASE(Editor_NarrowWindowsShowEverything)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    {
        Scene                    scene;
        PhysicsWorld             physics(*F().jobs, F().events, F().assets.get());
        SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
        FlyCamera                camera;
        std::vector<ModelHandle> modelRefs;
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .physics       = &physics,
                       .layoutFile    = {}});
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                editor.Update(1.0f / 30.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame, 0.5f);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        const auto fits = [&](const char* name, const char* what) {
            ImGui::SetWindowFocus(name);
            runFrames(3);
            ImGuiWindow* window = ImGui::FindWindowByName(name);
            CHECK(window != nullptr && window->Active);
            if (!window)
                return;
            if (window->DockIsActive) {
                ImGui::DockContextProcessUndockWindow(ImGui::GetCurrentContext(), window);
                runFrames(2);
                ImGui::SetWindowSize(name, ImVec2(340.0f, 400.0f));
                runFrames(3);
            }
            for (int depth = 0; depth < 3; ++depth) { // every section and the ones in it
                window->StateStorage.SetAllInt(1);
                runFrames(1);
            }
            const float width = window->WorkRect.GetWidth();
            CHECK(width > 280.0f);
            if (window->ContentSize.x > width + 1.0f)
                std::printf("    %s, %s: contents %.0f of %.0f pixels\n", name, what, window->ContentSize.x, width);
            CHECK(window->ContentSize.x <= width + 1.0f);
        };
        auto& registry = scene.GetRegistry();
        const auto with = [&]<typename T>(const char* what, T component) {
            const Entity e = scene.CreateEntity(what);
            registry.Emplace<T>(e, std::move(component));
            editor.Select(e);
            fits("Inspector", what);
            scene.DestroyEntity(e);
        };
        runFrames(3);
        with("Point light", Light{.type = LightType::Point});
        with("Spot light", Light{.type = LightType::Spot});
        with("Rigid body", RigidBody{});
        for (const ColliderShape shape : {ColliderShape::Box, ColliderShape::Sphere, ColliderShape::Capsule, ColliderShape::Mesh})
            with("Collider", Collider{.shape = shape});
        with("Character controller", CharacterController{});
        with("Player controller", PlayerController{});
        with("Joint", Joint{});
        with("Script", ScriptComponent{});
        with("Camera", CameraComponent{});
        with("UI canvas", UiCanvas{});
        with("Tags", Tags{});
        with("Audio source", AudioSource{});
        with("Audio listener", AudioListener{});
        with("Reverb zone", ReverbZone{});
        with("Particle system", ParticleSystem{});
        with("Sprite", Sprite{});
        with("Tile map", TileMap{});
        with("Decal", Decal{});
        with("Fog volume", FogVolume{});
        with("Terrain", Terrain{});
        with("Level streaming volume", LevelStreamingVolume{});
        with("Streaming source", StreamingSource{});
        with("AI controller", AiController{});
        with("AI target", AiTarget{});
        with("Health", Health{});
        with("Nav agent", NavAgent{});
        with("Nav mesh bounds", NavMeshBounds{});
        with("Nav area", NavArea{});
        with("Nav link", NavLink{});
        with("Nav obstacle", NavObstacle{});
        fits("Renderer", "everything open");
    }
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_TerrainToolsAndUndo)
{
    // Terrain creation (file in Content/Terrains + entity), brush strokes (raise, paint, holes,
    // foliage) with one undo step each, the Terrain window's settings commit, physics following the
    // sculpt, saving the scene saves the terrain, placing a .uterrain from the content browser.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir          = fs::temp_directory_path() / "ungine_gpu_terrain" / "editor";
    std::error_code     ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path previous = fs::current_path();
    fs::current_path(dir); // the content root without a project
    TerrainStore::Instance().Clear();
    {
        Scene         scene;
        PhysicsWorld  physics(*F().jobs, F().events, F().assets.get());
        SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
        sceneRenderer.shadows.resolution = 512;
        FlyCamera                camera;
        std::vector<ModelHandle> modelRefs;
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .physics       = &physics,
                       .layoutFile    = {}});
        camera.position = {0.0f, 30.0f, 40.0f};
        camera.pitch    = glm::radians(-35.0f);
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                editor.FixedUpdate(1.0f / 30.0f);
                F().assets->Update();
                editor.Update(1.0f / 30.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame, 0.5f);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        const Entity terrain = editor.CreateTerrain({0.0f, 0.0f, 0.0f});
        CHECK(terrain != NullEntity && editor.Selection().size() == 1);
        const std::string path = scene.GetRegistry().Get<Terrain>(terrain).data;
        CHECK(fs::exists(PathFromUtf8(path)) && PathFromUtf8(path).parent_path().filename() == "Terrains");
        runFrames(4);
        CHECK(sceneRenderer.Stats().terrains == 1u && physics.HasBody(terrain));
        // A narrow window: no button may lie beyond the right edge (the last brushes were out of reach).
        ImGui::SetWindowFocus("Terrain");
        runFrames(2);
        ImGuiWindow* tools = ImGui::FindWindowByName("Terrain");
        CHECK(tools != nullptr && tools->Active);
        if (tools)
            ImGui::DockContextProcessUndockWindow(ImGui::GetCurrentContext(), tools); // the test's own window is tiny
        runFrames(2);
        ImGui::SetWindowSize("Terrain", ImVec2(340.0f, 400.0f));
        runFrames(3);
        if (tools) {
            std::printf("    terrain window: contents %.0f of %.0f pixels\n", tools->ContentSize.x, tools->WorkRect.GetWidth());
            CHECK(tools->WorkRect.GetWidth() > 280.0f && tools->ContentSize.x <= tools->WorkRect.GetWidth() + 1.0f);
        }
        std::shared_ptr<TerrainData> data = TerrainStore::Instance().Get(path);
        CHECK(data != nullptr);
        if (!data) {
            fs::current_path(previous);
            return;
        }
        const glm::vec2 center(0.5f * data->size);
        const float     flat = TerrainHeight(*data, center);

        // Tool off: strokes are refused (the viewport selects).
        const glm::vec3 point[] = {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
        CHECK(!editor.ApplyTerrainStroke(point));
        editor.SetTerrainToolEnabled(true);
        TerrainBrush& brush = editor.TerrainBrushSettings();
        brush               = TerrainBrush{.tool = TerrainTool::Raise, .radius = 8.0f, .strength = 1.0f};
        CHECK(editor.ApplyTerrainStroke(point));
        const float raised = TerrainHeight(*data, center);
        std::printf("    terrain raise: %.2f -> %.2f\n", flat, raised);
        CHECK(raised > flat + 1.0f && editor.CanUndo());
        // Physics follows (rebuilt at most 4x per second outside play).
        bool high = false;
        for (int i = 0; i < 60 && !high; ++i) {
            runFrames(1);
            const auto hit = physics.Raycast({0.0f, 50.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f);
            high = hit && hit->entity == terrain && hit->point.y > raised - 0.1f;
        }
        CHECK(high);
        CHECK(editor.Undo());
        CHECK(std::abs(TerrainHeight(*data, center) - flat) < 1e-3f);
        CHECK(editor.Redo());
        CHECK(std::abs(TerrainHeight(*data, center) - raised) < 1e-3f);

        // Paint (a second layer), holes, foliage: each stroke one undo step.
        data->layers.push_back(TerrainLayer{.name = "Rock", .tint = {0.6f, 0.2f, 0.1f}});
        runFrames(2); // the window commits the new layer as a settings step
        CHECK(editor.Undo());
        CHECK(data->layers.size() == 1);
        CHECK(editor.Redo());
        CHECK(data->layers.size() == 2);
        brush = TerrainBrush{.tool = TerrainTool::Paint, .radius = 6.0f, .strength = 1.0f, .layer = 1};
        const glm::vec3 side[] = {{20.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 0.0f}};
        CHECK(editor.ApplyTerrainStroke(side));
        const auto splatAt = [&](glm::vec2 local) {
            const auto x = static_cast<std::size_t>(local.x / data->size * static_cast<float>(data->splatResolution));
            const auto z = static_cast<std::size_t>(local.y / data->size * static_cast<float>(data->splatResolution));
            return data->splat[(z * data->splatResolution + x) * kMaxTerrainLayers + 1];
        };
        CHECK(splatAt(center + glm::vec2(20.0f, 0.0f)) == 255);
        brush = TerrainBrush{.tool = TerrainTool::Holes, .radius = 3.0f};
        const glm::vec3 pit[] = {{-20.0f, 0.0f, 10.0f}};
        CHECK(editor.ApplyTerrainStroke(pit));
        CHECK(TerrainHole(*data, center + glm::vec2(-20.0f, 10.0f)));
        CHECK(editor.Undo());
        CHECK(!TerrainHole(*data, center + glm::vec2(-20.0f, 10.0f)));
        CHECK(editor.Redo());
        brush = TerrainBrush{.tool = TerrainTool::Foliage, .radius = 10.0f, .strength = 1.0f, .layer = 0};
        const glm::vec3 meadow[] = {{0.0f, 0.0f, 20.0f}, {0.0f, 0.0f, 20.0f}, {0.0f, 0.0f, 20.0f}};
        CHECK(!data->foliage.empty() && editor.ApplyTerrainStroke(meadow));
        runFrames(4);
        std::printf("    foliage after painting: %u instances\n", sceneRenderer.Stats().foliageInstances);
        CHECK(sceneRenderer.Stats().foliageInstances > 100u);
        CHECK(editor.Undo());
        runFrames(2);
        CHECK(sceneRenderer.Stats().foliageInstances == 0u);
        CHECK(editor.Redo());

        // Settings edit through the data (as the window's fields do): one undo step once idle.
        data->layers[0].tint = glm::vec3(0.1f, 0.2f, 0.9f);
        runFrames(2);
        CHECK(editor.Undo());
        CHECK(data->layers[0].tint != glm::vec3(0.1f, 0.2f, 0.9f));
        CHECK(editor.Redo());
        CHECK(data->layers[0].tint == glm::vec3(0.1f, 0.2f, 0.9f));

        // Saving the scene writes the terrain (relative path in the scene).
        CHECK(TerrainStore::Instance().Dirty(path));
        const fs::path sceneFile = dir / "Island.scene.json";
        CHECK(editor.SaveScene(sceneFile));
        CHECK(!TerrainStore::Instance().Dirty(path));
        const auto saved = LoadTerrain(PathFromUtf8(path));
        CHECK(saved && saved->layers.size() == 2 && saved->layers[0].tint == glm::vec3(0.1f, 0.2f, 0.9f) &&
              std::abs(TerrainHeight(*saved, center) - raised) < 1e-3f);
        std::ifstream     in(sceneFile);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(text.find("\"Terrains/") != std::string::npos);

        // Content browser: opening a .uterrain places it; tool off → selection works again.
        editor.OpenAsset(PathFromUtf8(path));
        int terrains = 0;
        scene.GetRegistry().ViewOf<Terrain>().Each([&](Entity, Terrain&) { ++terrains; });
        CHECK(terrains == 2);
        runFrames(3);
        CHECK(sceneRenderer.Stats().terrains == 2u);
        editor.SetTerrainToolEnabled(false);
        CHECK(!editor.TerrainToolActive());
        // Play: no brushes.
        editor.SetTerrainToolEnabled(true);
        const std::uint64_t terrainUuid = scene.GetRegistry().Get<Uuid>(terrain).value;
        editor.Play();
        runFrames(2);
        CHECK(!editor.TerrainToolActive() && !editor.ApplyTerrainStroke(point));
        editor.Stop();
        runFrames(2);
        // New scene drops unsaved terrain edits (the file keeps its saved state).
        editor.Select(scene.FindByUuid(terrainUuid)); // stop re-created the entities
        brush = TerrainBrush{.tool = TerrainTool::Raise, .radius = 8.0f, .strength = 1.0f};
        CHECK(editor.ApplyTerrainStroke(point) && TerrainStore::Instance().Dirty(path));
        editor.NewScene();
        CHECK(!TerrainStore::Instance().Dirty(path));
        const auto reloaded = TerrainStore::Instance().Get(path);
        CHECK(reloaded && std::abs(TerrainHeight(*reloaded, center) - raised) < 1e-3f);
    }
    TerrainStore::Instance().Clear();
    fs::current_path(previous);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_TerrainGenerator)
{
    // The generator in the Terrain window: background run, live preview, one undo step per edit
    // (recipe, layers and heights together), strokes stop the live preview, resolution, 2D map.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir          = fs::temp_directory_path() / "ungine_gpu_terrain" / "generator";
    std::error_code     ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path previous = fs::current_path();
    fs::current_path(dir);
    TerrainStore::Instance().Clear();
    {
        Scene         scene;
        PhysicsWorld  physics(*F().jobs, F().events, F().assets.get());
        SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
        sceneRenderer.shadows.resolution = 512;
        FlyCamera                camera;
        std::vector<ModelHandle> modelRefs;
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .physics       = &physics,
                       .layoutFile    = {}});
        camera.position = {0.0f, 70.0f, 90.0f};
        camera.pitch    = glm::radians(-35.0f);
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                F().assets->Update();
                editor.Update(1.0f / 30.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame, 0.5f);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        const auto finish = [&] { // the run and the frame that makes it an undo step
            runFrames(1);
            for (int i = 0; i < 2000 && editor.TerrainGenerationBusy(); ++i) {
                runFrames(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            runFrames(2);
            return !editor.TerrainGenerationBusy();
        };
        const Entity terrain = editor.CreateTerrain({0.0f, 0.0f, 0.0f});
        CHECK(terrain != NullEntity);
        const std::string path = scene.GetRegistry().Get<Terrain>(terrain).data;
        runFrames(3);
        const std::shared_ptr<TerrainData> data = TerrainStore::Instance().Get(path);
        CHECK(data && !editor.GenerateTerrainHeights()); // no recipe yet
        if (!data) {
            fs::current_path(previous);
            return;
        }
        const std::vector<std::uint16_t> flat = data->heights;
        const std::vector<TerrainLayer>  ground = data->layers;

        // A preset: layers, recipe and heights are one step.
        SetTerrainPreset(TerrainPreset::Mountains, data->size, data->generator, data->layers);
        CHECK(editor.GenerateTerrainHeights() && editor.TerrainGenerationBusy() && finish());
        const std::vector<std::uint16_t> mountains = data->heights;
        const std::vector<std::uint8_t>  painted   = data->splat;
        CHECK(mountains != flat && data->layers.size() == 3 && editor.UndoLabel() == "Generate terrain");
        CHECK(editor.Undo());
        CHECK(data->heights == flat && data->layers == ground && data->generator.Empty());
        CHECK(finish() && data->heights == flat);
        CHECK(editor.Redo());
        CHECK(data->heights == mountains && data->splat == painted && data->generator.steps.size() == 5);
        CHECK(finish() && data->heights == mountains && !editor.CanRedo());

        // Live: a changed value (as a slider does) generates by itself, again one step.
        data->generator.seed = 99;
        CHECK(finish());
        CHECK(data->heights != mountains);
        CHECK(editor.Undo());
        CHECK(data->heights == mountains && data->generator.seed == 1);

        // Undo while it is still running: the started edit goes, nothing arrives late.
        data->generator.seed = 5;
        runFrames(1);
        CHECK(editor.TerrainGenerationBusy() && editor.Undo() && !editor.TerrainGenerationBusy());
        CHECK(finish() && data->heights == mountains && data->generator.seed == 1);

        // Hand-made strokes: the live preview leaves them alone, Generate replaces them.
        editor.SetTerrainToolEnabled(true);
        editor.TerrainBrushSettings() = TerrainBrush{.tool = TerrainTool::Raise, .radius = 8.0f, .strength = 1.0f};
        const glm::vec3 point[] = {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
        CHECK(editor.ApplyTerrainStroke(point));
        const std::vector<std::uint16_t> sculpted = data->heights;
        data->generator.seed = 6;
        CHECK(finish() && data->heights == sculpted && editor.UndoLabel() == "Terrain settings");
        CHECK(editor.GenerateTerrainHeights() && finish() && data->heights != sculpted);
        CHECK(editor.Undo());
        CHECK(data->heights == sculpted);
        data->generator.seed = 7; // back at the handmade heights: live stays off
        CHECK(finish() && data->heights == sculpted && editor.Undo());

        // Something else selected while it runs: it still arrives, as an undo step.
        CHECK(editor.GenerateTerrainHeights());
        editor.Select(NullEntity);
        CHECK(finish() && data->heights != sculpted && editor.UndoLabel() == "Generate terrain");
        CHECK(editor.Undo());
        CHECK(data->heights == sculpted);
        editor.Select(terrain);
        runFrames(2);

        // The map's pixels: opaque, and every view shows something else.
        std::vector<std::vector<std::uint8_t>> views;
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(TerrainMapMode::Count); ++i) {
            views.push_back(TerrainMapPixels(*data, static_cast<TerrainMapMode>(i)));
            CHECK(views.back().size() == std::size_t{kTerrainMapSize} * kTerrainMapSize * 4 && views.back()[3] == 255);
            CHECK(std::ranges::count(views, views.back()) == 1);
        }

        // The window with its sections open: the map, all kinds of steps and the rules drawn.
        data->generator.steps.clear();
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(TerrainStepType::Count); ++i)
            data->generator.steps.push_back({.type = static_cast<TerrainStepType>(i), .enabled = i != 5});
        ImGuiWindow* window = ImGui::FindWindowByName("Terrain");
        CHECK(window != nullptr);
        if (window) {
            window->StateStorage.SetInt(window->GetID("Map"), 1);
            window->StateStorage.SetInt(window->GetID("Generator"), 1);
            const ImGuiID section = ImHashStr("generator", 0, window->ID);
            for (int row : {0, 1, 2, 3, 4, 5, 6, 1000, 1001, 1002}) {
                const ImGuiID id = ImHashData(&row, sizeof(row), section);
                window->StateStorage.SetInt(ImHashStr("##row", 0, id), 1);
            }
            ImGui::SetWindowFocus("Terrain");
            runFrames(12);
        }

        // Play: nothing is generated; New scene: nothing is left running.
        editor.Play();
        CHECK(!editor.GenerateTerrainHeights());
        editor.Stop();
        runFrames(2);
        scene.GetRegistry().ViewOf<Terrain>().Each([&](Entity e, Terrain&) { editor.Select(e); }); // re-created by Stop
        CHECK(editor.GenerateTerrainHeights());
        editor.NewScene();
        runFrames(2);
        CHECK(!editor.TerrainGenerationBusy());
    }
    TerrainStore::Instance().Clear();
    fs::current_path(previous);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

namespace {
// Unlit material whose emissive is a vector parameter "Color" (deterministic pixels without
// lighting); optional world position offset, mask and blend settings.
MaterialGraph UnlitColorMaterial(glm::vec4 color, MaterialSettings settings = {})
{
    MaterialGraph g;
    g.settings              = settings;
    g.settings.shadingModel = MaterialShadingModel::Unlit;
    MaterialParameter p;
    p.name  = "Color";
    p.type  = MaterialParameterType::Vector;
    p.value = color;
    g.parameters.push_back(p);
    const std::uint32_t out   = g.AddNode(kMaterialOutputNode, {400.0f, 0.0f});
    const std::uint32_t param = g.AddNode("Param.Vector", {0.0f, 0.0f}, "Color");
    g.Connect(param, "RGB", out, "Emissive");
    g.Connect(param, "A", out, "Opacity");
    return g;
}
} // namespace

TEST_CASE(Render_MaterialFunctionsAndSwitches)
{
    // A material whose color comes from a function; editing the function (unsaved) rebuilds the
    // material; an instance flips a static switch and gets shaders of its own.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_matfn_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    const fs::path function = dir / "Paint.umatfn";
    MaterialGraph  paint;
    (void)paint.AddNode(kMaterialOutputNode, {400.0f, 0.0f});
    const std::uint32_t color  = paint.AddNode("Constant3", {0.0f, 0.0f});
    const std::uint32_t result = paint.AddNode(kMaterialFunctionOutputNode, {200.0f, 0.0f}, "Color");
    paint.FindNode(color)->value = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
    CHECK(paint.Connect(color, "Value", result, "Value"));
    CHECK(SaveMaterialGraph(function, paint));

    MaterialGraph graph;
    graph.settings.shadingModel = MaterialShadingModel::Unlit;
    graph.parameters.push_back({.name = "Blue", .type = MaterialParameterType::Switch});
    const std::uint32_t out  = graph.AddNode(kMaterialOutputNode, {600.0f, 0.0f});
    const std::uint32_t call = graph.AddNode(kMaterialFunctionCallNode, {0.0f, 0.0f}, PathToUtf8(function));
    const std::uint32_t blue = graph.AddNode("Constant3", {0.0f, 200.0f});
    const std::uint32_t pick = graph.AddNode("Param.Switch", {300.0f, 0.0f}, "Blue");
    graph.FindNode(blue)->value = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
    CHECK(graph.Connect(call, "Color", pick, "False") && graph.Connect(blue, "Value", pick, "True") &&
          graph.Connect(pick, "Result", out, "Emissive"));
    CHECK(SaveMaterialGraph(dir / "Wall.umat", graph));
    MaterialInstanceFile instance;
    instance.parent = PathToUtf8(dir / "Wall.umat");
    instance.overrides.push_back({"Blue", MaterialParameterType::Switch, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f), {}});
    CHECK(SaveMaterialInstance(dir / "Blue.uminst", instance));

    AssetManager&        assets = *F().assets;
    const MaterialHandle wall   = assets.LoadMaterial(dir / "Wall.umat");
    const MaterialHandle other  = assets.LoadMaterial(dir / "Blue.uminst");
    CHECK(F().Pump([&] { return Settled(wall) && Settled(other); }));
    CHECK(assets.State(wall) == AssetState::Ready && assets.State(other) == AssetState::Ready);

    const ModelHandle box = assets.CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));
    Scene     scene;
    Registry& r = scene.GetRegistry();
    for (const auto& [x, material] : {std::pair{-1.0f, dir / "Wall.umat"}, std::pair{1.0f, dir / "Blue.uminst"}}) {
        const Entity e = scene.CreateEntity("Box");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        scene.EditTransform(e).position = {x, 0.0f, 0.0f};
        r.Emplace<MaterialOverrides>(e, MaterialOverrides{.materials = {PathToUtf8(material)}});
    }
    scene.UpdateTransforms();
    const CameraData camera = FrontCamera(4.0f);
    SceneRenderer    renderer(*F().renderer, *F().context, assets);
    renderer.taa.enabled       = false;
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.post.exposure     = 1.0f;
    renderer.post.tonemapper   = Tonemapper::None;
    const auto dominant = [&](const std::vector<std::uint8_t>& image, bool left) { // 0 red, 1 green, 2 blue
        const std::uint8_t* p = &image[(60 * 160 + (left ? 54 : 106)) * 4];
        return p[0] > p[1] + 60 && p[0] > p[2] + 60 ? 0 : p[1] > p[0] + 60 && p[1] > p[2] + 60 ? 1 : p[2] > p[0] + 60 && p[2] > p[1] + 60 ? 2 : -1;
    };
    auto image = RenderImage(renderer, scene, camera, 3);
    CHECK(dominant(image, true) == 0 && dominant(image, false) == 2);

    const std::uint32_t revision = assets.Revision(wall);
    paint.FindNode(color)->value = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
    assets.ProvideMaterial(function, paint);
    CHECK(F().Pump([&] { return assets.Revision(wall) != revision && Settled(wall) && Settled(other); }));
    image = RenderImage(renderer, scene, camera, 3);
    CHECK(dominant(image, true) == 1 && dominant(image, false) == 2);
    assets.ProvideMaterial(function, std::nullopt);
    assets.Release(wall);
    assets.Release(other);
    assets.Release(box);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
    fs::remove_all(dir, ec);
}

TEST_CASE(Render_ParticleMaterials)
{
    // Custom materials on sprites (CPU and GPU emitters), ribbons and mesh particles: the particle
    // color multiplies the material's, the age reaches the graph, lit materials are shaded; one
    // material on several particle types and on a mesh; a broken one leaves the built-in look.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_particlemat_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    MaterialGraph white; // unlit, emissive from a parameter
    white.settings.shadingModel = MaterialShadingModel::Unlit;
    white.settings.blendMode    = MaterialBlendMode::Translucent;
    white.parameters.push_back({.name = "Glow", .type = MaterialParameterType::Vector, .value = glm::vec4(1.0f)});
    {
        const std::uint32_t out  = white.AddNode(kMaterialOutputNode, {300.0f, 0.0f});
        const std::uint32_t glow = white.AddNode("Param.Vector", {0.0f, 0.0f}, "Glow");
        CHECK(white.Connect(glow, "RGB", out, "Emissive"));
    }
    CHECK(SaveMaterialGraph(dir / "White.umat", white));
    MaterialGraph aging; // blue at birth, green at the end; ignores the particle color
    aging.settings = white.settings;
    {
        const std::uint32_t out   = aging.AddNode(kMaterialOutputNode, {600.0f, 0.0f});
        const std::uint32_t blue  = aging.AddNode("Constant3", {0.0f, 0.0f});
        const std::uint32_t green = aging.AddNode("Constant3", {0.0f, 100.0f});
        const std::uint32_t age   = aging.AddNode("Particle.Age", {0.0f, 200.0f});
        const std::uint32_t mix   = aging.AddNode("Math.Lerp", {300.0f, 0.0f});
        const std::uint32_t color = aging.AddNode("Particle.Color", {0.0f, 300.0f});
        aging.FindNode(blue)->value  = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
        aging.FindNode(green)->value = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
        CHECK(aging.Connect(blue, "Value", mix, "A") && aging.Connect(green, "Value", mix, "B") && aging.Connect(age, "Age", mix, "Alpha") &&
              aging.Connect(mix, "Result", out, "Emissive") && aging.Connect(color, "A", out, "Opacity"));
    }
    CHECK(SaveMaterialGraph(dir / "Aging.umat", aging));
    MaterialGraph lit;
    {
        const std::uint32_t out  = lit.AddNode(kMaterialOutputNode, {300.0f, 0.0f});
        const std::uint32_t blue = lit.AddNode("Constant3", {0.0f, 0.0f});
        lit.FindNode(blue)->value = glm::vec4(0.02f, 0.02f, 1.0f, 0.0f);
        CHECK(lit.Connect(blue, "Value", out, "BaseColor"));
    }
    CHECK(SaveMaterialGraph(dir / "Lit.umat", lit));

    const auto emitter = [&](const char* material, ParticleRenderType type, glm::vec3 position, glm::vec4 color, std::uint32_t count = 1) {
        ParticleEmitter e;
        e.name            = std::format("E{}{}", position.x, position.y);
        e.render.type     = type;
        e.render.material = PathToUtf8(dir / material);
        e.render.softness = 0.0f;
        if (type == ParticleRenderType::Mesh)
            e.render.mesh = PathToUtf8(kBox);
        AddModule(e, SpawnBurstModule{.time = 0.0f, .count = count});
        AddModule(e, ShapeModule{.shape = ParticleShape::Box, .halfExtents = {count > 1 ? 0.6f : 0.0f, 0.0f, 0.0f}, .offset = position});
        AddModule(e, VelocityModule{.speed = {0.0f, 0.0f}});
        AddModule(e, LifetimeModule{.seconds = {2.0f, 2.0f}});
        AddModule(e, SizeModule{.size = {0.8f, 0.8f}});
        AddModule(e, ColorModule{.colorA = color, .colorB = color});
        return e;
    };
    ParticleEffect effect;
    effect.emitters.push_back(emitter("White.umat", ParticleRenderType::Sprite, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f}));
    effect.emitters.push_back(emitter("White.umat", ParticleRenderType::Mesh, {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}));
    effect.emitters.push_back(emitter("Aging.umat", ParticleRenderType::Sprite, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}));
    effect.emitters.back().gpu = true;
    effect.emitters.push_back(emitter("White.umat", ParticleRenderType::Ribbon, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 1.0f}, 24));
    effect.emitters.push_back(emitter("Lit.umat", ParticleRenderType::Sprite, {0.0f, 1.1f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}));
    effect.emitters.push_back(emitter("Missing.umat", ParticleRenderType::Sprite, {-1.0f, 1.1f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f}));

    Scene         scene;
    ParticleWorld world(F().jobs.get(), F().assets.get());
    world.Provide("materials.uparticle", std::make_shared<const ParticleEffect>(effect));
    const Entity e = scene.CreateEntity("Effect");
    scene.GetRegistry().Emplace<ParticleSystem>(e, ParticleSystem{.effect = "materials.uparticle", .seed = 3});
    scene.UpdateTransforms();
    const CameraData camera = FrontCamera(4.0f);
    SceneRenderer    renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled       = false;
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.post.exposure     = 1.0f;
    renderer.post.tonemapper   = Tonemapper::None;
    renderer.shadows.resolution = 512;
    renderer.particles         = &world;
    const auto dominant = [](const std::vector<std::uint8_t>& image, int x, int y) { // 0 red, 1 green, 2 blue
        const std::uint8_t* p = &image[static_cast<std::size_t>(y * 160 + x) * 4];
        return p[0] > p[1] + 40 && p[0] > p[2] + 40 ? 0 : p[1] > p[0] + 40 && p[1] > p[2] + 40 ? 1 : p[2] > p[0] + 40 && p[2] > p[1] + 40 ? 2 : -1;
    };
    AssetManager& assets = *F().assets;
    const auto    settled = [&] {
        const auto& batches = world.RenderData().batches;
        return batches.size() == 6 && std::ranges::all_of(batches, [&](const ParticleBatch& b) {
            const MaterialAsset* m = assets.Get(b.material);
            const MaterialShader need = b.render.type == ParticleRenderType::Mesh     ? MaterialShader::ParticleMesh
                                        : b.render.type == ParticleRenderType::Ribbon ? MaterialShader::ParticleRibbon
                                                                                      : MaterialShader::ParticleSprite;
            return (assets.State(b.material) == AssetState::Failed || (m && m->shaders->Has(need))) && (!b.mesh || Settled(b.mesh));
        });
    };
    world.Update(scene, 1.0f / 60.0f);
    (void)RenderImage(renderer, scene, camera, 1); // nothing is ready yet: no crash
    CHECK(F().Pump(settled));
    auto image = RenderImage(renderer, scene, camera, 2);
    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT")) {
        const auto png = EncodePng(image, 160, 120);
        std::ofstream(std::string(shot) + ".particlematerials.png", std::ios::binary).write(reinterpret_cast<const char*>(png.data()),
                                                                                             static_cast<std::streamsize>(png.size()));
    }
    CHECK(dominant(image, 54, 60) == 1 && dominant(image, 46, 52) == 1); // the material fills the quad
    CHECK(dominant(image, 80, 60) == 0);
    CHECK(dominant(image, 106, 60) == 2);                                // born just now
    CHECK(dominant(image, 80, 86) == 2);
    CHECK(dominant(image, 80, 31) == 2);
    CHECK(dominant(image, 54, 31) == 1 && dominant(image, 46, 23) != 1); // built-in round sprite
    CHECK(renderer.Stats().particleBatches == 6);

    // Later in their life; the same material on a mesh as well (its shaders are added).
    for (int i = 0; i < 100; ++i)
        world.Update(scene, 1.0f / 60.0f);
    const ModelHandle box = assets.CreatePrimitive({.shape = PrimitiveShape::Box, .size = 0.8f});
    CHECK(F().Pump([&] { return Settled(box); }));
    const Entity mesh = scene.CreateEntity("Box");
    scene.GetRegistry().Emplace<MeshRenderer>(mesh, MeshRenderer{.model = box, .meshIndex = 0});
    scene.GetRegistry().Emplace<MaterialOverrides>(mesh, MaterialOverrides{.materials = {PathToUtf8(dir / "White.umat")}});
    scene.EditTransform(mesh).position = {1.0f, 1.1f, 0.0f};
    scene.UpdateTransforms();
    (void)RenderImage(renderer, scene, camera, 1); // requests the material for meshes
    const MaterialHandle material = world.RenderData().batches.front().material;
    CHECK(F().Pump([&] { return assets.Get(material) && assets.Get(material)->shaders->Has(MaterialShader::Vertex); }));
    image = RenderImage(renderer, scene, camera, 3);
    CHECK(dominant(image, 106, 60) == 1);
    CHECK(dominant(image, 54, 60) == 1 && dominant(image, 80, 60) == 0);
    const std::uint8_t* lightBox = &image[static_cast<std::size_t>(31 * 160 + 106) * 4];
    CHECK(lightBox[0] > 200 && lightBox[1] > 200 && lightBox[2] > 200);

    F().context->WaitIdle();
    assets.Release(box);
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Render_CustomMaterials)
{
    // Boxes with node-graph materials (MaterialOverrides): an unlit red graph, a green instance of
    // it, a per-entity blue parameter override, a world position offset lifting a box, a masked
    // half, a translucent quad. GPU and CPU paths agree; picking, live edits (Provide) and removing
    // the override (back to the glTF material) follow.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_materials_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    const fs::path redFile = dir / "Red.umat";
    CHECK(SaveMaterialGraph(redFile, UnlitColorMaterial({1.0f, 0.0f, 0.0f, 1.0f})));
    MaterialInstanceFile green;
    green.parent = PathToUtf8(redFile);
    green.overrides.push_back({"Color", MaterialParameterType::Vector, glm::vec4(0.0f, 1.0f, 0.0f, 1.0f), {}});
    CHECK(SaveMaterialInstance(dir / "Green.uminst", green));
    // Lifted by 0.6 m (vertex stage), yellow.
    MaterialGraph lift = UnlitColorMaterial({1.0f, 1.0f, 0.0f, 1.0f}, {.maxDisplacement = 0.7f});
    {
        const std::uint32_t up = lift.AddNode("Constant3", {0.0f, 200.0f});
        lift.FindNode(up)->value = glm::vec4(0.0f, 0.6f, 0.0f, 0.0f);
        lift.Connect(up, "Value", lift.OutputNode()->id, "WorldPositionOffset");
    }
    CHECK(SaveMaterialGraph(dir / "Lift.umat", lift));
    // Masked: only the part above world y 0.5 stays (white).
    MaterialGraph masked = UnlitColorMaterial({1.0f, 1.0f, 1.0f, 1.0f}, {.blendMode = MaterialBlendMode::Masked});
    {
        const std::uint32_t pos  = masked.AddNode("Input.WorldPosition", {0.0f, 200.0f});
        const std::uint32_t mask = masked.AddNode("Math.Mask", {100.0f, 200.0f}, "y");
        const std::uint32_t step = masked.AddNode("Math.Step", {200.0f, 200.0f});
        masked.Connect(pos, "Position", mask, "X");
        masked.Connect(mask, "Result", step, "X");
        masked.Connect(step, "Result", masked.OutputNode()->id, "OpacityMask");
    }
    CHECK(SaveMaterialGraph(dir / "Masked.umat", masked));
    CHECK(SaveMaterialGraph(dir / "Glass.umat",
                            UnlitColorMaterial({0.0f, 0.0f, 1.0f, 0.5f}, {.blendMode = MaterialBlendMode::Translucent})));

    const ModelHandle plane = F().assets->CreatePrimitive({.shape = PrimitiveShape::Plane, .size = 20.0f,
                                                           .baseColor = {0.5f, 0.5f, 0.5f, 1.0f}});
    const ModelHandle box   = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f,
                                                           .baseColor = {0.6f, 0.6f, 0.6f, 1.0f}});
    CHECK(F().Pump([&] { return Settled(plane) && Settled(box); }));
    Scene        scene;
    Registry&    r      = scene.GetRegistry();
    const Entity ground = scene.CreateEntity("Ground");
    r.Emplace<MeshRenderer>(ground, MeshRenderer{.model = plane, .meshIndex = 0});
    const auto addBox = [&](const char* name, float x, const std::string& material) {
        const Entity e = scene.CreateEntity(name);
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        scene.EditTransform(e).position = {x, 0.5f, 0.0f};
        r.Emplace<MaterialOverrides>(e, MaterialOverrides{.materials = {material}});
        return e;
    };
    const Entity red    = addBox("Red", -3.0f, PathToUtf8(redFile));
    const Entity greenE = addBox("Green", -1.5f, PathToUtf8(dir / "Green.uminst"));
    const Entity blue   = addBox("Blue", 0.0f, PathToUtf8(redFile));
    r.Get<MaterialOverrides>(blue).parameters.push_back({"Color", glm::vec4(0.0f, 0.0f, 1.0f, 1.0f), -1});
    const Entity lifted = addBox("Lift", 1.5f, PathToUtf8(dir / "Lift.umat"));
    const Entity half   = addBox("Masked", 3.0f, PathToUtf8(dir / "Masked.umat"));
    const Entity glass  = addBox("Glass", 0.0f, PathToUtf8(dir / "Glass.umat"));
    scene.EditTransform(glass).position = {-1.5f, 1.0f, 1.5f};
    scene.EditTransform(glass).scale    = {3.0f, 0.4f, 0.05f};
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled       = false;
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.post.exposure     = 1.0f;
    renderer.post.tonemapper   = Tonemapper::None;
    const glm::vec3  eye{0.0f, 1.5f, 7.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 0.7f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto project = [&](glm::vec3 p) {
        const glm::vec4 clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
        return glm::ivec2(static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f));
    };
    const auto pixel = [](const std::vector<std::uint8_t>& image, glm::ivec2 p) {
        const std::size_t i = (static_cast<std::size_t>(p.y) * 160 + static_cast<std::size_t>(p.x)) * 4;
        return glm::ivec3(image[i], image[i + 1], image[i + 2]);
    };
    // Materials compile in the background.
    std::vector<std::uint8_t> image;
    for (int i = 0; i < 400; ++i) {
        image = RenderImage(renderer, scene, camera, 1);
        F().assets->Update();
        const std::vector<MaterialInfo> infos = F().assets->Materials();
        const bool ready = infos.size() == 5 && std::all_of(infos.begin(), infos.end(), [](const MaterialInfo& m) {
                               return m.state == AssetState::Ready || m.state == AssetState::Failed;
                           });
        if (ready && i > 3)
            break;
    }
    image = RenderImage(renderer, scene, camera, 2);
    for (const MaterialInfo& m : F().assets->Materials()) {
        if (!m.error.empty())
            std::printf("    %s: %s\n", m.path.c_str(), m.error.c_str());
        CHECK(m.state == AssetState::Ready);
    }
    const glm::ivec3 redPx    = pixel(image, project({-3.0f, 0.3f, 0.5f}));
    const glm::ivec3 greenPx  = pixel(image, project({-1.5f, 0.3f, 0.5f}));
    const glm::ivec3 bluePx   = pixel(image, project({0.0f, 0.3f, 0.5f}));
    const glm::ivec3 liftTop  = pixel(image, project({1.5f, 1.4f, 0.5f})); // above the unlifted box
    const glm::ivec3 liftLow  = pixel(image, project({1.5f, 0.25f, 0.5f})); // below the lifted box: ground
    const glm::ivec3 maskTop  = pixel(image, project({3.0f, 0.8f, 0.5f}));
    const glm::ivec3 maskLow  = pixel(image, project({3.0f, 0.2f, 0.5f}));
    const glm::ivec3 glassPx  = pixel(image, project({-2.2f, 1.0f, 1.5f})); // in front of the red box
    std::printf("    red %d %d %d, green %d %d %d, blue %d %d %d, lift top %d %d %d low %d %d %d, mask top %d %d %d "
                "low %d %d %d, glass %d %d %d\n",
                redPx.r, redPx.g, redPx.b, greenPx.r, greenPx.g, greenPx.b, bluePx.r, bluePx.g, bluePx.b, liftTop.r,
                liftTop.g, liftTop.b, liftLow.r, liftLow.g, liftLow.b, maskTop.r, maskTop.g, maskTop.b, maskLow.r,
                maskLow.g, maskLow.b, glassPx.r, glassPx.g, glassPx.b);
    CHECK(redPx.r > 200 && redPx.g < 30 && redPx.b < 30);
    CHECK(greenPx.g > 200 && greenPx.r < 30 && greenPx.b < 30); // instance override
    CHECK(bluePx.b > 200 && bluePx.r < 30 && bluePx.g < 30);    // per-entity parameter
    CHECK(liftTop.r > 200 && liftTop.g > 200 && liftTop.b < 30); // world position offset
    CHECK(!(liftLow.r > 200 && liftLow.g > 200 && liftLow.b < 30));
    CHECK(maskTop.r > 200 && maskTop.g > 200 && maskTop.b > 200);
    CHECK(maskLow.r < 200); // discarded: the ground shows through
    CHECK(glassPx.b > 90 && glassPx.b < 200 && glassPx.r > 90 && glassPx.r < 200); // half blue over the red box

    // The CPU path draws the same picture.
    renderer.culling.gpuDriven = false;
    const std::vector<std::uint8_t> cpu = RenderImage(renderer, scene, camera, 2);
    renderer.culling.gpuDriven = true;
    int differing = 0;
    for (std::size_t i = 0; i < cpu.size(); ++i)
        differing += std::abs(int(cpu[i]) - int(image[i])) > 3 ? 1 : 0;
    std::printf("    GPU vs CPU path: %d differing channels\n", differing);
    CHECK(differing < 40);

    // Looking up past the lifted box: its undisplaced bounds lie entirely below the view, only the
    // displaced part is visible. Both paths must widen the bounds by Max Displacement (the CPU
    // path's BVH and per-submesh tests used to cull it).
    {
        const glm::vec3  up{1.5f, 1.2f, 3.0f};
        const float      pitch = glm::radians(17.0f);
        const CameraData above{.view = glm::lookAt(up, up + glm::vec3(0.0f, std::sin(pitch), -std::cos(pitch)),
                                                   glm::vec3(0.0f, 1.0f, 0.0f)),
                               .projection = PerspectiveReverseZ(glm::radians(30.0f), 160.0f / 120.0f, 0.05f),
                               .position   = up};
        const Frustum view = Frustum::FromViewProjection(above.projection * above.view);
        CHECK(!view.Intersects(Aabb{{1.0f, 0.0f, -0.5f}, {2.0f, 1.0f, 0.5f}}) &&
              view.Intersects(Aabb{{1.0f, 0.6f, -0.5f}, {2.0f, 1.6f, 0.5f}}));
        const glm::vec4  clip = above.projection * above.view * glm::vec4(1.5f, 1.5f, 0.5f, 1.0f);
        const glm::vec2  ndc  = glm::vec2(clip) / clip.w;
        const glm::ivec2 at{static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f)};
        for (const bool gpu : {true, false}) {
            renderer.culling.gpuDriven = gpu;
            const glm::ivec3 px = pixel(RenderImage(renderer, scene, above, 2), at);
            std::printf("    displaced only (%s path): %d %d %d\n", gpu ? "GPU" : "CPU", px.r, px.g, px.b);
            CHECK(px.r > 200 && px.g > 200 && px.b < 30);
        }
        renderer.culling.gpuDriven = true;
    }

    // Picking through the material's own prepass.
    renderer.overlay.picking = true;
    std::optional<Entity> picked;
    bool                  requested = false;
    for (int i = 0; i < 8 && !picked; ++i)
        if (auto frame = F().renderer->BeginFrame()) {
            if (!requested) {
                const glm::ivec2 p = project({-3.0f, 0.3f, 0.5f});
                renderer.RequestPick(static_cast<std::uint32_t>(p.x) * frame->extent.width / 160,
                                     static_cast<std::uint32_t>(p.y) * frame->extent.height / 120);
                requested = true;
            }
            const CameraData wide{.view = camera.view,
                                  .projection = PerspectiveReverseZ(glm::radians(60.0f),
                                                                    static_cast<float>(frame->extent.width) /
                                                                        static_cast<float>(frame->extent.height), 0.05f),
                                  .position = eye};
            renderer.Render(*frame, scene, wide);
            F().renderer->EndFrame(*frame);
            picked = renderer.TakePickResult();
        }
    CHECK(picked.has_value() && *picked == red);
    renderer.overlay.picking = false;

    // Live edit of the base graph (unsaved): red -> yellow; the instance keeps its green.
    F().assets->ProvideMaterial(redFile, UnlitColorMaterial({1.0f, 1.0f, 0.0f, 1.0f}));
    glm::ivec3 edited{0};
    for (int i = 0; i < 200; ++i) {
        F().assets->Update();
        image  = RenderImage(renderer, scene, camera, 1);
        edited = pixel(image, project({-3.0f, 0.3f, 0.5f}));
        if (edited.g > 200)
            break;
    }
    CHECK(edited.r > 200 && edited.g > 200 && edited.b < 30);
    CHECK(pixel(image, project({-1.5f, 0.3f, 0.5f})).g > 200);
    CHECK(pixel(image, project({-1.5f, 0.3f, 0.5f})).r < 30);
    F().assets->ProvideMaterial(redFile, std::nullopt);

    // Without the override the glTF material comes back (lit gray).
    r.Remove<MaterialOverrides>(red);
    scene.MarkChanged(red);
    image = RenderImage(renderer, scene, camera, 2);
    const glm::ivec3 plain = pixel(image, project({-3.0f, 0.3f, 0.5f}));
    CHECK(std::abs(plain.r - plain.g) < 20 && std::abs(plain.g - plain.b) < 30);

    // A lit graph with the box's glTF values shades like the glTF material (sun, IBL, shadows).
    MaterialGraph litGraph = MakeDefaultMaterialGraph();
    litGraph.FindParameter("BaseColor")->value = glm::vec4(0.6f, 0.6f, 0.6f, 1.0f);
    litGraph.FindParameter("Roughness")->value = glm::vec4(0.6f, 0.0f, 0.0f, 0.0f);
    CHECK(SaveMaterialGraph(dir / "Lit.umat", litGraph));
    r.Emplace<MaterialOverrides>(red, MaterialOverrides{.materials = {PathToUtf8(dir / "Lit.umat")}});
    scene.MarkChanged(red);
    glm::ivec3 lit{0};
    for (int i = 0; i < 200; ++i) {
        F().assets->Update();
        const std::vector<MaterialInfo> infos = F().assets->Materials();
        const bool ready = std::any_of(infos.begin(), infos.end(), [](const MaterialInfo& m) {
            return m.path.ends_with("Lit.umat") && m.state == AssetState::Ready;
        });
        lit = pixel(RenderImage(renderer, scene, camera, 2), project({-3.0f, 0.3f, 0.5f}));
        if (ready)
            break;
    }
    lit = pixel(RenderImage(renderer, scene, camera, 2), project({-3.0f, 0.3f, 0.5f}));
    std::printf("    glTF %d %d %d vs lit graph %d %d %d\n", plain.r, plain.g, plain.b, lit.r, lit.g, lit.b);
    CHECK(glm::all(glm::lessThanEqual(glm::abs(lit - plain), glm::ivec3(3))));
    (void)greenE;
    (void)lifted;
    (void)half;
    F().assets->Release(plane);
    F().assets->Release(box);
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// LOD choice of a displaced material: both paths measure the distance to the grown bounds (the CPU
// path used the undisplaced ones and picked a coarser level than the GPU path).
TEST_CASE(Render_DisplacedLodSelection)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_displaced_lod_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir, ec);
    CHECK(SaveMaterialGraph(dir / "Wide.umat", UnlitColorMaterial({1.0f, 1.0f, 1.0f, 1.0f}, {.maxDisplacement = 395.0f})));
    const ModelHandle h = F().assets->CreateModel(
        MakeCapsule("LodBall", 1.0f, 0.0f, MaterialData{.name = "Ball", .metallic = 0.0f, .roughness = 0.5f}, 128, 64));
    CHECK(F().Pump([&] { return Settled(h); }));
    const Model* model = F().assets->Get(h);
    CHECK(model != nullptr && model->meshes[0].submeshes[0].lodCount > 1);
    if (!model)
        return;
    const std::uint64_t full = model->meshes[0].submeshes[0].indexCount / 3;

    Scene        scene;
    const Entity e = scene.CreateEntity("Ball");
    scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = h, .meshIndex = 0});
    scene.GetRegistry().Emplace<MaterialOverrides>(e, MaterialOverrides{.materials = {PathToUtf8(dir / "Wide.umat")}});
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    for (int i = 0; i < 400; ++i) { // the material compiles in the background
        (void)RenderImage(renderer, scene, FrontCamera(400.0f), 1);
        F().assets->Update();
        const std::vector<MaterialInfo> infos = F().assets->Materials();
        if (!infos.empty() && infos[0].state != AssetState::Loading && i > 3)
            break;
    }
    for (const bool gpu : {true, false}) { // 400 m away, but the grown bounds reach the camera: LOD 0
        renderer.culling.gpuDriven = gpu;
        (void)RenderImage(renderer, scene, FrontCamera(400.0f), gpu ? 5 : 1);
        std::printf("    %s path: %llu triangles (full %llu)\n", gpu ? "GPU" : "CPU",
                    static_cast<unsigned long long>(renderer.Stats().triangles), static_cast<unsigned long long>(full));
        CHECK(renderer.Stats().triangles == full && renderer.Stats().lodDraws == 0);
    }
    F().assets->Release(h);
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_MaterialEditorAndAssignment)
{
    // Assigning a material (undoable), the material window with its preview, live edits reaching
    // the asset, problems, palette by mouse, undo / redo, save; an instance window; the inspector
    // slots and scene files with relative material paths.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / std::format("ungine_gpu_mateditor_{}", std::random_device{}());
    std::error_code     ec;
    fs::create_directories(dir / "Materials", ec);
    const fs::path file = dir / "Materials" / "Paint.umat";
    CHECK(SaveMaterialGraph(file, MakeDefaultMaterialGraph()));

    Scene         scene;
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .layoutFile    = {}});
    camera.position = {0.0f, 1.5f, 5.0f};
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const auto click = [&](glm::vec2 at, int button) {
        editor.SimulateMouse(at);
        runFrames(1);
        editor.SimulateMouse(at, button, true);
        runFrames(1);
        editor.SimulateMouse(at, button, false);
        runFrames(1);
    };
    const auto materialOf = [&](const fs::path& path) -> const MaterialAsset* {
        for (const MaterialInfo& info : F().assets->Materials())
            if (fs::weakly_canonical(PathFromUtf8(info.path), ec) == fs::weakly_canonical(path, ec))
                return F().assets->Get(info.handle);
        return nullptr;
    };
    const bool screenshot = std::getenv("UNGINE_TEST_SCREENSHOT") != nullptr;
    if (screenshot)
        glfwSetWindowSize(F().window->Native(), 1600, 900);

    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    modelRefs.push_back(box);
    CHECK(F().Pump([&] { return Settled(box); }));
    const Entity e = scene.CreateEntity("Box");
    scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = box});
    scene.UpdateTransforms();
    runFrames(4);

    // Assign: undo / redo.
    CHECK(editor.AssignMaterial(e, file));
    Registry& r = scene.GetRegistry();
    CHECK(r.Has<MaterialOverrides>(e) && r.Get<MaterialOverrides>(e).materials.size() == 1);
    CHECK(editor.Undo() && !r.Has<MaterialOverrides>(e));
    CHECK(editor.Redo() && r.Has<MaterialOverrides>(e));
    editor.Select(e);
    for (int i = 0; i < 200 && !materialOf(file); ++i)
        runFrames(1);
    CHECK(materialOf(file) != nullptr);

    // The window + preview. (Its first size fits into the main window: that must not be tiny.)
    int width = 0, height = 0;
    glfwGetWindowSize(F().window->Native(), &width, &height);
    glfwSetWindowSize(F().window->Native(), 1280, 800);
    runFrames(6);
    editor.OpenAsset(file);
    MaterialEditor& me = editor.MaterialWindow();
    CHECK(me.IsOpen() && !me.IsInstance() && !me.Dirty());
    runFrames(20);
    CHECK(me.PreviewFrames() > 0);

    // A live edit of a parameter reaches the asset (unsaved).
    me.Graph().FindParameter("BaseColor")->value = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
    me.Commit();
    CHECK(me.Dirty());
    bool red = false;
    for (int i = 0; i < 200 && !red; ++i) {
        runFrames(1);
        if (const MaterialAsset* m = materialOf(file))
            red = m->block[m->ParameterSlot("BaseColor")] == glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
    }
    CHECK(red);

    // A broken parameter node: reported; undo removes it.
    const std::uint32_t broken = me.Graph().AddNode("Param.Scalar", {0.0f, 300.0f}, "Nope");
    me.Graph().Connect(broken, "Value", me.Graph().OutputNode()->id, "Opacity");
    me.Commit();
    runFrames(2);
    CHECK(std::any_of(me.Problems().begin(), me.Problems().end(), [&](const MaterialProblem& p) { return p.error && p.node == broken; }));
    CHECK(me.Undo() && !me.Graph().FindNode(broken));
    CHECK(me.Redo() && me.Graph().FindNode(broken));
    CHECK(me.Undo());
    runFrames(2);
    CHECK(std::none_of(me.Problems().begin(), me.Problems().end(), [](const MaterialProblem& p) { return p.error; }));

    // Palette by mouse: right click on the canvas, type, Enter.
    const glm::vec4 canvas = me.CanvasRect();
    CHECK(canvas.z > 100.0f && canvas.w > 100.0f);
    const auto fresnels = [&] {
        return std::ranges::count_if(me.Graph().nodes, [](const MaterialNode& n) { return n.type == "Utility.Fresnel"; });
    };
    const auto before = fresnels();
    click({canvas.x + canvas.z * 0.9f, canvas.y + canvas.w * 0.9f}, 1);
    runFrames(1);
    editor.SimulateText("Fresnel");
    runFrames(2);
    editor.SimulateKey("Enter", true);
    runFrames(1);
    editor.SimulateKey("Enter", false);
    runFrames(2);
    CHECK(fresnels() == before + 1);
    if (!screenshot)
        glfwSetWindowSize(F().window->Native(), width, height);

    CHECK(me.Save() && !me.Dirty());
    const auto saved = LoadMaterialGraph(file);
    CHECK(saved && saved->FindParameter("BaseColor")->value == glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
    runFrames(4); // inspector: material slots + parameters
    if (screenshot) {
        runFrames(30);
        CaptureScreen(std::getenv("UNGINE_TEST_SCREENSHOT"));
    }

    // An instance in the same window: an override reaches its asset.
    const fs::path instanceFile = dir / "Materials" / "Paint_Inst.uminst";
    MaterialInstanceFile instance;
    instance.parent = PathToUtf8(file);
    CHECK(SaveMaterialInstance(instanceFile, instance));
    editor.OpenAsset(instanceFile);
    CHECK(me.IsOpen() && me.IsInstance());
    runFrames(4);
    me.Instance().overrides.push_back({"BaseColor", MaterialParameterType::Vector, glm::vec4(0.0f, 1.0f, 0.0f, 1.0f), {}});
    me.Commit();
    CHECK(editor.AssignMaterial(e, instanceFile));
    bool green = false;
    for (int i = 0; i < 200 && !green; ++i) {
        runFrames(1);
        if (const MaterialAsset* m = materialOf(instanceFile))
            green = m->block[m->ParameterSlot("BaseColor")] == glm::vec4(0.0f, 1.0f, 0.0f, 1.0f);
    }
    CHECK(green);
    CHECK(me.Save());
    const auto savedInstance = LoadMaterialInstance(instanceFile);
    CHECK(savedInstance && savedInstance->overrides.size() == 1);

    // Scene files keep the material relative to the scene.
    const fs::path sceneFile = dir / "Main.scene.json";
    CHECK(editor.SaveScene(sceneFile));
    std::ifstream     in(sceneFile);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("Materials/Paint_Inst.uminst") != std::string::npos);
    CHECK(text.find(PathToUtf8(dir)) == std::string::npos);

    // A material function in the same window, then a material calling it: the call shows the pins
    // of the function, a preview follows.
    const fs::path functionFile = dir / "Materials" / "Tint.umatfn";
    CHECK(SaveMaterialGraph(functionFile, MakeDefaultMaterialFunction()));
    editor.OpenAsset(functionFile);
    CHECK(me.IsOpen() && me.IsFunction() && !me.IsInstance() && me.File().filename() == "Tint.umatfn");
    const auto errors = [&] { return std::ranges::count_if(me.Problems(), &MaterialProblem::error); };
    const auto compiled = [&](const fs::path& path) {
        for (int i = 0; i < 200 && !materialOf(path); ++i)
            runFrames(1);
        return materialOf(path) != nullptr;
    };
    CHECK(errors() == 0 && compiled(functionFile));
    const std::uint32_t extra = me.Graph().AddNode("Function.InputScalar", {0.0f, 160.0f}, "Strength");
    me.Selection() = {extra};
    me.Commit();
    CHECK(errors() == 1); // the name is taken
    runFrames(2);
    CHECK(me.Undo() && errors() == 0 && !me.Dirty());
    editor.OpenAsset(file);
    CHECK(!me.IsFunction() && !me.IsInstance());
    const std::uint32_t call = me.Graph().AddNode(kMaterialFunctionCallNode, {80.0f, 260.0f}, PathToUtf8(functionFile));
    CHECK(me.Graph().Connect(call, "Result", me.Graph().OutputNode()->id, "BaseColor"));
    me.Selection() = {call};
    me.Commit();
    CHECK(errors() == 0);
    runFrames(screenshot ? 60 : 4);
    if (screenshot)
        CaptureScreen((std::string(std::getenv("UNGINE_TEST_SCREENSHOT")) + ".function.png").c_str());
    CHECK(me.Undo());
    me.Close();
    runFrames(2);
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_SettingsUndoAndNestedPrefabs)
{
    // Settings in the scene history: renderer / physics settings (scene changes), project settings
    // and the editor view (no scene change), camera jumps; none while playing or from loading a
    // scene. Nested prefabs: the inspector shows the levels, Apply into the nested prefab, variants.
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      root = fs::temp_directory_path() / std::format("ungine_settings_undo_{}", std::random_device{}());
    const auto          templates = ProjectTemplates();
    const auto blank = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Blank"; });
    CHECK(blank != templates.end());
    if (blank == templates.end())
        return;
    std::optional<Project> project = Project::Create(root, "UndoGame", *blank);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = project->ContentDirectory();

    Scene                    scene;
    Registry&                r = scene.GetRegistry();
    PhysicsWorld             physics(*F().jobs, F().events, F().assets.get());
    SceneRenderer            sceneRenderer(*F().renderer, *F().context, *F().assets);
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    {
        Editor editor({.window        = *F().window,
                       .renderer      = *F().renderer,
                       .scene         = scene,
                       .assets        = *F().assets,
                       .sceneRenderer = sceneRenderer,
                       .camera        = camera,
                       .modelRefs     = modelRefs,
                       .physics       = &physics,
                       .project       = &*project,
                       .layoutFile    = {}});
        const auto runFrames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                F().window->PollEvents();
                F().events.Flush();
                editor.FixedUpdate(1.0f / 60.0f);
                F().assets->Update();
                editor.Update(1.0f / 60.0f);
                if (auto frame = F().renderer->BeginFrame()) {
                    editor.Render(*frame);
                    F().renderer->EndFrame(*frame);
                }
            }
        };
        runFrames(3);
        CHECK(!editor.CanUndo());

        // Renderer settings: one step, part of the scene.
        const float exposure = sceneRenderer.post.exposure;
        sceneRenderer.post.exposure = exposure + 1.5f;
        runFrames(2);
        CHECK(editor.UndoLabel() == "Renderer settings" && editor.HasUnsavedChanges());
        CHECK(editor.Undo() && sceneRenderer.post.exposure == exposure && !editor.HasUnsavedChanges());
        CHECK(editor.Redo() && sceneRenderer.post.exposure == exposure + 1.5f);
        runFrames(2);
        CHECK(editor.UndoLabel() == "Renderer settings" && !editor.CanRedo()); // the undo / redo made no new step

        // Physics settings.
        physics.settings.gravity.y = -3.0f;
        runFrames(2);
        CHECK(editor.UndoLabel() == "Physics settings");
        CHECK(editor.Undo() && physics.settings.gravity.y == -9.81f && editor.Redo() && physics.settings.gravity.y == -3.0f);

        // Save: project settings and the view are no scene changes.
        const fs::path sceneFile = content / "Scenes" / "Undo.scene.json";
        CHECK(editor.SaveScene(sceneFile) && !editor.HasUnsavedChanges());
        project->settings.saveVersion = 7;
        project->settings.audio.volume[0] = 0.25f;
        runFrames(2);
        CHECK(editor.UndoLabel() == "Project settings" && !editor.HasUnsavedChanges());
        sceneRenderer.post.debugView = DebugView::Normals;
        runFrames(2);
        CHECK(editor.UndoLabel() == "Viewport view" && !editor.HasUnsavedChanges());
        CHECK(editor.Undo() && sceneRenderer.post.debugView == DebugView::None);
        CHECK(editor.Undo() && project->settings.saveVersion == 1 && project->settings.audio.volume[0] == 1.0f);
        CHECK(!editor.HasUnsavedChanges() && editor.Redo() && project->settings.saveVersion == 7);

        // Camera: a jump (Focus) is a step; flying is not.
        const Entity box = scene.CreateEntity("Target");
        scene.EditTransform(box).position = {10.0f, 0.0f, -10.0f};
        scene.UpdateTransforms();
        runFrames(2);
        camera.position = {0.0f, 2.0f, 5.0f};
        runFrames(1);
        const glm::vec3 flown = camera.position;
        editor.Select(box);
        editor.FocusSelected();
        CHECK(editor.UndoLabel() == "Focus" && glm::length(camera.position - flown) > 1.0f);
        CHECK(editor.Undo() && camera.position == flown && editor.Redo() && camera.position != flown);

        // Play: settings changes are no steps, neither is Stop.
        const std::string beforePlay = editor.UndoLabel();
        editor.Play();
        runFrames(2);
        sceneRenderer.post.exposure = exposure - 1.0f;
        runFrames(2);
        editor.Stop();
        runFrames(2);
        CHECK(editor.UndoLabel() == beforePlay);
        sceneRenderer.post.exposure = exposure;
        runFrames(2);

        // Opening a scene loads its settings without a step.
        CHECK(editor.SaveScene(sceneFile));
        sceneRenderer.post.exposure = exposure + 3.0f;
        runFrames(2);
        CHECK(editor.OpenScene(sceneFile));
        runFrames(2);
        CHECK(!editor.CanUndo() && sceneRenderer.post.exposure == exposure);

        // Nested prefabs: a lamp inside a room.
        const Entity lamp = scene.CreateEntity("Lamp");
        r.Emplace<Light>(lamp, Light{});
        const Entity shade = scene.CreateEntity("Shade", lamp);
        r.Emplace<Tags>(shade, Tags{.values = {"shade"}});
        CHECK(editor.CreatePrefabFrom(lamp, content / "Prefabs" / "Lamp.uprefab"));
        const Entity room = scene.CreateEntity("Room");
        CHECK(scene.SetParent(lamp, room));
        CHECK(editor.CreatePrefabFrom(room, content / "Prefabs" / "Room.uprefab"));
        CHECK(PrefabLevels(scene, shade).size() == 2 && !r.Has<PrefabInstance>(lamp));
        editor.Select(shade);
        runFrames(3); // inspector: levels + "Apply to..."

        // Apply into the nested lamp prefab: undo takes back the scene and the file.
        const fs::path    lampFile   = content / "Prefabs" / "Lamp.uprefab";
        const std::string lampBefore = Vfs::ReadText(lampFile).value_or("");
        r.Get<Tags>(shade).values = {"shade", "applied"};
        editor.RunPrefabOp(Editor::PrefabOp::Apply, shade, {}, 1);
        runFrames(1);
        CHECK(editor.UndoLabel() == "Apply to Lamp.uprefab");
        {
            std::vector<ModelHandle> none;
            Scene                    check;
            const Entity lampCopy = InstantiatePrefab(check, nullptr, content / "Prefabs" / "Lamp.uprefab", NullEntity, Transform{}, none);
            const Entity shadeCopy = check.GetRegistry().Get<Hierarchy>(lampCopy).children.at(0);
            CHECK(check.GetRegistry().Get<Tags>(shadeCopy).Has("applied"));
        }
        CHECK(PrefabOverrides(scene, F().assets.get(), room).empty());
        const std::string   lampAfter = Vfs::ReadText(lampFile).value_or("");
        const std::uint64_t roomUuid = r.Get<Uuid>(room).value, shadeUuid = r.Get<Uuid>(shade).value;
        CHECK(editor.Undo() && Vfs::ReadText(lampFile).value_or("") == lampBefore && lampBefore != lampAfter);
        runFrames(1);
        (void)RefreshPrefabInstances(scene, F().assets.get(), modelRefs); // the instances fit the file again
        CHECK(!PrefabOverrides(scene, F().assets.get(), scene.FindByUuid(roomUuid)).empty());
        CHECK(r.Get<Tags>(scene.FindByUuid(shadeUuid)).Has("applied")); // edited by hand before the step
        WriteFile(lampFile, std::string_view("changed by another program"));
        CHECK(!editor.Redo() && editor.CanRedo() && Vfs::ReadText(lampFile).value_or("") == "changed by another program");
        WriteFile(lampFile, std::string_view(lampBefore));
        CHECK(editor.Redo() && Vfs::ReadText(lampFile).value_or("") == lampAfter);
        (void)RefreshPrefabInstances(scene, F().assets.get(), modelRefs);
        CHECK(PrefabOverrides(scene, F().assets.get(), scene.FindByUuid(roomUuid)).empty());

        // A variant of the room, placed and edited.
        const fs::path variant = editor.CreatePrefabVariantOf(content / "Prefabs" / "Room.uprefab");
        CHECK(fs::exists(variant) && fs::path(PrefabBase(variant)).filename() == "Room.uprefab");
        const Entity placed = editor.PlacePrefab(variant, {0.0f, 0.0f, -4.0f});
        CHECK(placed != NullEntity && r.Get<PrefabInstance>(placed).prefab.ends_with("Room_Variant.uprefab"));
        CHECK(r.Get<Hierarchy>(placed).children.size() == 1);
        editor.Select(placed);
        runFrames(3);
        CHECK(editor.Undo() && !r.Valid(placed));
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// Blueprint inheritance in the editor: child blueprint from the content browser, the Class section
// (parent, inherited variables with defaults, Override), Call Parent in the palette, play.
TEST_CASE(Editor_BlueprintInheritance)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir = fs::temp_directory_path() / ("ungine_gpu_p35_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    ScriptRegistry::Clear();

    Scene         scene;
    Registry&     r = scene.GetRegistry();
    ScriptSystem  scripts(F().events, nullptr, nullptr, F().assets.get());
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .scripts       = &scripts,
                   .layoutFile    = {}});
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame, 0.5f);
                F().renderer->EndFrame(*frame);
            }
        }
    };
    const auto printed = [&](std::string_view text) {
        return std::ranges::any_of(scripts.Messages(), [&](const ScriptMessage& m) { return m.text == text; });
    };

    // Parent on disk: Speed 1, Describe() -> "enemy", BeginPlay prints Describe and Speed.
    const fs::path baseFile = dir / "Enemy.ugraph";
    {
        ScriptGraph g;
        g.variables.push_back({"Speed", PinType::Float, 1.0f, false});
        CHECK(g.AddFunction("Describe"));
        g.FindFunction("Describe")->outputs = {{"Text", PinType::String}};
        g.FunctionSignatureChanged("Describe");
        for (ScriptNode& n : g.nodes)
            if (n.type == "Function.Return")
                n.defaults["Text"] = std::string("enemy");
        const std::uint32_t begin = g.AddNode("Event.BeginPlay", {});
        const std::uint32_t call  = g.AddNode("Function.Call", {200.0f, 0.0f}, "Describe");
        const std::uint32_t p1    = g.AddNode("Debug.Print", {400.0f, 0.0f});
        const std::uint32_t get   = g.AddNode("Variable.Get", {400.0f, 150.0f}, "Speed");
        const std::uint32_t p2    = g.AddNode("Debug.Print", {600.0f, 0.0f});
        CHECK(g.Connect(begin, "Out", call, "In").empty() && g.Connect(call, "Then", p1, "In").empty() &&
              g.Connect(call, "Text", p1, "Text").empty() && g.Connect(p1, "Then", p2, "In").empty() &&
              g.Connect(get, "Value", p2, "Text").empty());
        SaveScriptGraph(baseFile, g);
    }

    // Child blueprint (content browser): opened with the parent resolved, no own events.
    const fs::path childFile = editor.CreateChildBlueprint(baseFile);
    CHECK(childFile == dir / "Enemy_Child.ugraph" && fs::exists(childFile));
    ScriptGraphEditor& bp = editor.Blueprints();
    CHECK(bp.Graph() && bp.Graph()->parent == "Enemy.ugraph" && bp.Graph()->inherited && bp.ParentError().empty());
    if (!bp.Graph() || !bp.Graph()->inherited)
        return;
    CHECK(std::ranges::none_of(bp.Diagnostics(), &ScriptDiagnostic::error));
    runFrames(4); // Class section drawn

    // Override Describe (parent + "!"), Speed default 3, undo / redo keep the inheritance.
    bp.Edit("Override", [](ScriptGraph& g) {
        CHECK(g.OverrideFunction("Describe"));
        g.defaults["Speed"] = 3.0f;
        std::uint32_t parentCall = 0, ret = 0;
        for (const ScriptNode& n : g.nodes) {
            if (n.type == "Function.CallParent")
                parentCall = n.id;
            if (n.type == "Function.Return")
                ret = n.id;
        }
        const std::uint32_t append = g.AddNode("String.Append", {300.0f, 150.0f}, {}, "Describe");
        g.FindNode(append)->defaults["B"] = std::string("!");
        CHECK(g.Connect(parentCall, "Text", append, "A").empty() && g.Connect(append, "Result", ret, "Text").empty());
    });
    CHECK(std::ranges::none_of(bp.Diagnostics(), &ScriptDiagnostic::error));
    CHECK(bp.Undo() && bp.Graph()->inherited && bp.Graph()->functions.empty());
    CHECK(bp.Redo() && bp.Graph()->inherited && bp.Graph()->functions.size() == 1);
    bp.OpenScope("Describe");
    runFrames(3);
    bp.OpenScope({});
    // A broken parent shows up as an error; back to the real one.
    CHECK(!bp.SetParentClass(dir / "Missing.ugraph") && !bp.ParentError().empty());
    CHECK(std::ranges::any_of(bp.Diagnostics(), &ScriptDiagnostic::error));
    CHECK(bp.Undo() && bp.ParentError().empty() && bp.Graph()->parent == "Enemy.ugraph");
    CHECK(!bp.SetParentClass(childFile)); // not its own parent
    CHECK(bp.Save());

    // Refactoring: renaming Speed in the parent follows into the child (open) and a grandchild file.
    const fs::path grandFile = dir / "Orc.ugraph";
    {
        ScriptGraph g;
        g.parent = "Enemy_Child.ugraph";
        g.AddNode("Variable.Get", {}, "Speed");
        SaveScriptGraph(grandFile, g);
    }
    bp.SetSearchRoot(dir);
    CHECK(bp.Open(baseFile) && bp.Graph() && bp.Graph()->FindVariable("Speed"));
    bp.Edit("Rename", [](ScriptGraph& g) { g.RenameVariable("Speed", "Pace"); });
    CHECK(bp.RenameInChildClasses(false, "Speed", "Pace") == 2);
    CHECK(LoadScriptGraph(grandFile).nodes.at(0).param == "Pace");
    CHECK(bp.Open(childFile) && bp.Graph()->defaults.contains("Pace") && !bp.Graph()->defaults.contains("Speed"));
    CHECK(std::ranges::none_of(bp.Diagnostics(), &ScriptDiagnostic::error));
    // Move to parent: a variable and a function; a function using a child-only variable stays.
    bp.Edit("Add", [](ScriptGraph& g) {
        g.variables.push_back({"Armor", PinType::Int, std::int32_t{2}, false});
        g.variables.push_back({"Secret", PinType::Int, std::int32_t{0}, false});
        CHECK(g.AddFunction("Shout") && g.AddFunction("Peek"));
        g.AddNode("Variable.Get", {}, "Secret", "Peek");
    });
    CHECK(bp.MoveToParentClass(false, "Armor").empty());
    CHECK(bp.MoveToParentClass(true, "Shout").empty());
    CHECK(bp.MoveToParentClass(true, "Peek").find("Cannot move") != std::string::npos);
    const ScriptGraph* parentGraph = bp.Find(baseFile);
    CHECK(parentGraph && std::ranges::any_of(parentGraph->variables, [](const ScriptVariable& v) { return v.name == "Armor"; }) &&
          std::ranges::any_of(parentGraph->functions, [](const ScriptFunction& f) { return f.name == "Shout"; }));
    CHECK(std::ranges::none_of(bp.Graph()->variables, [](const ScriptVariable& v) { return v.name == "Armor"; }) &&
          std::ranges::none_of(bp.Graph()->functions, [](const ScriptFunction& f) { return f.name == "Shout"; }) &&
          std::ranges::any_of(bp.Graph()->functions, [](const ScriptFunction& f) { return f.name == "Peek"; }));
    CHECK(std::ranges::none_of(bp.Diagnostics(), &ScriptDiagnostic::error));
    runFrames(3);
    CHECK(bp.SaveAll());

    // Play: the child runs the parent's BeginPlay with its own Describe and default.
    const Entity orc = scene.CreateEntity("Orc");
    r.Emplace<ScriptComponent>(orc, ScriptComponent{PathToUtf8(childFile)});
    runFrames(2);
    editor.Play();
    runFrames(3);
    CHECK(printed("enemy!") && printed("3") && !printed("1"));
    CHECK(scripts.InstancesOf(baseFile).size() == 1);
    editor.Stop();
    runFrames(2);

    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Navigation_MeshColliderReloadRebuildsTiles)
{
    // A reload that changes a mesh collider's triangles but keeps its index count and bounds (the
    // same quad split along the other diagonal) rebuilds the navmesh; nothing else does.
    const fs::path dir = fs::temp_directory_path() / std::format("ungine_nav_reload_{}", std::random_device{}());
    fs::create_directories(dir);
    WriteFile(dir / "floor.gltf", QuadGltf(5.0f, ""));
    AssetManagerDesc desc;
    desc.textures.cacheDirectory = dir / "cache";
    {
        AssetManager      assets(*F().renderer, *F().jobs, F().events, desc);
        const auto        pump  = [&](const std::function<bool()>& done) {
            return F().Pump([&] {
                assets.Update();
                return done();
            });
        };
        const ModelHandle model = assets.LoadModel(dir / "floor.gltf");
        CHECK(pump([&] { return assets.State(model) == AssetState::Ready; }));

        Scene        scene;
        const Entity floor = scene.CreateEntity("Floor");
        scene.EditTransform(floor).rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
        scene.GetRegistry().Emplace<MeshRenderer>(floor, MeshRenderer{.model = model, .meshIndex = 0});
        scene.GetRegistry().Emplace<RigidBody>(floor, RigidBody{.type = BodyType::Static});
        scene.GetRegistry().Emplace<Collider>(floor, Collider{.shape = ColliderShape::Mesh});
        const Entity bounds = scene.CreateEntity("Bounds");
        scene.GetRegistry().Emplace<NavMeshBounds>(bounds, NavMeshBounds{.halfExtents = {6.0f, 2.0f, 6.0f}});
        scene.UpdateTransforms();

        NavigationWorld navigation(F().jobs.get(), &assets, nullptr);
        navigation.Update(scene, 1.0f / 60.0f);
        navigation.Flush(scene);
        CHECK(navigation.Stats().sources == 1 && navigation.Stats().tiles > 0);
        const std::uint64_t built = navigation.Stats().tilesBuilt;
        navigation.Update(scene, 1.0f / 60.0f);
        navigation.Flush(scene);
        CHECK(navigation.Stats().tilesBuilt == built); // unchanged sources: nothing rebuilt

        const std::uint32_t revision = assets.Revision(model);
        WriteFile(dir / "floor.gltf", QuadGltf(5.0f, "", true));
        CHECK(assets.Reload(model));
        CHECK(pump([&] { return assets.Revision(model) != revision && assets.State(model) == AssetState::Ready; }));
        navigation.Update(scene, 1.0f / 60.0f);
        navigation.Flush(scene);
        CHECK(navigation.Stats().tilesBuilt > built && navigation.Stats().tiles > 0);
        const std::uint64_t rebuilt = navigation.Stats().tilesBuilt;
        navigation.Update(scene, 1.0f / 60.0f);
        navigation.Flush(scene);
        CHECK(navigation.Stats().tilesBuilt == rebuilt);
        navigation.Reset();
        assets.Release(model);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// PCSS: the penumbra widens with the distance between receiver and blocker (sun angle for the
// cascades, source radius for local lights); without a source size the edge stays as sharp as PCF.
TEST_CASE(Render_SoftShadowsContactHardening)
{
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));

    Scene     scene;
    Registry& r   = scene.GetRegistry();
    const auto add = [&](glm::vec3 position, glm::vec3 scale) {
        const Entity e = scene.CreateEntity("E");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    };
    add({0.0f, -0.5f, 0.0f}, {40.0f, 1.0f, 40.0f}); // ground
    add({0.0f, 2.0f, 0.0f}, {0.2f, 4.0f, 3.0f});    // wall: its shadow falls along +x, edges at z = +-1.5
    scene.UpdateTransforms();

    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled             = false;
    renderer.post.autoExposure       = false;
    renderer.ao.enabled              = false;
    renderer.shadows.resolution      = 1024;
    renderer.shadows.maxDistance     = 20.0f;
    renderer.shadows.maxSoftness     = 32.0f;
    renderer.lighting.sky.sunDirection = glm::normalize(glm::vec3(1.0f, -1.0f, 0.0f));
    const glm::vec3  eye{2.0f, 7.0f, -1.5f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(2.0f, 0.0f, -1.5f), glm::vec3(0.0f, 0.0f, -1.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    // Width (world units) of the transition across the shadow edge z = -1.5 at distance x from the wall.
    const auto edgeWidth = [&](const std::vector<std::uint8_t>& image, float x) {
        std::vector<float> lum;
        for (float z = -3.4f; z <= -0.4f; z += 0.02f) {
            const glm::vec4 clip = camera.projection * camera.view * glm::vec4(x, 0.0f, z, 1.0f);
            const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
            const glm::ivec3 p   = PixelAt(image, std::clamp(static_cast<int>((ndc.x * 0.5f + 0.5f) * 160.0f), 0, 159),
                                           std::clamp(static_cast<int>((0.5f - ndc.y * 0.5f) * 120.0f), 0, 119));
            lum.push_back(static_cast<float>(p.r + p.g + p.b));
        }
        const auto [lo, hi] = std::minmax_element(lum.begin(), lum.end());
        const float span    = *hi - *lo;
        float       width   = 0.0f;
        for (const float l : lum)
            width += l > *lo + 0.15f * span && l < *hi - 0.15f * span ? 0.02f : 0.0f;
        return std::pair{width, span};
    };

    const std::vector<std::uint8_t> hard = RenderImage(renderer, scene, camera, 3);
    const auto [hardNear, hardSpan] = edgeWidth(hard, 0.6f);
    const auto [hardFar, hardFarSpan] = edgeWidth(hard, 3.4f);
    CHECK(hardSpan > 60.0f && hardFarSpan > 60.0f); // lit ground next to the wall's shadow
    CHECK(hardFar < 0.2f);

    renderer.shadows.sunAngle = 4.0f;
    const std::vector<std::uint8_t> soft = RenderImage(renderer, scene, camera, 3);
    const auto [softNear, softSpan] = edgeWidth(soft, 0.6f);
    const auto [softFar, softFarSpan] = edgeWidth(soft, 3.4f);
    std::printf("  PCSS edge widths: hard %.2f/%.2f, soft %.2f/%.2f\n", hardNear, hardFar, softNear, softFar);
    CHECK(softSpan > 60.0f);
    CHECK(softFar > softNear + 0.15f); // contact hardening
    CHECK(softFar > hardFar + 0.15f);
    CHECK(softNear < 0.25f);           // still sharp close to the wall

    // Local light: a point light with a source radius softens its shadow the same way.
    renderer.shadows.enabled            = false;
    renderer.lighting.sky.sunIntensity  = 0.0f;
    renderer.localShadows.maxSoftness   = 32.0f;
    const Entity lamp = scene.CreateEntity("Lamp");
    r.Emplace<Light>(lamp, Light{.type = LightType::Point, .intensity = 400.0f, .range = 30.0f});
    scene.EditTransform(lamp).position = {-4.0f, 8.0f, 0.0f}; // shadow of the wall top ends at x = 4
    scene.UpdateTransforms();
    const std::vector<std::uint8_t> pointHard = RenderImage(renderer, scene, camera, 3);
    r.Get<Light>(lamp).sourceRadius = 0.6f;
    scene.MarkChanged(lamp);
    const std::vector<std::uint8_t> pointSoft = RenderImage(renderer, scene, camera, 3);
    const float pointHardFar = edgeWidth(pointHard, 2.0f).first, pointSoftFar = edgeWidth(pointSoft, 2.0f).first;
    std::printf("  PCSS point light edge: hard %.2f, soft %.2f\n", pointHardFar, pointSoftFar);
    CHECK(edgeWidth(pointHard, 2.0f).second > 60.0f);
    CHECK(pointSoftFar > pointHardFar + 0.15f);

    // The settings travel with the scene's renderer settings.
    SceneRenderer copy(*F().renderer, *F().context, *F().assets);
    ApplyRendererSettingsText(copy, RendererSettingsText(renderer));
    CHECK(copy.shadows.sunAngle == 4.0f && copy.shadows.maxSoftness == 32.0f && copy.localShadows.maxSoftness == 32.0f);
    F().assets->Release(box);
}

// Cached far cascades look like freshly drawn ones, stay correct when a caster moves or goes, and
// the user's quality level never changes the scene's settings.
TEST_CASE(Render_CachedCascades)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const ModelHandle   box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));
    Scene      scene;
    Registry&  r   = scene.GetRegistry();
    const auto add = [&](glm::vec3 position, glm::vec3 scale) {
        const Entity e = scene.CreateEntity("E");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    };
    add({0.0f, -0.5f, -20.0f}, {80.0f, 1.0f, 80.0f});
    for (int i = 0; i < 6; ++i)
        add({-6.0f + 2.4f * static_cast<float>(i), 1.5f, -6.0f - 5.0f * static_cast<float>(i)}, {0.8f, 3.0f, 0.8f});
    const Entity mover = add({4.0f, 2.0f, -28.0f}, {3.0f, 4.0f, 3.0f});
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.taa.enabled               = false;
    renderer.post.autoExposure         = false;
    renderer.ao.enabled                = false;
    renderer.ssr.enabled               = false;
    renderer.shadows.maxDistance       = 60.0f;
    renderer.lighting.sky.sunDirection = glm::normalize(glm::vec3(0.6f, -0.7f, -0.3f));
    const auto cameraAt = [](const glm::vec3& eye) {
        return CameraData{.view       = glm::lookAt(eye, eye + glm::vec3(0.0f, -0.35f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                          .position   = eye};
    };
    for (const bool gpuDriven : {true, false}) {
        renderer.culling.gpuDriven = gpuDriven;
        const CameraData home = cameraAt({0.0f, 6.0f, 4.0f}), step = cameraAt({0.4f, 6.0f, 3.7f});
        renderer.shadows.cacheFar = true;
        (void)RenderImage(renderer, scene, home, 4);
        CHECK(renderer.Stats().cascadesDrawn == 2);
        // Casters hidden from `home` but not from `step` are in the kept maps too.
        const auto cached = RenderImage(renderer, scene, step, 1);
        CHECK(renderer.Stats().cascadesDrawn == 2);
        renderer.shadows.cacheFar = false;
        const auto fresh = RenderImage(renderer, scene, step, 2);
        CHECK(renderer.Stats().cascadesDrawn == 4);
        renderer.shadows.enabled = false;
        const auto none = RenderImage(renderer, scene, step, 2);
        renderer.shadows.enabled = true;
        std::printf("    %s: cached differs from fresh in %zu pixels (shadows cover %zu)\n", gpuDriven ? "GPU" : "CPU",
                    DifferentPixels(cached, fresh), DifferentPixels(none, fresh));
        CHECK(DifferentPixels(none, fresh) > 150);
        CHECK(DifferentPixels(cached, fresh) < DifferentPixels(none, fresh) / 6); // shadow edges, 12 % larger texels

        // The far box moves: after 4 frames the kept maps show it at its new place.
        renderer.shadows.cacheFar = true;
        (void)RenderImage(renderer, scene, step, 4);
        scene.EditTransform(mover).position.x = -5.0f;
        scene.UpdateTransforms();
        const auto moved = RenderImage(renderer, scene, step, 5);
        renderer.shadows.cacheFar = false;
        const auto movedFresh = RenderImage(renderer, scene, step, 2);
        CHECK(DifferentPixels(moved, fresh) > 150);
        CHECK(DifferentPixels(moved, movedFresh) < DifferentPixels(none, fresh) / 6);
        scene.EditTransform(mover).position.x = 4.0f;
        scene.UpdateTransforms();
    }

    // Quality level: drawn with less, stored as before.
    renderer.shadows.cacheFar = true;
    renderer.taa.enabled      = true;
    renderer.ao.enabled       = true;
    const std::string settings = RendererSettingsText(renderer);
    renderer.quality           = GraphicsQuality::Low;
    (void)RenderImage(renderer, scene, cameraAt({0.0f, 6.0f, 4.0f}), 2);
    CHECK(renderer.Stats().renderWidth == 120); // 75 %
    CHECK(RendererSettingsText(renderer) == settings);
    SceneFeatures features;
    features.shadows.resolution = 512;
    features.taa.renderScale    = 0.6f;
    LimitQuality(features, GraphicsQuality::Low); // never raises
    CHECK(features.shadows.resolution == 512 && features.taa.renderScale == 0.6f && !features.ssr.enabled);

    // Dynamic resolution: an impossible frame rate ends at the lowest scale; the output keeps its
    // size and the TAA history survives the new scene targets.
    renderer.quality = GraphicsQuality::High;
    if (F().renderer->Profiler().Supported()) {
        renderer.dynamicResolution = {.enabled = true, .targetFps = 100000.0f};
        (void)RenderImage(renderer, scene, cameraAt({0.0f, 6.0f, 4.0f}), 60);
        CHECK(renderer.Stats().renderWidth == 80 && renderer.Stats().renderHeight == 60);
        renderer.dynamicResolution.enabled = false;
        (void)RenderImage(renderer, scene, cameraAt({0.0f, 6.0f, 4.0f}), 1);
        CHECK(renderer.Stats().renderWidth == 160);
    }
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
    F().assets->Release(box);
}

// TAA upscaling: half the resolution per axis, TAA reconstructs the output; the converged image is
// close to the full-resolution one, smoother than the half-resolution frame shown without
// accumulation, and picking/outline still address the scene-resolution ID target.
TEST_CASE(Render_TaaUpscaling)
{
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));
    Scene        scene;
    const Entity e = scene.CreateEntity("Box");
    scene.GetRegistry().Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
    scene.EditTransform(e).rotation = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.bloom        = false;
    renderer.taa.sharpness     = 0.0f;
    const CameraData camera    = FrontCamera(3.0f);
    const auto meanDifference  = [](const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
        double sum = 0.0;
        for (std::size_t i = 0; i + 3 < a.size(); i += 4)
            sum += std::abs(int{a[i]} - int{b[i]}) + std::abs(int{a[i + 1]} - int{b[i + 1]}) + std::abs(int{a[i + 2]} - int{b[i + 2]});
        return sum / static_cast<double>(a.size() / 4);
    };

    const auto full = RenderImage(renderer, scene, camera, 24);
    CHECK(renderer.Stats().renderWidth == 160 && renderer.Stats().renderHeight == 120);
    renderer.taa.renderScale = 0.5f;
    renderer.ResetHistory();
    const auto first = RenderImage(renderer, scene, camera, 1); // no history: filtered half resolution
    CHECK(renderer.Stats().renderWidth == 80 && renderer.Stats().renderHeight == 60);
    const auto upscaled = RenderImage(renderer, scene, camera, 32);
    const double firstError = meanDifference(first, full), upscaledError = meanDifference(upscaled, full);
    std::printf("    mean difference to full resolution: first frame %.2f, converged %.2f; stable %zu\n", firstError,
                upscaledError, DifferentPixels(upscaled, RenderImage(renderer, scene, camera, 1)));
    CHECK(upscaledError < firstError * 0.8);
    CHECK(upscaledError < 6.0);
    CHECK(DifferentPixels(upscaled, RenderImage(renderer, scene, camera, 1)) < 20);

    // Without TAA the render scale is ignored.
    renderer.taa.enabled = false;
    (void)RenderImage(renderer, scene, camera, 1);
    CHECK(renderer.Stats().renderWidth == 160);
    renderer.taa.enabled = true;

    // Picking: output pixel -> scene-resolution ID target.
    renderer.overlay.picking = true;
    std::optional<Entity> picked;
    bool                  requested = false;
    for (int i = 0; i < 8 && !picked; ++i)
        if (auto frame = F().renderer->BeginFrame()) {
            if (!requested) {
                renderer.RequestPick(frame->extent.width / 2, frame->extent.height / 2);
                requested = true;
            }
            renderer.Render(*frame, scene, camera);
            F().renderer->EndFrame(*frame);
            picked = renderer.TakePickResult();
        }
    CHECK(picked.has_value() && *picked == e);
    renderer.overlay.picking = false;
    F().assets->Release(box);
}

// Temporal AO (with TAA): half the slices per frame, accumulated over frames. The converged AO
// matches the per-frame AO on average, is less noisy, the lit image holds still, and a moved box leaves no
// ghost (history clamped to this frame's range).
TEST_CASE(Render_TemporalAmbientOcclusion)
{
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));
    Scene     scene;
    Registry& r = scene.GetRegistry();
    const auto add = [&](glm::vec3 position, glm::vec3 scale) {
        const Entity e = scene.CreateEntity("E");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    };
    add({0.0f, -0.5f, 0.0f}, {20.0f, 1.0f, 20.0f});
    const Entity cube = add({0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f});
    scene.UpdateTransforms();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    renderer.post.autoExposure = false;
    renderer.post.debugView    = DebugView::AmbientOcclusion;
    renderer.taa.sharpness     = 0.0f;
    const glm::vec3  eye{2.0f, 2.5f, 3.0f};
    const CameraData camera{.view       = glm::lookAt(eye, glm::vec3(0.0f, 0.3f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                            .projection = PerspectiveReverseZ(glm::radians(60.0f), 160.0f / 120.0f, 0.05f),
                            .position   = eye};
    const auto stats = [](const std::vector<std::uint8_t>& image) { // mean AO, gradient energy (noise)
        double mean = 0.0, energy = 0.0;
        for (int y = 0; y < 120; ++y)
            for (int x = 0; x < 160; ++x) {
                const int v = image[(static_cast<std::size_t>(y) * 160 + static_cast<std::size_t>(x)) * 4];
                mean += v;
                if (x + 1 < 160)
                    energy += std::abs(v - int{image[(static_cast<std::size_t>(y) * 160 + static_cast<std::size_t>(x) + 1) * 4]});
            }
        return std::pair{mean / (160.0 * 120.0), energy / (160.0 * 120.0)};
    };

    renderer.ao.temporal = false;
    const auto perFrame = RenderImage(renderer, scene, camera, 8);
    renderer.ao.temporal = true;
    const auto accumulated = RenderImage(renderer, scene, camera, 16);
    const auto [frameMean, frameNoise] = stats(perFrame);
    const auto [tMean, tNoise]         = stats(accumulated);
    std::printf("    AO mean %.1f/%.1f, noise %.2f/%.2f (per frame/temporal)\n", frameMean, tMean, frameNoise, tNoise);
    CHECK(frameMean < 250.0 && std::abs(frameMean - tMean) < 4.0); // occlusion present, same on average
    CHECK(tNoise <= frameNoise * 0.8);
    // The rotating noise is visible in the raw AO view only: the lit, TAA-resolved image holds still.
    // (Compared with the same TAA image without temporal AO: edges always shimmer a little.)
    renderer.post.debugView = DebugView::None;
    renderer.ao.temporal    = false;
    const auto        base         = RenderImage(renderer, scene, camera, 16);
    const std::size_t baseUnstable = DifferentPixels(base, RenderImage(renderer, scene, camera, 1));
    renderer.ao.temporal = true;
    const auto        lit          = RenderImage(renderer, scene, camera, 16);
    const std::size_t litUnstable  = DifferentPixels(lit, RenderImage(renderer, scene, camera, 1));
    std::printf("    lit image unstable pixels: %zu (without temporal AO %zu)\n", litUnstable, baseUnstable);
    CHECK(litUnstable <= baseUnstable + 10);
    renderer.post.debugView = DebugView::AmbientOcclusion;

    // Move the cube away: its old contact shadow must not linger.
    scene.EditTransform(cube).position.x = 3.0f;
    scene.UpdateTransforms();
    const auto moved = RenderImage(renderer, scene, camera, 3);
    renderer.ao.temporal = false;
    const auto reference = RenderImage(renderer, scene, camera, 3);
    std::printf("    after the move: mean %.1f vs %.1f\n", stats(moved).first, stats(reference).first);
    CHECK(std::abs(stats(moved).first - stats(reference).first) < 3.0);
    F().assets->Release(box);
}

namespace {
void PlainLook(SceneRenderer& renderer, const glm::vec3& background)
{
    renderer.taa.enabled              = false;
    renderer.post.autoExposure        = false;
    renderer.post.bloom               = false;
    renderer.post.tonemapper          = Tonemapper::None;
    renderer.shadows.resolution       = 512;
    renderer.lighting.plainBackground = true;
    renderer.lighting.background      = background;
}
CameraData ParallelCamera(const glm::vec3& position, float viewHeight)
{
    return CameraFromWorld(glm::translate(glm::mat4(1.0f), position), CameraComponent{.parallel = true, .viewHeight = viewHeight}, 160.0f / 120.0f);
}
bool About(const glm::ivec3& a, const glm::ivec3& b, int tolerance = 12)
{
    return std::abs(a.r - b.r) <= tolerance && std::abs(a.g - b.g) <= tolerance && std::abs(a.b - b.b) <= tolerance;
}
} // namespace

// Pictures in the world: colors, sheets, mirroring, repeating, what lies in front, hard and soft pixels.
TEST_CASE(Render_Sprites)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir          = fs::temp_directory_path() / "ungine_tests" / "sprites";
    fs::create_directories(dir);
    // A sheet of two pictures: left half red over yellow, right half green with a transparent lower half.
    std::vector<std::uint8_t> pixels(16 * 8 * 4);
    for (std::size_t y = 0; y < 8; ++y)
        for (std::size_t x = 0; x < 16; ++x) {
            const std::uint8_t cells[2][2][4] = {{{255, 0, 0, 255}, {0, 255, 0, 255}}, {{255, 255, 0, 255}, {0, 255, 0, 0}}};
            std::copy_n(cells[y / 4][x / 8], 4, pixels.begin() + static_cast<std::ptrdiff_t>((y * 16 + x) * 4));
        }
    WriteFile(dir / "sheet.png", EncodePng(pixels, 16, 8));
    WriteFile(dir / "blue.png", SolidPng(0, 0, 255));
    // Left half white, right half black: mirroring, filters.
    std::vector<std::uint8_t> halves;
    for (int i = 0; i < 2 * 2; ++i)
        halves.insert(halves.end(), 4, i % 2 == 0 ? std::uint8_t{255} : std::uint8_t{0});
    for (std::size_t i = 3; i < halves.size(); i += 4)
        halves[i] = 255;
    WriteFile(dir / "halves.png", EncodePng(halves, 2, 2));

    Scene         scene;
    Registry&     r = scene.GetRegistry();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    PlainLook(renderer, glm::vec3(1.0f)); // white
    const CameraData camera = ParallelCamera({0.0f, 0.0f, 20.0f}, 6.0f); // 20 pixels per meter
    const auto       add    = [&](const char* file, glm::vec3 position, float pixelsPerMeter) {
        const Entity e = scene.CreateEntity("Sprite");
        scene.EditTransform(e).position = position;
        r.Emplace<Sprite>(e, Sprite{.image = PathToUtf8(dir / file), .pixelsPerMeter = pixelsPerMeter});
        return e;
    };
    const auto render = [&](std::uint32_t expected) {
        scene.UpdateTransforms();
        std::vector<std::uint8_t> image;
        CHECK(F().Pump([&] {
            image = RenderImage(renderer, scene, camera, 1);
            return renderer.Stats().sprites == expected;
        }));
        return RenderImage(renderer, scene, camera, 2);
    };
    const auto at = [&](const std::vector<std::uint8_t>& image, float x, float y) {
        return PixelAt(image, static_cast<int>(80.0f + x * 20.0f), static_cast<int>(60.0f - y * 20.0f));
    };
    const glm::ivec3 white(255), red(255, 0, 0), green(0, 255, 0), yellow(255, 255, 0), blue(0, 0, 255), black(0);

    // One picture of the sheet, 2 x 2 m, with its true colors; its neighbor does not shine in.
    const Entity sheet      = add("sheet.png", {0.0f, 0.0f, 0.0f}, 4.0f);
    r.Get<Sprite>(sheet).columns = 2;
    std::vector<std::uint8_t> image = render(1);
    CHECK(About(at(image, -0.5f, 0.5f), red) && About(at(image, 0.9f, 0.5f), red) && About(at(image, 0.9f, -0.5f), yellow));
    CHECK(About(at(image, 1.2f, 0.5f), white) && About(at(image, 0.0f, 1.3f), white));
    r.Get<Sprite>(sheet).frame = 1; // transparent below
    image                      = render(1);
    CHECK(About(at(image, -0.9f, 0.5f), green) && About(at(image, 0.0f, -0.6f), white));
    r.Get<Sprite>(sheet).flipY = true;
    image                      = render(1);
    CHECK(About(at(image, 0.0f, -0.5f), green) && About(at(image, 0.0f, 0.6f), white));

    // Order before distance; without an order the nearer one is in front.
    const Entity plate = add("blue.png", {0.0f, -0.5f, -2.0f}, 16.0f);
    image              = render(2);
    CHECK(About(at(image, 0.0f, -0.5f), green));
    r.Get<Sprite>(plate).order = 1;
    image                      = render(2);
    CHECK(About(at(image, 0.0f, -0.5f), blue) && About(at(image, 0.8f, -0.5f), green));
    CHECK(renderer.Sprites().size() == 2 && renderer.Sprites().back().entity == plate);

    // Half transparent, tinted.
    r.Get<Sprite>(plate).color = {0.0f, 0.0f, 0.0f, 0.5f};
    image                      = render(2);
    const glm::ivec3 mixed     = at(image, 0.0f, -0.5f);
    CHECK(mixed.g > 90 && mixed.g < 215 && mixed.r < 12);
    scene.DestroyEntity(plate);
    scene.DestroyEntity(sheet);

    // Hard pixels have an edge in the middle, soft ones a transition; mirrored; repeated.
    const Entity pair = add("halves.png", {0.0f, 0.0f, 0.0f}, 0.5f); // 4 x 4 m
    Sprite&      s    = r.Get<Sprite>(pair);
    s.smooth          = false;
    renderer.lighting.background = {0.0f, 1.0f, 0.0f};
    image = render(1);
    CHECK(About(at(image, -0.2f, 0.0f), white) && About(at(image, 0.2f, 0.0f), black) && About(at(image, 2.5f, 0.0f), green));
    r.Get<Sprite>(pair).smooth = true;
    image                      = render(1);
    const int soft             = at(image, -0.2f, 0.0f).g;
    CHECK(soft > 30 && soft < 235);
    r.Get<Sprite>(pair).smooth = false;
    r.Get<Sprite>(pair).flipX  = true;
    image                      = render(1);
    CHECK(About(at(image, -1.0f, 0.0f), black) && About(at(image, 1.0f, 0.0f), white));
    r.Get<Sprite>(pair).flipX          = false;
    r.Get<Sprite>(pair).pixelsPerMeter = 2.0f; // 1 m
    r.Get<Sprite>(pair).repeat         = {4.0f, 1.0f};
    image                              = render(1);
    for (int i = 0; i < 4; ++i)
        CHECK(About(at(image, -1.75f + static_cast<float>(i), 0.0f), white) && About(at(image, -1.25f + static_cast<float>(i), 0.0f), black));
    scene.DestroyEntity(pair);

    // A solid thing in front hides it, one behind does not.
    const ModelHandle box = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f, .baseColor = {0.5f, 0.0f, 0.5f, 1.0f}});
    CHECK(F().Pump([&] { return Settled(box); }));
    const Entity solid = scene.CreateEntity("Box");
    r.Emplace<MeshRenderer>(solid, MeshRenderer{.model = box, .meshIndex = 0});
    scene.EditTransform(solid).position = {0.0f, 0.0f, 2.0f};
    const Entity wall = add("blue.png", {0.0f, 0.0f, 0.0f}, 8.0f); // 2 x 2 m
    image             = render(1);
    CHECK(!About(at(image, 0.0f, 0.0f), blue, 60) && About(at(image, 0.8f, 0.0f), blue));
    scene.EditTransform(solid).position.z = -2.0f;
    image                                 = render(1);
    CHECK(About(at(image, 0.0f, 0.0f), blue));

    // Lit: dark without light, a lamp in front lights its middle.
    scene.DestroyEntity(solid);
    r.Get<Sprite>(wall).lit            = true;
    renderer.lighting.sky.sunIntensity = 0.0f;
    renderer.lighting.sky.skyIntensity = 0.0f;
    renderer.lighting.iblIntensity     = 0.0f;
    image                              = render(1);
    CHECK(About(at(image, 0.0f, 0.0f), black));
    const Entity lamp = scene.CreateEntity("Lamp");
    r.Emplace<Light>(lamp, Light{.type = LightType::Point, .intensity = 3.0f, .range = 1.5f});
    scene.EditTransform(lamp).position = {0.0f, 0.0f, 0.8f};
    image                              = render(1);
    CHECK(at(image, 0.0f, 0.0f).b > 60 && at(image, 0.0f, 0.0f).b > at(image, 0.9f, 0.9f).b + 30);

    // Fine stripes that move over an empty background with TAA: the history follows them, they stay black and white.
    scene.DestroyEntity(lamp);
    Sprite& stripes        = r.Get<Sprite>(wall);
    stripes.image          = PathToUtf8(dir / "halves.png");
    stripes.pixelsPerMeter = 10.0f; // 2 pixels each
    stripes.repeat         = {10.0f, 10.0f};
    stripes.lit = stripes.smooth = false;
    (void)render(1);
    renderer.taa.enabled = true;
    const auto contrast  = [&](float step) {
        for (int i = 0; i <= 16; ++i) {
            scene.EditTransform(wall).position = {-1.0f + step * static_cast<float>(i), 0.0f, 0.0f};
            scene.UpdateTransforms();
            image = RenderImage(renderer, scene, camera, 1);
        }
        int       sum    = 0;
        const int center = static_cast<int>(80.0f + (-1.0f + step * 16.0f) * 20.0f);
        for (int x = center - 12; x < center + 12; ++x)
            sum += std::abs(PixelAt(image, x, 60).g - PixelAt(image, x + 1, 60).g);
        return sum / 24;
    };
    const int still = contrast(0.0f), moving = contrast(0.15f); // 3 pixels per frame
    std::printf("  stripes with TAA: contrast %d still, %d moving\n", still, moving);
    CHECK(moving > still * 7 / 10);

    F().assets->Release(box);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// A scene without perspective: sizes, light, shadow, ambient occlusion and fog are where they belong.
TEST_CASE(Render_WithoutPerspective)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const ModelHandle   box          = F().assets->CreatePrimitive({.shape = PrimitiveShape::Box, .size = 1.0f});
    CHECK(F().Pump([&] { return Settled(box); }));
    Scene      scene;
    Registry&  r   = scene.GetRegistry();
    const auto add = [&](glm::vec3 position, glm::vec3 scale) {
        const Entity e = scene.CreateEntity("Box");
        r.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        scene.EditTransform(e).position = position;
        scene.EditTransform(e).scale    = scale;
        return e;
    };
    add({-2.0f, 0.0f, 5.0f}, glm::vec3(1.0f));
    add({2.0f, 0.0f, -300.0f}, glm::vec3(1.0f)); // far away: the same size
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    PlainLook(renderer, glm::vec3(0.0f, 1.0f, 0.0f));
    const CameraData camera = ParallelCamera({0.0f, 0.0f, 20.0f}, 6.0f);
    scene.UpdateTransforms();
    std::vector<std::uint8_t> image = RenderImage(renderer, scene, camera, 4);
    const auto isBox = [&](int x, int y) { return !About(PixelAt(image, x, y), {0, 255, 0}, 20); };
    int nearCount = 0, farCount = 0;
    for (int y = 0; y < 120; ++y)
        for (int x = 0; x < 160; ++x)
            (x < 80 ? nearCount : farCount) += isBox(x, y) ? 1 : 0;
    std::printf("  parallel: near box %d px, far box %d px\n", nearCount, farCount);
    CHECK(std::abs(nearCount - 400) < 45 && std::abs(farCount - 400) < 45); // 20 x 20
    CHECK(isBox(40, 60) && isBox(120, 60));

    // From above on a floor: a lamp's light circle and the shadow of a wall are where they are in a perspective
    // camera far above (nearly the same image).
    Scene ground;
    Registry& g = ground.GetRegistry();
    const auto put = [&](glm::vec3 position, glm::vec3 scale) {
        const Entity e = ground.CreateEntity("Box");
        g.Emplace<MeshRenderer>(e, MeshRenderer{.model = box, .meshIndex = 0});
        ground.EditTransform(e).position = position;
        ground.EditTransform(e).scale    = scale;
    };
    put({0.0f, -0.5f, 0.0f}, {40.0f, 1.0f, 40.0f});
    put({0.0f, 0.5f, 0.0f}, {0.3f, 1.0f, 3.0f});
    const Entity lamp = ground.CreateEntity("Lamp");
    g.Emplace<Light>(lamp, Light{.type = LightType::Point, .color = {1.0f, 0.1f, 0.1f}, .intensity = 6.0f, .range = 3.0f});
    ground.EditTransform(lamp).position = {-2.0f, 1.0f, 0.5f};
    ground.UpdateTransforms();
    SceneRenderer groundRenderer(*F().renderer, *F().context, *F().assets); // (a renderer draws one scene)
    PlainLook(groundRenderer, glm::vec3(0.0f, 1.0f, 0.0f));
    groundRenderer.lighting.sky.sunDirection = glm::normalize(glm::vec3(1.0f, -1.0f, 0.0f));
    const glm::mat4 down = glm::rotate(glm::mat4(1.0f), -glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
    const auto      seen = [&](bool parallel) {
        const float     height = parallel ? 30.0f : 60.0f;
        const glm::mat4 world  = glm::translate(glm::mat4(1.0f), {0.0f, height, 0.0f}) * down;
        const CameraComponent lens{.fovY = 2.0f * std::atan(3.0f / height), .nearPlane = 0.1f, .parallel = parallel, .viewHeight = 6.0f};
        return RenderImage(groundRenderer, ground, CameraFromWorld(world, lens, 160.0f / 120.0f), 4);
    };
    groundRenderer.shadows.maxDistance = 70.0f;
    const std::vector<std::uint8_t> flat = seen(true), reference = seen(false);
    double difference = 0.0;
    for (std::size_t i = 0; i < flat.size(); ++i)
        difference += std::abs(static_cast<int>(flat[i]) - static_cast<int>(reference[i]));
    difference /= static_cast<double>(flat.size());
    if (const char* shot = std::getenv("UNGINE_TEST_DUMP")) {
        WriteFile(fs::path(shot) / "flat.png", EncodePng(flat, 160, 120));
        WriteFile(fs::path(shot) / "reference.png", EncodePng(reference, 160, 120));
    }
    std::printf("  parallel against far perspective: mean difference %.2f\n", difference);
    CHECK(difference < 5.0);
    const glm::ivec3 lit = PixelAt(flat, 80 - 40, 60 + 10), plain = PixelAt(flat, 80 + 50, 60 + 50), shadow = PixelAt(flat, 80 + 12, 60);
    CHECK(lit.r > plain.r + 15 && shadow.g < plain.g - 40);

    // Fog by height and distance: nothing breaks, the farther box is hazier.
    renderer.fog.enabled = true;
    image                = RenderImage(renderer, scene, camera, 4);
    CHECK(PixelAt(image, 40, 60) != PixelAt(image, 120, 60));
    F().assets->Release(box);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

// The editor's 2D side: views, placing and picking pictures, playing a side view.
// Four tiles of 8 x 8 pixels: 1 red, 2 green, 3 blue, 4 yellow with a transparent upper half.
static fs::path TileSheet(const fs::path& dir)
{
    fs::create_directories(dir);
    std::vector<std::uint8_t> pixels(16 * 16 * 4);
    for (std::size_t y = 0; y < 16; ++y)
        for (std::size_t x = 0; x < 16; ++x) {
            const std::uint8_t tiles[4][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}};
            const std::size_t  tile        = y / 8 * 2 + x / 8;
            std::copy_n(tiles[tile], 4, pixels.begin() + static_cast<std::ptrdiff_t>((y * 16 + x) * 4));
            if (tile == 3 && y < 12)
                pixels[(y * 16 + x) * 4 + 3] = 0;
        }
    WriteFile(dir / "tiles.png", EncodePng(pixels, 16, 16));
    return dir / "tiles.png";
}

TEST_CASE(Render_TileMaps)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir          = fs::temp_directory_path() / "ungine_tests" / "tiles";
    const std::string   sheet        = PathToUtf8(TileSheet(dir));
    WriteFile(dir / "white.png", SolidPng(255, 255, 255));
    Scene         scene;
    Registry&     r = scene.GetRegistry();
    SceneRenderer renderer(*F().renderer, *F().context, *F().assets);
    PlainLook(renderer, glm::vec3(1.0f)); // white
    CameraData   camera = ParallelCamera({0.0f, 0.0f, 20.0f}, 6.0f); // 20 pixels per meter
    const Entity level  = scene.CreateEntity("Level");
    TileMap&     map    = r.Emplace<TileMap>(level, TileMap{.image = sheet, .columns = 2, .rows = 2});
    const auto   render = [&](std::uint32_t expected) {
        scene.UpdateTransforms();
        CHECK(F().Pump([&] {
            (void)RenderImage(renderer, scene, camera, 1);
            return renderer.Stats().sprites == expected;
        }));
        return RenderImage(renderer, scene, camera, 2);
    };
    const auto at = [&](const std::vector<std::uint8_t>& image, float x, float y) {
        return PixelAt(image, static_cast<int>(80.0f + x * 20.0f), static_cast<int>(60.0f - y * 20.0f));
    };
    const glm::ivec3 white(255), red(255, 0, 0), green(0, 255, 0), blue(0, 0, 255), yellow(255, 255, 0);

    // Tiles sit in their cells, over the borders of chunks; empty ones and those the image does not have show nothing.
    CHECK(map.tiles.Set({-1, 0}, 1) && map.tiles.Set({0, 0}, 2) && map.tiles.Set({0, -1}, 3) && map.tiles.Set({-1, -1}, 4) && map.tiles.Set({2, 0}, 5));
    auto image = render(4);
    CHECK(About(at(image, -0.5f, 0.5f), red) && About(at(image, 0.5f, 0.5f), green) && About(at(image, 0.5f, -0.5f), blue));
    CHECK(About(at(image, -0.5f, -0.8f), yellow) && About(at(image, -0.5f, -0.3f), white)); // the right way up
    CHECK(About(at(image, 1.5f, 0.5f), white) && About(at(image, 2.5f, 0.5f), white) && About(at(image, 0.5f, 1.2f), white));
    CHECK(About(at(image, 0.05f, 0.9f), green) && About(at(image, -0.1f, 0.05f), red));

    // A figure at the same place stands before the level, unless the level has the higher order.
    const Entity figure = scene.CreateEntity("Figure");
    r.Emplace<Sprite>(figure, Sprite{.image = PathToUtf8(dir / "white.png"), .pixelsPerMeter = 16.0f});
    image = render(5);
    CHECK(About(at(image, 0.3f, 0.3f), white) && About(at(image, 0.8f, 0.8f), green));
    r.Get<TileMap>(level).order = 1;
    image                       = render(5);
    CHECK(About(at(image, 0.3f, 0.3f), green));
    scene.DestroyEntity(figure);

    // Moved, scaled, bigger tiles, tinted.
    {
        TileMap& m = r.Get<TileMap>(level);
        m.tiles.Clear();
        CHECK(m.tiles.Set({0, 0}, 1));
        m.tileSize                              = 0.5f;
        m.color                                 = {0.5f, 1.0f, 1.0f, 1.0f};
        scene.EditTransform(level).scale        = glm::vec3(4.0f);
        scene.EditTransform(level).position     = {-2.0f, -1.0f, 0.0f};
        image                                   = render(1);
        const glm::ivec3 dark                   = at(image, -0.2f, 0.8f);
        CHECK(dark.r > 100 && dark.r < 220 && dark.g < 10 && About(at(image, 0.2f, 0.0f), white) && About(at(image, -0.2f, 1.2f), white));
        m.color                                 = glm::vec4(1.0f);
        m.tileSize                              = 1.0f;
        scene.EditTransform(level).scale        = glm::vec3(0.37f);
        scene.EditTransform(level).position     = {0.013f, 0.007f, 0.0f};
    }

    // No gaps between tiles and chunks, whatever the angle, with hard and with soft pixels.
    CHECK(FillTiles(r.Get<TileMap>(level).tiles, {{-60, -60}, {60, 60}}, TileStamp{.width = 1, .tiles = {3}}));
    for (const float angle : {0.0f, 0.3f, 1.1f})
        for (const bool smooth : {false, true}) {
            r.Get<TileMap>(level).smooth         = smooth;
            scene.EditTransform(level).rotation  = glm::angleAxis(angle, glm::vec3(0.0f, 0.0f, 1.0f));
            scene.UpdateTransforms();
            image   = RenderImage(renderer, scene, camera, 2);
            int gap = 0, most = 0;
            for (std::size_t i = 0; i < image.size(); i += 4) {
                most = std::max({most, static_cast<int>(image[i]), static_cast<int>(image[i + 1])});
                gap += image[i] > 12 || image[i + 1] > 12 ? 1 : 0;
            }
            if (gap != 0)
                std::printf("  %d pixels of gaps, angle %.1f, smooth %d, up to %d\n", gap, static_cast<double>(angle), smooth ? 1 : 0, most);
            CHECK(gap == 0);
        }

    // Isometric pictures: as wide as the diamond of a cell, nearer ones over farther ones, figures between them.
    camera = CameraFromWorld(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f)) *
                                 glm::mat4_cast(glm::angleAxis(glm::radians(45.0f), glm::vec3(0, 1, 0)) * glm::angleAxis(glm::radians(-30.0f), glm::vec3(1, 0, 0))) *
                                 glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, 20.0f}),
                             CameraComponent{.parallel = true, .viewHeight = 6.0f}, 160.0f / 120.0f);
    {
        TileMap& m = r.Get<TileMap>(level);
        m          = TileMap{.image = sheet, .columns = 2, .rows = 2, .drawing = TileDrawing::Isometric};
        // Lying on the ground: cell (0, 0) reaches from x 0 to 1 and z 0 to -1. (0, -1) is nearer to the viewer (x, z both count).
        CHECK(m.tiles.Set({0, 0}, 1) && m.tiles.Set({1, -1}, 2));
        Transform& t = scene.EditTransform(level);
        t            = {};
        t.rotation   = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
    }
    image             = render(2);
    const auto screen = [&](const glm::vec3& p) {
        const glm::vec4 clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        return glm::vec2(clip.x / clip.w * 4.0f, clip.y / clip.w * 3.0f); // meters in the image
    };
    const glm::vec2 far = screen({0.5f, 0.0f, -0.5f}), near = screen({1.5f, 0.0f, 0.5f});
    CHECK(near.y < far.y); // lower in the image
    CHECK(About(at(image, far.x, far.y + 0.95f), red) && About(at(image, near.x, near.y + 0.5f), green)); // 1.41 m high, the foot 0.35 m below the middle
    CHECK(About(at(image, far.x, far.y + 0.2f), green)); // the nearer one covers it
    CHECK(About(at(image, far.x + 0.65f, far.y + 0.95f), red) && About(at(image, far.x + 0.8f, far.y + 0.95f), white));
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_TileMaps)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      sheet        = TileSheet(fs::temp_directory_path() / "ungine_tests" / "tiles_editor");
    glfwSetWindowSize(F().window->Native(), 1280, 800);
    Scene         scene;
    Registry&     r = scene.GetRegistry();
    PhysicsWorld  physics(*F().jobs, F().events);
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .layoutFile    = {}});
    EventBus   inputEvents;
    Input      input(inputEvents);
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            inputEvents.Flush();
            editor.UpdateCamera(input, 1.0f / 60.0f);
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
            input.NewFrame();
        }
    };
    camera.position = {0.0f, 1.0f, 10.0f};
    camera.LookAt({0.0f, 1.0f, 0.0f});
    editor.SetView(EditorView::Side);
    runFrames(3);

    const Entity level = editor.CreateTileMapEntity(sheet);
    const auto   map   = [&]() -> TileMap& { return r.Get<TileMap>(level); };
    CHECK(editor.Selected() == level && !map().ground && !editor.TileToolActive());
    map().columns = map().rows = 2;
    editor.SetTileTool(TileTool::Brush);
    CHECK(editor.TileToolActive());

    // The tools; each use is one undo step.
    editor.TileBrush() = {.width = 2, .tiles = {1, 2}};
    editor.SetTileTool(TileTool::Rectangle);
    CHECK(editor.UseTileTool({5, -1}, {-6, -3}) && map().tiles.Count() == 36 && map().tiles.Get({-6, -3}) == 1 && map().tiles.Get({5, -1}) == 2);
    CHECK(!editor.UseTileTool({5, -1}, {-6, -3})); // the same again: no step
    editor.SetTileTool(TileTool::Eraser);
    CHECK(editor.UseTileTool({-6, -1}, {5, -1}) && map().tiles.Count() == 24);
    editor.TileBrush() = {.width = 1, .tiles = {3}};
    editor.SetTileTool(TileTool::Fill);
    CHECK(editor.UseTileTool({0, -2}, {0, -2}) && map().tiles.Get({0, -2}) == 3 && map().tiles.Get({1, -2}) == 2); // only what is connected
    editor.SetTileTool(TileTool::Pick);
    CHECK(!editor.UseTileTool({1, -2}, {1, -2}) && editor.TileBrush().tiles == std::vector<std::uint16_t>{2});
    CHECK(editor.Undo() && map().tiles.Get({0, -2}) == 1);
    CHECK(editor.Undo() && map().tiles.Count() == 36);
    CHECK(editor.Undo() && map().tiles.Empty());
    CHECK(editor.Redo() && map().tiles.Count() == 36);

    // Painting with the mouse: a drag is one step, without gaps; nothing is selected, no box, no gizmo.
    CHECK(F().Pump([&] {
        runFrames(1);
        return !sceneRenderer.Sprites().empty();
    }));
    const auto screen = [&](glm::ivec2 cell) {
        const glm::vec4  rect = editor.ViewportRect();
        const CameraData view = camera.GetData(rect.z / std::max(rect.w, 1.0f));
        const glm::vec4  clip = view.projection * view.view * glm::vec4(glm::vec2(cell) + 0.5f, 0.0f, 1.0f);
        return glm::vec2(rect.x + (clip.x / clip.w * 0.5f + 0.5f) * rect.z, rect.y + (0.5f - clip.y / clip.w * 0.5f) * rect.w);
    };
    const auto drag = [&](glm::ivec2 from, glm::ivec2 to) {
        for (int i = 0; i < 2; ++i) {
            editor.SimulateMouse(screen(from));
            runFrames(1);
        }
        editor.SimulateMouse(screen(from), 0, true);
        runFrames(2);
        for (int i = 0; i < 2; ++i) {
            editor.SimulateMouse(screen(to));
            runFrames(1);
        }
        editor.SimulateMouse(screen(to), 0, false);
        runFrames(2);
    };
    editor.SetTileTool(TileTool::Brush);
    const std::size_t before = map().tiles.Count();
    drag({-3, 1}, {2, 1});
    CHECK(map().tiles.Count() == before + 6 && map().tiles.Get({0, 1}) == 2 && editor.Selected() == level);
    CHECK(editor.Undo() && map().tiles.Count() == before && editor.Redo());
    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT")) {
        editor.SimulateMouse(screen({3, 3}));
        runFrames(20);
        CaptureScreen(shot);
    }
    editor.SetTileTool(TileTool::Rectangle);
    drag({-2, 3}, {0, 4});
    CHECK(map().tiles.Count() == before + 12 && map().tiles.Get({-2, 4}) == 2);

    // A new layer lies over it and is painted for itself; both can be picked where they are painted.
    const Entity layer = editor.AddTileLayer();
    CHECK(layer != NullEntity && editor.Selected() == layer && r.Get<TileMap>(layer).order == map().order + 1 && r.Get<TileMap>(layer).tiles.Empty());
    CHECK(editor.UseTileTool({0, 1}, {0, 1}) && map().tiles.Count() == before + 12);
    runFrames(3);
    editor.SetTileTool(std::nullopt);
    CHECK(!editor.TileToolActive());
    CHECK(editor.PickSprite({{0.5f, 1.5f, 50.0f}, {0.0f, 0.0f, -1.0f}}) == layer && editor.PickSprite({{1.5f, 1.5f, 50.0f}, {0.0f, 0.0f, -1.0f}}) == level);
    CHECK(!editor.PickSprite({{1.5f, 2.5f, 50.0f}, {0.0f, 0.0f, -1.0f}}));

    // Solid tiles carry the player at once; tiles changed while playing are back after Stop.
    map().solid         = {1, 2};
    const Entity player = scene.CreateEntity("Player");
    scene.EditTransform(player).position = {4.5f, 0.0f, 0.0f};
    r.Emplace<CharacterController>(player, CharacterController{.keepInPlane = true});
    r.Emplace<PlayerController>(player, PlayerController{.view = PlayerView::Side});
    const std::uint64_t id = r.Get<Uuid>(player).value, levelId = r.Get<Uuid>(level).value;
    editor.SetTileTool(TileTool::Brush);
    editor.Play();
    CHECK(!editor.TileToolActive());
    runFrames(40);
    CHECK(std::abs(scene.GetTransform(scene.FindByUuid(id)).position.y) < 0.05f);
    CHECK(r.Get<TileMap>(scene.FindByUuid(levelId)).tiles.Set({4, -1}, 0));
    editor.Stop();
    runFrames(2);
    CHECK(r.Get<TileMap>(scene.FindByUuid(levelId)).tiles.Get({4, -1}) != 0);

    // From above it lies on the ground.
    editor.SetView(EditorView::Above);
    runFrames(2);
    const Entity ground = editor.CreateTileMapEntity();
    CHECK(r.Get<TileMap>(ground).ground && std::abs((scene.GetTransform(ground).rotation * glm::vec3(0.0f, 0.0f, 1.0f)).y - 1.0f) < 1e-4f);
    editor.SetTileTool(std::nullopt);
    editor.NewScene();
    glfwSetWindowSize(F().window->Native(), 320, 240);
    runFrames(3);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}

TEST_CASE(Editor_TwoDimensions)
{
    const std::uint32_t errorsBefore = VulkanContext::ValidationErrorCount();
    const fs::path      dir          = fs::temp_directory_path() / "ungine_tests" / "sprites_editor";
    fs::create_directories(dir);
    WriteFile(dir / "blue.png", SolidPng(0, 0, 255));
    glfwSetWindowSize(F().window->Native(), 1280, 800);
    Scene         scene;
    Registry&     r = scene.GetRegistry();
    PhysicsWorld  physics(*F().jobs, F().events);
    SceneRenderer sceneRenderer(*F().renderer, *F().context, *F().assets);
    sceneRenderer.shadows.resolution = 512;
    FlyCamera                camera;
    std::vector<ModelHandle> modelRefs;
    Editor editor({.window        = *F().window,
                   .renderer      = *F().renderer,
                   .scene         = scene,
                   .assets        = *F().assets,
                   .sceneRenderer = sceneRenderer,
                   .camera        = camera,
                   .modelRefs     = modelRefs,
                   .physics       = &physics,
                   .layoutFile    = {}});
    EventBus   inputEvents;
    Input      input(inputEvents);
    const auto runFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            F().window->PollEvents();
            F().events.Flush();
            inputEvents.Flush();
            editor.UpdateCamera(input, 1.0f / 60.0f);
            editor.FixedUpdate(1.0f / 60.0f);
            F().assets->Update();
            editor.Update(1.0f / 60.0f);
            if (auto frame = F().renderer->BeginFrame()) {
                editor.Render(*frame);
                F().renderer->EndFrame(*frame);
            }
            input.NewFrame();
        }
    };
    camera.position = {0.0f, 1.0f, 10.0f};
    camera.LookAt({0.0f, 1.0f, 0.0f});
    runFrames(3);
    CHECK(editor.CurrentView() == EditorView::Perspective);
    for (const EditorView view : {EditorView::Isometric, EditorView::Above, EditorView::Side}) {
        editor.SetView(view);
        CHECK(editor.CurrentView() == view && camera.viewHeight > 0.0f);
        runFrames(2);
        CHECK(editor.CurrentView() == view);
        CHECK(glm::length(camera.position) < 150.0f); // the place in the middle stays
    }
    CHECK(editor.Undo() && editor.CurrentView() == EditorView::Above);
    CHECK(editor.Redo() && editor.CurrentView() == EditorView::Side);

    // Two pictures, one behind the other: a click takes the front one, beside it nothing.
    const fs::path image = dir / "blue.png";
    const Entity   back  = editor.CreateSpriteEntity(image, {0.0f, 1.0f, -1.0f});
    r.Get<Sprite>(back).pixelsPerMeter = 4.0f;
    const Entity front = editor.CreateSpriteEntity(image, {0.0f, 1.0f, 0.0f});
    r.Get<Sprite>(front).pixelsPerMeter = 16.0f;
    CHECK(editor.Selected() == front && r.Get<Sprite>(front).facing == SpriteFacing::Fixed);
    CHECK(F().Pump([&] {
        runFrames(1);
        return sceneRenderer.Sprites().size() == 2;
    }));
    CHECK(editor.PickSprite({{0.2f, 1.2f, 50.0f}, {0.0f, 0.0f, -1.0f}}) == front);
    CHECK(editor.PickSprite({{1.2f, 1.2f, 50.0f}, {0.0f, 0.0f, -1.0f}}) == back);
    CHECK(!editor.PickSprite({{5.0f, 1.2f, 50.0f}, {0.0f, 0.0f, -1.0f}}));
    r.Get<Sprite>(back).order = 5;
    runFrames(2);
    CHECK(editor.PickSprite({{0.2f, 1.2f, 50.0f}, {0.0f, 0.0f, -1.0f}}) == back);
    CHECK(editor.Undo() && editor.Undo());
    runFrames(2);
    CHECK(sceneRenderer.Sprites().empty());
    CHECK(editor.Redo() && editor.Redo());

    // Playing from the side: the pointer stays free, the camera is the game's; Stop brings the view back.
    const Entity floor = scene.CreateEntity("Floor");
    scene.EditTransform(floor).position = {0.0f, -0.5f, 0.0f};
    r.Emplace<RigidBody>(floor, RigidBody{.type = BodyType::Static});
    r.Emplace<Collider>(floor, Collider{.halfExtents = {20.0f, 0.5f, 5.0f}});
    const Entity player = scene.CreateEntity("Player");
    r.Emplace<CharacterController>(player, CharacterController{.keepInPlane = true});
    r.Emplace<PlayerController>(player, PlayerController{.view = PlayerView::Side, .viewHeight = 8.0f});
    const std::uint64_t uuid = r.Get<Uuid>(player).value;
    runFrames(1);
    const float viewHeight = camera.viewHeight;
    editor.Play();
    runFrames(3);
    CHECK(editor.FigureActive() && !camera.IsCaptured());
    inputEvents.Publish(KeyEvent{Key::D, 0, InputAction::Press, 0});
    runFrames(40);
    CHECK(scene.GetTransform(scene.FindByUuid(uuid)).position.x > 0.8f);
    inputEvents.Publish(KeyEvent{Key::D, 0, InputAction::Release, 0});
    runFrames(1);
    if (const char* shot = std::getenv("UNGINE_TEST_SCREENSHOT"))
        CaptureScreen(shot);
    editor.Stop();
    runFrames(2);
    CHECK(camera.viewHeight == viewHeight && editor.CurrentView() == EditorView::Side);

    // Leaving the figure while playing: the editor's camera sees the same flat picture.
    editor.Play();
    runFrames(3);
    CHECK(camera.viewHeight == 8.0f);
    editor.Stop();
    runFrames(2);

    // A scene without a figure: the temporary one stands on the ground in the middle of the image, seen from the side.
    editor.SetPlayFigure(true);
    scene.DestroyEntity(scene.FindByUuid(uuid));
    runFrames(1);
    editor.Play();
    runFrames(3);
    int figures = 0;
    r.ViewOf<PlayerController>().Each([&](Entity, PlayerController& p) { figures += p.view == PlayerView::Side && p.viewHeight == viewHeight ? 1 : 0; });
    CHECK(editor.FigureActive() && figures == 1);
    editor.Stop();
    runFrames(2);

    // The plain background belongs to its scene.
    sceneRenderer.lighting.plainBackground = true;
    editor.NewScene();
    CHECK(!sceneRenderer.lighting.plainBackground);
    glfwSetWindowSize(F().window->Native(), 320, 240);
    runFrames(3);
    CHECK(VulkanContext::ValidationErrorCount() == errorsBefore);
}
