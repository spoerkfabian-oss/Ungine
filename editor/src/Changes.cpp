// "Changes" window: what is different from the saved scene.
#include "Editor/Editor.h"
#include "Editor/History.h"
#include "Editor/UiTheme.h"

#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptSystem.h"

#include <imgui.h>

#include <exception>
#include <string>

namespace Engine {

std::string Editor::SceneText(const std::filesystem::path& file)
{
    PROFILE_ZONE("Scene text");
    if (m_Ctx.scripts) // without what construction scripts did (they run again when the scene loads)
        m_Ctx.scripts->ResetConstructed(m_Ctx.scene);
    std::string text;
    try {
        text = SceneFileText(file, m_Ctx.scene, &m_Ctx.assets,
                             {.renderer = &m_Ctx.sceneRenderer,
                              .camera   = &m_Ctx.camera,
                              .physics  = m_Ctx.physics ? &m_Ctx.physics->settings : nullptr});
    } catch (...) {
        RunConstructionScripts();
        throw;
    }
    RunConstructionScripts();
    return text;
}

const std::vector<SceneChange>& Editor::ChangesSinceSaving()
{
    if (m_ChangesRevision == m_History->Revision() && m_ChangesScene == m_SceneNumber)
        return m_Changes;
    // While playing the scene is the one of the game: the text that Play took for the backup is the edited one.
    const bool playing = m_PlayState != PlayState::Edit;
    if (playing && HasUnsavedChanges() && !(m_BackupScene && m_BackupScene->revision == m_History->Revision())) {
        m_Changes.clear();
        return m_Changes;
    }
    m_ChangesRevision = m_History->Revision();
    m_ChangesScene    = m_SceneNumber;
    m_Changes.clear();
    try {
        if (playing && !HasUnsavedChanges())
            return m_Changes;
        const std::filesystem::path file = m_ScenePath.empty() ? ContentRoot() / "untitled.scene.json" : m_ScenePath;
        m_Changes = CompareScenes(m_SavedText.empty() ? R"({"entities":[]})" : m_SavedText, playing ? m_BackupScene->text : SceneText(file));
        if (m_SavedText.empty()) // never saved: the settings have nothing to compare with
            std::erase_if(m_Changes, [](const SceneChange& c) { return c.uuid == 0; });
    } catch (const std::exception& e) {
        ENGINE_WARN("Changes of the scene: {}", e.what());
    }
    return m_Changes;
}

void Editor::DrawChanges()
{
    ImGui::SetNextWindowSize(Ui::Px(ImVec2(460.0f, 420.0f)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Changes", &m_ShowChanges, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    const std::vector<SceneChange>& changes = ChangesSinceSaving();
    if (m_PlayState != PlayState::Edit)
        ImGui::TextDisabled("As before Play: what happens in the game is gone after Stop.");
    if (changes.empty()) {
        ImGui::TextWrapped("%s", HasUnsavedChanges() ? m_PlayState != PlayState::Edit ? "Stop playing to see them." : "Something was changed that does not show here, for example a painted terrain."
                                                     : "Nothing was changed since the scene was last saved.");
    } else {
        ImGui::TextDisabled("%s", m_SavedText.empty() ? "This scene was never saved." : "Since the scene was last saved:");
    }
    ImGui::BeginDisabled(m_PlayState != PlayState::Edit || !HasUnsavedChanges());
    if (ImGui::Button("Save now"))
        SaveSceneOrAsk();
    ImGui::EndDisabled();
    ImGui::Separator();

    if (ImGui::BeginChild("list")) {
        for (const SceneChange& change : changes) {
            ImGui::PushID(static_cast<int>(change.uuid ^ (change.uuid >> 32)));
            const bool   added = change.kind == SceneChange::Kind::Added, removed = change.kind == SceneChange::Kind::Removed;
            const Entity entity = change.uuid != 0 && !removed ? m_Ctx.scene.FindByUuid(change.uuid) : NullEntity;
            const ImVec4 color = Ui::Readable(added ? ImVec4(0.45f, 0.85f, 0.5f, 1.0f) : removed ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f) : ImVec4(0.95f, 0.75f, 0.35f, 1.0f));
            ImGui::TextColored(color, "%s", added ? "New" : removed ? "Gone" : "Changed");
            ImGui::SameLine(Ui::Px(70.0f));
            const std::string name = change.uuid == 0 ? "Settings of the scene" : change.name.empty() ? "(unnamed)" : change.name;
            if (entity != NullEntity) {
                if (ImGui::Selectable((name + "##entity").c_str(), IsSelected(entity)))
                    Select(entity);
            } else {
                ImGui::TextUnformatted(name.c_str());
            }
            ImGui::Indent(Ui::Px(70.0f));
            for (const std::string& detail : change.details)
                ImGui::TextDisabled("%s", detail.c_str());
            if (change.more > 0)
                ImGui::TextDisabled("and %zu more", change.more);
            ImGui::Unindent(Ui::Px(70.0f));
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

} // namespace Engine
