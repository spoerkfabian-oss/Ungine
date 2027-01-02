// UnginePlayer: runs a project's start scene as the game (physics, visual scripts, audio, the
// scene's primary Camera component). Started by the editor (Build & Run) with the project file, or as a
// packaged game that finds the .ungineproj next to the executable.
// Keys: Esc opens/closes the pause menu, F11 toggles fullscreen. Open Level loads the next scene in
// the background behind a loading screen; streaming volumes / Load Stream Level add sub-levels.
#include "Engine/Assets/AssetManager.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Ai/AiSystem.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Engine/Scene/Decals.h"
#include "Engine/Core/Application.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Game/GameSystems.h"
#include "Engine/Game/PlayerControl.h"
#include "Engine/Core/GameOptions.h"
#include "Engine/Core/Platform.h"
#include "Engine/Assets/Packaging.h"
#include "Engine/Core/Project.h"
#include "Engine/Core/Window.h"
#include "Engine/Events/Events.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Renderer/LoadDisplay.h"
#include "Engine/Renderer/TextOverlay.h"
#include "Engine/Renderer/Vulkan/VulkanContext.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/LevelStreaming.h"

#include "OptionsMenu.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Sprites/Sprite.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptRegistry.h"
#include "Engine/Script/ScriptSystem.h"
#include "Engine/Assets/Animation.h"
#include "Engine/UI/UiSystem.h"

#include <array>
#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace Engine;

void SavePng(const fs::path& file, const CapturedFrame& frame)
{
    const std::string png   = EncodePng(frame);
    std::string       error = "cannot encode it";
    if (png.empty() || !WriteFileAtomic(file, png, &error))
        ENGINE_ERROR("Screenshot: {}", error);
}

class PlayerApp final : public Application {
public:
    PlayerApp(const ApplicationDesc& desc, Project project, fs::path saveDirectory, std::uint32_t exitAfterFrames,
              fs::path screenshot, GameOptions options)
        : Application(desc), m_Project(std::move(project)), m_SaveDirectory(std::move(saveDirectory)),
          m_ExitAfterFrames(exitAfterFrames), m_Screenshot(std::move(screenshot)), m_Options(std::move(options))
    {
        m_KeySub = GetEvents().Subscribe<KeyEvent>([this](const KeyEvent& e) {
            if (e.action != InputAction::Press)
                return;
            if (e.key == 300) { // F11
                m_Options.Edit().fullscreen = !GetWindow().IsFullscreen();
                m_Options.Changed();
                (void)m_Options.Save();
            }
            if (e.key == 292 && m_Project.settings.loadDisplay) // F3
                GetLoad().SetRecording(!GetLoad().Recording());
        });
    }

    [[nodiscard]] bool Failed() const { return m_Failed; }

protected:
    void OnInit() override
    {
        m_SceneRenderer = std::make_unique<SceneRenderer>(GetRenderer(), GetContext(), GetAssets());
        m_Text          = std::make_unique<TextOverlay>(GetRenderer());
        m_Systems    = std::make_unique<GameSystems>(GameSystems::Desc{.jobs          = GetJobs(),
                                                                       .events        = GetEvents(),
                                                                       .assets        = GetAssets(),
                                                                       .audio         = GetAudio(),
                                                                       .input         = &GetInput(),
                                                                       .sceneRenderer = m_SceneRenderer.get(),
                                                                       .settings      = &m_Project.settings});
        m_FreshRenderer = RendererSettingsText(*m_SceneRenderer);
        m_FreshPhysics  = PhysicsSettingsText(Physics().settings);
        Scripts().SetInputMap(m_Project.settings.input);
        Scripts().SetSaveDirectory(m_SaveDirectory);
        Scripts().SetSaveVersion(m_Project.settings.saveVersion);
        // The player's own options (Settings.json): window, graphics caps, mixer, key bindings.
        Scripts().SetGameOptions(&m_Options);
        m_Options.SetApply([this](const GameOptions& options) { ApplyOptions(options); });
        ApplyOptions(m_Options);
        m_Loader = std::make_unique<LevelLoader>(GetJobs(), &GetAssets());
        LoadLoadingScreen();

        // Blueprint types, interfaces and libraries of the project (before the scene: values of them).
        ScriptRegistry::Clear();
        for (const std::string& problem : ScriptRegistry::LoadDirectory(m_Project.ContentDirectory()))
            ENGINE_WARN("[Blueprint types] {}", problem);
        if (!LoadLevel(m_Project.StartScene())) {
            m_Failed = true;
            GetWindow().RequestClose();
        }
    }

