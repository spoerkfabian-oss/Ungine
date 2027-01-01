// Automatic backup of unsaved work, what is asked after a crash, and windows by name (--window).
#include "Editor/AnimGraphEditor.h"
#include "Editor/BehaviorEditor.h"
#include "Editor/BookWindow.h"
#include "Editor/Editor.h"
#include "Editor/History.h"
#include "Editor/MaterialEditor.h"
#include "Editor/ParticleEditor.h"
#include "Editor/ScriptGraphEditor.h"
#include "Editor/UiTheme.h"

#include "Engine/Audio/AudioSystem.h"
#include "Engine/Audio/SoundCue.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Core/Project.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Physics/PhysicsMaterial.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/ECS/Registry.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptSystem.h"
#include "Engine/Terrain/TerrainData.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <ctime>
#include <format>
#include <utility>

namespace Engine {

namespace fs = std::filesystem;

namespace {
constexpr int   kMostMinutes = 120;
constexpr float kPulse       = 30.0f; // seconds

std::string TimeText(WorkBackup::Clock::time_point when)
{
    const std::time_t time = WorkBackup::Clock::to_time_t(when);
    std::tm           tm{};
#ifdef _WIN32
    localtime_s(&tm, &time);
#else
    localtime_r(&time, &tm);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &tm);
    return buffer;
}
} // namespace

void Editor::SetBackupMinutes(int minutes)
{
    m_BackupMinutes = std::clamp(minutes, 0, kMostMinutes);
    if (m_BackupMinutes == 0 && m_Backup)
        m_Backup->Clear();
    ImGui::MarkIniSettingsDirty();
}

void Editor::RegisterBackupSettings()
{
    ImGuiSettingsHandler handler;
    handler.TypeName   = "Backup";
    handler.TypeHash   = ImHashStr("Backup");
    handler.UserData   = &m_BackupMinutes;
    handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler* h, const char*) { return h->UserData; };
    handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
        if (std::string_view(line).starts_with("Minutes="))
            *static_cast<int*>(entry) = static_cast<int>(std::clamp(std::strtol(line + 8, nullptr, 10), 0l, static_cast<long>(kMostMinutes)));
    };
    handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* out) {
        out->appendf("[%s][Automatic]\nMinutes=%d\n\n", h->TypeName, *static_cast<const int*>(h->UserData));
    };
    ImGui::AddSettingsHandler(&handler);
}

void Editor::CaptureBackupScene()
{
    if (!m_Backup || m_PlayState != PlayState::Edit) // also when it is off: it may be switched on while playing
        return;
    if (!HasUnsavedChanges()) {
        m_BackupScene.reset();
        return;
    }
    // A scene that has no file yet gets one next to the others when it is restored.
    const fs::path file = m_ScenePath.empty() ? m_Ctx.project->ContentDirectory() / "Scenes" / "Restored.scene.json" : m_ScenePath;
    if (m_BackupScene && m_BackupScene->revision == m_History->Revision() && m_BackupScene->file == file)
        return;
    if (m_Ctx.scripts) // as SaveScene: without what construction scripts did
        m_Ctx.scripts->ResetConstructed(m_Ctx.scene);
    try {
        const SceneFileOptions options{.renderer = &m_Ctx.sceneRenderer,
                                       .camera   = &m_Ctx.camera,
                                       .physics  = m_Ctx.physics ? &m_Ctx.physics->settings : nullptr};
        m_BackupScene = BackupScene{SceneFileText(file, m_Ctx.scene, &m_Ctx.assets, options), file, m_History->Revision()};
    } catch (const std::exception& e) {
        ENGINE_WARN("Backup of the scene failed: {}", e.what());
    }
    RunConstructionScripts();
}

