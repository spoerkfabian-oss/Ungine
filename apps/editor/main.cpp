// UngineEditor: the editor application. Started with a project file (double-click on a
// .ungineproj, or the first argument) it opens the project's start scene; without one it shows
// the project browser first (recent projects, new project from a template, open).
#include "Editor/Editor.h"
#include "Editor/ProjectLauncher.h"
#include "Editor/Keys.h"
#include "Editor/Look.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Engine/Core/Application.h"
#include "Engine/Game/GameSystems.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Core/SelfUpdate.h"
#include "Engine/Core/Window.h"
#include "Engine/Events/Events.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Renderer/Vulkan/VulkanContext.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/LevelStreaming.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Script/ScriptSystem.h"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace Engine;

// The project browser as its own small application (runs before the editor).
class LauncherApp final : public Application {
public:
    LauncherApp(const ApplicationDesc& desc, SelfUpdater& updater) : Application(desc), m_Updater(updater) {}
    [[nodiscard]] const std::optional<fs::path>& Chosen() const { return m_Chosen; }

protected:
    void OnInit() override { m_Launcher = std::make_unique<ProjectLauncher>(GetWindow(), GetRenderer(), &m_Updater); }
    void OnUpdate(double) override
    {
        m_Launcher->Update();
        if (m_Launcher->Chosen()) {
            m_Chosen = m_Launcher->Chosen();
            GetWindow().RequestClose();
        }
    }
    void OnRender(const FrameContext& frame, double) override { m_Launcher->Render(frame); }
    void OnShutdown() override { m_Launcher.reset(); }

private:
    SelfUpdater&                     m_Updater;
    std::unique_ptr<ProjectLauncher> m_Launcher;
    std::optional<fs::path>          m_Chosen;
};

class EditorApp final : public Application {
public:
    // The project's start scene exists but did not open (smoke tests fail on it).
    [[nodiscard]] bool StartSceneFailed() const { return m_StartSceneFailed; }

    EditorApp(const ApplicationDesc& desc, Project project, std::uint32_t exitAfterFrames, SelfUpdater& updater, std::string window)
        : Application(desc), m_Project(std::move(project)), m_Updater(updater), m_ExitAfterFrames(exitAfterFrames), m_Window(std::move(window))
    {
        // Closing the window with unsaved work asks first.
        m_CloseSub = GetEvents().Subscribe<WindowCloseEvent>([this](const WindowCloseEvent&) {
            if (m_Editor && !m_Editor->ConfirmQuit())
                GetWindow().CancelClose();
        });
    }

protected:
    void OnInit() override
    {
        m_SceneRenderer = std::make_unique<SceneRenderer>(GetRenderer(), GetContext(), GetAssets());
        m_Systems       = std::make_unique<GameSystems>(GameSystems::Desc{.jobs          = GetJobs(),
                                                                          .events        = GetEvents(),
                                                                          .assets        = GetAssets(),
                                                                          .audio         = GetAudio(),
                                                                          .input         = &GetInput(),
                                                                          .sceneRenderer = m_SceneRenderer.get(),
                                                                          .settings      = &m_Project.settings});
        m_Editor        = std::make_unique<Editor>(EditorContext{.window        = GetWindow(),
                                                                 .renderer      = GetRenderer(),
                                                                 .scene         = m_Scene,
                                                                 .assets        = GetAssets(),
                                                                 .sceneRenderer = *m_SceneRenderer,
                                                                 .camera        = m_Camera,
                                                                 .modelRefs     = m_ModelRefs,
                                                                 .physics       = &m_Systems->Physics(),
                                                                 .scripts       = &m_Systems->Scripts(),
                                                                 .audio         = &m_Systems->Audio(),
                                                                 .project       = &m_Project,
                                                                 .streaming     = &m_Systems->Streamer(),
                                                                 .particles     = &m_Systems->Particles(),
                                                                 .navigation    = &m_Systems->Navigation(),
                                                                 .animation     = &m_Systems->Animation(),
                                                                 .ai            = &m_Systems->Ai(),
                                                                 .updater       = &m_Updater,
                                                                 .layoutFile    = m_Project.SavedDirectory() / "EditorLayout.ini",
                                                                 // Not in smoke tests.
                                                                 .remoteControl = m_ExitAfterFrames == 0 ? UserConfigDirectory() : fs::path(),
                                                                 .backup        = m_ExitAfterFrames == 0});
        m_Editor->SetPlayFigure(true); // unless the layout file says otherwise
        std::error_code ec;
        if (const fs::path start = m_Project.StartScene(); !start.empty() && fs::exists(start, ec))
            m_StartSceneFailed = !m_Editor->OpenScene(start); // logged; the editor starts with an empty scene
        else
            m_Editor->NewScene();
        if (!m_Window.empty() && !m_Editor->ShowWindow(m_Window))
            ENGINE_WARN("--window: there is no window '{}'", m_Window);
    }