    bool LoadLevel(const fs::path& scene)
    {
        try {
            m_Models = LoadSceneFile(scene, m_Scene, GetAssets(),
                                     {.renderer = m_SceneRenderer.get(), .camera = &m_FallbackCamera, .physics = &Physics().settings});
        } catch (const std::exception& e) {
            ENGINE_ERROR("Cannot load the scene: {}", e.what());
            return false;
        }
        StartLevel(scene);
        return true;
    }

    void StartLevel(const fs::path& scene)
    {
        // The level's renderer settings; the user's graphics options cap them (ApplyGraphics).
        m_LevelShadows      = m_SceneRenderer->shadows;
        m_LevelLocalShadows = m_SceneRenderer->localShadows;
        m_LevelAo           = m_SceneRenderer->ao;
        m_LevelBloom        = m_SceneRenderer->post.bloom;
        ApplyGraphics();
        m_Scene.UpdateTransforms();
        Physics().Sync(m_Scene);
        m_Figure.Begin(m_Scene, Physics()); // its camera is there for BeginPlay, which may choose another
        // The level's baked navmesh (Main.unav next to Main.scene.json); tiles of what changed since,
        // or everything without a file, are built in the background.
        if (const fs::path baked = NavMeshFileFor(scene); Vfs::Exists(baked)) {
            std::string error;
            if (!Navigation().LoadBaked(baked, &error))
                ENGINE_WARN("Navigation: {} (rebuilding)", error);
        }
        // Bounced light computed in the editor (Main.ugi), if the level uses it.
        std::string giError;
        m_SceneRenderer->SetBakedGi(LoadBakedGi(GiFileFor(scene), &giError));
        if (!giError.empty())
            ENGINE_WARN("Bounced light: {}", giError);
        Audio().Begin(m_Scene);
        Scripts().SetCurrentLevel(m_Project.Relative(scene));
        Scripts().Begin(m_Scene);
        CreatePauseMenu();
        ENGINE_INFO("Playing '{}' ({})", m_Project.settings.name, PathToUtf8(scene));
    }

    // Open Level: the next scene is read and its models loaded in the background while a loading
    // screen shows (the current level waits); then it replaces the current one (scripts, audio,
    // physics and streamed levels start over; save game values in memory stay). A file that does
    // not load keeps the current level.
    void ChangeLevel(const std::string& scene)
    {
        std::error_code ec;
        const fs::path  file = fs::absolute(PathFromUtf8(scene), ec).lexically_normal(); // relative to the project root
        if (!m_Loader->Begin(file)) {
            ENGINE_WARN("Open Level '{}' ignored: another level is loading", scene);
            return;
        }
        m_LoadingName = scene;
        Audio().SetPaused(true);
    }

    [[nodiscard]] bool LoadingLevel() const { return m_Loader && m_Loader->State() != LevelState::Unloaded; }

    void UpdateLevelLoad()
    {
        m_Loader->Update();
        if (m_Loader->State() == LevelState::Failed) {
            ENGINE_ERROR("Open Level '{}' failed: {}", m_LoadingName, m_Loader->Error());
            m_Loader->Cancel();
            Audio().SetPaused(false);
            return;
        }
        if (m_Loader->State() != LevelState::Ready)
            return;
        const fs::path                     file   = m_Loader->File();
        std::optional<LevelLoader::Result> result = m_Loader->Take();
        Scripts().End(m_Scene);
        Audio().End(m_Scene);
        Audio().SetPaused(false);
        m_Scene.Clear();
        Streamer().Reset(); // the streamed levels went with the scene
        Physics().Reset();
        Particles().Reset();
        Navigation().Reset();
        Animation().Reset();
        m_Systems->Ai().Reset();
        m_SceneRenderer->ResetHistory(); // camera cut
        ApplyRendererSettingsText(*m_SceneRenderer, m_FreshRenderer); // what the new level does not set is not the old one's
        ApplyPhysicsSettingsText(Physics().settings, m_FreshPhysics);
        const std::vector<ModelHandle> previous = std::exchange(m_Models, {}); // released after the new level holds its models
        try {
            (void)InstantiatePreparedScene(*result->scene, m_Scene, &GetAssets(), result->models,
                                           {.renderer = m_SceneRenderer.get(), .camera = &m_FallbackCamera, .physics = &Physics().settings});
        } catch (const std::exception& e) {
            ENGINE_ERROR("Open Level '{}' failed: {}", m_LoadingName, e.what());
            m_Failed = true;
            GetWindow().RequestClose();
        }
        for (const auto& [key, handle] : result->models)
            m_Models.push_back(handle);
        for (ModelHandle h : previous)
            GetAssets().Release(h);
        if (!m_Failed)
            StartLevel(file);
    }

