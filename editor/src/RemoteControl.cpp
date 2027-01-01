#include "RemoteControl.h"

#include "Editor/AnimGraphEditor.h"
#include "Editor/BehaviorEditor.h"
#include "Editor/Editor.h"
#include "Editor/History.h"
#include "Editor/MaterialEditor.h"
#include "Editor/ParticleEditor.h"
#include "Editor/ScriptGraphEditor.h"
#include "Editor/UiTheme.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Assets/ContentCooker.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptSystem.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <utility>

namespace Engine {

namespace fs = std::filesystem;
using Automation::Failure;
using Automation::Json;
using Automation::Reply;
using Clock = std::chrono::steady_clock;

namespace {

// --- The latest messages of the log, for the command `log` ---

struct LogLine {
    int         number = 0;
    Log::Level  level{};
    std::string text;
};
struct LogStore {
    std::mutex          mutex;
    std::deque<LogLine> lines;
    int                 last = 0;
};
LogStore& Messages()
{
    static LogStore store;
    return store;
}

void KeepMessage(Log::Level level, const std::string& message) // any thread
{
    constexpr std::size_t kMaxLines = 2000, kMaxLength = 2000;
    if (level < Log::Level::Info)
        return;
    LogStore&             store = Messages();
    const std::scoped_lock lock(store.mutex);
    store.lines.push_back({++store.last, level, message.size() > kMaxLength ? message.substr(0, kMaxLength) + "..." : message});
    if (store.lines.size() > kMaxLines)
        store.lines.pop_front();
}

int LastMessage()
{
    LogStore&             store = Messages();
    const std::scoped_lock lock(store.mutex);
    return store.last;
}

// Messages after the number `after`, the newest `limit` of them.
Json MessagesAfter(int after, Log::Level level, std::size_t limit)
{
    LogStore&             store = Messages();
    const std::scoped_lock lock(store.mutex);
    std::vector<const LogLine*> found;
    for (const LogLine& line : store.lines)
        if (line.number > after && line.level >= level)
            found.push_back(&line);
    Json list = Json::array();
    for (std::size_t i = found.size() - std::min(found.size(), limit); i < found.size(); ++i)
        list.push_back({{"number", found[i]->number},
                        {"level", found[i]->level >= Log::Level::Error ? "error" : found[i]->level == Log::Level::Warn ? "warning" : "info"},
                        {"text", found[i]->text}});
    return list;
}

bool SameFile(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    return a.lexically_normal() == b.lexically_normal() || (fs::equivalent(a, b, ec) && !ec);
}

glm::vec3 Vector(const Json& j) { return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()}; }
Json      Rounded(const glm::vec3& v)
{
    const auto round = [](float f) { return std::round(static_cast<double>(f) * 1000.0) / 1000.0; };
    return {round(v.x), round(v.y), round(v.z)};
}

} // namespace

RemoteControl::RemoteControl(Editor& editor, const fs::path& directory)
    : m_Editor(editor), m_SwitchFile(directory / "remote_control.json"), m_Server(editor.m_Ctx.project->File(), directory / "editors")
{
    Log::g_Tap.store(&KeepMessage, std::memory_order_release);
    if (Automation::RemoteControlEnabled(m_SwitchFile))
        (void)m_Server.SetEnabled(true, &m_Problem);
}

RemoteControl::~RemoteControl() { Log::g_Tap.store(nullptr, std::memory_order_release); }

void RemoteControl::Poll(bool minimized)
{
    m_Minimized = minimized;
    m_Server.Poll([this](const std::string& command, const Json& arguments) {
        m_LastCommand = command;
        return Automation::Run(*this, command, arguments);
    });
}

