#include "Editor/Editor.h"
#include "Editor/BookWindow.h"
#include "RemoteControl.h"

#include "Engine/Core/Profiling.h"
#include "ViewportProjector.h"
#include "Editor/AnimGraphEditor.h"
#include "Editor/BehaviorEditor.h"
#include "Engine/Ai/AiSystem.h"
#include "Engine/Game/GameSystems.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Editor/ParticleEditor.h"
#include "Editor/TerrainGeneration.h"
#include "Editor/MaterialEditor.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Editor/ScriptGraphEditor.h"
#include "Editor/FileDialog.h"
#include "Editor/History.h"
#include "Editor/ImGuiLayer.h"
#include "Editor/LoadWindow.h"
#include "Editor/UiPointer.h"
#include "Editor/UiTheme.h"
#include "Editor/WindowBar.h"
#include "Editor/UpdateWindow.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Assets/ContentCooker.h"
#include "Engine/Assets/Packaging.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Core/Window.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Renderer/TextOverlay.h"
#include "Engine/Renderer/Vulkan/VkUtils.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Decals.h"
#include "Engine/Core/GameOptions.h"
#include "Engine/Scene/LevelStreaming.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Sprites/Sprite.h"
#include "Engine/Sprites/TileMap.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptRegistry.h"
#include "Engine/Script/ScriptSystem.h"
#include "Engine/Assets/Animation.h"

#include <ImGuizmo.h>
#include <imgui.h>
#include <imgui_internal.h> // DockBuilder

#include <GLFW/glfw3.h>

#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <format>
#include <string_view>
#include <utility>

namespace Engine {

namespace {
constexpr VkFormat kViewportFormat = VK_FORMAT_R8G8B8A8_SRGB; // sampled by ImGui, encoded like the swapchain

// Local TRS that puts an entity at `world` under its parent (false: not decomposable, e.g. skew).
bool SetWorldMatrix(Scene& scene, Entity entity, const glm::mat4& world)
{
    const Registry& registry    = scene.GetRegistry();
    const Entity    parent      = registry.Get<Hierarchy>(entity).parent;
    const glm::mat4 parentWorld = parent != NullEntity ? registry.Get<WorldTransform>(parent).matrix : glm::mat4(1.0f);
    glm::vec3       scale, translation, skew;
    glm::vec4       perspective;
    glm::quat       rotation;
    if (!glm::decompose(glm::inverse(parentWorld) * world, scale, rotation, translation, skew, perspective))
        return false;
    Transform& t = scene.EditTransform(entity);
    t.position   = translation;
    t.rotation   = glm::normalize(rotation);
    t.scale      = scale;
    return true;
}
} // namespace

namespace {
// Renderer > Performance: [Performance][Viewport] in the layout file.
void RegisterPerformanceSettings(SceneRenderer& renderer)
{
    ImGuiSettingsHandler handler;
    handler.TypeName   = "Performance";
    handler.TypeHash   = ImHashStr("Performance");
    handler.UserData   = &renderer;
    handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler* h, const char*) { return h->UserData; };
    handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
        SceneRenderer& sr      = *static_cast<SceneRenderer*>(entry);
        const std::string_view text(line);
        const auto             equals = text.find('=');
        if (equals == std::string_view::npos)
            return;
        const std::string_view key = text.substr(0, equals);
        if (const auto topic = GraphicsTopicFromString(key)) {
            sr.details[*topic] = Sanitized(*topic, DetailLevelFromString(text.substr(equals + 1)).value_or(DetailLevel::Auto));
            return;
        }
        const float value = std::strtof(line + equals + 1, nullptr);
        if (!std::isfinite(value))
            return;
        if (key == "Quality" && value >= 0.0f && value < static_cast<float>(kGraphicsQualityCount))
            sr.quality = static_cast<GraphicsQuality>(static_cast<std::uint32_t>(value));
        else if (key == "KeepFps" || (key == "DynamicResolution" && value != 0.0f)) // 0 there was the old default, no choice
            sr.dynamicResolution.enabled = value != 0.0f;
        else if (key == "FastPreview")
            sr.fastPreview = value != 0.0f;
        else if (key == "TargetFps")
            sr.dynamicResolution.targetFps = std::clamp(value, 20.0f, 240.0f);
        else if (key == "MinScale")
            sr.dynamicResolution.minScale = std::clamp(value, 0.5f, 1.0f);
    };
    handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* out) {
        const SceneRenderer& sr = *static_cast<const SceneRenderer*>(h->UserData);
        out->appendf("[%s][Viewport]\nQuality=%u\nFastPreview=%d\nKeepFps=%d\nTargetFps=%.0f\nMinScale=%.2f\n", h->TypeName,
                     static_cast<unsigned>(sr.quality), sr.fastPreview ? 1 : 0, sr.dynamicResolution.enabled ? 1 : 0,
                     static_cast<double>(sr.dynamicResolution.targetFps), static_cast<double>(sr.dynamicResolution.minScale));
        for (std::size_t i = 0; i < kGraphicsTopicCount; ++i)
            out->appendf("%s=%s\n", ToString(static_cast<GraphicsTopic>(i)), ToString(sr.details.levels[i]));
        out->append("\n");
    };
    ImGui::AddSettingsHandler(&handler);
}
} // namespace

Editor::Editor(const EditorContext& context)
    : m_Ctx(context),
      m_ImGui(std::make_unique<ImGuiLayer>(context.window, context.renderer, PathToUtf8(context.layoutFile))),
      m_Load(std::make_unique<LoadWindow>()),
      m_UiOverlay(std::make_unique<TextOverlay>(context.renderer)),
      m_History(std::make_unique<History>()),
      m_FileDialog(std::make_unique<FileDialog>()),
      m_Graphs(std::make_unique<ScriptGraphEditor>()),
      m_TerrainGeneration(std::make_unique<TerrainGeneration>()),
      m_ParticleEditor(std::make_unique<ParticleEditor>(
          ParticleEditor::Context{context.renderer, context.assets, *m_ImGui, context.particles})),
      m_AnimGraphEditor(std::make_unique<AnimGraphEditor>(
          AnimGraphEditor::Context{context.renderer, context.assets, *m_ImGui, context.animation})),
      m_BehaviorEditor(std::make_unique<BehaviorEditor>(BehaviorEditor::Context{&context.scene, context.ai})),
      m_MaterialEditor(std::make_unique<MaterialEditor>(MaterialEditor::Context{context.renderer, context.assets, *m_ImGui}))
{
    m_FreshRenderer = RendererSettingsText(m_Ctx.sceneRenderer);
    m_FreshPhysics  = m_Ctx.physics ? PhysicsSettingsText(m_Ctx.physics->settings) : std::string();
    m_Ctx.sceneRenderer.overlay.picking = true;
    // Graphics built into the processor are often just fast enough: one late frame halves the rate (vsync).
    m_Ctx.sceneRenderer.dynamicResolution.enabled =
        m_Ctx.renderer.GetContext().Properties().deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    RegisterPerformanceSettings(m_Ctx.sceneRenderer); // before the first frame reads the layout file
    m_Graphs->RegisterSettings();
    RegisterViewportSettings(m_ViewportOptions);
    Ui::RegisterSectionSettings();
    ReloadScriptRegistry();
    if (m_Ctx.project) {
        m_Graphs->SetSearchRoot(m_Ctx.project->ContentDirectory()); // Find in Blueprints
        PurgeTrash();
    }
    if (m_Ctx.streaming) // its wiring to the scripts belongs to the owner (GameSystems)
        m_Ctx.streaming->volumesEnabled = false; // edit mode: previews only
    if (m_Ctx.project && !m_Ctx.remoteControl.empty())
        m_Remote = std::make_unique<RemoteControl>(*this, m_Ctx.remoteControl);
    m_WindowBar = std::make_unique<WindowBar>();
    m_Book = std::make_unique<BookWindow>(*this, m_Ctx.remoteControl);
    RegisterBackupSettings();
    RegisterWindowSettings();
    if (m_Ctx.project && m_Ctx.backup) {
        m_Backup      = std::make_unique<WorkBackup>(m_Ctx.project->Root(), m_Ctx.project->SavedDirectory());
        m_FoundBackup = m_Backup->Find();
    }
    m_AlwaysProfile = kProfilingBuilt && !m_Ctx.remoteControl.empty() && AlwaysProfile(m_Ctx.remoteControl);
}

void Editor::RegisterWindowSettings()
{
    ImGuiSettingsHandler handler;
    handler.TypeName   = "Windows";
    handler.TypeHash   = ImHashStr("Windows");
    handler.UserData   = this;
    handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler* h, const char*) { return h->UserData; };
    handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
        Editor& self = *static_cast<Editor*>(entry);
        if (std::string_view(line).starts_with("Leave="))
            ImGuiLayer::SetWindowsLeave(line[6] != '0');
        else if (std::string_view(line).starts_with("Load="))
            self.m_ShowLoad = line[5] != '0';
    };
    handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* out) {
        const Editor& self = *static_cast<const Editor*>(h->UserData);
        out->appendf("[%s][Editor]\nLeave=%d\nLoad=%d\n\n", h->TypeName, ImGuiLayer::WindowsLeave() ? 1 : 0, self.m_ShowLoad ? 1 : 0);
    };
    ImGui::AddSettingsHandler(&handler);
}

namespace {
// Another program that takes the focus must not release the simulated buttons and keys.
void IgnoreDesktopFocus(GLFWwindow* window)
{
    if (glfwSetWindowFocusCallback(window, nullptr)) // (ImGui puts the callback before its own back when it shuts down)
        ImGui::GetIO().AddFocusEvent(true);
}
} // namespace

void Editor::SimulateMouse(glm::vec2 position, int button, bool down)
{
    IgnoreDesktopFocus(m_Ctx.window.Native());
    ImGuiIO& io             = ImGui::GetIO();
    if (io.MouseDoubleClickTime < 2.0f) { // simulated clicks are frames apart
        io.MouseDoubleClickTime  = 2.0f;
        io.MouseSingleClickDelay = std::max(io.MouseSingleClickDelay, 2.5f); // must stay longer (ImGui check)
    }
    const ImVec2 window = ImGui::GetMainViewport()->Pos;
    glfwSetCursorPos(m_Ctx.window.Native(), position.x - window.x, position.y - window.y); // the backend may poll the cursor
    io.AddMousePosEvent(position.x, position.y);
    m_ImGui->SetSimulatedMouse({position.x, position.y});
    if (button >= 0)
        io.AddMouseButtonEvent(button, down);
}

glm::vec4 Editor::ViewportRect() const
{
    const ImVec2 window = ImGui::GetMainViewport()->Pos;
    return {window.x + m_ViewportRect.x, window.y + m_ViewportRect.y, m_ViewportRect.z, m_ViewportRect.w};
}

void Editor::SimulateKey(std::string_view key, bool down)
{
    IgnoreDesktopFocus(m_Ctx.window.Native());
    for (const auto& [name, mod, left] : {std::tuple{"Ctrl", ImGuiMod_Ctrl, ImGuiKey_LeftCtrl}, std::tuple{"Shift", ImGuiMod_Shift, ImGuiKey_LeftShift},
                                          std::tuple{"Alt", ImGuiMod_Alt, ImGuiKey_LeftAlt}})
        if (key == name) { // the modifier as the platform backend reports it
            ImGui::GetIO().AddKeyEvent(mod, down);
            ImGui::GetIO().AddKeyEvent(left, down);
            return;
        }
    const ImGuiKey k = key == "Enter" ? ImGuiKey_Enter : key == "Escape" ? ImGuiKey_Escape : key == "Delete" ? ImGuiKey_Delete
                     : key == "Tab"   ? ImGuiKey_Tab
                     : key == "Up"    ? ImGuiKey_UpArrow
                     : key == "Down"  ? ImGuiKey_DownArrow
                     : key.size() == 1 && key[0] >= '0' && key[0] <= '9' ? static_cast<ImGuiKey>(ImGuiKey_0 + (key[0] - '0'))
                     : key.size() == 1 && key[0] >= 'A' && key[0] <= 'Z' ? static_cast<ImGuiKey>(ImGuiKey_A + (key[0] - 'A'))
                                      : ImGuiKey_None;
    if (k != ImGuiKey_None)
        ImGui::GetIO().AddKeyEvent(k, down);
}

void Editor::SimulateText(std::string_view utf8) { ImGui::GetIO().AddInputCharactersUTF8(std::string(utf8).c_str()); }

void Editor::RunConstructionScripts()
{
    m_ConstructedRevision = m_History->Revision();
    m_ConstructedGraphs   = m_Graphs->Revision();
    m_LastConstruction    = ImGui::GetTime();
    if (!m_Ctx.scripts || m_PlayState != PlayState::Edit)
        return;
    m_Graphs->ProvideTo(*m_Ctx.scripts); // unsaved graph edits count
    (void)m_Ctx.scripts->RunAllConstruction(m_Ctx.scene);
    ValidateSelection();
}

std::vector<std::string> Editor::ReloadScriptRegistry()
{
    if (!m_Ctx.project)
        return {};
    ScriptRegistry::Clear();
    std::vector<std::string> problems = ScriptRegistry::LoadDirectory(m_Ctx.project->ContentDirectory());
    for (std::string& p : ScriptRegistry::Validate())
        problems.push_back(std::move(p));
    for (const std::string& p : problems)
        ENGINE_WARN("[Blueprint types] {}", p);
    return problems;
}

Editor::~Editor()
{
    m_Book.reset(); // may run a command of m_Remote; its pictures belong to the assets
    m_Remote.reset();
    if (m_ImportWorker.joinable()) {
        m_ImportWorker.request_stop();
        m_ImportWorker.join();
    }
    if (m_PackageWorker.joinable()) {
        CancelPackaging();
        m_PackageWorker.join();
    }
    if (m_Ctx.load)
        m_Ctx.load->SetRecording(false);
    Stop(); // leaving the editor while playing returns to the edit scene
    if (m_Ctx.streaming) // previews belong to the editor
        m_Ctx.streaming->UnloadAll(m_Ctx.scene);
    ReleaseContentPreview();
    m_Ctx.sceneRenderer.overlay = {};

    if (m_ViewportImage) {
        m_ImGui->RemoveTexture(m_ViewportTexture);
        m_Ctx.renderer.DeferRelease(std::move(m_ViewportImage));
    }
    ReleaseTexturePreviews(true);
    ReleasePalette();
    ReleaseTerrainMap();
    m_ParticleEditor.reset(); // its preview texture belongs to the ImGui layer
    m_AnimGraphEditor.reset();
    m_BehaviorEditor.reset();
    m_MaterialEditor.reset();
    m_ImGui.reset(); // waits for the device, frees pending textures, shuts the backends down
}

bool Editor::WantsKeyboard() const
{
    return ImGui::GetIO().WantCaptureKeyboard; // text field or active widget (keyboard nav is off)
}

float Editor::ViewportAspect() const
{
    const VkExtent2D e = m_ViewportImage ? m_ViewportImage.Extent2D() : VkExtent2D{16, 9};
    return static_cast<float>(e.width) / static_cast<float>(std::max(e.height, 1u));
}