    // The project's loading screen scene (UI canvases), if it has one.
    void LoadLoadingScreen()
    {
        if (m_Project.settings.loadingScreen.empty())
            return;
        const fs::path file = (m_Project.Root() / PathFromUtf8(m_Project.settings.loadingScreen)).lexically_normal();
        try {
            m_LoadingModels = LoadSceneFile(file, m_LoadingScene, GetAssets());
            m_LoadingScene.UpdateTransforms();
            m_HasLoadingScreen = true;
        } catch (const std::exception& e) {
            ENGINE_WARN("Loading screen '{}' not used: {}", m_Project.settings.loadingScreen, e.what());
        }
    }

    void DrawLoadingScreen(const FrameContext& frame)
    {
        const glm::vec2 size(static_cast<float>(frame.extent.width), static_cast<float>(frame.extent.height));
        const float     progress = m_Loader->Progress();
        m_Text->AddRect(glm::vec2(0.0f), size, glm::vec4(0.02f, 0.02f, 0.03f, 1.0f)); // covers the old frame
        if (m_HasLoadingScreen) {
            m_LoadingScene.GetRegistry().ViewOf<UiWidget, Tags>().Each([&](Entity, UiWidget& widget, const Tags& tags) {
                if (tags.Has("LoadingProgress"))
                    widget.value = widget.minimum + progress * (widget.maximum - widget.minimum);
            });
            m_LoadingUi.PrepareLayout(m_LoadingScene, size);
            m_LoadingUi.SyncAssets(m_LoadingScene, GetAssets());
            m_LoadingUi.Draw(m_LoadingScene, *m_Text);
        } else { // built in: name and a bar in the lower third
            const glm::vec2 window = GetWindow().WindowSize();
            const float     dpi    = window.x > 0.0f ? size.x / window.x : 1.0f;
            const glm::vec2 bar(std::min(size.x * 0.5f, 640.0f * dpi), 8.0f * dpi);
            const glm::vec2 at((size.x - bar.x) * 0.5f, size.y * 0.7f);
            m_Text->Add("Loading " + m_LoadingName, {at.x, at.y - 28.0f * dpi}, glm::vec4(0.85f, 0.88f, 0.95f, 1.0f), 2.0f * dpi);
            m_Text->AddRect(at, bar, glm::vec4(0.15f, 0.16f, 0.2f, 1.0f));
            m_Text->AddRect(at, {bar.x * std::clamp(progress, 0.0f, 1.0f), bar.y}, glm::vec4(0.35f, 0.75f, 1.0f, 1.0f));
        }
        m_Text->Render(frame);
    }

    // The game camera: the scene's primary Camera component, else the camera saved with the scene.
    [[nodiscard]] CameraData CurrentCamera(float aspect)
    {
        if (const Entity e = m_Scene.FindPrimaryCamera(); e != NullEntity) {
            const CameraComponent& cam = m_Scene.GetRegistry().Get<CameraComponent>(e);
            return CameraFromWorld(m_Scene.GetRegistry().Get<WorldTransform>(e).matrix, cam, aspect);
        }
        return m_FallbackCamera.GetData(aspect);
    }

    void OnFixedUpdate(double dt) override
    {
        if (!m_Failed && !m_Paused && !LoadingLevel())
            Physics().Step(m_Scene, static_cast<float>(dt));
    }

