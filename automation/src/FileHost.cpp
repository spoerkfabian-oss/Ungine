#include "Automation/FileHost.h"

#include "Engine/Assets/ContentCooker.h"
#include "Engine/Assets/GltfLoader.h"
#include "Engine/Assets/Model.h"
#include "Engine/Assets/Packaging.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptRegistry.h"

#include <format>
#include <system_error>
#include <utility>

namespace Engine::Automation {

namespace fs = std::filesystem;

namespace {

Json ParseFile(const fs::path& file)
{
    const std::optional<std::string> text = Vfs::ReadText(file);
    Json document = text ? Json::parse(*text, nullptr, false) : Json();
    return document.is_object() ? std::move(document) : Json::object();
}

} // namespace

FileHost::FileHost(Project project, fs::path scene) : m_Project(std::move(project)), m_ScenePath(std::move(scene)) {}

fs::path FileHost::ScenePath()
{
    std::error_code ec;
    if (!m_ScenePath.empty())
        return m_ScenePath;
    if (const fs::path start = m_Project.StartScene(); !start.empty() && fs::is_regular_file(start, ec))
        return m_ScenePath = start;
    std::vector<fs::path> scenes;
    for (const fs::path& file : Vfs::ListFiles(m_Project.ContentDirectory(), true))
        if (AssetKind(file) == "scene")
            scenes.push_back(file);
    if (scenes.size() == 1)
        return m_ScenePath = scenes.front();
    throw Failure(scenes.empty() ? "the project has no scene yet (scene_new makes one)"
                                 : "the project has several scenes and no start scene: name one with 'scene' (asset_list with kind scene shows them)");
}

void FileHost::SelectScene(const std::string& scene)
{
    const fs::path  file = ProjectPath(m_Project, scene);
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || AssetKind(file) != "scene")
        throw Failure("there is no scene '" + scene + "'");
    m_ScenePath = file;
}

Scene& FileHost::GetScene()
{
    if (!m_Scene) {
        const fs::path file = ScenePath();
        m_Scene.emplace();
        try {
            m_Models = LoadSceneFile(file, *m_Scene, nullptr);
        } catch (...) {
            m_Scene.reset();
            throw;
        }
        m_Scene->UpdateTransforms();
        m_Document = ParseFile(file);
    }
    return *m_Scene;
}

Json FileHost::Status()
{
    Json j{{"mode", "files"}, {"project", PathToUtf8(m_Project.File())}, {"name", m_Project.settings.name}};
    try {
        j["scene"] = m_Project.Relative(ScenePath());
    } catch (const Failure& e) {
        j["scene"] = nullptr;
        j["note"]  = e.what();
    }
    return j;
}

void FileHost::Created(const std::string&, std::span<const Entity>) { m_Changed = true; }
void FileHost::Changed(const std::string&, std::uint64_t, const std::string&) { m_Changed = true; }

void FileHost::Destroy(std::span<const Entity> roots)
{
    for (const Entity e : roots)
        GetScene().DestroyEntity(e);
    m_Changed = true;
}

void FileHost::Reparent(Entity child, Entity parent)
{
    (void)GetScene().SetParentKeepWorld(child, parent);
    m_Changed = true;
}

void FileHost::CreatePrefab(Entity root, const fs::path& file)
{
    Engine::CreatePrefab(file, GetScene(), nullptr, root);
    m_Changed = true;
}

void FileHost::EditPrefab(PrefabAction action, Entity entity, const std::string& key, std::size_t level)
{
    Scene& scene = GetScene();
    switch (action) {
    case PrefabAction::Apply: ApplyPrefabLevel(scene, nullptr, entity, level, m_Models); break;
    case PrefabAction::Revert: RevertPrefabOverrides(scene, nullptr, entity, key, m_Models); break;
    case PrefabAction::Unlink: UnlinkPrefabInstance(scene, PrefabInstanceRoot(scene, entity)); break;
    }
    m_Changed = true;
}

Reply FileHost::PlaceModel(const fs::path& file, Entity parent, std::function<Json(Entity)> placed)
{
    Scene& scene = GetScene();
    // The reference that scenes loaded without an asset manager use for this file.
    const Entity carrier = scene.CreateEntity("model");
    ModelHandle  handle;
    ModelData    data;
    try {
        (void)PatchEntityFile(scene, nullptr, carrier, Json{{"mesh", {{"model", {{"file", PathToUtf8(file)}}}}}}.dump(), m_Project.Root(), m_Models);
        handle = scene.GetRegistry().Get<MeshRenderer>(carrier).model;
        data   = LoadGltf(file);
    } catch (...) {
        scene.DestroyEntity(carrier);
        throw;
    }
    scene.DestroyEntity(carrier);
    Model model; // what InstantiateModel reads
    model.name       = std::move(data.name);
    model.meshes     = std::move(data.meshes);
    model.nodes      = std::move(data.nodes);
    model.animations = std::move(data.animations);
    return {placed(InstantiateModel(scene, handle, model, parent))};
}