bool Editor::CanUndo() const { return m_History->CanUndo(); }
bool Editor::CanRedo() const { return m_History->CanRedo(); }
bool Editor::HasUnsavedChanges() const { return m_History->Dirty(); }
const std::string& Editor::UndoLabel() const { return m_History->UndoLabel(); }

void Editor::Update(float dt)
{
    m_FrameTimes[m_FrameTimeHead] = dt * 1000.0f;
    m_FrameTimeHead               = (m_FrameTimeHead + 1) % kHistory;

    // Pick requested a few frames ago (click in the viewport).
    if (const std::optional<Entity> picked = m_Ctx.sceneRenderer.TakePickResult())
        SelectFromClick(*picked, m_PickAdditive);
    ValidateSelection();
    UpdateBouncedLight();

    // Mouse look hides and warps the cursor: keep ImGui from hovering widgets meanwhile.
    ImGuiIO& io = ImGui::GetIO();
    if (m_Ctx.camera.IsCaptured())
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    else
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;

    ApplyLoadedLayout();
    if (m_Ctx.ownFrame)
        m_Ctx.window.SetOwnFrame(Ui::CurrentLook().ownTitleBar);
    m_ImGui->NewFrame();
    m_WindowBar->TakeMouse(m_Ctx.window);
    DrawMenuBar();
    DrawToolbar();
    DrawStatusBar();

    const ImGuiID dockspace = ImGui::GetID("EditorDockSpace");
    if (!ImGui::DockBuilderGetNode(dockspace))
        m_BuildLayout = m_BuildLayout.value_or(WindowLayout::Standard); // first run (no editor.ini yet)
    if (m_BuildLayout)
        BuildLayout(dockspace, *std::exchange(m_BuildLayout, std::nullopt));
    ImGui::DockSpaceOverViewport(dockspace, ImGui::GetMainViewport());

    if (m_Ctx.scripts && m_Ctx.scripts->DebugPaused())
        m_ShowBlueprint = true; // a breakpoint hit: the graph editor shows where (and syncs breakpoints)
    if (m_ShowBlueprint) // before the viewport: new dock tabs are selected in submission order
        m_Graphs->Draw(&m_ShowBlueprint, m_Ctx.scripts, &m_Ctx.scene);
    DrawViewport();
    if (m_ShowHierarchy)
        DrawHierarchy();
    if (m_ShowInspector)
        DrawInspector();
    if (m_ShowRenderer)
        DrawRendererSettings();
    if (m_ShowAssets)
        DrawAssets();
    if (m_ShowProjectSettings)
        DrawProjectSettings();
    if (m_ShowPackageReport)
        DrawPackageReport();
    DrawPackagingProgress();
    bool assetFocus = m_ShowTypes && DrawBlueprintTypes();
    assetFocus |= m_ShowPhysicsMaterial && DrawPhysicsMaterial();
    assetFocus |= m_ShowSoundCue && DrawSoundCue();
    m_AssetWindowFocused = assetFocus;
    m_ParticleEditor->Draw(dt);
    m_AnimGraphEditor->Draw(dt);
    m_BehaviorEditor->Draw(Selected());
    m_MaterialEditor->Draw(dt);
    if (m_ShowChanges)
        DrawChanges();
    if (m_ShowLevels && m_Ctx.streaming)
        DrawLevels();
    if (m_ShowNavigation && m_Ctx.navigation)
        DrawNavigation();
    CommitTerrainSettings(); // also with the window hidden behind another tab or closed
    if (m_ShowTerrain)
        DrawTerrainTools();
    if (m_ShowStats)
        DrawStats();
    if (m_Ctx.load) {
        if (m_ShowLoad) {
            const LoadWindow::Options options{.canLeave = ImGuiLayer::WindowsLeave() && ImGuiLayer::CanWindowsLeave(),
                                              .folder   = m_Ctx.project ? m_Ctx.project->SavedDirectory() / "Load" : std::filesystem::path()};
            if (std::string said = m_Load->Draw(*m_Ctx.load, &m_ShowLoad, options); !said.empty())
                m_Status = std::move(said);
        } else {
            m_Ctx.load->SetRecording(false); // measures only for the window
        }
    }
    if (m_ShowContent) // last of the bottom dock node: its visible tab on first run
        DrawContentBrowser();
    if (m_ShowDemo)
        ImGui::ShowDemoWindow(&m_ShowDemo);
    Ui::DrawAboutWindow(m_ShowAbout);
    if (!m_FocusWindow.empty() && m_FocusViewport == 0) // after a new layout: once the tabs are there
        ImGui::SetWindowFocus(std::exchange(m_FocusWindow, {}).c_str());
    DrawBackupDialog();
    DrawAppearance();
    DrawKeys();
    UpdateBackup(dt);
    if (m_Ctx.updater)
        Ui::DrawUpdateWindow(*m_Ctx.updater, m_Ctx.window);
    DrawDialogs();
    if (m_Remote)
        m_Remote->DrawWindow();
    m_Book->Draw();
    Ui::DrawPointer();
    m_WindowBar->Draw();

    HandleHotkeys();
    ApplyPendingEdits();
    if (m_Remote)
        m_Remote->Poll(/*minimized=*/false);
    TrackSettings();
    UpdatePendingInstances();
    UpdateContentImport(); // also with the content browser closed
    UpdatePackaging();
    // Prefab files changed on disk (another editor, version control): instances follow.
    if (m_PlayState == PlayState::Edit && ImGui::GetTime() - m_PrefabPollTime > 1.0) {
        m_PrefabPollTime = ImGui::GetTime();
        if (const std::size_t updated = RefreshPrefabInstances(m_Ctx.scene, &m_Ctx.assets, m_Ctx.modelRefs))
            m_Status = std::format("Updated {} prefab instance(s)", updated);
    }
    ValidateSelection();

    // Script debugger stopped: sound waits with the world (physics skips its steps).
    const bool debugPaused = m_Ctx.scripts && m_PlayState == PlayState::Playing && m_Ctx.scripts->DebugPaused();
    if (m_Ctx.audio && debugPaused != m_DebugPauseAudio) {
        m_Ctx.audio->SetPaused(debugPaused);
        m_DebugPauseAudio = debugPaused;
    }

    // Scripts tick with the frame while playing; they see the keyboard when the viewport has it.
    if (m_Ctx.scripts && m_PlayState == PlayState::Playing) {
        m_Ctx.scripts->Update(m_Ctx.scene, dt, (m_ViewportHovered || m_ViewportFocused) && !WantsKeyboard());
        for (const UiEvent& event : std::exchange(m_UiEvents, {})) // UI Clicked / Value Changed / Checked Changed
            m_Ctx.scripts->DispatchUiEvent(m_Ctx.scene, event);
        if (const auto request = m_Ctx.scripts->TakeLevelRequest()) { // Open Level / Quit Game
            if (request->quit)
                Stop();
            else
                (void)PlayLevel(PathFromUtf8(request->scene));
        }
    }
    m_UiEvents.clear(); // no scripts / not playing: nobody listens

    if (m_PlayState == PlayState::Playing && !(m_Ctx.scripts && m_Ctx.scripts->DebugPaused())) {
        UpdateAnimations(m_Ctx.scene, m_Ctx.assets, static_cast<float>(dt));
        if (m_Ctx.animation) // graphs after the scripts set their parameters
            m_Ctx.animation->Update(m_Ctx.scene, static_cast<float>(dt));
        UpdateSprites(m_Ctx.scene, m_Ctx.physics, static_cast<float>(dt));
    }
    // Level streaming: previews in edit mode, volumes + requests while playing (around the camera).
    if (m_Ctx.streaming && (m_PlayState == PlayState::Edit ||
                            (m_PlayState == PlayState::Playing && !(m_Ctx.scripts && m_Ctx.scripts->DebugPaused())))) {
        m_Ctx.streaming->volumesEnabled = m_PlayState != PlayState::Edit;
        m_Ctx.streaming->Update(m_Ctx.scene, ViewFocus(m_Ctx.scene, m_Ctx.camera.GetData(ViewportAspect())));
    }

    // Inspector and gizmo edit local transforms: propagate before this frame is rendered.
    m_Ctx.scene.UpdateTransforms();
    // Audio follows the scene (while playing) and the editor camera (previews, no listener entity).
    if (m_Ctx.audio) {
        const CameraData view = m_Ctx.camera.GetData(ViewportAspect());
        m_Ctx.audio->Update(m_Ctx.scene, dt, &view);
    }
    // The AI thinks after the scripts and before the walking.
    if (m_Ctx.ai && m_PlayState == PlayState::Playing && !(m_Ctx.scripts && m_Ctx.scripts->DebugPaused())) {
        m_Ctx.ai->SetLighting(AiLightingOf(m_Ctx.sceneRenderer));
        m_Ctx.ai->Update(m_Ctx.scene, static_cast<float>(dt));
    }
    // Navigation: edit mode keeps the tiles up to date (no agents); playing moves the crowd;
    // pause / breakpoints hold it.
    if (m_Ctx.navigation) {
        if (m_PlayState == PlayState::Edit)
            m_Ctx.navigation->Update(m_Ctx.scene, dt, false);
        else if (m_PlayState == PlayState::Playing && !(m_Ctx.scripts && m_Ctx.scripts->DebugPaused()))
            m_Ctx.navigation->Update(m_Ctx.scene, dt, true);
    }
    // Decal lifetimes only run while playing (edit mode keeps placed decals).
    if (m_PlayState == PlayState::Playing && !(m_Ctx.scripts && m_Ctx.scripts->DebugPaused()))
        UpdateDecals(m_Ctx.scene, dt);
    // Particles run in edit mode too; pause / breakpoints hold them.
    if (m_Ctx.particles) {
        m_Ctx.particles->SetPaused(m_PlayState == PlayState::Paused || (m_Ctx.scripts && m_Ctx.scripts->DebugPaused()));
        m_Ctx.particles->Update(m_Ctx.scene, dt);
    }
    // Edit mode: construction scripts follow every edit (History change, New / Open, Stop).
    // While a widget is dragged at most 4 times a second, then once more when it is let go.
    if (m_PlayState == PlayState::Edit && m_Ctx.scripts &&
        (m_History->Revision() != m_ConstructedRevision || m_Graphs->Revision() != m_ConstructedGraphs) &&
        (!ImGui::IsAnyItemActive() || ImGui::GetTime() - m_LastConstruction >= 0.25))
        RunConstructionScripts();
    // Edit mode: bodies follow the scene (collider overlay, queries); Play steps in FixedUpdate.
    if (m_Ctx.physics && m_PlayState == PlayState::Edit)
        m_Ctx.physics->Sync(m_Ctx.scene);
    UpdateSelectionOverlay();
}

void Editor::Idle()
{
    if (m_Remote)
        m_Remote->Poll(/*minimized=*/true);
    // No frames while minimized: the backup still has to show that this editor is alive and follow remote saves.
    const auto now     = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration<float>(now - std::exchange(m_BackupIdle, now)).count();
    UpdateBackup(std::min(elapsed, 1.0f));
}

void Editor::ShowRemoteControl()
{
    if (m_Remote)
        m_Remote->ShowWindow();
}

void Editor::Render(const FrameContext& frame, float physicsAlpha)
{
    // Paused: the fixed tick keeps running without steps, so show the last step as it is.
    const bool running = m_PlayState == PlayState::Playing && !(m_Ctx.scripts && m_Ctx.scripts->DebugPaused());
    if (m_Ctx.physics && m_PlayState != PlayState::Edit)
        m_Ctx.physics->Interpolate(m_Ctx.scene, running ? physicsAlpha : 1.0f);
    if (m_FigureActive) {
        m_Player.UpdateView(m_Ctx.scene, *m_Ctx.physics);
        FollowGameCamera();
    }

    const VkCommandBuffer cmd = frame.cmd;
    if (m_ViewportImage && m_ViewportVisible) {
        // Shared by all frames in flight: the previous frame's UI pass may still sample it.
        CmdImageBarrier(cmd, {.image     = m_ViewportImage.Handle(),
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .srcStage  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                              .dstStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                              .dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT});
        const CameraData camera = ShownCamera(ViewportAspect());
        m_Ctx.sceneRenderer.spriteParallax = m_GameCamera || m_FigureActive;
        m_Ctx.sceneRenderer.Render(frame, m_Ctx.scene, camera,
                                   {.image  = m_ViewportImage.Handle(),
                                    .view   = m_ViewportImage.View(),
                                    .format = kViewportFormat,
                                    .extent = m_ViewportImage.Extent2D()});
        m_UiSystem.PrepareLayout(m_Ctx.scene,
                                 {static_cast<float>(m_ViewportImage.Extent().width),
                                  static_cast<float>(m_ViewportImage.Extent().height)});
        m_UiSystem.SyncAssets(m_Ctx.scene, m_Ctx.assets);
        m_UiSystem.Draw(m_Ctx.scene, *m_UiOverlay);
        m_UiOverlay->Render(frame, m_ViewportImage.View(), kViewportFormat, m_ViewportImage.Extent2D());
        if (m_ViewportCapture)
            m_Ctx.renderer.CaptureImage(cmd, m_ViewportImage.Handle(), kViewportFormat, m_ViewportImage.Extent2D(),
                                        std::exchange(m_ViewportCapture, nullptr));
        CmdImageBarrier(cmd, {.image     = m_ViewportImage.Handle(),
                              .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              .srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                              .srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                              .dstStage  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                              .dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT});
    }

    m_ParticleEditor->Render(frame); // preview of the particle effect window
    m_AnimGraphEditor->Render(frame);
    m_MaterialEditor->Render(frame);

    GpuScope scope(&m_Ctx.renderer.Profiler(), cmd, "Editor UI");
    m_ImGui->Render(cmd, frame.view, frame.extent);
}