bool Editor::BackUpNow()
{
    PROFILE_ZONE("Back up");
    if (!m_Backup || m_BackupMinutes == 0)
        return false;
    m_BackupTime  = 0.0f;
    m_BackupFiles = UnsavedFiles();
    CaptureBackupScene();
    std::vector<BackupFile> files;
    std::string             error;
    if (m_BackupScene && HasUnsavedChanges())
        files.push_back({m_BackupScene->file, m_BackupScene->text, true});
    {
        CapturedFileWrites captured; // every save below goes into it instead of onto the disk
        const auto         attempt = [&](const auto& write) { // one that fails does not cost the others
            try {
                write();
            } catch (const std::exception& e) {
                error = e.what();
            }
        };
        attempt([&] { m_Graphs->WriteUnsaved(); });
        if (m_ParticleEditor->Dirty())
            attempt([&] { (void)m_ParticleEditor->Write(&error); });
        if (m_AnimGraphEditor->Dirty())
            attempt([&] { (void)m_AnimGraphEditor->Write(&error); });
        if (m_BehaviorEditor->Dirty())
            attempt([&] { (void)m_BehaviorEditor->Write(&error); });
        if (m_MaterialEditor->Dirty())
            attempt([&] { (void)m_MaterialEditor->Write(&error); });
        if (m_BlueprintType.Dirty())
            attempt([&] { WriteBlueprintType(); });
        if (m_PhysicsMaterial.Dirty())
            attempt([&] { (void)SavePhysicsMaterial(m_PhysicsMaterial.File(), m_PhysicsMaterial.state, &error); });
        if (m_SoundCue.Dirty())
            attempt([&] { (void)SaveSoundCue(m_SoundCue.File(), m_SoundCue.state, &error); });
        if (m_ProjectDirty)
            attempt([&] { (void)m_Ctx.project->Save(&error); });
        // Not only those of the scene: while playing it may be another level.
        for (const std::string& path : TerrainStore::Instance().DirtyFiles())
            if (const auto data = TerrainStore::Instance().Get(path))
                attempt([&] { (void)SaveTerrain(PathFromUtf8(path), *data, &error); });
        for (auto& [file, bytes] : captured.files)
            files.push_back({file, std::move(bytes)});
    }
    std::string why;
    for (const BackupFile& f : files)
        if (!m_Backup->Covers(f.file))
            error = "'" + PathToUtf8(f.file) + "' lies outside of the project folder";
    if (!m_Backup->Write(files, &why))
        error = std::move(why);
    if (error.empty())
        return true;
    ENGINE_WARN("Automatic backup: {}", error);
    m_Status = "The automatic backup failed (see log): save your work";
    return false;
}

void Editor::UpdateBackup(float dt)
{
    if (!m_Backup || m_BackupMinutes == 0 || m_FoundBackup) // first the question about the old one
        return;
    m_BackupTime += dt;
    m_BackupPulse += dt;
    if (m_BackupPulse >= kPulse) {
        m_BackupPulse = 0.0f;
        m_Backup->Refresh();
    }
    const std::vector<fs::path> unsaved = UnsavedFiles();
    if (unsaved.empty()) {
        m_BackupFiles.clear();
        m_BackupTime = 0.0f;
        m_BackupScene.reset();
        m_Backup->Clear();
        return;
    }
    // Not while something is dragged or typed: the scene is between two states and a pause would be felt.
    const bool busy = ImGui::IsAnyItemActive() || ImGui::IsAnyMouseDown() || m_GizmoEdit || m_TileStroke || m_TerrainStroke || m_Ctx.camera.IsCaptured();
    // Something of it was saved or given up: its old copy must not come back.
    const bool less = m_Backup->Exists() && std::ranges::any_of(m_BackupFiles, [&](const fs::path& f) { return std::ranges::find(unsaved, f) == unsaved.end(); });
    if (less && m_PlayState == PlayState::Edit) {
        (void)BackUpNow();
        return;
    }
    if (m_BackupTime >= 60.0f * static_cast<float>(m_BackupMinutes) && !busy)
        (void)BackUpNow();
}

bool Editor::RestoreBackup()
{
    if (!m_Backup || !m_FoundBackup)
        return false;
    WorkBackup::Found found = *m_FoundBackup;
    // A scene without a file: never over one that has been saved under this name meanwhile.
    std::error_code ec;
    if (const fs::path unnamed = m_Ctx.project->ContentDirectory() / "Scenes" / "Restored.scene.json"; found.scene == unnamed.lexically_normal() && fs::exists(unnamed, ec)) {
        fs::path free = unnamed;
        for (int n = 2; fs::exists(free, ec); ++n)
            free = unnamed.parent_path() / std::format("Restored{}.scene.json", n);
        std::ranges::replace(found.files, found.scene, free);
        found.scene = free;
    }
    Stop();
    std::string error;
    if (!m_Backup->Restore(found, &error)) {
        ENGINE_ERROR("Restoring the backup failed: {}", error);
        m_Status = "Restoring failed (see log); the backup is still there";
        return false;
    }
    m_FoundBackup = m_Backup->Find(); // of another editor that ended with this one
    for (const fs::path& file : found.files) {
        ENGINE_INFO("Restored '{}'", PathToUtf8(file));
        if (file.extension() == ".uterrain")
            TerrainStore::Instance().Reload(PathToUtf8(file));
        if (file == m_Ctx.project->File().lexically_normal())
            if (const std::optional<Project> loaded = Project::Load(file)) {
                m_Ctx.project->settings = loaded->settings;
                if (m_Ctx.audio)
                    m_Ctx.audio->Apply(loaded->settings.audio);
                if (m_Ctx.navigation) {
                    NavSettings navigation = loaded->settings.navigation;
                    SanitizeNavSettings(navigation);
                    if (!(navigation == m_Ctx.navigation->Settings()))
                        m_Ctx.navigation->SetSettings(navigation);
                }
            }
    }
    ReloadScriptRegistry();
    // Also when only something the scene uses came back: it is loaded with it.
    if (const fs::path scene = found.scene.empty() ? m_ScenePath : found.scene; !scene.empty() && !OpenScene(scene))
        return false;
    m_Status = std::format("Restored {} file(s) from {}. The old ones are in Saved/Backup/Replaced", found.files.size(), TimeText(found.time));
    return true;
}