void RemoteControl::DrawWindow()
{
    if (!m_ShowWindow)
        return;
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::Begin("Remote control", &m_ShowWindow,
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::PushTextWrapPos(em * 34.0f);
        bool enabled = Enabled();
        if (ImGui::Checkbox("Let programs on this computer control the editor", &enabled)) {
            m_Problem.clear();
            if (m_Server.SetEnabled(enabled, &m_Problem) && !Automation::SetRemoteControlEnabled(enabled, m_SwitchFile))
                m_Problem = "The choice could not be saved: it is forgotten when the editor closes.";
        }
        ImGui::TextUnformatted("AI assistants such as Claude Code and the command line tool ungine-cli can then change the open scene, play it "
                               "and take pictures. Changes to the scene can be undone; files they write, such as Blueprints, cannot.");
        ImGui::TextDisabled("%s", "Only programs of your own user account get in; nothing is reachable from the network. "
                                  "The choice is kept for the next start.");
        if (!m_Problem.empty())
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.45f, 0.35f, 1.0f)), "%s", m_Problem.c_str());
        if (!m_LastCommand.empty())
            ImGui::TextDisabled("Last command: %s", m_LastCommand.c_str());
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::TextUnformatted("Claude Code: run this once in a terminal, then start a new session.");
        std::string command = "claude mcp add --scope user ungine -- \"" + PathToUtf8(SiblingExecutable("UngineCli")) + "\" mcp";
        ImGui::SetNextItemWidth(em * 28.0f);
        ImGui::InputText("##command", command.data(), command.size() + 1, ImGuiInputTextFlags_ReadOnly);
        ImGui::SameLine();
        if (ImGui::Button("Copy"))
            ImGui::SetClipboardText(command.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

// --- What is open -------------------------------------------------------------------------------

Project&                  RemoteControl::GetProject() { return *m_Editor.m_Ctx.project; }
Scene&                    RemoteControl::GetScene() { return m_Editor.m_Ctx.scene; }
fs::path                  RemoteControl::ScenePath() { return m_Editor.m_ScenePath; }
AssetManager*             RemoteControl::Assets() { return &m_Editor.m_Ctx.assets; }
std::vector<ModelHandle>& RemoteControl::Models() { return m_Editor.m_Ctx.modelRefs; }

Json RemoteControl::Status()
{
    static constexpr const char* kStates[] = {"stopped", "playing", "paused"};
    Json                         j{{"mode", "editor"},
                                   {"project", PathToUtf8(GetProject().File())},
                                   {"name", GetProject().settings.name},
                                   {"scene", m_Editor.m_ScenePath.empty() ? Json(nullptr) : Json(GetProject().Relative(m_Editor.m_ScenePath))},
                                   {"unsavedChanges", m_Editor.HasUnsavedChanges()},
                                   {"play", kStates[static_cast<std::size_t>(m_Editor.m_PlayState)]},
                                   {"selection", Json::array()}};
    for (const Entity e : m_Editor.m_Selection)
        if (GetScene().GetRegistry().Valid(e))
            j["selection"].push_back({{"id", Automation::EntityId(GetScene(), e)}, {"name", GetScene().GetRegistry().Get<Name>(e).value}});
    if (m_Editor.m_PlayState != PlayState::Edit)
        j["note"] = "changes made while playing are gone after stop";
    if (m_Editor.m_Ctx.scripts && m_Editor.m_Ctx.scripts->DebugPaused())
        j["breakpoint"] = true;
    if (m_Minimized)
        j["minimized"] = true;
    return j;
}

void RemoteControl::SelectScene(const std::string& scene)
{
    const fs::path file = Automation::ProjectPath(GetProject(), scene);
    if (m_Editor.m_ScenePath.empty() || !SameFile(file, m_Editor.m_ScenePath))
        throw Failure(std::format("the editor has {} open; scene_open opens another one",
                                  m_Editor.m_ScenePath.empty() ? std::string("a new scene") : "'" + GetProject().Relative(m_Editor.m_ScenePath) + "'"));
}

void RemoteControl::RequireEditable(Entity entity)
{
    if (m_Editor.IsStreamed(entity))
        throw Failure("'" + GetScene().GetRegistry().Get<Name>(entity).value + "' belongs to a streamed level: open that scene to change it");
}

void RemoteControl::RequireStopped() const
{
    if (m_Editor.m_PlayState != PlayState::Edit)
        throw Failure("the game is running in the editor: stop it first");
}

void RemoteControl::RequireVisible(const char* what) const
{
    if (m_Minimized)
        throw Failure(std::string("the editor's window is minimized: ") + what + " needs it on the screen");
}

// --- Edits --------------------------------------------------------------------------------------

void RemoteControl::Created(const std::string& label, std::span<const Entity> roots)
{
    m_Editor.PushCreated(label, roots);
    m_Editor.m_Selection.assign(roots.begin(), roots.end());
    GetScene().UpdateTransforms();
    m_Editor.m_Status = label;
}

void RemoteControl::Changed(const std::string& label, std::uint64_t uuid, const std::string& stateBefore)
{
    m_Editor.PushStateChange(label, {Editor::StateEdit{uuid, stateBefore}});
    GetScene().UpdateTransforms();
    m_Editor.m_Status = label;
}

void RemoteControl::Destroy(std::span<const Entity> roots)
{
    m_Editor.DeleteEntities(roots);
    m_Editor.m_Status = roots.size() == 1 ? "Deleted an entity" : std::format("Deleted {} entities", roots.size());
}

void RemoteControl::Reparent(Entity child, Entity parent) { m_Editor.Reparent(child, parent); }

void RemoteControl::CreatePrefab(Entity root, const fs::path& file)
{
    RequireStopped();
    if (!m_Editor.CreatePrefabFrom(root, file))
        throw Failure(m_Editor.m_Status);
}

void RemoteControl::EditPrefab(Automation::PrefabAction action, Entity entity, const std::string& key, std::size_t level)
{
    RequireStopped();
    const Editor::PrefabOp op = action == Automation::PrefabAction::Apply    ? Editor::PrefabOp::Apply
                                : action == Automation::PrefabAction::Revert ? Editor::PrefabOp::Revert
                                                                             : Editor::PrefabOp::Unlink;
    if (!m_Editor.RunPrefabOp(op, entity, key, level))
        throw Failure(m_Editor.m_Status);
}

Reply RemoteControl::PlaceModel(const fs::path& file, Entity parent, std::function<Json(Entity)> placed)
{
    const ModelHandle handle = m_Editor.m_Ctx.assets.LoadModel(file);
    Models().push_back(handle);
    const std::uint64_t below = parent != NullEntity ? m_Editor.UuidOf(parent) : 0;
    return {{}, [this, handle, below, scene = m_Editor.m_SceneNumber, playing = m_Editor.m_PlayState != PlayState::Edit, name = PathToUtf8(file.filename()), placed = std::move(placed)](Json& result) {
                if (scene != m_Editor.m_SceneNumber || playing != (m_Editor.m_PlayState != PlayState::Edit))
                    throw Failure("another scene was opened, or the game started or stopped, before '" + name + "' was loaded");
                AssetManager& assets = m_Editor.m_Ctx.assets;
                switch (assets.State(handle)) {
                case AssetState::Ready: break;
                case AssetState::Failed: throw Failure("'" + name + "' could not be loaded (log shows why)");
                case AssetState::Invalid: throw Failure("the scene was closed before '" + name + "' was loaded");
                default: return false;
                }
                const Entity target = below != 0 ? GetScene().FindByUuid(below) : NullEntity;
                if (below != 0 && target == NullEntity)
                    throw Failure("the parent is gone");
                const Model* model = assets.Get(handle);
                if (!model)
                    throw Failure("'" + name + "' could not be loaded (log shows why)");
                result = placed(InstantiateModel(GetScene(), handle, *model, target));
                return true;
            }};
}

// --- Scenes and settings ------------------------------------------------------------------------

void RemoteControl::LeaveScene(bool discard)
{
    if (m_Editor.HasUnsavedChanges() && !discard)
        throw Failure("the open scene has unsaved changes: scene_save first, or 'discard' them");
    m_Editor.Stop();
}

void RemoteControl::OpenScene(const fs::path& file, bool discard)
{
    LeaveScene(discard);
    if (!m_Editor.OpenScene(file))
        throw Failure("the scene could not be opened (log shows why)");
}

void RemoteControl::NewScene(const fs::path& file, bool discard)
{
    LeaveScene(discard);
    m_Editor.NewScene();
    if (!file.empty())
        SaveScene(file);
}

void RemoteControl::SaveScene(const fs::path& file)
{
    RequireStopped();
    const fs::path& target = file.empty() ? m_Editor.m_ScenePath : file;
    if (target.empty())
        throw Failure("the scene was never saved: name a 'file', e.g. Content/Scenes/Main.scene.json");
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    if (!m_Editor.SaveScene(fs::path(target)))
        throw Failure("the scene could not be saved (log shows why)");
    m_Editor.RefreshContent();
}

Json RemoteControl::SceneSettings(const Json& patch)
{
    SceneRenderer& renderer = m_Editor.m_Ctx.sceneRenderer;
    PhysicsWorld*  physics  = m_Editor.m_Ctx.physics;
    if (patch.is_object()) {
        RequireStopped();
        const std::string rendererBefore = RendererSettingsText(renderer), physicsBefore = physics ? PhysicsSettingsText(physics->settings) : "";
        try {
            if (const auto change = patch.find("renderer"); change != patch.end()) {
                Json wanted = Json::parse(rendererBefore);
                Automation::ApplyPatch(wanted, *change);
                ApplyRendererSettingsText(renderer, wanted.dump());
                Automation::RequireApplied(*change, Json::parse(RendererSettingsText(renderer)));
            }
            if (const auto change = patch.find("physics"); change != patch.end() && physics) {
                Json wanted = Json::parse(physicsBefore);
                Automation::ApplyPatch(wanted, *change);
                ApplyPhysicsSettingsText(physics->settings, wanted.dump());
                Automation::RequireApplied(*change, Json::parse(PhysicsSettingsText(physics->settings)));
            }
        } catch (...) {
            ApplyRendererSettingsText(renderer, rendererBefore);
            if (physics)
                ApplyPhysicsSettingsText(physics->settings, physicsBefore);
            throw;
        }
        m_Editor.TrackSettings(); // the undo step
    }
    return {{"renderer", Json::parse(RendererSettingsText(renderer))},
            {"physics", physics ? Json::parse(PhysicsSettingsText(physics->settings)) : Json::object()}};
}

void RemoteControl::ProjectChanged(const std::string& settings)
{
    RequireStopped();
    Project&              project = GetProject();
    const ProjectSettings before  = project.settings;
    std::string           error;
    const std::string     name = Json::parse(settings).value("name", before.name);
    if (!ApplyProjectSettingsText(project.settings, settings, &error)) {
        project.settings = before;
        throw Failure(error);
    }
    project.settings.name = name;
    if (!project.Save(&error)) {
        project.settings = before;
        throw Failure(error);
    }
    m_Editor.m_ProjectDirty = false;
    if (m_Editor.m_Ctx.audio)
        m_Editor.m_Ctx.audio->Apply(project.settings.audio);
    if (m_Editor.m_Ctx.navigation) {
        NavSettings next = project.settings.navigation;
        SanitizeNavSettings(next);
        if (!(next == m_Editor.m_Ctx.navigation->Settings()))
            m_Editor.m_Ctx.navigation->SetSettings(next);
    }
    m_Editor.TrackSettings(); // the undo step
}

// --- Assets -------------------------------------------------------------------------------------

void RemoteControl::LoadScriptTypes() { (void)m_Editor.ReloadScriptRegistry(); }

bool RemoteControl::OpenInWindow(const fs::path& file) const
{
    const auto open = [&](const auto& window) { return window.IsOpen() && SameFile(window.File(), file); };
    for (std::size_t i = 0; i < m_Editor.m_Graphs->Count(); ++i)
        if (SameFile(m_Editor.m_Graphs->DocumentPath(i), file))
            return true;
    return open(*m_Editor.m_MaterialEditor) || open(*m_Editor.m_ParticleEditor) || open(*m_Editor.m_AnimGraphEditor) || open(*m_Editor.m_BehaviorEditor) || open(m_Editor.m_BlueprintType) ||
           open(m_Editor.m_PhysicsMaterial) || open(m_Editor.m_SoundCue);
}

void RemoteControl::BeforeAssetWrite(const fs::path& file)
{
    RequireStopped();
    m_Reopen = OpenInWindow(file);
    if (!m_Editor.CloseDocumentsOf(file))
        throw Failure(m_Editor.m_Status);
}

void RemoteControl::AssetWritten(const fs::path& file)
{
    const std::string kind = Automation::AssetKind(file);
    if (kind == "enum" || kind == "struct" || kind == "interface" || kind == "blueprint")
        (void)m_Editor.ReloadScriptRegistry();
    if (std::exchange(m_Reopen, false) && !m_Minimized) // with the new content
        m_Editor.OpenAsset(file);
    m_Editor.RefreshContent();
    m_Editor.m_Status = "Wrote " + PathToUtf8(file.filename());
}

Reply RemoteControl::Import(const Json& arguments)
{
    RequireStopped();
    const fs::path source = PathFromUtf8(arguments.at("source").get<std::string>());
    if (!source.is_absolute())
        throw Failure("'source' must be an absolute path");
    const fs::path  folder = arguments.contains("folder") ? Automation::ProjectPath(GetProject(), arguments["folder"].get<std::string>())
                                                          : GetProject().ContentDirectory();
    const fs::path  below  = folder.lexically_relative(GetProject().ContentDirectory());
    std::error_code ec;
    if (below.empty() || *below.begin() == "..")
        throw Failure("'folder' must be Content or a folder below it");
    fs::create_directories(folder, ec);
    m_Editor.UpdateContentImport(); // one that has just ended
    if (!m_Editor.ImportContent(source, folder))
        throw Failure(m_Editor.m_Status);
    return {{}, [this, file = m_Editor.m_ImportFile](Json& result) {
                m_Editor.UpdateContentImport();
                if (m_Editor.ContentImportBusy())
                    return false;
                if (!m_Editor.m_ImportSuccess) // (the worker has ended)
                    throw Failure(m_Editor.m_Status);
                result = {{"file", GetProject().Relative(file)}, {"kind", Automation::AssetKind(file)}};
                return true;
            }};
}

Reply RemoteControl::Package(const Automation::PackageRequest& request)
{
    RequireStopped();
    if (!m_Editor.StartPackaging(request.output, request.patch, request.dlc))
        throw Failure(m_Editor.m_Status);
    return {{}, [this, output = request.output](Json& result) {
                m_Editor.UpdatePackaging();
                if (m_Editor.PackagingBusy())
                    return false;
                if (!m_Editor.m_PackageOk)
                    throw Failure("packaging failed: " + m_Editor.m_PackageError);
                const CookReport& report = *m_Editor.PackageReport();
                result = {{"output", PathToUtf8(output)}, {"megabytes", static_cast<double>(report.pakBytes) / 1048576.0}, {"warnings", report.warnings}};
                return true;
            }};
}

// --- Only in the editor -------------------------------------------------------------------------

Reply RemoteControl::Play(double seconds, bool here)
{
    RequireVisible("the game");
    const int before = LastMessage();
    m_Editor.Play(here ? PlayStart::Camera : PlayStart::Scene);
    if (m_Editor.m_PlayState != PlayState::Playing)
        throw Failure("the game could not be started: " + m_Editor.m_Status);
    const auto answer = [this, before] {
        Json status       = Status();
        status["message"] = m_Editor.m_Status;
        if (Json problems = MessagesAfter(before, Log::Level::Warn, 20); !problems.empty())
            status["problems"] = std::move(problems);
        return status;
    };
    if (seconds <= 0.0)
        return {answer()};
    return {{}, [this, answer, end = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds))](Json& result) {
                const bool running = m_Editor.m_PlayState == PlayState::Playing && !(m_Editor.m_Ctx.scripts && m_Editor.m_Ctx.scripts->DebugPaused());
                if (running && Clock::now() < end)
                    return false;
                result = answer();
                return true;
            }};
}