    void OnFixedUpdate(double dt) override { m_Editor->FixedUpdate(static_cast<float>(dt)); }

    void OnUpdate(double dt) override
    {
        m_Editor->UpdateCamera(GetInput(), static_cast<float>(dt));
        m_Editor->Update(static_cast<float>(dt));

        m_TitleTimer += dt;
        if (m_TitleTimer > 0.5) {
            m_TitleTimer             = 0.0;
            const fs::path&   scene  = m_Editor->ScenePath();
            const std::string title  = std::format("{} - {}{} - Ungine Editor", m_Project.settings.name,
                                                   scene.empty() ? std::string("untitled") : PathToUtf8(scene.filename()),
                                                   m_Editor->HasUnsavedChanges() ? "*" : "");
            GetWindow().SetTitle(title);
        }
        if (m_ExitAfterFrames > 0 && ++m_Frames >= m_ExitAfterFrames) // smoke tests
            GetWindow().RequestClose();
    }

    void OnRender(const FrameContext& frame, double alpha) override { m_Editor->Render(frame, static_cast<float>(alpha)); }

    void OnIdle() override { m_Editor->Idle(); }

    void OnShutdown() override
    {
        m_Editor.reset(); // stops playing, unloads streamed levels
        m_Systems->Scripts().End(m_Scene);
        m_Systems.reset(); // reverse construction order
        m_Scene.Clear();
        for (ModelHandle h : m_ModelRefs)
            if (GetAssets().State(h) != AssetState::Invalid)
                GetAssets().Release(h);
        m_ModelRefs.clear();
    }

private:
    Project                        m_Project;
    SelfUpdater&                   m_Updater;
    std::uint32_t                  m_ExitAfterFrames = 0;
    std::uint32_t                  m_Frames          = 0;
    std::string                    m_Window; // --window
    bool                           m_StartSceneFailed = false;
    double                         m_TitleTimer      = 1.0;
    Subscription                   m_CloseSub;
    Scene                          m_Scene;
    FlyCamera                      m_Camera;
    std::vector<ModelHandle>       m_ModelRefs;
    std::unique_ptr<SceneRenderer> m_SceneRenderer;
    std::unique_ptr<GameSystems>   m_Systems;
    std::unique_ptr<Editor>        m_Editor; // references the members above: declared after them
};

// Installs the downloaded update (the user chose "Restart and update"): a script replaces the files
// after this process has ended and starts the editor again, with the same project.
void InstallUpdate(SelfUpdater& updater, const fs::path& projectFile)
{
    std::vector<std::string> arguments;
    if (!projectFile.empty()) {
        std::error_code ec;
        arguments.push_back(PathToUtf8(fs::absolute(projectFile, ec)));
    }
    if (!updater.LaunchInstall(arguments))
        ShowErrorMessage("Ungine Update", "The update could not be started. See editor.log in " + PathToUtf8(UserConfigDirectory()) + ".");
}

} // namespace