    void OnUpdate(double dt) override
    {
        if (m_Failed)
            return;
        if (LoadingLevel()) { // the current level waits behind the loading screen
            UpdateLevelLoad();
            return;
        }
        // Mouse / camera nodes work in window coordinates of the whole window.
        Scripts().SetViewport({.origin = glm::vec2(0.0f), .size = GetWindow().WindowSize()});
        const bool capturing = m_OptionsMenu.Capturing(); // "press a key": Escape cancels the capture, not the pause
        m_OptionsMenu.Update(m_Scene, m_Options, GetInput());
        if (!capturing && GetInput().WasKeyPressed(Key::Escape))
            SetPaused(!m_Paused);
        UpdateFigure(static_cast<float>(dt));
        if (!m_Paused)
            Scripts().Update(m_Scene, static_cast<float>(dt));
        if (!m_Paused) {
            if (const auto request = Scripts().TakeLevelRequest()) {
                if (request->quit)
                    GetWindow().RequestClose();
                else
                    ChangeLevel(request->scene);
            }
        }
        const VkExtent2D framebuffer = GetWindow().FramebufferExtent();
        m_Ui.Update(m_Scene, GetInput(), GetWindow().WindowSize(),
                    {static_cast<float>(framebuffer.width), static_cast<float>(framebuffer.height)});
        m_Ui.SyncAssets(m_Scene, GetAssets());
        for (const UiEvent& event : m_Ui.Events()) {
            HandleMenuEvent(event);
            Scripts().DispatchUiEvent(m_Scene, event);
        }
        UpdateAnimations(m_Scene, GetAssets(), static_cast<float>(dt));
        // Animation graphs after the scripts set their parameters (paused menu: frozen pose).
        Animation().SetPaused(m_Paused);
        Animation().Update(m_Scene, static_cast<float>(dt));
        UpdateSprites(m_Scene, &Physics(), static_cast<float>(dt));
        m_Scene.UpdateTransforms();
        // Sub-levels follow the streaming sources (else the camera).
        if (!m_Paused) {
            Streamer().Update(m_Scene, ViewFocus(m_Scene, CurrentCamera(1.0f)));
            m_Scene.UpdateTransforms();
        }
        // Heard from an Audio Listener, else the primary camera, else the saved camera.
        const CameraData view = m_FallbackCamera.GetData(1.0f);
        Audio().Update(m_Scene, static_cast<float>(dt), &view);
        // Agents after the scripts gave their orders (characters: input for the next physics steps).
        if (!m_Paused) {
            m_Systems->UpdateAi(m_Scene, static_cast<float>(dt));
            Navigation().Update(m_Scene, static_cast<float>(dt));
            UpdateDecals(m_Scene, static_cast<float>(dt)); // lifetimes
        }
        // Particles after physics / scripts / animation moved things (paused menu: frozen).
        Particles().SetPaused(m_Paused);
        Particles().Update(m_Scene, static_cast<float>(dt));
        if (m_ExitAfterFrames > 0 && ++m_Frames >= m_ExitAfterFrames) // smoke tests
            GetWindow().RequestClose();
    }

    // The Player Controller figure of the level, if it has one. The mouse looks around (hidden)
    // unless the game is paused or shows something to click.
    void UpdateFigure(float dt)
    {
        const Entity figure = m_Paused ? NullEntity : PlayerControl::Find(m_Scene, m_Figure.Figure());
        const bool   menu   = m_Ui.HasInteractive(m_Scene);
        const bool   look   = figure != NullEntity && !menu && PlayerControl::UsesMouse(m_Scene, figure);
        if (look != m_MouseLook) {
            GetWindow().SetCursorCaptured(look);
            GetInput().SuppressNextMouseDelta();
            m_MouseLook = look;
        }
        if (figure == NullEntity) {
            if (m_Paused)
                m_Figure.Halt(Physics());
            else
                (void)m_Figure.Update(m_Scene, Physics(), {}, dt); // gone for good: what it showed goes, too
            return;
        }
        const float sensitivity = m_Scene.GetRegistry().Get<PlayerController>(figure).mouseSensitivity;
        (void)m_Figure.Update(m_Scene, Physics(), PlayerControl::Read(GetInput(), sensitivity, {.mouse = look, .buttons = !menu, .menu = menu}, dt, &m_Input), dt, &m_Systems->Ai());
    }

    void OnRender(const FrameContext& frame, double alpha) override
    {
        if (m_Failed)
            return;
        if (!m_Screenshot.empty() && m_Frames >= m_ExitAfterFrames) // the last frame
            GetRenderer().CaptureFrame([file = std::exchange(m_Screenshot, {})](CapturedFrame captured) { SavePng(file, captured); });
        if (LoadingLevel()) {
            DrawLoadingScreen(frame);
            return;
        }
        Physics().Interpolate(m_Scene, static_cast<float>(alpha));
        m_Figure.UpdateView(m_Scene, Physics());
        const float aspect = static_cast<float>(frame.extent.width) / static_cast<float>(std::max(frame.extent.height, 1u));
        m_SceneRenderer->spriteParallax = true;
        m_SceneRenderer->Render(frame, m_Scene, CurrentCamera(aspect));
        m_Ui.Draw(m_Scene, *m_Text);
        if (GetLoad().Recording())
            AddLoadDisplay(GetLoad(), *m_Text, GetContext().DeviceName(), frame.extent, PixelsPerPoint(frame));
        DrawPrints(frame);
    }