void FileHost::OpenScene(const fs::path& file, bool)
{
    if (AssetKind(file) != "scene")
        throw Failure("'" + m_Project.Relative(file) + "' is not a scene");
    m_Scene.reset();
    m_ScenePath = file;
    (void)GetScene();
}

void FileHost::NewScene(const fs::path& file, bool)
{
    if (file.empty())
        throw Failure("without the editor a new scene needs 'file'");
    m_Scene.emplace();
    m_Document  = Json::object();
    m_ScenePath = file;
    m_Changed   = true;
}

void FileHost::SaveScene(const fs::path& file)
{
    (void)GetScene();
    if (!file.empty())
        m_ScenePath = file;
    m_Changed = true;
}

void FileHost::Finish()
{
    if (!std::exchange(m_Changed, false))
        return;
    // The editor's sections (renderer, camera) are not in the scene: they stay as they were.
    Json document = Json::parse(SceneFileText(m_ScenePath, *m_Scene, nullptr));
    for (auto it = m_Document.begin(); it != m_Document.end(); ++it)
        if (!document.contains(it.key()))
            document[it.key()] = *it;
    std::error_code ec;
    fs::create_directories(m_ScenePath.parent_path(), ec);
    if (std::string error; !WriteFileAtomic(m_ScenePath, document.dump(2) + '\n', &error))
        throw Failure(error);
}

Json FileHost::SceneSettings(const Json& patch)
{
    (void)GetScene();
    PhysicsSettings physics;
    if (const auto stored = m_Document.find("physics"); stored != m_Document.end())
        ApplyPhysicsSettingsText(physics, stored->dump());
    if (patch.is_object()) {
        if (patch.contains("renderer"))
            throw Failure("renderer settings need the open editor (editor_open)");
        if (const auto change = patch.find("physics"); change != patch.end()) {
            Json wanted = Json::parse(PhysicsSettingsText(physics));
            ApplyPatch(wanted, *change);
            ApplyPhysicsSettingsText(physics, wanted.dump());
            RequireApplied(*change, Json::parse(PhysicsSettingsText(physics)));
            m_Document["physics"] = Json::parse(PhysicsSettingsText(physics));
            m_Changed             = true;
        }
    }
    Json j{{"physics", Json::parse(PhysicsSettingsText(physics))}};
    j["renderer"] = m_Document.contains("renderer") ? m_Document["renderer"] : Json("the defaults");
    return j;
}

void FileHost::ProjectChanged(const std::string& settings)
{
    std::string           error;
    const ProjectSettings before = m_Project.settings;
    const std::string     name   = Json::parse(settings).value("name", before.name);
    if (!ApplyProjectSettingsText(m_Project.settings, settings, &error))
        throw Failure(error);
    m_Project.settings.name = name;
    if (!m_Project.Save(&error)) {
        m_Project.settings = before;
        throw Failure(error);
    }
}

void FileHost::LoadScriptTypes()
{
    ScriptRegistry::Clear();
    (void)ScriptRegistry::LoadDirectory(m_Project.ContentDirectory());
}

Reply FileHost::Package(const PackageRequest& request)
{
    std::string    error;
    CookReport     report;
    PackageOptions options;
    fs::path       file = request.output;
    const bool     ok   = !request.dlc.empty() ? PackageDlc(m_Project, request.dlc, request.output, &error, &report, &options, &file)
                          : request.patch      ? PackagePatch(m_Project, request.output, &error, &report, &options, &file)
                                               : PackageProject(m_Project, SiblingExecutable("UnginePlayer"), request.output, &error, &report, &options);
    if (!ok)
        throw Failure("packaging failed: " + error);
    return {{{"output", PathToUtf8(file)}, {"nothingChanged", file.empty()}, {"megabytes", report.pakBytes / 1048576.0}, {"warnings", report.warnings}}};
}

Reply FileHost::EditorCommand(const std::string& name, const Json&)
{
    throw Failure("'" + name + "' needs the open editor (editor_open starts it)");
}

} // namespace Engine::Automation