void Editor::EnsureViewportTarget(std::uint32_t width, std::uint32_t height)
{
    if (m_ViewportImage && m_ViewportImage.Extent().width == width && m_ViewportImage.Extent().height == height)
        return;
    if (m_ViewportImage) { // resized: frames in flight may still draw the old one
        m_ImGui->RemoveTexture(m_ViewportTexture);
        m_Ctx.renderer.DeferRelease(std::move(m_ViewportImage));
    }
    m_ViewportImage   = Image(m_Ctx.renderer.GetContext(),
                              {.extent    = {width, height, 1},
                               .format    = kViewportFormat,
                               .usage     = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                               .debugName = "EditorViewport"});
    m_ViewportTexture = m_ImGui->AddTexture(m_ViewportImage.View(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

std::string Editor::WindowTitle() const
{
    const std::string scene = (m_ScenePath.empty() ? std::string("untitled") : PathToUtf8(m_ScenePath.filename())) + (HasUnsavedChanges() ? "*" : "");
    return m_Ctx.project ? std::format("{} - {} - Ungine Editor", m_Ctx.project->settings.name, scene) : scene + " - Ungine Editor";
}

void Editor::DrawMenuBar()
{
    if (!ImGui::BeginMainMenuBar())
        return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New scene", Keys::Label(Keys::Command::NewScene)))
            RequestSceneChange([this] { NewScene(); });
        if (ImGui::MenuItem("Open scene...", Keys::Label(Keys::Command::OpenScene)))
            RequestSceneChange([this] {
                m_DialogPurpose = DialogPurpose::OpenScene;
                m_FileDialog->Open("Open scene", FileDialog::Mode::Open,
                                   m_ScenePath.empty() ? ContentRoot() : m_ScenePath.parent_path(),
                                   {".json"});
            });
        if (ImGui::MenuItem("Save scene", Keys::Label(Keys::Command::Save)))
            SaveSceneOrAsk();
        if (ImGui::MenuItem("Save scene as...", Keys::Label(Keys::Command::SaveAs))) {
            m_DialogPurpose = DialogPurpose::SaveScene;
            m_FileDialog->Open("Save scene", FileDialog::Mode::Save,
                               m_ScenePath.empty() ? ContentRoot() : m_ScenePath.parent_path(),
                               {".scene.json", ".json"},
                               m_ScenePath.empty() ? "untitled.scene.json" : PathToUtf8(m_ScenePath.filename()));
        }
        if (ImGui::MenuItem("Save all"))
            SaveAll();
        if (m_Backup && ImGui::BeginMenu("Automatic backup")) {
            for (const int minutes : {0, 1, 2, 5, 10, 20, 30})
                if (ImGui::MenuItem(minutes == 0 ? "Off" : std::format("Every {} min", minutes).c_str(), nullptr, m_BackupMinutes == minutes))
                    SetBackupMinutes(minutes);
            ImGui::Separator();
            if (ImGui::MenuItem("Back up now", nullptr, false, AnythingUnsaved()) && BackUpNow())
                m_Status = "Backed up. Your files are unchanged: save to keep the changes";
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (m_Ctx.project) {
            if (ImGui::MenuItem("Project settings..."))
                m_ShowProjectSettings = true;
            if (ImGui::MenuItem("Show project folder"))
                (void)OpenInFileBrowser(m_Ctx.project->Root());
            ImGui::Separator();
        }
        if (ImGui::MenuItem("Exit"))
            m_Ctx.window.RequestClose();
        ImGui::EndMenu();
    }
    if (m_Ctx.project && ImGui::BeginMenu("Build")) {
        if (ImGui::MenuItem("Build & Run", Keys::Label(Keys::Command::BuildAndRun)))
            BuildAndRun();
        if (ImGui::MenuItem("Package project...", nullptr, false, !m_PackageWorker.joinable())) {
            m_DialogPurpose = DialogPurpose::Package;
            m_FileDialog->Open("Package into folder", FileDialog::Mode::Folder, m_Ctx.project->Root().parent_path(), {});
        }
        if (ImGui::MenuItem("Package patch...", nullptr, false, !m_PackageWorker.joinable())) {
            m_DialogPurpose = DialogPurpose::PackagePatch;
            m_FileDialog->Open("Packaged game to patch", FileDialog::Mode::Folder, m_PackageOutput.empty() ? m_Ctx.project->Root().parent_path() : m_PackageOutput, {});
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Patch_<n>.upak with only what changed since the game in the chosen folder was packaged");
        if (ImGui::BeginMenu("Package DLC", !m_PackageWorker.joinable())) {
            const std::vector<std::string> dlcs = ProjectDlcs(*m_Ctx.project);
            for (const std::string& name : dlcs)
                if (ImGui::MenuItem((name + "...").c_str())) {
                    m_PackageDlc    = name;
                    m_DialogPurpose = DialogPurpose::PackageDlc;
                    m_FileDialog->Open("Folder for DLC_" + name + ".upak (next to the game)", FileDialog::Mode::Folder,
                                       m_PackageOutput.empty() ? m_Ctx.project->Root().parent_path() : m_PackageOutput, {});
                }
            if (dlcs.empty())
                ImGui::TextDisabled("No DLC: create a folder Content/DLC/<name>");
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        const std::string undo = "Undo " + m_History->UndoLabel();
        const std::string redo = "Redo " + m_History->RedoLabel();
        if (ImGui::MenuItem(undo.c_str(), Keys::Label(Keys::Command::Undo), false, CanUndo()))
            Undo();
        if (ImGui::MenuItem(redo.c_str(), Keys::Label(Keys::Command::Redo), false, CanRedo()))
            Redo();
        ImGui::Separator();
        if (ImGui::MenuItem("Duplicate", Keys::Label(Keys::Command::Duplicate), false, !m_Selection.empty()))
            DuplicateSelection();
        if (ImGui::MenuItem("Delete", Keys::Label(Keys::Command::Delete), false, !m_Selection.empty()))
            DeleteSelection();
        if (ImGui::MenuItem("Select none", nullptr, false, !m_Selection.empty()))
            Select(NullEntity);
        ImGui::Separator();
        ImGui::MenuItem("Appearance...", nullptr, &m_ShowAppearance);
        ImGui::MenuItem("Keys...", nullptr, &m_ShowKeys);
        if (m_Remote) {
            ImGui::Separator();
            if (ImGui::MenuItem("Remote control...", nullptr, m_Remote->Enabled()))
                m_Remote->ShowWindow();
            if (ImGui::MenuItem("Timesaver monitoring", nullptr, m_AlwaysProfile, kProfilingBuilt)) {
                if (SetAlwaysProfile(!m_AlwaysProfile, m_Ctx.remoteControl)) {
                    m_AlwaysProfile = !m_AlwaysProfile;
                    m_Status        = std::format("Timesaver monitoring is {} from the next start on", m_AlwaysProfile ? "on" : "off");
                } else {
                    m_Status = "The choice could not be saved";
                }
            }
            static constexpr const char* kHint = kProfilingBuilt ? "Shows in Timesaver what this editor does, for example to find a stutter.\n"
                                                                   "Keeps the last minute on this computer, so that Timesaver can show what\n"
                                                                   "happened before a crash. Ungine sends nothing anywhere."
                                                                 : "This build has no Timesaver support (the downloads have it)";
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", kHint);
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        ImGui::MenuItem("Hierarchy", nullptr, &m_ShowHierarchy);
        ImGui::MenuItem("Inspector", nullptr, &m_ShowInspector);
        ImGui::MenuItem("Renderer", nullptr, &m_ShowRenderer);
        ImGui::MenuItem("Stats", nullptr, &m_ShowStats);
        if (m_Ctx.load)
            ImGui::MenuItem("Load", nullptr, &m_ShowLoad);
        ImGui::MenuItem("Assets", nullptr, &m_ShowAssets);
        ImGui::MenuItem("Content browser", nullptr, &m_ShowContent);
        if (ImGui::MenuItem("Blueprint", nullptr, &m_ShowBlueprint) && m_ShowBlueprint)
            m_Graphs->Focus();
        ImGui::MenuItem("Blueprint types", nullptr, &m_ShowTypes);
        if (m_Ctx.streaming)
            ImGui::MenuItem("Levels", nullptr, &m_ShowLevels);
        if (m_Ctx.navigation)
            ImGui::MenuItem("Navigation", nullptr, &m_ShowNavigation);
        ImGui::MenuItem("Terrain", nullptr, &m_ShowTerrain);
        ImGui::MenuItem("Changes since saving", nullptr, &m_ShowChanges);
        if (ImGui::MenuItem("Find in Blueprints", Keys::Label(Keys::Command::Find))) {
            m_ShowBlueprint = true;
            m_Graphs->OpenSearch({});
        }
        ImGui::Separator();
        DrawLayoutMenu();
        if (ImGuiLayer::CanWindowsLeave()) {
            if (bool leave = ImGuiLayer::WindowsLeave(); ImGui::MenuItem("Windows can leave Ungine", nullptr, &leave)) {
                ImGuiLayer::SetWindowsLeave(leave);
                ImGui::MarkIniSettingsDirty();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Drag the tab of a window out of Ungine, for example onto a second monitor,\nand back in again");
        }
        ImGui::MenuItem("ImGui demo", nullptr, &m_ShowDemo);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("Learning book"))
            m_Book->Open();
        ImGui::Separator();
        if (m_Ctx.updater) {
            Ui::UpdateMenuItems(*m_Ctx.updater);
            ImGui::Separator();
        }
        if (ImGui::MenuItem("About Ungine"))
            m_ShowAbout = true;
        ImGui::EndMenu();
    }
    m_WindowBar->Row(WindowTitle());
    ImGui::EndMainMenuBar();
}

void Editor::DrawToolbar()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Ui::Px(ImVec2(8.0f, 5.0f)));
    const float height = ImGui::GetFrameHeight() + 12.0f;
    if (ImGui::BeginViewportSideBar("##toolbar", ImGui::GetMainViewport(), ImGuiDir_Up, height,
                                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::BeginDisabled(m_PlayState != PlayState::Edit);
        if (Ui::IconButton(Ui::Icon::Save, "save", Keys::WithKey("Save scene", Keys::Command::Save).c_str()))
            SaveSceneOrAsk();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!CanUndo());
        if (Ui::IconButton(Ui::Icon::Reset, "undo", Keys::WithKey("Undo " + m_History->UndoLabel(), Keys::Command::Undo).c_str()))
            Undo();
        ImGui::EndDisabled();
        if (m_Ctx.physics || m_Ctx.scripts) { // centered, like the player's controls
            const bool  edit    = m_PlayState == PlayState::Edit;
            const bool  playing = m_PlayState == PlayState::Playing;
            const float width   = 5.0f * (ImGui::GetFontSize() + 12.0f) + 4.0f * ImGui::GetStyle().ItemSpacing.x;
            ImGui::SameLine((ImGui::GetWindowWidth() - width) * 0.5f);
            ImGui::BeginDisabled(playing);
            if (Ui::IconButton(Ui::Icon::Play, "play", (edit ? Keys::WithKey("Play", Keys::Command::Play) : std::string("Resume")).c_str(), false, Ui::Rgb(90, 210, 100)))
                Play();
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!edit || !m_Ctx.physics || m_GameCamera); // (Game: the editor camera is not the one you see)
            if (Ui::IconButton(Ui::Icon::Local, "play-here", Keys::WithKey("Play from here: the figure starts below the camera", Keys::Command::PlayHere).c_str()))
                Play(PlayStart::Camera);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!playing);
            if (Ui::IconButton(Ui::Icon::Pause, "pause", "Pause"))
                Pause();
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(edit);
            if (Ui::IconButton(Ui::Icon::Step, "step", "Step one frame"))
                StepOnce();
            ImGui::SameLine();
            if (Ui::IconButton(Ui::Icon::Stop, "stop", Keys::WithKey("Stop", Keys::Command::Play).c_str(), false, Ui::Rgb(235, 85, 75)))
                Stop();
            ImGui::EndDisabled();
        }
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetFrameHeight() - Ui::Px(16.0f));
        if (Ui::IconButton(Ui::Icon::Beginner, "book", "Learning book"))
            m_Book->Open();
        const std::string scene = (m_ScenePath.empty() ? std::string("untitled") : PathToUtf8(m_ScenePath.filename())) + (HasUnsavedChanges() ? " *" : "");
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(scene.c_str()).x - ImGui::GetFrameHeight() - Ui::Px(32.0f));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", scene.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", HasUnsavedChanges() ? "* not saved yet. Click: what was changed" : "Saved");
        if (ImGui::IsItemClicked())
            m_ShowChanges = !m_ShowChanges;
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void Editor::DrawStatusBar()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Ui::Px(ImVec2(10.0f, 4.0f)));
    const float height = ImGui::GetTextLineHeight() + 9.0f;
    if (ImGui::BeginViewportSideBar("##statusbar", ImGui::GetMainViewport(), ImGuiDir_Down, height,
                                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        const char* state = m_PlayState == PlayState::Playing ? "Playing" : m_PlayState == PlayState::Paused ? "Paused" : "Ready";
        ImGui::TextDisabled("%s", m_Status.empty() ? state : m_Status.c_str());
        const std::string fps = std::format("{}{:.0f} FPS   {:.1f} ms", (timesaver::is_connected() ? "Timesaver records     " : "") + std::string(m_Remote && m_Remote->Enabled() ? "Remote control on     " : ""), ImGui::GetIO().Framerate, 1000.0f / std::max(ImGui::GetIO().Framerate, 0.01f));
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(fps.c_str()).x - 12.0f);
        ImGui::TextDisabled("%s", fps.c_str());
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void Editor::SaveSceneOrAsk()
{
    if (!m_ScenePath.empty()) {
        SaveScene(m_ScenePath);
        return;
    }
    m_DialogPurpose = DialogPurpose::SaveScene;
    m_FileDialog->Open("Save scene", FileDialog::Mode::Save, ContentRoot(), {".scene.json", ".json"}, "untitled.scene.json");
}

void Editor::DrawViewport()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    if (m_FocusViewport > 0 && --m_FocusViewport == 0)
        ImGui::SetNextWindowFocus();
    const bool visible = ImGui::Begin("Viewport");
    ImGui::PopStyleVar();
    m_ViewportVisible = visible; // hidden tab / collapsed: the scene is not rendered (Render)
    if (!visible) {
        m_ViewportRect    = glm::vec4(0.0f);
        m_ViewportHovered = false;
        m_ViewportPress = m_BoxSelecting = false;
        ImGui::End();
        return;
    }

    const ImVec2        avail  = ImGui::GetContentRegionAvail();
    const std::uint32_t width  = static_cast<std::uint32_t>(std::max(avail.x, 1.0f));
    const std::uint32_t height = static_cast<std::uint32_t>(std::max(avail.y, 1.0f));
    EnsureViewportTarget(width, height);

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 window = ImGui::GetMainViewport()->Pos;
    m_ViewportRect = {origin.x - window.x, origin.y - window.y, static_cast<float>(width), static_cast<float>(height)};
    if (m_Ctx.scripts) // mouse / camera nodes: the viewport in window coordinates
        m_Ctx.scripts->SetViewport({.origin = glm::vec2(m_ViewportRect.x, m_ViewportRect.y),
                                    .size   = glm::vec2(m_ViewportRect.z, m_ViewportRect.w)});
    ImGui::Image(ImTextureRef(m_ViewportTexture), ImVec2(static_cast<float>(width), static_cast<float>(height)));
    // Content browser drops: models are placed where the cursor points, blueprints go to the selection.
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("UNGINE_CONTENT")) {
            const std::filesystem::path file = PathFromUtf8(static_cast<const char*>(payload->Data));
            const std::string           ext  = PathToUtf8(file.extension());
            if (ext == ".ugraph") {
                if (Selected() != NullEntity)
                    AssignScript(Selected(), file);
                else
                    m_Status = "Select an entity to give it the script";
            } else if (ext == kPrefabExtension) { // an instance on the surface under the cursor
                const ViewRay ray = CursorRay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
                const glm::vec3 target = DropPoint(ray, true);
                if (m_PlayState == PlayState::Edit)
                    PlacePrefab(file, target);
                else
                    m_Status = "Stop playing to place prefabs";
            } else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".ktx2") { // a picture standing there
                const ViewRay ray = CursorRay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
                if (m_PlayState == PlayState::Edit)
                    CreateSpriteEntity(file, DropPoint(ray, true));
                else
                    m_Status = "Stop playing to place pictures";
            } else if (ext == kTerrainExtension) { // a terrain centered where the cursor points
                const ViewRay ray = CursorRay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
                const glm::vec3 target = DropPoint(ray, false);
                if (m_PlayState == PlayState::Edit)
                    PlaceTerrain(file, glm::vec3(target.x, 0.0f, target.z));
                else
                    m_Status = "Stop playing to place terrains";
            } else if (IsMaterialFile(file) || IsMaterialInstanceFile(file)) { // onto the mesh under the cursor
                const ViewRay ray = CursorRay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
                const auto       hit = m_Ctx.sceneRenderer.Spatial().Raycast(ray.origin, ray.direction, 10000.0f);
                if (m_PlayState != PlayState::Edit)
                    m_Status = "Stop playing to assign materials";
                else if (!hit || !AssignMaterial(hit->entity, file))
                    m_Status = "Drop materials onto a mesh";
                else
                    Select(hit->entity);
            } else if (IsParticleEffectFile(file)) { // a new particle system on the surface under the cursor
                const ViewRay ray = CursorRay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
                const glm::vec3 target = DropPoint(ray, true);
                if (m_PlayState == PlayState::Edit)
                    CreateParticleEntity(file, target);
                else
                    m_Status = "Stop playing to place particle systems";
            } else if (IsSoundFile(file) || IsSoundCueFile(file)) { // a new audio source where the cursor points
                const ViewRay ray = CursorRay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
                const glm::vec3 target = DropPoint(ray, true);
                CreateAudioEntity(file, target);
            } else {
                const std::size_t before = m_PendingInstances.size();
                OpenAsset(file);
                if (m_PendingInstances.size() > before) { // a model: under the cursor
                    const ViewRay ray = CursorRay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
                    const glm::vec3 target = DropPoint(ray, true);
                    m_PendingInstances.back().second = target;
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
    m_ViewportHovered  = ImGui::IsItemHovered();
    m_ViewportFocused  = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows); // also after a click on its toolbar
    // Runtime UI while playing: the viewport is the game's screen (pointer in image pixels); a
    // click on a widget belongs to the game, not to picking.
    bool uiPointer = false;
    if (m_PlayState == PlayState::Playing && !(m_Ctx.scripts && m_Ctx.scripts->DebugPaused()) && m_ViewportImage) {
        const ImGuiIO&  uiIo   = ImGui::GetIO();
        const glm::vec2 extent(static_cast<float>(m_ViewportImage.Extent().width),
                               static_cast<float>(m_ViewportImage.Extent().height));
        UiInput ui;
        if (m_ViewportHovered || m_UiSystem.CapturesPointer())
            ui.pointer = glm::vec2(uiIo.MousePos.x - origin.x, uiIo.MousePos.y - origin.y) *
                         (extent / glm::vec2(static_cast<float>(width), static_cast<float>(height)));
        ui.pointerPressed  = m_ViewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        ui.pointerDown     = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        ui.pointerReleased = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        if (m_ViewportFocused && !WantsKeyboard()) {
            const bool tab = ImGui::IsKeyPressed(ImGuiKey_Tab, false);
            ui.next     = (tab && !uiIo.KeyShift) || ImGui::IsKeyPressed(ImGuiKey_DownArrow, false);
            ui.previous = (tab && uiIo.KeyShift) || ImGui::IsKeyPressed(ImGuiKey_UpArrow, false);
            ui.left     = ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false);
            ui.right    = ImGui::IsKeyPressed(ImGuiKey_RightArrow, false);
            ui.submit   = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_Space, false);
        }
        m_UiSystem.Update(m_Ctx.scene, ui, extent);
        const auto events = m_UiSystem.Events();
        m_UiEvents.insert(m_UiEvents.end(), events.begin(), events.end());
        uiPointer = m_UiSystem.CapturesPointer();
    }
    m_RotateGizmo.Begin(ImGui::GetFrameCount());
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() && !GizmoInUse() &&
                         m_RotateGizmo.RingAt({ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y}) == RotateGizmo::Ring::None &&
                         !uiPointer && !m_FigureActive && !ImGui::GetIO().KeyAlt; // Alt + drag orbits
    bool iconHit = DrawLightOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height), clicked);
    if (m_ShowAudio)
        iconHit = DrawAudioOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height), clicked && !iconHit) || iconHit;
    if (m_ShowParticles)
        iconHit = DrawParticleOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height), clicked && !iconHit) || iconHit;
    m_DrawnBones = 0;
    if (m_ShowBones)
        iconHit = DrawBoneOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height), clicked && !iconHit) || iconHit;
    if (m_ShowBvh)
        DrawBvhOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
    if (!m_GameCamera && !m_FigureActive)
        DrawSpriteOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
    if (m_ShowColliders && m_Ctx.physics) {
        DrawColliderOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
        DrawJointOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
    }
    if (m_ShowVolumes)
        DrawStreamingOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
    if (m_Ctx.navigation && m_ShowNavMesh)
        DrawNavigationOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
    if (m_ShowAi)
        DrawAiOverlay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
    // Navigation test path: a click places its start / end on the surface under the cursor.
    if (m_Ctx.navigation && m_NavPick != NavPick::None && clicked && !iconHit) {
        const ViewRay ray = CursorRay(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
        std::optional<glm::vec3> picked;
        if (m_Ctx.physics)
            if (const auto physicsHit = m_Ctx.physics->Raycast(ray.origin, ray.direction, 10000.0f))
                picked = physicsHit->point;
        if (!picked)
            if (const auto boundsHit = m_Ctx.sceneRenderer.Spatial().Raycast(ray.origin, ray.direction, 10000.0f))
                picked = ray.origin + ray.direction * boundsHit->distance;
        if (!picked && ray.direction.y < -1e-3f)
            picked = ray.origin + ray.direction * (-ray.origin.y / ray.direction.y); // ground plane y = 0
        if (picked) {
            const glm::vec3 snapped = m_Ctx.navigation->ProjectPoint(*picked, m_NavProfile).value_or(*picked);
            (m_NavPick == NavPick::Start ? m_NavStart : m_NavEnd) = snapped;
            m_NavPick = m_NavPick == NavPick::Start && !m_NavEnd ? NavPick::End : NavPick::None;
            UpdateNavigationTestPath();
        }
        iconHit = true; // no selection
    }
    // Terrain brushes: the left button sculpts / paints the selected terrain (no selection, no gizmo).
    if (TerrainToolActive())
        iconHit = UpdateTerrainBrush(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height), clicked && !iconHit) || iconHit;
    if (TileToolActive())
        iconHit = UpdateTilePainting(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height), clicked && !iconHit) || iconHit;
    else
        EndTileStroke();
    // Script prints (like UE's on-screen debug messages), newest at the top.
    if (m_Ctx.scripts && m_Ctx.scripts->Running()) {
        const auto  messages = m_Ctx.scripts->Messages();
        ImDrawList* list     = ImGui::GetWindowDrawList();
        float       y        = origin.y + Ui::Px(40.0f);
        for (auto it = messages.rbegin(); it != messages.rend() && y < origin.y + static_cast<float>(height) - 20.0f; ++it) {
            const ImU32 color = it->error ? IM_COL32(255, 90, 90, 255) : IM_COL32(120, 200, 255, 255);
            list->AddText(ImVec2(origin.x + 11.0f, y + 1.0f), IM_COL32(0, 0, 0, 200), it->text.c_str());
            list->AddText(ImVec2(origin.x + 10.0f, y), color, it->text.c_str());
            y += ImGui::GetTextLineHeightWithSpacing();
        }
    }
    if (m_PlayState != PlayState::Edit) { // frame: this is the simulated scene, changes are temporary
        const bool breakpoint = m_Ctx.scripts && m_Ctx.scripts->DebugPaused();
        ImGui::GetWindowDrawList()->AddRect(origin, ImVec2(origin.x + static_cast<float>(width), origin.y + static_cast<float>(height)),
                                            breakpoint                           ? IM_COL32(230, 60, 60, 255)
                                            : m_PlayState == PlayState::Playing ? IM_COL32(60, 200, 90, 255)
                                                                                : IM_COL32(230, 170, 40, 255),
                                            0.0f, 3.0f);
        if (breakpoint)
            ImGui::GetWindowDrawList()->AddText(ImVec2(origin.x + 10.0f, origin.y + static_cast<float>(height) - Ui::Px(24.0f)),
                                                IM_COL32(255, 120, 120, 255), std::format("Breakpoint - see the Blueprint window ({} continue, {} step)", Keys::Label(Keys::Command::DebugContinue),
                                                            Keys::Label(Keys::Command::DebugOver)).c_str());
    }
    // Left button: a click picks (on release), a drag selects everything in the box.
    const ImGuiIO&  io    = ImGui::GetIO();
    const glm::vec2 mouse = glm::vec2(io.MousePos.x - origin.x, io.MousePos.y - origin.y);
    if (clicked && !iconHit) {
        m_ViewportPress = true;
        m_BoxSelecting  = false;
        m_PressPos      = mouse;
    }
    if (m_ViewportPress) {
        const glm::vec2 lo = glm::min(m_PressPos, mouse), hi = glm::max(m_PressPos, mouse);
        if (!m_BoxSelecting && glm::distance(m_PressPos, mouse) > 4.0f && !GizmoInUse())
            m_BoxSelecting = true;
        if (m_BoxSelecting) {
            ImDrawList* list = ImGui::GetWindowDrawList();
            const ImVec2 a(origin.x + lo.x, origin.y + lo.y), b(origin.x + hi.x, origin.y + hi.y);
            list->AddRectFilled(a, b, IM_COL32(90, 150, 255, 40));
            list->AddRect(a, b, IM_COL32(90, 150, 255, 200));
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const bool additive = io.KeyCtrl || io.KeyShift;
            if (m_BoxSelecting) {
                SelectInRect(lo, hi, additive);
            } else if (m_PressPos.x >= 0.0f && m_PressPos.y >= 0.0f && m_PressPos.x < static_cast<float>(width) &&
                       m_PressPos.y < static_cast<float>(height)) {
                // GPU picking: the entity under the cursor arrives a few frames later (Update). Sprites are not in it.
                const glm::vec2 ndc(2.0f * m_PressPos.x / static_cast<float>(width) - 1.0f, 1.0f - 2.0f * m_PressPos.y / static_cast<float>(height));
                const CameraData view = ShownCamera(static_cast<float>(width) / static_cast<float>(std::max(height, 1u)));
                if (const auto sprite = PickSprite(RayThrough(view, ndc))) {
                    SelectFromClick(*sprite, additive);
                } else {
                    m_Ctx.sceneRenderer.RequestPick(static_cast<std::uint32_t>(m_PressPos.x), static_cast<std::uint32_t>(m_PressPos.y));
                    m_PickAdditive = additive;
                }
            }
            m_ViewportPress = m_BoxSelecting = false;
        }
    }

    // Toolbar overlay: gizmo on the left, what is shown on the right.
    const float barHeight = ImGui::GetFrameHeight() + Ui::Px(6.0f);
    std::optional<Ui::DarkArea> dark; // over the scene
    const auto  beginBar  = [&](const char* id, float x) {
        dark.emplace();
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y + 8.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, Ui::Rgb(22, 22, 22, 225));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Ui::Px(ImVec2(3.0f, 3.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Ui::Px(6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, Ui::Px(ImVec2(2.0f, 2.0f)));
        ImGui::BeginChild(id, ImVec2(0.0f, barHeight), ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    };
    const auto endBar = [&] {
        ImGui::EndChild();
        ImGui::PopStyleVar(4);
        ImGui::PopStyleColor();
        dark.reset();
    };
    const auto tool = [&](const char* icon, const char* id, const char* tooltip, bool active) {
        const bool pressed = Ui::IconButton(icon, id, tooltip, active);
        ImGui::SameLine();
        return pressed;
    };
    const auto toolButton = [&](const char* label, bool active) {
        ImGui::PushStyleColor(ImGuiCol_Button, active ? ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive) : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        const bool pressed = ImGui::Button(label);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::SameLine();
        return pressed;
    };
    beginBar("##gizmobar", origin.x + 8.0f);
    if (tool(Ui::Icon::Move, "move", Keys::WithKey("Move", Keys::Command::ToolMove).c_str(), m_GizmoOperation == GizmoOperation::Translate))
        m_GizmoOperation = GizmoOperation::Translate;
    if (tool(Ui::Icon::Rotate, "rotate", Keys::WithKey("Rotate", Keys::Command::ToolRotate).c_str(), m_GizmoOperation == GizmoOperation::Rotate))
        m_GizmoOperation = GizmoOperation::Rotate;
    if (tool(Ui::Icon::Scale, "scale", Keys::WithKey("Scale", Keys::Command::ToolScale).c_str(), m_GizmoOperation == GizmoOperation::Scale))
        m_GizmoOperation = GizmoOperation::Scale;
    if (tool(m_GizmoLocal ? Ui::Icon::Local : Ui::Icon::World, "space", m_GizmoLocal ? "Local axes" : "World axes", false))
        m_GizmoLocal = !m_GizmoLocal;
    if (m_Ctx.scene.GetRegistry().Valid(Selected()) && m_Ctx.scene.GetRegistry().Has<NavLink>(Selected())) {
        if (toolButton("Link start", m_GizmoTarget == GizmoTarget::LinkStart))
            SetGizmoTarget(m_GizmoTarget == GizmoTarget::LinkStart ? GizmoTarget::Transform : GizmoTarget::LinkStart);
        if (toolButton("Link end", m_GizmoTarget == GizmoTarget::LinkEnd))
            SetGizmoTarget(m_GizmoTarget == GizmoTarget::LinkEnd ? GizmoTarget::Transform : GizmoTarget::LinkEnd);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The gizmo moves the selected Nav Link's start / end point");
    }
    if (m_GizmoTarget == GizmoTarget::IkGoal && toolButton(("IK: " + m_IkGizmoGoal).c_str(), true))
        SetGizmoTarget(GizmoTarget::Transform);
    if (m_Ctx.scene.GetRegistry().Valid(Selected()) && m_Ctx.scene.GetRegistry().Has<Joint>(Selected())) {
        if (toolButton("Anchor", m_EditJointAnchor))
            m_EditJointAnchor = !m_EditJointAnchor;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The gizmo moves / turns the selected joint's anchor (X: hinge / slider / twist axis)");
    }
    ImGui::NewLine();
    endBar();

    const std::string showLabel = UNGINE_ICON_TEXT(Ui::Icon::Show, "Show");
    const std::string camLabel  = UNGINE_ICON_TEXT(Ui::Icon::Camera, "Game");
    const ImGuiStyle& style     = ImGui::GetStyle();
    static constexpr const char* kViews[] = {"3D", "2D side", "2D above", "Isometric"};
    const auto        view      = CurrentView();
    const char*       viewName  = view ? kViews[static_cast<int>(*view)] : "2D turned";
    const float       showWidth = ImGui::CalcTextSize(showLabel.c_str()).x + ImGui::CalcTextSize(camLabel.c_str()).x +
                            ImGui::CalcTextSize(viewName).x + 6.0f * style.FramePadding.x + 12.0f + 2.0f * (ImGui::GetFontSize() + Ui::Px(14.0f));
    beginBar("##showbar", origin.x + std::max(static_cast<float>(width) - showWidth - 8.0f, 0.0f));
    DrawLookMenu();
    if (toolButton(viewName, view != EditorView::Perspective))
        ImGui::OpenPopup("view");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How the viewport looks at the scene: with perspective, or flat for 2D games\n(flat: drag with the right button to move, wheel to zoom)");
    if (ImGui::BeginPopup("view")) {
        static constexpr const char* kLong[] = {"3D (perspective)", "2D from the side", "2D from above", "Isometric (from diagonally above)"};
        for (int i = 0; i < 4; ++i)
            if (ImGui::MenuItem(kLong[i], nullptr, view == static_cast<EditorView>(i)))
                SetView(static_cast<EditorView>(i));
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (toolButton(camLabel.c_str(), m_GameCamera))
        m_GameCamera = !m_GameCamera;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Look through the scene's primary Camera component (as the player will)");
    if (toolButton(showLabel.c_str(), false))
        ImGui::OpenPopup("show");
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Ui::Px(ImVec2(10.0f, 8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, Ui::Px(ImVec2(6.0f, 5.0f)));
    if (ImGui::BeginPopup("show")) {
        const auto toggle = [](const char* label, bool* value, const char* tooltip) {
            ImGui::Checkbox(label, value);
            if (tooltip && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tooltip);
        };
        toggle("Lights", &m_ShowLightIcons, "Light icons");
        toggle("Audio", &m_ShowAudio, "Audio sources and their distances");
        toggle("Effects", &m_ShowParticles, "Particle system icons");
        toggle("Volumes", &m_ShowVolumes, nullptr);
        if (m_Ctx.physics)
            toggle("Colliders", &m_ShowColliders, nullptr);
        toggle("Bones", &m_ShowBones, "Skeletons of the selected model instances (click a joint to select it)");
        if (m_Ctx.navigation)
            toggle("Navigation", &m_ShowNavMesh, "Navmesh (areas colored), links, obstacles, agents and the test path");
        toggle("AI", &m_ShowAi, "What enemies see and know: sight of the selected ones, their routes; while playing how much they noticed");
        toggle("Bounding volumes (BVH)", &m_ShowBvh, nullptr);
        ImGui::Separator();
        if (ImGui::Checkbox("Controls", &m_ViewportOptions.hint))
            m_ViewportOptions.practice = 0.0f;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How to move in the viewport, written at its lower edge");
        if (m_Ctx.physics) {
            ImGui::Checkbox("Play as a figure", &m_ViewportOptions.figure);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Play walks through the scene from here, also without a Player Character in it.\n"
                                  "Off: the editor camera stays, as in a scene that controls itself.");
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::NewLine();
    endBar();

    DrawControlsHint(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
    if (!m_GameCamera && !m_FigureActive && !IsStreamed(Selected())) // the gizmo works in the editor camera; streamed levels are read-only
        DrawGizmo(origin.x, origin.y, static_cast<float>(width), static_cast<float>(height));
    ImGui::End();
}

// What of the picture is drawn, and how fast: for looking at shapes and colors, and for slow computers.
void Editor::DrawLookMenu()
{
    SceneRenderer& sr   = m_Ctx.sceneRenderer;
    DebugView&     view = sr.post.debugView;
    if (Ui::IconButton(Ui::Icon::Light, "look", (std::string("Show: ") + (view == DebugView::None ? "the finished picture" : ToString(view))).c_str(), view != DebugView::None))
        ImGui::OpenPopup("looks");
    ImGui::SameLine();
    if (Ui::IconButton(Ui::Icon::Event, "fast", "Fast preview: a coarser picture with few shadows, without reflections and dark corners.\nOnly this editor; the scene keeps its settings.", sr.fastPreview)) {
        sr.fastPreview = !sr.fastPreview;
        ImGui::MarkIniSettingsDirty();
    }
    ImGui::SameLine();
    if (ImGui::BeginPopup("looks")) {
        static constexpr std::array<std::pair<DebugView, const char*>, 5> kLooks{{{DebugView::None, "Finished picture"},
                                                                                  {DebugView::Unlit, "Without light (only colors)"},
                                                                                  {DebugView::LightOnly, "Only light (everything gray)"},
                                                                                  {DebugView::BouncedLight, "Only bounced light"},
                                                                                  {DebugView::Normals, "Directions of the surfaces"}}};
        for (const auto& [look, label] : kLooks)
            if (ImGui::MenuItem(label, nullptr, view == look))
                view = look;
        ImGui::EndPopup();
    }
}

void Editor::SetGizmoTarget(GizmoTarget target, std::string_view ikGoal)
{
    if (m_GizmoEdit) { // a drag in progress ends here, as one undo step
        PushStateChange("Move", std::move(*m_GizmoEdit));
        m_GizmoEdit.reset();
    }
    m_GizmoTarget = target;
    m_IkGizmoGoal = target == GizmoTarget::IkGoal ? std::string(ikGoal) : std::string{};
    m_IkGizmoTarget.reset();
    m_IkGizmoEntity = NullEntity;
}

std::optional<glm::vec3> Editor::GizmoTargetPosition() const
{
    const Registry& registry = m_Ctx.scene.GetRegistry();
    const Entity    primary  = Selected();
    if (primary == NullEntity || !registry.Valid(primary))
        return std::nullopt;
    const glm::mat4& world = registry.Get<WorldTransform>(primary).matrix;
    switch (m_GizmoTarget) {
    case GizmoTarget::Transform:
        return std::nullopt;
    case GizmoTarget::LinkStart:
    case GizmoTarget::LinkEnd: {
        const NavLink* link = registry.TryGet<NavLink>(primary);
        if (!link)
            return std::nullopt;
        return glm::vec3(world * glm::vec4(m_GizmoTarget == GizmoTarget::LinkStart ? link->start : link->end, 1.0f));
    }
    case GizmoTarget::IkGoal: {
        if (m_PlayState == PlayState::Edit || !m_Ctx.animation || !registry.Has<AnimationController>(primary))
            return std::nullopt;
        if (m_IkGizmoTarget && m_IkGizmoEntity == primary)
            return m_IkGizmoTarget;
        // Not dragged yet: start at the goal's end bone (a node entity below the controller).
        std::string bone;
        if (const auto graph = m_Ctx.animation->Graph(registry.Get<AnimationController>(primary).graph))
            for (const AnimIk& goal : graph->ik)
                if (goal.name == m_IkGizmoGoal)
                    bone = !goal.endBone.empty() ? goal.endBone : goal.bones.empty() ? std::string{} : goal.bones.back();
        std::vector<Entity> stack{primary};
        while (!bone.empty() && !stack.empty()) {
            const Entity e = stack.back();
            stack.pop_back();
            if (const Name* name = registry.TryGet<Name>(e); name && name->value == bone)
                return glm::vec3(registry.Get<WorldTransform>(e).matrix[3]);
            if (const Hierarchy* h = registry.TryGet<Hierarchy>(e))
                stack.insert(stack.end(), h->children.begin(), h->children.end());
        }
        return glm::vec3(world[3]);
    }
    }
    return std::nullopt;
}

bool Editor::MoveGizmoTarget(const glm::vec3& world)
{
    if (!GizmoTargetPosition())
        return false;
    Registry&    registry = m_Ctx.scene.GetRegistry();
    const Entity primary  = Selected();
    if (m_GizmoTarget == GizmoTarget::IkGoal) {
        if (!m_Ctx.animation->SetIkTarget(primary, m_IkGizmoGoal, world))
            return false;
        m_IkGizmoTarget = world;
        m_IkGizmoEntity = primary;
        return true;
    }
    const bool dragging = m_GizmoEdit.has_value();
    if (!dragging)
        m_GizmoEdit.emplace(std::vector<StateEdit>{{UuidOf(primary), SnapshotEntityState(m_Ctx.scene, primary)}});
    NavLink&        link  = registry.Get<NavLink>(primary);
    const glm::vec3 local = glm::vec3(glm::inverse(registry.Get<WorldTransform>(primary).matrix) * glm::vec4(world, 1.0f));
    (m_GizmoTarget == GizmoTarget::LinkStart ? link.start : link.end) = local;
    if (!dragging) {
        PushStateChange(m_GizmoTarget == GizmoTarget::LinkStart ? "Move link start" : "Move link end", std::move(*m_GizmoEdit));
        m_GizmoEdit.reset();
    }
    return true;
}

namespace {
// Without a pointer (it left the window) ImGuizmo computes NaN: nothing moves then.
bool FiniteMatrix(const glm::mat4& m)
{
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (!std::isfinite(m[c][r]))
                return false;
    return true;
}
} // namespace

bool Editor::DrawTargetGizmo(const glm::mat4& view, const glm::mat4& projection)
{
    const std::optional<glm::vec3> position = GizmoTargetPosition();
    if (!position)
        return false;
    glm::mat4  frame = glm::translate(glm::mat4(1.0f), *position);
    const bool moved = ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(projection), ImGuizmo::TRANSLATE,
                                            ImGuizmo::WORLD, glm::value_ptr(frame));
    const bool link  = m_GizmoTarget != GizmoTarget::IkGoal;
    if (link && ImGuizmo::IsUsing() && !m_GizmoEdit)
        m_GizmoEdit.emplace(std::vector<StateEdit>{{UuidOf(Selected()), SnapshotEntityState(m_Ctx.scene, Selected())}});
    if (moved && FiniteMatrix(frame))
        MoveGizmoTarget(glm::vec3(frame[3]));
    if (link && !ImGuizmo::IsUsing() && m_GizmoEdit) {
        PushStateChange(m_GizmoTarget == GizmoTarget::LinkStart ? "Move link start" : "Move link end", std::move(*m_GizmoEdit));
        m_GizmoEdit.reset();
    }
    return true;
}

bool Editor::GizmoInUse() const { return ImGuizmo::IsUsing() || m_RotateGizmo.Active(); }

bool Editor::TurnWithGizmo(const glm::mat4& view, const glm::mat4& projection, const glm::vec4& rect, bool local, bool enabled,
                           glm::mat4& matrix)
{
    const ImVec2               mouse = ImGui::GetIO().MousePos;
    const bool                 free  = enabled && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive();
    const RotateGizmo::Pointer pointer{.position = {mouse.x, mouse.y},
                                       .usable   = free && ImGui::IsMousePosValid(),
                                       .pressed  = free && ImGui::IsMouseClicked(ImGuiMouseButton_Left),
                                       .down     = ImGui::IsMouseDown(ImGuiMouseButton_Left)};
    const bool changed = m_RotateGizmo.Update(view, projection, rect, Ui::Px(1.0f), local, pointer, matrix);
    ImDrawList* list   = ImGui::GetWindowDrawList();
    list->PushClipRect({rect.x, rect.y}, {rect.x + rect.z, rect.y + rect.w}, true);
    m_RotateGizmo.Draw(*list);
    list->PopClipRect();
    return changed;
}

void Editor::DrawGizmo(float x, float y, float width, float height)
{
    Registry&    registry = m_Ctx.scene.GetRegistry();
    const Entity primary  = Selected();
    if (primary == NullEntity || TerrainToolActive() || TileToolActive()) { // the brushes own the left button
        m_GizmoEdit.reset();
        return;
    }

    ImGuizmo::SetOrthographic(m_Ctx.camera.viewHeight > 0.0f);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(x, y, width, height);
    // Alt + drag orbits, also over the gizmo. The click that selected something does not take hold of it, too.
    const bool other     = std::exchange(m_GizmoEntity, primary) != primary;
    const bool selecting = other && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if (other)
        m_RotateGizmo = {}; // a drag does not go on with another entity
    const bool enabled = !ImGui::GetIO().KeyAlt && !selecting;
    ImGuizmo::Enable(enabled || ImGuizmo::IsUsing());

    // The engine projection is reverse-Z with an infinite far plane; ImGuizmo handles both.
    const CameraData camera = m_Ctx.camera.GetData(width / std::max(height, 1.0f));

    if (m_GizmoTarget != GizmoTarget::Transform && DrawTargetGizmo(camera.view, camera.projection))
        return;

    // Joint anchor: the frame (entity world x anchor) moves; the entity stays.
    if (Joint* joint = registry.TryGet<Joint>(primary); joint && m_EditJointAnchor && m_GizmoOperation != GizmoOperation::Scale) {
        const glm::mat4 entityWorld = registry.Get<WorldTransform>(primary).matrix;
        glm::vec3       scale, translation, skew;
        glm::vec4       perspective;
        glm::quat       rotation;
        glm::decompose(entityWorld, scale, rotation, translation, skew, perspective);
        glm::mat4 frame = glm::translate(glm::mat4(1.0f), glm::vec3(entityWorld * glm::vec4(joint->anchor, 1.0f))) *
                          glm::mat4_cast(glm::normalize(rotation) * glm::normalize(joint->anchorRotation));
        const bool moved = m_GizmoOperation == GizmoOperation::Rotate
                               ? TurnWithGizmo(camera.view, camera.projection, {x, y, width, height}, true, enabled, frame)
                               : ImGuizmo::Manipulate(glm::value_ptr(camera.view), glm::value_ptr(camera.projection), ImGuizmo::TRANSLATE,
                                                      ImGuizmo::LOCAL, glm::value_ptr(frame));
        if (GizmoInUse() && !m_GizmoEdit)
            m_GizmoEdit.emplace(std::vector<StateEdit>{{UuidOf(primary), SnapshotEntityState(m_Ctx.scene, primary)}});
        if (moved && FiniteMatrix(frame)) {
            joint->anchor = glm::vec3(glm::inverse(entityWorld) * frame[3]);
            joint->anchorRotation =
                glm::normalize(glm::conjugate(glm::normalize(rotation)) * glm::normalize(glm::quat_cast(glm::mat3(frame))));
        }
        if (!GizmoInUse() && m_GizmoEdit) {
            PushStateChange("Move joint anchor", std::move(*m_GizmoEdit));
            m_GizmoEdit.reset();
        }
        return;
    }

    const glm::mat4  before = registry.Get<WorldTransform>(primary).matrix;
    glm::mat4        world  = before;

    const bool                turning = m_GizmoOperation == GizmoOperation::Rotate;
    const ImGuizmo::OPERATION op      = m_GizmoOperation == GizmoOperation::Translate ? ImGuizmo::TRANSLATE : ImGuizmo::SCALE;
    const ImGuizmo::MODE mode = m_GizmoLocal || op == ImGuizmo::SCALE ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
    const bool changed = turning ? TurnWithGizmo(camera.view, camera.projection, {x, y, width, height}, m_GizmoLocal, enabled, world)
                                 : ImGuizmo::Manipulate(glm::value_ptr(camera.view), glm::value_ptr(camera.projection), op, mode,
                                                        glm::value_ptr(world));

    // One undo step per drag, covering every moved root.
    const std::vector<Entity> roots = SelectionRoots();
    if (GizmoInUse() && !m_GizmoEdit) {
        m_GizmoEdit.emplace();
        for (Entity e : roots)
            m_GizmoEdit->push_back({UuidOf(e), SnapshotEntityState(m_Ctx.scene, e)});
    }
    if (changed && FiniteMatrix(world)) {
        // The same world-space delta for all roots: they move / turn / scale about the primary's pivot.
        const glm::mat4 delta = world * glm::inverse(before);
        for (Entity e : roots)
            if (e == primary || FiniteMatrix(delta)) // not when the primary is flat (scale 0)
                SetWorldMatrix(m_Ctx.scene, e, e == primary ? world : delta * registry.Get<WorldTransform>(e).matrix);
    }
    if (!GizmoInUse() && m_GizmoEdit) {
        const char* label = turning ? "Rotate" : op == ImGuizmo::TRANSLATE ? "Move" : "Scale";
        PushStateChange(label, std::move(*m_GizmoEdit));
        m_GizmoEdit.reset();
    }
}

namespace {

ImU32 LightColor(const Light& light, float alpha)
{
    const glm::vec3 c = light.color / std::max({light.color.r, light.color.g, light.color.b, 1e-4f});
    return ImGui::GetColorU32(ImVec4(c.r, c.g, c.b, alpha));
}

} // namespace

bool Editor::DrawLightOverlay(float x, float y, float width, float height, bool clicked)
{
    if (!m_ShowLightIcons)
        return false;
    Registry&               registry = m_Ctx.scene.GetRegistry();
    const CameraData        camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);

    const float     kIconRadius = Ui::Px(7.0f);
    const ImVec2    mouse       = ImGui::GetIO().MousePos;
    Entity          hit         = NullEntity;
    float           hitDistance = kIconRadius + 3.0f;
    registry.ViewOf<Light, WorldTransform>().Each([&](Entity e, Light& light, WorldTransform& world) {
        ImVec2 p;
        if (!projector.Project(glm::vec3(world.matrix[3]), p))
            return;
        const bool selected = IsSelected(e);
        list->AddCircleFilled(p, kIconRadius, LightColor(light, 0.9f));
        list->AddCircle(p, kIconRadius + 1.0f, selected ? IM_COL32(255, 200, 40, 255) : IM_COL32(0, 0, 0, 200), 0,
                        selected ? 2.5f : 1.5f);
        if (light.type == LightType::Spot) // direction tick
            projector.Line(list, glm::vec3(world.matrix[3]),
                           glm::vec3(world.matrix[3]) - glm::normalize(glm::vec3(world.matrix[2])) * (EffectiveRange(light) * 0.15f),
                           LightColor(light, 0.9f));
        const float d = std::hypot(mouse.x - p.x, mouse.y - p.y);
        if (d < hitDistance) {
            hitDistance = d;
            hit         = e;
        }
    });
    if (clicked && hit != NullEntity)
        SelectFromClick(hit, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift);

    // Selected lights: range sphere (three great circles) or spot cone.
    for (Entity e : m_Selection) {
        if (!registry.Has<Light>(e))
            continue;
        const Light&     light = registry.Get<Light>(e);
        const glm::mat4& world = registry.Get<WorldTransform>(e).matrix;
        const glm::vec3  pos   = world[3];
        const float      range = EffectiveRange(light);
        const ImU32      color = LightColor(light, 0.8f);
        if (light.type == LightType::Point) {
            projector.Circle(list, pos, {1, 0, 0}, {0, 1, 0}, range, color);
            projector.Circle(list, pos, {1, 0, 0}, {0, 0, 1}, range, color);
            projector.Circle(list, pos, {0, 1, 0}, {0, 0, 1}, range, color);
        } else {
            const glm::vec3 dir  = glm::normalize(-glm::vec3(world[2]));
            const glm::vec3 u    = glm::normalize(glm::vec3(world[0]));
            const glm::vec3 v    = glm::normalize(glm::cross(dir, u));
            const auto      cone = [&](float angle, ImU32 c) {
                const glm::vec3 center = pos + dir * (range * std::cos(angle));
                const float     radius = range * std::sin(angle);
                projector.Circle(list, center, u, v, radius, c);
                for (const glm::vec3& edge : {u, -u, v, -v})
                    projector.Line(list, pos, center + edge * radius, c);
            };
            cone(light.outerConeAngle, color);
            if (light.innerConeAngle > 0.0f && light.innerConeAngle < light.outerConeAngle)
                cone(light.innerConeAngle, LightColor(light, 0.35f));
        }
    }
    list->PopClipRect();
    return clicked && hit != NullEntity;
}

bool Editor::DrawAudioOverlay(float x, float y, float width, float height, bool clicked)
{
    Registry&               registry = m_Ctx.scene.GetRegistry();
    const CameraData        camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);

    // Reverb zones: oriented boxes (entity transform).
    registry.ViewOf<ReverbZone, WorldTransform>().Each([&](Entity e, ReverbZone& zone, WorldTransform& world) {
        const glm::vec3& h = zone.halfExtents;
        glm::vec3        c[8];
        for (int i = 0; i < 8; ++i)
            c[i] = glm::vec3(world.matrix * glm::vec4((i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z, 1.0f));
        static constexpr int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                              {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        const ImU32 color = IsSelected(e) ? IM_COL32(90, 255, 220, 255) : IM_COL32(60, 190, 170, 140);
        for (const auto& edge : kEdges)
            projector.Line(list, c[edge[0]], c[edge[1]], color);
    });

    // Sources: speaker icons (click selects), distance spheres of the selected ones.
    const float     kIcon       = Ui::Px(7.0f);
    const ImVec2    mouse       = ImGui::GetIO().MousePos;
    Entity          hit         = NullEntity;
    float           hitDistance = kIcon + 3.0f;
    registry.ViewOf<AudioSource, WorldTransform>().Each([&](Entity e, AudioSource& source, WorldTransform& world) {
        const glm::vec3 pos = world.matrix[3];
        ImVec2          p;
        if (!projector.Project(pos, p))
            return;
        const bool  selected = IsSelected(e);
        const bool  playing  = m_Ctx.audio && m_Ctx.audio->Running() && m_Ctx.audio->IsPlaying(e);
        const ImU32 fill     = playing ? IM_COL32(120, 230, 120, 240) : IM_COL32(120, 190, 255, 230);
        const ImU32 outline  = selected ? IM_COL32(255, 200, 40, 255) : IM_COL32(0, 0, 0, 200);
        // Speaker: box + cone.
        const ImVec2 box0(p.x - kIcon, p.y - kIcon * 0.4f), box1(p.x - kIcon * 0.3f, p.y + kIcon * 0.4f);
        list->AddRectFilled(box0, box1, fill);
        list->AddTriangleFilled(ImVec2(box1.x, p.y - kIcon * 0.4f), ImVec2(p.x + kIcon, p.y - kIcon),
                                ImVec2(p.x + kIcon, p.y + kIcon), fill);
        list->AddQuadFilled(ImVec2(box1.x, p.y - kIcon * 0.4f), ImVec2(p.x + kIcon, p.y - kIcon),
                            ImVec2(p.x + kIcon, p.y + kIcon), ImVec2(box1.x, p.y + kIcon * 0.4f), fill);
        list->AddCircle(p, kIcon + 3.0f, outline, 0, selected ? 2.5f : 1.0f);
        if (!source.spatial)
            list->AddText(ImVec2(p.x + kIcon + 4.0f, p.y - kIcon), IM_COL32(200, 200, 200, 200), "2D");
        const float d = std::hypot(mouse.x - p.x, mouse.y - p.y);
        if (d < hitDistance) {
            hitDistance = d;
            hit         = e;
        }
        if (selected && source.spatial)
            for (const auto& [radius, color] : {std::pair{source.minDistance, IM_COL32(120, 190, 255, 200)},
                                                std::pair{source.maxDistance, IM_COL32(120, 190, 255, 90)}}) {
                projector.Circle(list, pos, {1, 0, 0}, {0, 1, 0}, radius, color);
                projector.Circle(list, pos, {1, 0, 0}, {0, 0, 1}, radius, color);
                projector.Circle(list, pos, {0, 1, 0}, {0, 0, 1}, radius, color);
            }
    });
    if (clicked && hit != NullEntity)
        SelectFromClick(hit, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift);
    list->PopClipRect();
    return clicked && hit != NullEntity;
}

bool Editor::DrawBoneOverlay(float x, float y, float width, float height, bool clicked)
{
    Registry& registry = m_Ctx.scene.GetRegistry();
    // Instances with a selected root or a selected node.
    std::vector<Entity> roots;
    for (const Entity e : m_Selection) {
        if (!registry.Valid(e))
            continue;
        const ModelNodeRef* ref  = registry.TryGet<ModelNodeRef>(e);
        const Entity        root = registry.Has<ModelInstance>(e) ? e : ref ? ref->instanceRoot : NullEntity;
        if (root != NullEntity && registry.Valid(root) && std::ranges::find(roots, root) == roots.end())
            roots.push_back(root);
    }
    if (roots.empty())
        return false;

    const CameraData        camera = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    const float     kJoint      = Ui::Px(3.5f);
    const ImVec2    mouse       = ImGui::GetIO().MousePos;
    Entity          hit         = NullEntity;
    float           hitDistance = kJoint + 4.0f;
    for (const Entity root : roots) {
        const Model* model = m_Ctx.assets.Get(registry.Get<ModelInstance>(root).model);
        if (!model)
            continue;
        const auto color = [&](Entity e, std::size_t) { return IsSelected(e) ? IM_COL32(255, 200, 40, 255) : IM_COL32(120, 220, 255, 230); };
        for (const DrawnJoint& joint : DrawSkeleton(registry, root, *model, projector, list, kJoint, color)) {
            ++m_DrawnBones;
            if (IsSelected(joint.entity))
                if (const Name* name = registry.TryGet<Name>(joint.entity))
                    list->AddText(ImVec2(joint.at.x + kJoint + 4.0f, joint.at.y - kJoint - 6.0f), IM_COL32(230, 230, 230, 230),
                                  name->value.c_str());
            if (const float d = std::hypot(mouse.x - joint.at.x, mouse.y - joint.at.y); d < hitDistance) {
                hitDistance = d;
                hit         = joint.entity;
            }
        }
    }
    if (clicked && hit != NullEntity)
        SelectFromClick(hit, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift);
    list->PopClipRect();
    return clicked && hit != NullEntity;
}

bool Editor::DrawParticleOverlay(float x, float y, float width, float height, bool clicked)
{
    Registry&               registry = m_Ctx.scene.GetRegistry();
    const CameraData        camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    const float     kIcon       = Ui::Px(7.0f);
    const ImVec2    mouse       = ImGui::GetIO().MousePos;
    Entity          hit         = NullEntity;
    float           hitDistance = kIcon + 3.0f;
    registry.ViewOf<ParticleSystem, WorldTransform>().Each([&](Entity e, ParticleSystem&, WorldTransform& world) {
        ImVec2 p;
        if (!projector.Project(glm::vec3(world.matrix[3]), p))
            return;
        const bool  selected = IsSelected(e);
        const bool  active   = m_Ctx.particles && m_Ctx.particles->IsActive(e);
        const ImU32 fill     = active ? IM_COL32(255, 160, 60, 240) : IM_COL32(170, 140, 110, 220);
        // Spark: four-pointed star.
        list->AddQuadFilled(ImVec2(p.x, p.y - kIcon), ImVec2(p.x + kIcon * 0.3f, p.y), ImVec2(p.x, p.y + kIcon),
                            ImVec2(p.x - kIcon * 0.3f, p.y), fill);
        list->AddQuadFilled(ImVec2(p.x - kIcon, p.y), ImVec2(p.x, p.y - kIcon * 0.3f), ImVec2(p.x + kIcon, p.y),
                            ImVec2(p.x, p.y + kIcon * 0.3f), fill);
        list->AddCircle(p, kIcon + 3.0f, selected ? IM_COL32(255, 200, 40, 255) : IM_COL32(0, 0, 0, 200), 0, selected ? 2.5f : 1.0f);
        if (selected && m_Ctx.particles) {
            const std::string count = std::to_string(m_Ctx.particles->ParticleCount(e));
            list->AddText(ImVec2(p.x + kIcon + 4.0f, p.y - kIcon), IM_COL32(230, 230, 230, 220), count.c_str());
        }
        const float d = std::hypot(mouse.x - p.x, mouse.y - p.y);
        if (d < hitDistance) {
            hitDistance = d;
            hit         = e;
        }
    });
    if (clicked && hit != NullEntity)
        SelectFromClick(hit, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift);
    list->PopClipRect();
    return clicked && hit != NullEntity;
}

void Editor::DrawStreamingOverlay(float x, float y, float width, float height)
{
    Registry&               registry = m_Ctx.scene.GetRegistry();
    const CameraData        camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    // Streaming volumes: oriented boxes (entity transform), the load box of selected ones dashed
    // by its margin; the level's file name at the top center.
    registry.ViewOf<LevelStreamingVolume, WorldTransform>().Each(
        [&](Entity e, LevelStreamingVolume& volume, WorldTransform& world) {
            const bool  selected = IsSelected(e);
            const bool  loaded   = m_Ctx.streaming && !volume.level.empty() && m_Ctx.streaming->IsLoaded(PathFromUtf8(volume.level));
            const auto  box      = [&](const glm::vec3& h, ImU32 color) {
                glm::vec3 c[8];
                for (int i = 0; i < 8; ++i)
                    c[i] = glm::vec3(world.matrix * glm::vec4((i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z, 1.0f));
                static constexpr int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                                      {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
                for (const auto& edge : kEdges)
                    projector.Line(list, c[edge[0]], c[edge[1]], color);
            };
            const ImU32 color = selected ? IM_COL32(255, 190, 80, 255)
                                : loaded ? IM_COL32(240, 150, 50, 200)
                                         : IM_COL32(200, 120, 40, 120);
            box(volume.halfExtents, color);
            if (selected && volume.loadMargin > 0.0f)
                box(volume.halfExtents + volume.loadMargin, IM_COL32(255, 190, 80, 110));
            if (selected && volume.unloadMargin > 0.0f)
                box(volume.halfExtents + volume.loadMargin + volume.unloadMargin, IM_COL32(255, 190, 80, 60));
            ImVec2 p;
            if (!volume.level.empty() &&
                projector.Project(glm::vec3(world.matrix * glm::vec4(0.0f, volume.halfExtents.y, 0.0f, 1.0f)), p)) {
                const std::string label = PathToUtf8(PathFromUtf8(volume.level).filename()) + (loaded ? " (loaded)" : "");
                const ImVec2      size  = ImGui::CalcTextSize(label.c_str());
                list->AddText(ImVec2(p.x - size.x * 0.5f, p.y - size.y - 2.0f), color, label.c_str());
            }
        });
    // Decals (violet, arrow along the projection) and fog volumes (light blue).
    const auto box = [&](const glm::mat4& m, const glm::vec3& h, ImU32 color) {
        glm::vec3 c[8];
        for (int i = 0; i < 8; ++i)
            c[i] = glm::vec3(m * glm::vec4((i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z, 1.0f));
        static constexpr int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                              {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& edge : kEdges)
            projector.Line(list, c[edge[0]], c[edge[1]], color);
    };
    registry.ViewOf<Decal, WorldTransform>().Each([&](Entity e, Decal& decal, WorldTransform& world) {
        const ImU32 color = IsSelected(e) ? IM_COL32(220, 140, 255, 255) : IM_COL32(170, 100, 230, 150);
        box(world.matrix, decal.halfExtents, color);
        const glm::vec3 from(world.matrix * glm::vec4(0.0f, 0.0f, decal.halfExtents.z, 1.0f));
        const glm::vec3 to(world.matrix * glm::vec4(0.0f, 0.0f, -decal.halfExtents.z, 1.0f));
        projector.Line(list, from, to, color);
    });
    registry.ViewOf<FogVolume, WorldTransform>().Each([&](Entity e, FogVolume& fog, WorldTransform& world) {
        box(world.matrix, fog.halfExtents, IsSelected(e) ? IM_COL32(170, 220, 255, 255) : IM_COL32(130, 180, 230, 130));
    });
    list->PopClipRect();
}

void Editor::DrawNavigationOverlay(float x, float y, float width, float height)
{
    NavigationWorld&        nav      = *m_Ctx.navigation;
    const NavSettings&      settings = nav.Settings();
    Registry&               registry = m_Ctx.scene.GetRegistry();
    const CameraData        camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    const glm::vec3 lift(0.0f, 0.03f, 0.0f); // above the floor it lies on
    const auto      areaColor = [&](std::uint32_t area, float alpha) {
        const glm::vec3 c = area < settings.areas.size() ? settings.areas[area].color : glm::vec3(1.0f, 0.0f, 1.0f);
        return ImGui::GetColorU32(ImVec4(c.r, c.g, c.b, alpha));
    };
    const auto box = [&](const glm::mat4& m, const glm::vec3& h, ImU32 color) {
        glm::vec3 c[8];
        for (int i = 0; i < 8; ++i)
            c[i] = glm::vec3(m * glm::vec4((i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z, 1.0f));
        static constexpr int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                              {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& edge : kEdges)
            projector.Line(list, c[edge[0]], c[edge[1]], color);
    };

    // The navmesh of the shown profile: polygons in their area's color, walls darker.
    std::uint32_t triangles = 0;
    nav.ForEachTriangle(m_NavProfile, [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, std::uint32_t area) {
        if (++triangles <= 40000)
            projector.Triangle(list, a + lift, b + lift, c + lift, areaColor(area, 0.28f));
    });
    nav.ForEachBoundaryEdge(m_NavProfile, [&](const glm::vec3& a, const glm::vec3& b) {
        projector.Line(list, a + lift, b + lift, IM_COL32(20, 60, 110, 220));
    });
    if (m_NavShowTiles)
        nav.ForEachTile(m_NavProfile, [&](const glm::vec3& min, const glm::vec3& max) {
            const glm::vec3 c[4] = {{min.x, min.y, min.z}, {max.x, min.y, min.z}, {max.x, min.y, max.z}, {min.x, min.y, max.z}};
            for (int i = 0; i < 4; ++i)
                projector.Line(list, c[i], c[(i + 1) % 4], IM_COL32(255, 255, 255, 60));
        });

    // Volumes: bounds green, areas in their color (blocked red).
    registry.ViewOf<NavMeshBounds, WorldTransform>().Each([&](Entity e, NavMeshBounds& b, WorldTransform& w) {
        box(w.matrix, b.halfExtents, IsSelected(e) ? IM_COL32(120, 255, 140, 255) : IM_COL32(80, 200, 100, 140));
    });
    registry.ViewOf<NavArea, WorldTransform>().Each([&](Entity e, NavArea& a, WorldTransform& w) {
        const auto  index = settings.Area(a.area);
        const ImU32 color = a.area == kNavAreaBlocked ? IM_COL32(230, 60, 60, 220)
                            : index               ? areaColor(static_cast<std::uint32_t>(*index), IsSelected(e) ? 1.0f : 0.7f)
                                                  : IM_COL32(255, 0, 255, 200);
        box(w.matrix, a.halfExtents, color);
    });
    // Links: arcs from start to end (an arrow head at the end of one-way links).
    registry.ViewOf<NavLink, WorldTransform>().Each([&](Entity e, NavLink& l, WorldTransform& w) {
        const glm::vec3 a = glm::vec3(w.matrix * glm::vec4(l.start, 1.0f));
        const glm::vec3 b = glm::vec3(w.matrix * glm::vec4(l.end, 1.0f));
        const ImU32     color = IsSelected(e) ? IM_COL32(255, 230, 120, 255) : IM_COL32(240, 200, 60, 200);
        const float     arc   = glm::distance(a, b) * 0.25f + 0.25f;
        glm::vec3       prev  = a;
        for (int i = 1; i <= 16; ++i) {
            const float     t    = static_cast<float>(i) / 16.0f;
            const glm::vec3 next = glm::mix(a, b, t) + glm::vec3(0.0f, arc * 4.0f * t * (1.0f - t), 0.0f);
            projector.Line(list, prev, next, color);
            prev = next;
        }
        projector.Circle(list, a + lift, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), l.radius, color);
        projector.Circle(list, b + lift, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), l.radius, color);
        if (!l.bidirectional) {
            const glm::vec3 dir  = glm::normalize(glm::vec3(b.x - a.x, 0.0f, b.z - a.z) + glm::vec3(1e-6f));
            const glm::vec3 side = glm::cross(dir, glm::vec3(0, 1, 0)) * 0.2f;
            projector.Line(list, b + lift, b + lift - dir * 0.35f + side, color);
            projector.Line(list, b + lift, b + lift - dir * 0.35f - side, color);
        }
    });
    // Obstacles: boxes / cylinders, dimmed while disabled.
    registry.ViewOf<NavObstacle, WorldTransform>().Each([&](Entity e, NavObstacle& o, WorldTransform& w) {
        const ImU32 color = !o.enabled ? IM_COL32(200, 120, 60, 80) : IsSelected(e) ? IM_COL32(255, 160, 80, 255) : IM_COL32(240, 130, 50, 200);
        if (o.shape == NavObstacleShape::Box) {
            box(w.matrix, o.halfExtents, color);
        } else {
            const glm::vec3 p(w.matrix[3]);
            const float     s = std::max(glm::length(glm::vec3(w.matrix[0])), glm::length(glm::vec3(w.matrix[2])));
            const float     h = o.height * glm::length(glm::vec3(w.matrix[1]));
            projector.Circle(list, p, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), o.radius * s, color);
            projector.Circle(list, p + glm::vec3(0, h, 0), glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), o.radius * s, color);
        }
    });
    // Agents (playing): body circle, velocity, next corners, target.
    nav.ForEachAgent([&](const NavAgentDebug& a) {
        const ImU32 color = a.status == NavMoveStatus::Failed ? IM_COL32(255, 90, 90, 230) : IM_COL32(90, 220, 255, 230);
        projector.Circle(list, a.position + lift, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), a.radius, color);
        projector.Line(list, a.position + lift, a.position + lift + a.velocity * 0.5f, color);
        glm::vec3 prev = a.position;
        for (const glm::vec3& c : a.corners) {
            projector.Line(list, prev + lift, c + lift, IM_COL32(90, 220, 255, 120));
            prev = c;
        }
        if (a.status == NavMoveStatus::Moving) {
            projector.Line(list, a.target + glm::vec3(-0.2f, 0.05f, 0.0f), a.target + glm::vec3(0.2f, 0.05f, 0.0f), color);
            projector.Line(list, a.target + glm::vec3(0.0f, 0.05f, -0.2f), a.target + glm::vec3(0.0f, 0.05f, 0.2f), color);
        }
    });
    // Test path.
    const ImU32 pathColor = m_NavPath.status == NavPathStatus::Complete ? IM_COL32(255, 235, 80, 255) : IM_COL32(255, 140, 60, 255);
    for (std::size_t i = 1; i < m_NavPath.points.size(); ++i) {
        ImVec2 a, b;
        if (projector.Project(m_NavPath.points[i - 1] + lift * 3.0f, a) && projector.Project(m_NavPath.points[i] + lift * 3.0f, b))
            list->AddLine(a, b, pathColor, 3.0f);
    }
    for (const auto& [point, label] : {std::pair{m_NavStart, "start"}, std::pair{m_NavEnd, "end"}}) {
        ImVec2 p;
        if (point && projector.Project(*point, p)) {
            list->AddCircleFilled(p, 5.0f, pathColor);
            list->AddText(ImVec2(p.x + 7.0f, p.y - 7.0f), pathColor, label);
        }
    }
    list->PopClipRect();
}

void Editor::DrawBvhOverlay(float x, float y, float width, float height)
{
    const CameraData        camera = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);

    const auto box = [&](const Aabb& b, ImU32 color) {
        const glm::vec3 c[8] = {{b.min.x, b.min.y, b.min.z}, {b.max.x, b.min.y, b.min.z}, {b.max.x, b.max.y, b.min.z},
                                {b.min.x, b.max.y, b.min.z}, {b.min.x, b.min.y, b.max.z}, {b.max.x, b.min.y, b.max.z},
                                {b.max.x, b.max.y, b.max.z}, {b.min.x, b.max.y, b.max.z}};
        static constexpr int kEdges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6},
                                              {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& e : kEdges)
            projector.Line(list, c[e[0]], c[e[1]], color);
    };
    // Fat node boxes, colored by depth (leaves dimmer).
    m_Ctx.sceneRenderer.Spatial().MeshTree().ForEachNode([&](const Aabb& b, int depth, bool leaf) {
        if (depth > m_BvhDepth)
            return;
        const float hue = std::fmod(static_cast<float>(depth) * 0.13f, 1.0f);
        float       r, g, bl;
        ImGui::ColorConvertHSVtoRGB(hue, 0.7f, 1.0f, r, g, bl);
        box(b, ImGui::GetColorU32(ImVec4(r, g, bl, leaf ? 0.35f : 0.8f)));
    });
    if (const std::optional<Aabb> selection = SelectionBounds())
        box(*selection, IM_COL32(255, 220, 60, 255));
    list->PopClipRect();
}

void Editor::DrawJointOverlay(float x, float y, float width, float height)
{
    Registry&               registry = m_Ctx.scene.GetRegistry();
    const CameraData        camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    registry.ViewOf<Joint>().Each([&](Entity e, Joint& joint) {
        const glm::mat4& world = registry.Get<WorldTransform>(e).matrix;
        glm::vec3        scale, translation, skew;
        glm::vec4        perspective;
        glm::quat        rotation;
        glm::decompose(world, scale, rotation, translation, skew, perspective);
        const glm::quat q      = glm::normalize(rotation) * glm::normalize(joint.anchorRotation);
        const glm::vec3 p      = glm::vec3(world * glm::vec4(joint.anchor, 1.0f));
        const glm::vec3 ax     = q * glm::vec3(1.0f, 0.0f, 0.0f), ay = q * glm::vec3(0.0f, 1.0f, 0.0f), az = q * glm::vec3(0.0f, 0.0f, 1.0f);
        const bool      active = m_Ctx.physics->GetJointState(e).active;
        const float     alpha  = IsSelected(e) ? 1.0f : 0.55f;
        const ImU32     line   = active ? ImGui::GetColorU32(ImVec4(1.0f, 0.6f, 0.2f, alpha)) : ImGui::GetColorU32(ImVec4(0.6f, 0.6f, 0.6f, alpha));
        const float     size   = 0.25f;
        // Bodies: lines from their origins to the anchor.
        for (const std::uint64_t uuid : {joint.ownerBody, joint.connectedBody})
            if (const Entity body = uuid ? m_Ctx.scene.FindByUuid(uuid) : NullEntity; body != NullEntity)
                projector.Line(list, glm::vec3(registry.Get<WorldTransform>(body).matrix[3]), p, line);
        if (!joint.ownerBody)
            projector.Line(list, glm::vec3(world[3]), p, line);
        // Frame: X (joint axis) red, Y (normal) green.
        projector.Line(list, p, p + ax * size, ImGui::GetColorU32(ImVec4(1.0f, 0.25f, 0.25f, alpha)));
        projector.Line(list, p, p + ay * size * 0.6f, ImGui::GetColorU32(ImVec4(0.3f, 1.0f, 0.3f, alpha)));
        // Limits.
        const auto arc = [&](float from, float to) { // about X, from Y
            constexpr int kSteps = 24;
            glm::vec3     prev   = p + (ay * std::cos(from) + az * std::sin(from)) * size;
            projector.Line(list, p, prev, line);
            for (int i = 1; i <= kSteps; ++i) {
                const float     t    = from + (to - from) * static_cast<float>(i) / kSteps;
                const glm::vec3 next = p + (ay * std::cos(t) + az * std::sin(t)) * size;
                projector.Line(list, prev, next, line);
                prev = next;
            }
            projector.Line(list, p, prev, line);
        };
        switch (joint.type) {
        case JointType::Hinge:
            if (joint.limits)
                arc(joint.minLimit, joint.maxLimit);
            else
                projector.Circle(list, p, ay, az, size, line);
            break;
        case JointType::Slider:
            if (joint.limits)
                projector.Line(list, p + ax * joint.minLimit, p + ax * joint.maxLimit, line);
            break;
        case JointType::Cone:
        case JointType::SwingTwist: {
            const float angle = std::min(joint.coneAngle, glm::radians(89.0f));
            projector.Circle(list, p + ax * size, ay, az, size * std::tan(angle), line);
            if (joint.type == JointType::SwingTwist)
                arc(joint.minLimit, joint.maxLimit);
            break;
        }
        default: break;
        }
    });
    list->PopClipRect();
}

void Editor::DrawColliderOverlay(float x, float y, float width, float height)
{
    const CameraData        camera = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);

    // Static gray, kinematic yellow, active green, sleeping blue, character cyan, trigger magenta.
    const auto color = [&](const ColliderDebugShape& s) {
        float alpha = IsSelected(s.entity) ? 1.0f : 0.6f;
        if (s.trigger)
            return ImGui::GetColorU32(ImVec4(1.0f, 0.3f, 1.0f, alpha));
        switch (s.activity) {
        case BodyActivity::Kinematic: return ImGui::GetColorU32(ImVec4(1.0f, 0.85f, 0.2f, alpha));
        case BodyActivity::Active: return ImGui::GetColorU32(ImVec4(0.3f, 1.0f, 0.4f, alpha));
        case BodyActivity::Sleeping: return ImGui::GetColorU32(ImVec4(0.35f, 0.55f, 1.0f, alpha));
        case BodyActivity::Character: return ImGui::GetColorU32(ImVec4(0.2f, 0.9f, 1.0f, alpha));
        default: alpha *= 0.7f; return ImGui::GetColorU32(ImVec4(0.75f, 0.75f, 0.75f, alpha));
        }
    };
    const glm::vec3 eye = glm::inverse(camera.view)[3];
    m_Ctx.physics->ForEachCollider([&](const ColliderDebugShape& s) {
        const glm::mat4& m      = s.transform;
        const glm::vec3  center = m[3];
        const glm::vec3  ax     = glm::normalize(glm::vec3(m[0])), ay = glm::normalize(glm::vec3(m[1])),
                        az     = glm::normalize(glm::vec3(m[2]));
        const ImU32 c = color(s);
        switch (s.shape) {
        case ColliderShape::Box:
        case ColliderShape::Mesh: {
            glm::vec3 corners[8];
            for (int i = 0; i < 8; ++i)
                corners[i] = center + ax * ((i & 1) ? s.halfExtents.x : -s.halfExtents.x) +
                             ay * ((i & 2) ? s.halfExtents.y : -s.halfExtents.y) +
                             az * ((i & 4) ? s.halfExtents.z : -s.halfExtents.z);
            for (int i = 0; i < 8; ++i)
                for (int bit : {1, 2, 4})
                    if (!(i & bit))
                        projector.Line(list, corners[i], corners[i | bit], c);
            break;
        }
        case ColliderShape::Sphere: {
            projector.Circle(list, center, ax, ay, s.radius, c);
            projector.Circle(list, center, ax, az, s.radius, c);
            projector.Circle(list, center, ay, az, s.radius, c);
            // Silhouette: circle facing the camera.
            const glm::vec3 view = glm::normalize(center - eye);
            const glm::vec3 u    = glm::normalize(glm::cross(view, std::abs(view.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
            projector.Circle(list, center, u, glm::cross(view, u), s.radius, c);
            break;
        }
        case ColliderShape::Capsule: {
            const glm::vec3 top = center + ay * s.halfHeight, bottom = center - ay * s.halfHeight;
            projector.Circle(list, top, ax, az, s.radius, c);
            projector.Circle(list, bottom, ax, az, s.radius, c);
            for (const glm::vec3& side : {ax, -ax, az, -az})
                projector.Line(list, top + side * s.radius, bottom + side * s.radius, c);
            // Hemisphere arcs in the two vertical planes.
            constexpr int kArc = 12;
            for (const glm::vec3& side : {ax, az}) {
                glm::vec3 prevTop = top + side * s.radius, prevBottom = bottom + side * s.radius;
                for (int i = 1; i <= kArc; ++i) {
                    const float     t  = glm::pi<float>() * static_cast<float>(i) / kArc;
                    const glm::vec3 d  = side * std::cos(t);
                    const glm::vec3 nt = top + (d + ay * std::sin(t)) * s.radius;
                    const glm::vec3 nb = bottom + (d - ay * std::sin(t)) * s.radius;
                    projector.Line(list, prevTop, nt, c);
                    projector.Line(list, prevBottom, nb, c);
                    prevTop    = nt;
                    prevBottom = nb;
                }
            }
            break;
        }
        }
    });
    list->PopClipRect();
}

std::optional<Aabb> Editor::SelectionBounds() const
{
    const Registry&     registry = m_Ctx.scene.GetRegistry();
    const SpatialIndex& spatial  = m_Ctx.sceneRenderer.Spatial();
    Aabb                bounds{glm::vec3(std::numeric_limits<float>::max()), glm::vec3(std::numeric_limits<float>::lowest())};
    const auto          include = [&](const Aabb& b) { bounds = {glm::min(bounds.min, b.min), glm::max(bounds.max, b.max)}; };
    std::vector<Entity> stack(m_Selection.begin(), m_Selection.end());
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        if (const auto b = registry.Has<MeshRenderer>(e) ? spatial.Bounds(e) : std::nullopt) {
            include(*b);
        } else if (registry.Has<Light>(e)) { // a quarter of the range: the light and its closest surroundings
            const glm::vec3 p = registry.Get<WorldTransform>(e).matrix[3];
            const float     r = EffectiveRange(registry.Get<Light>(e)) * 0.25f;
            include({p - glm::vec3(r), p + glm::vec3(r)});
        }
        const TileMap* tiles = registry.TryGet<TileMap>(e);
        if (tiles) // all of it, not only what is in view
            if (const auto b = TileMapBounds(*tiles, registry.Get<WorldTransform>(e).matrix))
                include(*b);
        for (const SpriteQuad& quad : m_Ctx.sceneRenderer.Sprites())
            if (quad.entity == e && !tiles)
                for (const glm::vec3& c : quad.Corners())
                    include({c, c});
        const auto& children = registry.Get<Hierarchy>(e).children;
        stack.insert(stack.end(), children.begin(), children.end());
    }
    return bounds.min.x <= bounds.max.x ? std::optional(bounds) : std::nullopt;
}

glm::vec3 Editor::PlacementPoint(float distance) const
{
    const glm::vec3 origin  = m_Ctx.camera.position;
    const glm::vec3 forward = m_Ctx.camera.Forward();
    if (m_Ctx.camera.viewHeight > 0.0f) // the middle of the image: on something, the ground or the plane of 2D games
        return DropPoint({origin, forward}, true);
    if (const auto hit = m_Ctx.sceneRenderer.Spatial().Raycast(origin, forward, distance * 4.0f))
        return origin + forward * hit->distance;
    return origin + forward * distance;
}

void Editor::HandleHotkeys()
{
    using Key = Keys::Command;
    const ImGuiIO& io       = ImGui::GetIO();
    const auto     playStop = [&] {
        if (m_PlayState == PlayState::Edit)
            Play();
        else
            Stop();
    };
    if (m_FigureActive && m_Ctx.camera.IsCaptured() && Keys::Pressed(Key::Play)) {
        Stop(); // the figure has the mouse: the toolbar is out of reach
        return;
    }
    if (io.WantTextInput || m_Ctx.camera.IsCaptured() || ImGui::IsAnyItemActive() || m_FileDialog->IsOpen())
        return;
    if (Keys::Pressed(Key::Play)) {
        playStop();
        return;
    }
    if (Keys::Pressed(Key::PlayHere) && m_PlayState == PlayState::Edit && m_Ctx.physics && !m_GameCamera) {
        Play(PlayStart::Camera);
        return;
    }
    // Document windows have their own undo / save (and copy / delete) keys: only Play stays global.
    if (m_Graphs->Focused() || m_MaterialEditor->Focused() || m_ParticleEditor->Focused() || m_AnimGraphEditor->Focused() || m_BehaviorEditor->Focused() ||
        m_AssetWindowFocused)
        return;
    if (m_FigureActive && !io.KeyCtrl && !io.KeyAlt)
        return; // the keys are the game's

    // Global shortcuts (any editor window).
    if (Keys::Pressed(Key::Undo))
        Undo();
    if (Keys::Pressed(Key::Redo))
        Redo();
    if (Keys::Pressed(Key::Duplicate))
        DuplicateSelection();
    if (Keys::Pressed(Key::BuildAndRun) && m_Ctx.project)
        BuildAndRun();
    if (Keys::Pressed(Key::NewScene))
        RequestSceneChange([this] { NewScene(); });
    if (Keys::Pressed(Key::OpenScene))
        RequestSceneChange([this] {
            m_DialogPurpose = DialogPurpose::OpenScene;
            m_FileDialog->Open("Open scene", FileDialog::Mode::Open,
                               m_ScenePath.empty() ? ContentRoot() : m_ScenePath.parent_path(),
                               {".json"});
        });
    const bool save = Keys::Pressed(Key::Save);
    if (Keys::Pressed(Key::SaveAs) || (save && m_ScenePath.empty())) {
        m_DialogPurpose = DialogPurpose::SaveScene;
        m_FileDialog->Open("Save scene", FileDialog::Mode::Save,
                           m_ScenePath.empty() ? ContentRoot() : m_ScenePath.parent_path(),
                           {".scene.json", ".json"},
                           m_ScenePath.empty() ? "untitled.scene.json" : PathToUtf8(m_ScenePath.filename()));
    } else if (save) {
        SaveScene(m_ScenePath);
    }

    // Viewport tools.
    if (m_FigureActive || !(m_ViewportHovered || m_ViewportFocused))
        return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        SetTileTool(std::nullopt);
    if (Keys::Pressed(Key::ToolMove)) // the camera keys: UpdateCamera
        m_GizmoOperation = GizmoOperation::Translate;
    if (Keys::Pressed(Key::ToolRotate))
        m_GizmoOperation = GizmoOperation::Rotate;
    if (Keys::Pressed(Key::ToolScale))
        m_GizmoOperation = GizmoOperation::Scale;
    if (Keys::Pressed(Key::Focus))
        FocusSelected();
    if (Keys::Pressed(Key::Delete))
        DeleteSelection();
}

void Editor::FocusSelected()
{
    if (Selected() == NullEntity)
        return;
    const CameraPose before = CaptureCameraPose();
    FrameSelection();
    PushCameraJump("Focus", before);
}

ViewRay Editor::CursorRay(float x, float y, float width, float height) const
{
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    return RayThrough(m_Ctx.camera.GetData(width / std::max(height, 1.0f)),
                      {(mouse.x - x) / std::max(width, 1.0f) * 2.0f - 1.0f, 1.0f - (mouse.y - y) / std::max(height, 1.0f) * 2.0f});
}

CameraData Editor::ShownCamera(float aspect) const
{
    if (m_GameCamera || m_FigureActive) // preview through the game camera (what the player shows)
        if (const Entity e = m_Ctx.scene.FindPrimaryCamera(); e != NullEntity)
            return CameraFromWorld(m_Ctx.scene.GetRegistry().Get<WorldTransform>(e).matrix,
                                   m_Ctx.scene.GetRegistry().Get<CameraComponent>(e), aspect);
    return m_Ctx.camera.GetData(aspect);
}

glm::vec3 Editor::DropPoint(const ViewRay& ray, bool onMeshes) const
{
    if (onMeshes)
        if (const auto hit = m_Ctx.sceneRenderer.Spatial().Raycast(ray.origin, ray.direction, 10000.0f))
            return ray.origin + ray.direction * hit->distance;
    if (ray.direction.y < -1e-3f) // the ground plane y = 0
        return ray.origin + ray.direction * (-ray.origin.y / ray.direction.y);
    if (m_Ctx.camera.viewHeight > 0.0f && std::abs(ray.direction.z) > 0.5f) { // seen from the side: the plane of 2D games
        const glm::vec3 p = ray.origin + ray.direction * (-ray.origin.z / ray.direction.z);
        return {p.x, p.y, 0.0f};
    }
    return ray.origin + ray.direction * std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f;
}

void Editor::FrameSelection()
{
    const Entity primary = Selected();
    if (primary == NullEntity)
        return;
    // Frame the selection's bounds (keeping the viewing direction); without meshes, the pivot.
    glm::vec3 target   = glm::vec3(m_Ctx.scene.GetRegistry().Get<WorldTransform>(primary).matrix[3]);
    float     distance = std::clamp(glm::length(target - m_Ctx.camera.position), 1.0f, 10.0f);
    if (const std::optional<Aabb> bounds = SelectionBounds()) {
        target              = (bounds->min + bounds->max) * 0.5f;
        const float radius  = std::max(glm::length(bounds->max - bounds->min) * 0.5f, 1e-3f);
        const float halfFov = m_Ctx.camera.fovY * 0.5f;
        distance            = std::max(radius / std::sin(halfFov) * 1.1f, m_Ctx.camera.nearPlane * 10.0f);
        if (m_Ctx.camera.viewHeight > 0.0f)
            m_Ctx.camera.viewHeight = std::max(radius * 2.2f, 0.1f);
    }
    m_Ctx.camera.position = target - m_Ctx.camera.Forward() * distance;
    m_Ctx.camera.LookAt(target);
}

// --- Selection --------------------------------------------------------------------------------

Entity Editor::Selected() const
{
    return m_Selection.empty() ? NullEntity : m_Selection.back();
}

void Editor::Select(Entity entity)
{
    m_Selection.clear();
    if (entity != NullEntity)
        m_Selection.push_back(entity);
}

void Editor::ToggleSelection(Entity entity)
{
    if (entity == NullEntity)
        return;
    if (const auto it = std::ranges::find(m_Selection, entity); it != m_Selection.end())
        m_Selection.erase(it);
    else
        m_Selection.push_back(entity);
}

bool Editor::IsSelected(Entity entity) const
{
    return std::ranges::find(m_Selection, entity) != m_Selection.end();
}

void Editor::SelectInRect(glm::vec2 min, glm::vec2 max, bool additive)
{
    if (!m_ViewportImage)
        return;
    const VkExtent2D extent = m_ViewportImage.Extent2D();
    const glm::vec2  size(static_cast<float>(extent.width), static_cast<float>(extent.height));
    const CameraData camera   = m_Ctx.camera.GetData(size.x / std::max(size.y, 1.0f));
    const glm::mat4  viewProj = camera.projection * camera.view;
    const auto inside = [&](const glm::vec3& p) {
        const glm::vec4 clip = viewProj * glm::vec4(p, 1.0f);
        if (clip.w <= 1e-4f)
            return false;
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        const glm::vec2 px((ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y);
        return glm::all(glm::greaterThanEqual(px, min)) && glm::all(glm::lessThanEqual(px, max));
    };

    Registry&           registry = m_Ctx.scene.GetRegistry();
    const SpatialIndex& spatial  = m_Ctx.sceneRenderer.Spatial();
    std::vector<Entity> hits;
    registry.ViewOf<MeshRenderer>().Each([&](Entity e, MeshRenderer&) {
        if (const std::optional<Aabb> b = spatial.Bounds(e); b && inside((b->min + b->max) * 0.5f))
            hits.push_back(e);
    });
    for (const SpriteQuad& quad : m_Ctx.sceneRenderer.Sprites())
        if (registry.Valid(quad.entity) && registry.Has<Sprite>(quad.entity) && inside(quad.corner + 0.5f * (quad.right + quad.up)) && std::ranges::find(hits, quad.entity) == hits.end())
            hits.push_back(quad.entity);
    if (m_ShowLightIcons)
        registry.ViewOf<Light, WorldTransform>().Each([&](Entity e, Light&, WorldTransform& world) {
            if (inside(glm::vec3(world.matrix[3])) && std::ranges::find(hits, e) == hits.end())
                hits.push_back(e);
        });
    if (m_ShowAudio)
        registry.ViewOf<AudioSource, WorldTransform>().Each([&](Entity e, AudioSource&, WorldTransform& world) {
            if (inside(glm::vec3(world.matrix[3])) && std::ranges::find(hits, e) == hits.end())
                hits.push_back(e);
        });
    if (m_ShowParticles)
        registry.ViewOf<ParticleSystem, WorldTransform>().Each([&](Entity e, ParticleSystem&, WorldTransform& world) {
            if (inside(glm::vec3(world.matrix[3])) && std::ranges::find(hits, e) == hits.end())
                hits.push_back(e);
        });
    if (!additive)
        m_Selection.clear();
    for (Entity e : hits)
        if (!IsSelected(e))
            m_Selection.push_back(e);
}

void Editor::SelectFromClick(Entity entity, bool additive)
{
    if (additive)
        ToggleSelection(entity);
    else
        Select(entity);
}

void Editor::ValidateSelection()
{
    const Registry& registry = m_Ctx.scene.GetRegistry();
    std::erase_if(m_Selection, [&](Entity e) { return !registry.Valid(e) || !registry.Has<Hierarchy>(e); });
}

std::vector<Entity> Editor::SelectionRoots() const
{
    std::vector<Entity> roots;
    for (Entity e : m_Selection) {
        if (IsStreamed(e)) // streamed levels are read-only: not moved, duplicated or deleted
            continue;
        const bool coveredByAncestor = std::ranges::any_of(
            m_Selection, [&](Entity other) { return other != e && m_Ctx.scene.IsAncestor(other, e); });
        if (!coveredByAncestor)
            roots.push_back(e);
    }
    return roots;
}

void Editor::UpdateSelectionOverlay()
{
    // Outline every mesh below the selected entities (selecting a model root outlines the model).
    const Registry&     registry = m_Ctx.scene.GetRegistry();
    std::vector<Entity> outlined;
    std::vector<Entity> stack(m_Selection.begin(), m_Selection.end());
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        if (registry.Has<MeshRenderer>(e))
            outlined.push_back(e);
        const auto& children = registry.Get<Hierarchy>(e).children;
        stack.insert(stack.end(), children.begin(), children.end());
    }
    m_Ctx.sceneRenderer.overlay.picking  = true;
    m_Ctx.sceneRenderer.overlay.outlined = std::move(outlined);
}

} // namespace Engine