    [[nodiscard]] float PixelsPerPoint(const FrameContext& frame)
    {
        const glm::vec2 window = GetWindow().WindowSize();
        return window.x > 0.0f ? static_cast<float>(frame.extent.width) / window.x : 1.0f;
    }

    // Print String output, newest first, top left (scaled with the display's pixel density).
    void DrawPrints(const FrameContext& frame)
    {
        const float     dpi    = PixelsPerPoint(frame);
        const float     scale  = 2.0f * dpi;
        float           y      = 8.0f * dpi;
        const auto      prints = Scripts().Messages();
        for (auto it = prints.rbegin(); it != prints.rend() && y < static_cast<float>(frame.extent.height); ++it) {
            m_Text->Add(it->text, {8.0f * dpi, y}, it->error ? glm::vec4(1.0f, 0.45f, 0.4f, 1.0f) : glm::vec4(0.35f, 0.8f, 1.0f, 1.0f),
                        scale);
            y += TextOverlay::Measure(it->text, scale).y + 4.0f * dpi;
        }
        m_Text->Render(frame);
    }

    void OnShutdown() override
    {
        Scripts().End(m_Scene);
        Audio().End(m_Scene);
        const AudioSystemStats& audio = Audio().Stats();
        ENGINE_INFO("Audio: {} source(s), {} playing, {} voice(s) on '{}'", audio.sources, audio.playing,
                    Audio().Engine().Stats().voices,
                    GetAudio().HasDevice() ? GetAudio().DeviceName() : std::string("no device"));
        const ParticleWorldStats& particles = Particles().Stats();
        ENGINE_INFO("Particles: {} effect(s), {} particle(s)", particles.instances, particles.particles);
        const AnimationStats& anim = Animation().Stats();
        ENGINE_INFO("Animation: {} graph instance(s), {} graph file(s)", anim.instances, anim.graphs);
        const NavStats& nav = Navigation().Stats();
        ENGINE_INFO("Navigation: {} tile(s), {} polygon(s), {} agent(s)", nav.tiles, nav.polygons, nav.agents);
        const AiStats& ai = m_Systems->Ai().Stats();
        ENGINE_INFO("AI: {} character(s), {} behavior file(s)", ai.agents, ai.trees);
        m_Scene.Clear();
        Streamer().Reset();
        m_Loader->Cancel();
        // Reverse construction order (animation before the audio and particles it uses).
        m_Systems.reset();
        for (ModelHandle h : m_Models)
            GetAssets().Release(h);
        m_LoadingScene.Clear();
        for (ModelHandle h : m_LoadingModels)
            GetAssets().Release(h);
    }

private:
    // The game systems, owned by m_Systems (valid from OnInit until OnShutdown resets it). Accessors
    // instead of pointers into it, so nothing here can outlive it.
    [[nodiscard]] PhysicsWorld&    Physics() { return m_Systems->Physics(); }
    [[nodiscard]] AudioSystem&     Audio() { return m_Systems->Audio(); }
    [[nodiscard]] ScriptSystem&    Scripts() { return m_Systems->Scripts(); }
    [[nodiscard]] LevelStreamer&   Streamer() { return m_Systems->Streamer(); }
    [[nodiscard]] ParticleWorld&   Particles() { return m_Systems->Particles(); }
    [[nodiscard]] NavigationWorld& Navigation() { return m_Systems->Navigation(); }
    [[nodiscard]] AnimationSystem& Animation() { return m_Systems->Animation(); }

    // Window, renderer, mixer and key bindings from the user's options.
    void ApplyOptions(const GameOptions& options)
    {
        const UserSettings& u = options.Values();
        if (GetWindow().IsFullscreen() != u.fullscreen)
            GetWindow().SetFullscreen(u.fullscreen);
        if (u.windowWidth && u.windowHeight && (u.windowWidth != m_AppliedWidth || u.windowHeight != m_AppliedHeight)) {
            GetWindow().SetSize(static_cast<int>(u.windowWidth), static_cast<int>(u.windowHeight));
            m_AppliedWidth  = u.windowWidth;
            m_AppliedHeight = u.windowHeight;
        }
        GetRenderer().SetVSync(u.vsync);
        ApplyGraphics();
        for (std::size_t i = 0; i < kAudioBusCount; ++i) {
            const auto bus    = static_cast<AudioBus>(i);
            const bool paused = m_Paused && std::ranges::find(kPausedBuses, bus) != kPausedBuses.end();
            Audio().Engine().SetBusVolume(bus, u.audio.volume[i]);
            Audio().Engine().SetBusMuted(bus, paused || u.audio.muted[i]);
        }
        m_Input = options.Input();
        Scripts().SetInputMap(m_Input);
    }

