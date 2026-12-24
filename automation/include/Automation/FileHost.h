#pragma once
#include "Automation/Commands.h"

#include "Engine/Assets/AssetHandle.h"
#include "Engine/Core/Project.h"
#include "Engine/Scene/Scene.h"

#include <optional>

namespace Engine::Automation {

// Works on the files of a project without the editor (no window, no GPU). The scene is loaded when a
// command needs it and saved after every command that changed it. There is no undo.
class FileHost final : public Host {
public:
    // scene: the file to work on (empty: the start scene, else the project's only one).
    explicit FileHost(Project project, std::filesystem::path scene = {});

    Json                      Status() override;
    Project&                  GetProject() override { return m_Project; }
    Scene&                    GetScene() override;
    std::filesystem::path     ScenePath() override;
    AssetManager*             Assets() override { return nullptr; }
    std::vector<ModelHandle>& Models() override { return m_Models; }
    void                      SelectScene(const std::string& scene) override;

    void  Created(const std::string& label, std::span<const Entity> roots) override;
    void  Changed(const std::string& label, std::uint64_t uuid, const std::string& stateBefore) override;
    void  Destroy(std::span<const Entity> roots) override;
    void  Reparent(Entity child, Entity parent) override;
    void  CreatePrefab(Entity root, const std::filesystem::path& file) override;
    void  EditPrefab(PrefabAction action, Entity entity, const std::string& key, std::size_t level) override;
    Reply PlaceModel(const std::filesystem::path& file, Entity parent, std::function<Json(Entity)> placed) override;

    void  OpenScene(const std::filesystem::path& file, bool discard) override;
    void  NewScene(const std::filesystem::path& file, bool discard) override;
    void  SaveScene(const std::filesystem::path& file) override;
    Json  SceneSettings(const Json& patch) override;
    void  ProjectChanged(const std::string& settings) override;
    void  LoadScriptTypes() override;
    Reply Package(const PackageRequest& request) override;
    Reply EditorCommand(const std::string& name, const Json& arguments) override;
    void  Finish() override; // saves

private:
    Project                  m_Project;
    std::filesystem::path    m_ScenePath;
    std::optional<Scene>     m_Scene;
    Json                     m_Document;        // the loaded file: sections the scene does not hold (renderer, camera)
    std::vector<ModelHandle> m_Models;          // references only, nothing to release
    bool                     m_Changed = false; // the scene differs from its file
};

} // namespace Engine::Automation