int main(int argc, char** argv)
{
    // Usage: UngineEditor [project.ungineproj] [--window NAME] [--frames N] [--profile | --profile=FILE.trace] [--profile-port N]
    fs::path                 projectFile;
    std::uint32_t            frames = 0;
    std::string              window; // Editor::ShowWindow
    std::vector<std::string> args   = CommandLineUtf8(argc, argv);
    ProfileOptions           profile;
    const std::string        profileError = TakeProfileOptions(args, profile);
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--frames" && i + 1 < args.size())
            frames = static_cast<std::uint32_t>(std::strtoul(args[++i].c_str(), nullptr, 10));
        else if (args[i] == "--window" && i + 1 < args.size())
            window = args[++i];
        else
            projectFile = PathFromUtf8(args[i]);
    }
    (void)Log::OpenFile(PathToUtf8(UserConfigDirectory() / "editor.log").c_str());
    if (!profileError.empty())
        ENGINE_WARN("{}", profileError);

    // Not in smoke tests; copies built by hand never go online.
    SelfUpdater updater;
    if (frames == 0 && updater.CheckAtStart())
        updater.Check(false);

    const auto fail = [&](const std::string& message) {
        if (frames == 0)
            ShowErrorMessage("Ungine Editor", message);
        else
            ENGINE_ERROR("{}", message);
        Log::CloseFile();
        return 1;
    };
    if (frames == 0) // not in smoke tests
        if (const auto look = Ui::LoadLook(UserConfigDirectory()))
            Ui::SetLook(*look);
    if (frames == 0)
        Keys::Load(UserConfigDirectory());
    try {
        if (projectFile.empty()) {
            ApplicationDesc desc;
            desc.window        = {.title = "Ungine - Project Browser", .width = 1100, .height = 680, .scaleToDisplay = true, .appId = "Ungine"};
            desc.pipelineCache = UserConfigDirectory() / "pipelines.bin";
            desc.assets.textures.cacheDirectory = UserConfigDirectory() / "cache" / "textures";
            LauncherApp launcher(desc, updater);
            launcher.Run();
            if (updater.InstallRequested()) {
                InstallUpdate(updater, {});
                Log::CloseFile();
                return 0;
            }
            if (!launcher.Chosen())
                return 0; // closed without choosing
            projectFile = *launcher.Chosen();
        }

        std::string error;
        std::optional<Project> project = Project::Load(projectFile, &error);
        if (!project)
            return fail("Cannot open the project.\n" + error);
        projectFile = project->File(); // absolute: the working directory changes below
        AddRecentProject(*project);
        std::error_code ec;
        fs::create_directories(project->SavedDirectory(), ec);
        fs::current_path(project->Root(), ec); // relative paths (model paths typed in the editor) start there

        ApplicationDesc desc;
        desc.window        = {.title = project->settings.name + " - Ungine Editor", .width = 1600, .height = 900, .maximized = true, .scaleToDisplay = true, .appId = "Ungine"};
        desc.renderer      = {.vsync = true};
        desc.pipelineCache = project->SavedDirectory() / "pipelines.bin";
        desc.assets.textures.cacheDirectory = project->SavedDirectory() / "Cache" / "Textures";
        desc.profile       = profile;
        desc.profile.program = "Ungine";
        if constexpr (kProfilingBuilt)
            desc.profile.live |= frames == 0 && !profile.Enabled() && AlwaysProfile(UserConfigDirectory()); // not in smoke tests
        EditorApp app(desc, std::move(*project), frames, updater, window);
        app.Run();
        if (frames > 0 && app.StartSceneFailed()) { // --frames (smoke tests): a broken start scene fails the run
            Log::CloseFile();
            return 1;
        }
        if (updater.InstallRequested())
            InstallUpdate(updater, projectFile);
    } catch (const std::exception& e) {
        return fail(std::format("Fatal: {}\n\nUngine needs a graphics card and driver with Vulkan 1.3; installing the newest graphics driver "
                                "often helps.\nDetails are in {}.",
                                e.what(), PathToUtf8(UserConfigDirectory() / "editor.log")));
    }
    Log::CloseFile();
    return VulkanContext::ValidationErrorCount() > 0 ? 2 : 0;
}