Reply RemoteControl::Pause(int steps)
{
    if (m_Editor.m_PlayState == PlayState::Edit)
        throw Failure("nothing is running (play starts the game)");
    m_Editor.Pause();
    if (steps == 0)
        return {Status()};
    RequireVisible("the game");
    const auto atBreakpoint = [this] { return m_Editor.m_Ctx.scripts && m_Editor.m_Ctx.scripts->DebugPaused(); };
    if (atBreakpoint())
        throw Failure("a Blueprint breakpoint holds the game: continue in the Blueprint editor first");
    return {{}, [this, atBreakpoint, left = steps](Json& result) mutable {
                if (atBreakpoint()) { // reached by one of the steps
                    result = Status();
                    return true;
                }
                if (m_Editor.m_StepRequested && m_Editor.m_PlayState == PlayState::Paused && !m_Minimized)
                    return false; // the step before
                if (left-- > 0 && m_Editor.m_PlayState == PlayState::Paused && !m_Minimized) {
                    m_Editor.StepOnce();
                    return false;
                }
                result = Status();
                return true;
            }};
}

Reply RemoteControl::Screenshot(const Json& arguments)
{
    const bool window = arguments.value("window", false);
    fs::path   copy;
    if (arguments.contains("file")) {
        copy = Automation::ProjectPath(GetProject(), arguments["file"].get<std::string>());
        if (copy.extension() != ".png")
            throw Failure("'file' must end with .png");
        const fs::path below = copy.lexically_relative(GetProject().SavedDirectory());
        if (below.empty() || *below.begin() == "..") // never over a texture of the game
            throw Failure("pictures are saved below Saved/ (asset_import copies one into the project)");
    }
    struct Shot {
        int                                           frames = 0; // drawn since the request
        bool                                          asked  = false;
        Clock::time_point                             since  = Clock::now();
        std::shared_ptr<std::optional<CapturedFrame>> picture = std::make_shared<std::optional<CapturedFrame>>();
    };
    return {{}, [this, window, copy, width = arguments.value("width", 1024u), shot = Shot{}](Json& result) mutable {
                RequireVisible("a screenshot");
                const auto waited = Clock::now() - shot.since;
                if (!*shot.picture) {
                    if (waited > std::chrono::seconds(30)) {
                        m_Editor.m_ViewportCapture = nullptr;
                        throw Failure(window || m_Editor.m_ViewportVisible ? "the picture could not be taken" : "the viewport is not on the screen");
                    }
                    if (shot.asked)
                        return false;
                    if (!window && !m_Editor.m_ViewportVisible) {
                        m_Editor.FocusViewport();
                        shot.frames = 0;
                        return false;
                    }
                    if (m_Editor.m_Ctx.assets.JobsInFlight() > 0 && waited < std::chrono::seconds(15))
                        shot.frames = 0; // models and textures appear first
                    if (++shot.frames < 12) // smoothing over frames settles
                        return false;
                    const auto take = [picture = shot.picture](CapturedFrame frame) { *picture = std::move(frame); };
                    if (window)
                        m_Editor.m_Ctx.renderer.CaptureFrame(take);
                    else
                        m_Editor.m_ViewportCapture = take;
                    shot.asked = true;
                    return false;
                }
                const CapturedFrame picture = ScaledDown(**shot.picture, width);
                const std::string   png     = EncodePng(picture);
                const fs::path      file    = GetProject().SavedDirectory() / "RemoteControl" / "screenshot.png";
                for (const fs::path& target : {file, copy}) {
                    if (target.empty())
                        continue;
                    std::error_code ec;
                    std::string     error = "the picture could not be encoded";
                    fs::create_directories(target.parent_path(), ec);
                    if (png.empty() || !WriteFileAtomic(target, png, &error))
                        throw Failure(error);
                }
                result = {{"image", PathToUtf8(copy.empty() ? file : copy)}, {"width", picture.width}, {"height", picture.height}};
                return true;
            }};
}