    // The level's shadow / AO / bloom settings, capped by the graphics options.
    void ApplyGraphics()
    {
        const UserSettings& u   = m_Options.Values();
        const std::uint32_t cap = GameOptions::ShadowResolution(u.shadowQuality);
        ShadowSettings      sun = m_LevelShadows;
        sun.enabled             = sun.enabled && cap > 0;
        if (cap > 0)
            sun.resolution = std::min(sun.resolution, cap);
        m_SceneRenderer->shadows      = sun;
        m_SceneRenderer->localShadows = m_LevelLocalShadows;
        m_SceneRenderer->localShadows.enabled = m_LevelLocalShadows.enabled && cap > 0;
        if (cap > 0)
            m_SceneRenderer->localShadows.atlasSize = std::min(m_LevelLocalShadows.atlasSize, cap);
        m_SceneRenderer->ao         = m_LevelAo;
        m_SceneRenderer->ao.enabled = m_LevelAo.enabled && u.ambientOcclusion;
        m_SceneRenderer->post.bloom = m_LevelBloom && u.bloom;
        m_SceneRenderer->quality    = static_cast<GraphicsQuality>(std::min(u.graphicsQuality, kGraphicsQualityCount - 1));
        m_SceneRenderer->details    = u.details;
        m_SceneRenderer->dynamicResolution.enabled = u.dynamicFps > 0;
        if (u.dynamicFps > 0)
            m_SceneRenderer->dynamicResolution.targetFps = static_cast<float>(u.dynamicFps);
    }

    Entity AddUiEntity(std::string name, Entity parent, const UiWidget& widget)
    {
        const Entity entity = m_Scene.CreateEntity(std::move(name), parent);
        m_Scene.GetRegistry().Emplace<UiWidget>(entity, widget);
        return entity;
    }

    void CreatePauseMenu()
    {
        Registry& registry = m_Scene.GetRegistry();
        m_MenuCanvas = m_Scene.CreateEntity("Pause Menu");
        registry.Emplace<UiCanvas>(m_MenuCanvas, UiCanvas{.designSize = {1280.0f, 720.0f},
                                                          .sortOrder = 100, .visible = false});
        const auto panel = [&](const char* name) {
            return AddUiEntity(name, m_MenuCanvas,
                               UiWidget{.type = UiWidgetType::Panel,
                                        .anchorMin = {0.5f, 0.5f}, .anchorMax = {0.5f, 0.5f},
                                        .offsetMax = {460.0f, 430.0f}, .pivot = {0.5f, 0.5f},
                                        .background = {0.035f, 0.045f, 0.07f, 0.97f}});
        };
        m_MenuMainPanel = panel("Pause Panel");
        const auto button = [&](Entity parent, const char* name, const char* text, float top) {
            return AddUiEntity(name, parent,
                               UiWidget{.type = UiWidgetType::Button,
                                        .offsetMin = {30.0f, top}, .offsetMax = {430.0f, top + 58.0f},
                                        .color = {1.0f, 1.0f, 1.0f, 1.0f},
                                        .background = {0.14f, 0.2f, 0.3f, 1.0f}, .text = text,
                                        .fontSize = 24.0f});
        };
        AddUiEntity("Paused", m_MenuMainPanel,
                    UiWidget{.type = UiWidgetType::Text,
                             .offsetMin = {30.0f, 24.0f}, .offsetMax = {430.0f, 72.0f},
                             .color = {1.0f, 0.84f, 0.36f, 1.0f}, .text = "PAUSED", .fontSize = 32.0f});
        m_MenuResume = button(m_MenuMainPanel, "Resume", "Resume", 100.0f);
        m_MenuOptions = button(m_MenuMainPanel, "Open Options", "Options", 178.0f);
        m_MenuQuit = button(m_MenuMainPanel, "Quit", "Quit game", 256.0f);

        m_OptionsMenu = {};
        m_OptionsMenu.Create(m_Scene, m_MenuCanvas);
    }