void Editor::DiscardBackup()
{
    if (m_Backup && m_FoundBackup)
        m_Backup->Discard(*m_FoundBackup);
    m_FoundBackup = m_Backup ? m_Backup->Find() : std::nullopt;
}

void Editor::DrawBackupDialog()
{
    constexpr const char* kTitle = "Restore unsaved work?";
    if (!m_FoundBackup)
        return;
    if (!ImGui::IsPopupOpen(kTitle))
        ImGui::OpenPopup(kTitle);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::TextUnformatted("The editor was not closed properly the last time.");
    ImGui::Text("Work that was not saved is still there, from %s:", TimeText(m_FoundBackup->time).c_str());
    constexpr std::size_t kShown = 8;
    for (std::size_t i = 0; i < std::min(m_FoundBackup->files.size(), kShown); ++i)
        ImGui::BulletText("%s", m_Ctx.project->Relative(m_FoundBackup->files[i]).c_str());
    if (m_FoundBackup->files.size() > kShown)
        ImGui::TextDisabled("and %zu more", m_FoundBackup->files.size() - kShown);
    ImGui::TextDisabled("The files as they were saved last are kept in Saved/Backup/Replaced.");
    ImGui::Spacing();
    if (ImGui::Button("Restore", Ui::Px(ImVec2(130.0f, 0.0f))) && RestoreBackup())
        ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (ImGui::Button("Throw away", Ui::Px(ImVec2(130.0f, 0.0f)))) {
        DiscardBackup();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

bool Editor::ShowWindow(std::string_view name)
{
    if (name == "book") {
        m_Book->Open();
        return true;
    }
    return OpenWindow(name).has_value();
}

// The windows that programs know by name. A member: only members may name private ones.
struct Editor::NamedWindow {
    std::string_view name;
    const char*      title;
    bool Editor::*   shown;

    static const NamedWindow* Find(std::string_view name);
};

const Editor::NamedWindow* Editor::NamedWindow::Find(std::string_view name)
{
    static constexpr std::array kWindows{
        NamedWindow{"terrain", "Terrain", &Editor::m_ShowTerrain},          NamedWindow{"content", "Content", &Editor::m_ShowContent},
        NamedWindow{"blueprint", "Blueprint", &Editor::m_ShowBlueprint},    NamedWindow{"navigation", "Navigation", &Editor::m_ShowNavigation},
        NamedWindow{"levels", "Levels", &Editor::m_ShowLevels},             NamedWindow{"renderer", "Renderer", &Editor::m_ShowRenderer},
        NamedWindow{"hierarchy", "Hierarchy", &Editor::m_ShowHierarchy},    NamedWindow{"inspector", "Inspector", &Editor::m_ShowInspector},
        NamedWindow{"load", "Load", &Editor::m_ShowLoad},
        NamedWindow{"stats", "Stats", &Editor::m_ShowStats},                NamedWindow{"assets", "Assets", &Editor::m_ShowAssets},
        NamedWindow{"project-settings", "Project Settings", &Editor::m_ShowProjectSettings},
        NamedWindow{"blueprint-types", "Blueprint Types", &Editor::m_ShowTypes},
        NamedWindow{"keys", "Keys", &Editor::m_ShowKeys},
        NamedWindow{"appearance", "Appearance", &Editor::m_ShowAppearance},
    };
    const auto it = std::ranges::find(kWindows, name, &NamedWindow::name);
    return it == kWindows.end() ? nullptr : &*it;
}

bool Editor::CloseWindow(std::string_view name)
{
    const NamedWindow* window = NamedWindow::Find(name);
    if (window)
        this->*(window->shown) = false;
    return window != nullptr;
}

std::optional<std::string> Editor::OpenWindow(std::string_view name)
{
    const NamedWindow* it = NamedWindow::Find(name);
    if (!it) {
        if (name != "viewport")
            return std::nullopt;
        m_FocusWindow = "Viewport";
        return m_FocusWindow;
    }
    this->*(it->shown) = true;
    m_FocusWindow      = it->title;
    return m_FocusWindow;
}

} // namespace Engine