Json RemoteControl::Camera(const Json& arguments)
{
    FlyCamera& camera = m_Editor.m_Ctx.camera;
    if (!arguments.empty()) {
        if (m_Editor.m_FigureActive)
            throw Failure("the game controls the camera while a figure is played");
        if (arguments.contains("focus")) {
            const Entity              entity   = Automation::FindEntity(GetScene(), arguments["focus"]);
            const std::vector<Entity> selected = std::exchange(m_Editor.m_Selection, {entity});
            GetScene().UpdateTransforms();
            if (arguments.contains("position")) { // the direction to look from
                camera.position = Vector(arguments["position"]);
                camera.LookAt(glm::vec3(GetScene().GetRegistry().Get<WorldTransform>(entity).matrix[3]));
            }
            m_Editor.FrameSelection();
            m_Editor.m_Selection = selected;
        } else {
            if (arguments.contains("position"))
                camera.position = Vector(arguments["position"]);
            if (arguments.contains("lookAt")) {
                const glm::vec3 target = Vector(arguments["lookAt"]);
                if (glm::length(target - camera.position) < 1e-4f)
                    throw Failure("the camera cannot look at the point it is at");
                camera.LookAt(target);
            }
        }
    }
    return {{"position", Rounded(camera.position)}, {"forward", Rounded(camera.Forward())}, {"fovDegrees", std::round(glm::degrees(camera.fovY))}};
}