    void SetPaused(bool paused)
    {
        if (m_Paused == paused)
            return;
        m_Paused = paused;
        if (m_MenuCanvas != NullEntity && m_Scene.GetRegistry().Valid(m_MenuCanvas))
            m_Scene.GetRegistry().Get<UiCanvas>(m_MenuCanvas).visible = paused;
        if (m_MenuMainPanel != NullEntity && m_Scene.GetRegistry().Valid(m_MenuMainPanel))
            m_Scene.GetRegistry().Get<UiWidget>(m_MenuMainPanel).visible = true;
        m_OptionsMenu.Show(m_Scene, m_Options, false);
        // The game's buses are muted while paused (the menu's UI bus stays); unpausing restores the
        // options' mutes.
        for (const AudioBus bus : kPausedBuses)
            Audio().Engine().SetBusMuted(bus, paused || m_Options.Values().audio.muted[static_cast<std::size_t>(bus)]);
    }

    void HandleMenuEvent(const UiEvent& event)
    {
        if (!m_Paused)
            return;
        bool closed = false;
        if (event.entity == m_MenuResume) {
            SetPaused(false);
        } else if (event.entity == m_MenuOptions) {
            m_Scene.GetRegistry().Get<UiWidget>(m_MenuMainPanel).visible = false;
            m_OptionsMenu.Show(m_Scene, m_Options, true);
        } else if (event.entity == m_MenuQuit) {
            GetWindow().RequestClose();
        } else if (m_OptionsMenu.Handle(m_Scene, m_Options, event, closed) && closed) {
            m_OptionsMenu.Show(m_Scene, m_Options, false);
            m_Scene.GetRegistry().Get<UiWidget>(m_MenuMainPanel).visible = true;
        }
    }

    Project                        m_Project;
    fs::path                       m_SaveDirectory;
    std::uint32_t                  m_ExitAfterFrames = 0;
    std::uint32_t                  m_Frames          = 0;
    fs::path                       m_Screenshot; // empty: none (or taken)
    bool                           m_Failed          = false;
    Subscription                   m_KeySub;
    Scene                          m_Scene;
    FlyCamera                      m_FallbackCamera;
    std::vector<ModelHandle>       m_Models;
    std::unique_ptr<SceneRenderer> m_SceneRenderer;
    std::unique_ptr<TextOverlay>   m_Text;
    UiSystem                      m_Ui;
    Entity                        m_MenuCanvas = NullEntity;
    Entity                        m_MenuMainPanel = NullEntity;
    Entity                        m_MenuResume = NullEntity;
    Entity                        m_MenuOptions = NullEntity;
    Entity                        m_MenuQuit = NullEntity;
    OptionsMenu                   m_OptionsMenu;
    GameOptions                   m_Options;
    InputMap                      m_Input; // of the options
    std::string                   m_FreshRenderer, m_FreshPhysics; // before any level was loaded
    ShadowSettings                m_LevelShadows;      // the level's renderer settings (before the
    LocalShadowSettings           m_LevelLocalShadows; // options cap them)
    AoSettings                    m_LevelAo;
    bool                          m_LevelBloom = true;
    std::uint32_t                 m_AppliedWidth = 0, m_AppliedHeight = 0;
    static constexpr std::array<AudioBus, 3> kPausedBuses{AudioBus::World, AudioBus::Music, AudioBus::Ambient};
    bool                          m_Paused = false;
    PlayerControl                 m_Figure;
    bool                          m_MouseLook = false; // the figure has the mouse (cursor hidden)
    std::unique_ptr<GameSystems>   m_Systems; // OnInit .. OnShutdown; reached through the accessors
    std::unique_ptr<LevelLoader>   m_Loader;
    std::string                    m_LoadingName;
    Scene                          m_LoadingScene; // the project's loading screen (UI)
    UiSystem                       m_LoadingUi;
    std::vector<ModelHandle>       m_LoadingModels;
    bool                           m_HasLoadingScreen = false;
};

// The project next to the executable (packaged game).
fs::path FindProjectNextToExecutable()
{
    std::error_code ec;
    for (const fs::directory_entry& e : fs::directory_iterator(ExecutableDirectory(), ec))
        if (e.path().extension() == Project::kExtension)
            return e.path();
    return {};
}

} // namespace

int main(int argc, char** argv)
{
    // Usage: UnginePlayer [project.ungineproj] [--frames N] [--scene FILE] [--screenshot FILE.png]
    //                     [--profile | --profile=FILE.trace] [--profile-port N]
    // --scene: instead of the start scene (relative to the project). --screenshot: the last of the N frames.
    fs::path                 projectFile;
    std::uint32_t            frames = 0;
    std::string              scene;
    fs::path                 screenshot;
    std::vector<std::string> args   = CommandLineUtf8(argc, argv);
    ProfileOptions           profile;
    const std::string        profileError = TakeProfileOptions(args, profile);
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--frames" && i + 1 < args.size())
            frames = static_cast<std::uint32_t>(std::strtoul(args[++i].c_str(), nullptr, 10));
        else if (args[i] == "--scene" && i + 1 < args.size())
            scene = args[++i];
        else if (args[i] == "--screenshot" && i + 1 < args.size())
            screenshot = fs::absolute(PathFromUtf8(args[++i]));
        else
            projectFile = PathFromUtf8(args[i]);
    }
    if (projectFile.empty())
        projectFile = FindProjectNextToExecutable();
    if (projectFile.empty()) {
        ENGINE_ERROR("No project: UnginePlayer <project.ungineproj> (or a .ungineproj next to the executable)");
        return 1;
    }
    if (!screenshot.empty() && frames == 0) {
        ENGINE_ERROR("--screenshot needs --frames");
        return 1;
    }
    std::string            error;
    std::optional<Project> project = Project::Load(projectFile, &error);
    if (!project) {
        ENGINE_ERROR("Cannot open project: {}", error);
        return 1;
    }
    if (!scene.empty())
        project->settings.startScene = scene;
    if (project->settings.startScene.empty()) {
        ENGINE_ERROR("Project '{}' has no start scene (Project Settings in the editor)", project->settings.name);
        return 1;
    }

    // Relative paths in scripts (e.g. "Content/Sounds/hit.wav") start at the project root, as in the editor.
    std::error_code ec;
    fs::current_path(project->Root(), ec);

    // Caches: the project's Saved/ during development (shared with the editor), else per user.
    const fs::path  saved = fs::is_directory(project->SavedDirectory(), ec)
                                ? project->SavedDirectory()
                                : UserConfigDirectory() / "Games" / PathFromUtf8(project->settings.name);
    fs::create_directories(saved, ec);
    (void)Log::OpenFile(PathToUtf8(saved / "player.log").c_str());
    if (!profileError.empty())
        ENGINE_WARN("{}", profileError);

    // Packaged game: the cooked content (Content.upak and its patches next to the project file) is
    // mounted at the project root; without it the loose Content/ is used (development, Build & Run).
    std::vector<std::string> dlcProblems; // a DLC that cannot be used does not stop the game
    if (std::string mountError; !MountPackagedContent(*project, &mountError, &dlcProblems)) {
        ENGINE_ERROR("Cannot use the game data: {}", mountError);
        return 1;
    }
    for (const std::string& problem : dlcProblems)
        ENGINE_WARN("{}", problem);
    if (Vfs::Mounted())
        ENGINE_INFO("Mounted the packaged content ({} patch(es), {} DLC{})", PakPatches(project->Root()).size(),
                    DlcPaks(project->Root()).size() - dlcProblems.size(), project->settings.pakPublicKey.empty() ? "" : ", signatures checked");

    // The player's options (window, graphics, mixer, keys), kept per user next to the saves.
    GameOptions options(project->settings, saved / "Settings.json");

    bool failed = false;
    try {
        const UserSettings& user = options.Values();
        ApplicationDesc     desc;
        desc.window        = {.title      = project->settings.name,
                              .width      = user.windowWidth ? user.windowWidth : project->settings.windowWidth,
                              .height     = user.windowHeight ? user.windowHeight : project->settings.windowHeight,
                              .resizable  = true,
                              .fullscreen = user.fullscreen};
        desc.renderer      = {.vsync = user.vsync};
        desc.pipelineCache = saved / "pipelines.bin";
        desc.assets.textures.cacheDirectory = saved / "Cache" / "Textures";
        desc.profile       = profile;
        desc.profile.program = project->settings.name;
        PlayerApp app(desc, *project, saved / "SaveGames", frames, std::move(screenshot), std::move(options));
        app.Run();
        failed = app.Failed();
    } catch (const std::exception& e) {
        const std::string message = std::string("Fatal: ") + e.what();
        if (frames == 0) // not in smoke tests
            ShowErrorMessage(project->settings.name, message + "\n\nThe game needs a graphics card and driver with Vulkan 1.3; installing the "
                                                               "newest graphics driver often helps.");
        else
            ENGINE_ERROR("{}", message);
        Log::CloseFile();
        return 1;
    }
    Log::CloseFile();
    if (failed)
        return 1;
    return VulkanContext::ValidationErrorCount() > 0 ? 2 : 0;
}