Json RemoteControl::UndoSteps(bool redo, int steps)
{
    RequireStopped();
    Json done = Json::array();
    for (int i = 0; i < steps; ++i) {
        const std::string label = redo ? m_Editor.m_History->RedoLabel() : m_Editor.m_History->UndoLabel();
        if (!(redo ? m_Editor.Redo() : m_Editor.Undo()))
            break;
        done.push_back(label);
    }
    if (done.empty())
        throw Failure(redo ? "there is nothing to do again" : "there is nothing to undo");
    m_Editor.m_Status = (redo ? "Redid " : "Undid ") + done.back().get<std::string>();
    return {{redo ? "redone" : "undone", std::move(done)}, {"unsavedChanges", m_Editor.HasUnsavedChanges()}};
}

Reply RemoteControl::EditorCommand(const std::string& name, const Json& arguments)
{
    if (name == "play")
        return Play(arguments.value("seconds", 0.0), arguments.value("fromCamera", false));
    if (name == "pause")
        return Pause(arguments.value("steps", 0));
    if (name == "stop") {
        m_Editor.Stop();
        return {Status()};
    }
    if (name == "screenshot")
        return Screenshot(arguments);
    if (name == "camera")
        return {Camera(arguments)};
    if (name == "select") {
        std::vector<Entity> entities;
        for (const Json& reference : arguments.at("entities"))
            entities.push_back(Automation::FindEntity(GetScene(), reference));
        m_Editor.m_Selection = std::move(entities);
        return {Status()};
    }
    if (name == "undo" || name == "redo")
        return {UndoSteps(name == "redo", arguments.value("steps", 1))};
    if (name == "log") {
        const std::string level = arguments.value("level", std::string("info"));
        const Log::Level  from  = level == "error" ? Log::Level::Error : level == "warning" ? Log::Level::Warn : Log::Level::Info;
        const int         last  = LastMessage();
        return {{{"messages", MessagesAfter(arguments.value("after", 0), from, arguments.value("limit", std::size_t{50}))}, {"last", last}}};
    }
    if (name == "asset_import")
        return Import(arguments);
    if (name == "asset_open") {
        const fs::path  file = Automation::ProjectPath(GetProject(), arguments.at("file").get<std::string>());
        std::error_code ec;
        std::string     type = PathToUtf8(file.extension());
        std::ranges::transform(type, type.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!fs::is_regular_file(file, ec))
            throw Failure("there is no file '" + arguments.at("file").get<std::string>() + "'");
        if (type == ".json" || type == ".glb" || type == ".gltf" || type == ".uprefab" || type == ".uterrain") // these change the scene
            throw Failure("open scenes with scene_open; place models and prefabs with entity_create and prefab_place");
        if (!type.starts_with(".u") || type == ".ungineproj") // pictures, sounds
            throw Failure("the editor has no window for " + type + " files");
        m_Editor.m_Status.clear();
        m_Editor.OpenAsset(file);
        if (!m_Editor.m_Status.empty()) // damaged, or its window holds another file with unsaved changes
            throw Failure(m_Editor.m_Status);
        return {{{"opened", GetProject().Relative(file)}}};
    }
    if (name == "asset_move" || name == "asset_delete") {
        RequireStopped();
        const fs::path  file = Automation::ProjectPath(GetProject(), arguments.at("file").get<std::string>());
        std::error_code ec;
        if (name == "asset_delete") {
            if (!m_Editor.DeleteContent(file))
                throw Failure(m_Editor.m_Status);
            return {{{"deleted", GetProject().Relative(file)}, {"note", "undo brings it back"}}};
        }
        const fs::path target = Automation::ProjectPath(GetProject(), arguments.at("target").get<std::string>());
        fs::create_directories(target.parent_path(), ec);
        if (!m_Editor.MoveContent(file, target))
            throw Failure(m_Editor.m_Status);
        return {{{"moved", GetProject().Relative(target)}}};
    }
    if (name == "navigation_bake") {
        RequireStopped();
        if (!m_Editor.m_Ctx.navigation)
            throw Failure("there is no navigation here");
        m_Editor.BakeNavigation();
        return {{{"message", m_Editor.m_Status}}};
    }
    if (name == "run_game") {
        if (!m_Editor.BuildAndRun())
            throw Failure(m_Editor.m_Status);
        return {{{"message", m_Editor.m_Status}}};
    }
    throw Failure("the editor does not know '" + name + "'");
}

} // namespace Engine
