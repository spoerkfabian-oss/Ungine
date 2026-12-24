#pragma once
#include "Engine/Assets/AssetHandle.h"
#include "Engine/ECS/Entity.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {
class AssetManager;
class Project;
class Scene;
struct Model;
struct Transform;
} // namespace Engine

// Everything a program can do with Ungine from outside: one table of commands, used by the command
// line tool (UngineCli), its MCP server and the running editor. A command works on a Host: the editor's
// open scene (undoable) or the files of a project (FileHost, no window or GPU needed).
namespace Engine::Automation {

using Json = nlohmann::json;

// A message for the user: the command did nothing (or says what it did).
struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// What a command answers. `poll`: not finished yet; called every frame until it returns true and has
// set the result (it may throw a Failure). Without a frame loop: Wait.
struct Reply {
    Json                       result;
    std::function<bool(Json&)> poll{};
};

enum class Needs : std::uint8_t {
    Nothing, // answered by the Router itself (projects, starting the editor)
    Project,
    Scene,
    Editor, // only the running editor can do it
};

class Host;
struct Command {
    std::string name;       // "entity_list"
    std::string summary;
    Json        parameters; // JSON schema of the arguments
    Needs       needs       = Needs::Project;
    bool        readOnly    = false;
    bool        destructive = false; // deletes or overwrites something
    std::function<Reply(Host&, const Json&)> run{}; // null: the Router or Host::EditorCommand
};

[[nodiscard]] const std::vector<Command>& Commands();
[[nodiscard]] const Command*              FindCommand(std::string_view name); // "entity-list" too
// Unknown, missing or wrong arguments throw a Failure that names them. Objects and lists may be given as text.
void CheckArguments(const Command& command, Json& arguments);
// Checks the arguments and runs the command on the host.
[[nodiscard]] Reply Run(Host& host, std::string_view name, Json arguments);

enum class PrefabAction : std::uint8_t { Apply, Revert, Unlink };
struct PackageRequest {
    std::filesystem::path output;
    bool                  patch = false;
    std::string           dlc{};
};

class Host {
public:
    virtual ~Host() = default;

    [[nodiscard]] virtual Json                   Status() = 0;
    [[nodiscard]] virtual Project&               GetProject() = 0; // throws a Failure without one
    [[nodiscard]] virtual Scene&                 GetScene() = 0;
    [[nodiscard]] virtual std::filesystem::path  ScenePath() = 0;  // empty: never saved
    [[nodiscard]] virtual AssetManager*          Assets() = 0;     // null: models keep their reference only
    [[nodiscard]] virtual std::vector<ModelHandle>& Models() = 0;  // owns what the commands acquire
    // The scene the arguments name must be the open one (editor) / is the one to work on (files).
    virtual void SelectScene(const std::string& scene) = 0;
    virtual void RequireEditable(Entity) {} // throws a Failure for entities that are read-only

    // Edits: `Created` and `Changed` report what was done (an undo step, the file is saved).
    virtual void Created(const std::string& label, std::span<const Entity> roots) = 0;
    virtual void Changed(const std::string& label, std::uint64_t uuid, const std::string& stateBefore) = 0;
    virtual void Destroy(std::span<const Entity> roots) = 0;
    virtual void Reparent(Entity child, Entity parent) = 0; // keeps the place in the world
    virtual void CreatePrefab(Entity root, const std::filesystem::path& file) = 0;
    virtual void EditPrefab(PrefabAction action, Entity entity, const std::string& key, std::size_t level) = 0;
    // The entities of a model file below `parent`; `placed` gets the root and gives the answer.
    [[nodiscard]] virtual Reply PlaceModel(const std::filesystem::path& file, Entity parent,
                                           std::function<Json(Entity)> placed) = 0;

    virtual void OpenScene(const std::filesystem::path& file, bool discard) = 0;
    virtual void NewScene(const std::filesystem::path& file, bool discard) = 0; // file empty: not saved yet
    virtual void SaveScene(const std::filesystem::path& file) = 0;              // empty: where it belongs
    // The scene's renderer / physics settings; a patch changes them.
    [[nodiscard]] virtual Json SceneSettings(const Json& patch) = 0;
    virtual void ProjectChanged(const std::string& settings) = 0; // ProjectSettingsText: apply and save

    virtual void LoadScriptTypes() = 0;                             // ScriptRegistry of the project
    virtual void BeforeAssetWrite(const std::filesystem::path&) {}  // throws a Failure: open with unsaved changes
    virtual void AssetWritten(const std::filesystem::path&) {}
    [[nodiscard]] virtual Reply Package(const PackageRequest& request) = 0;
    // Commands without a function of their own: those only an editor has, and asset_import.
    [[nodiscard]] virtual Reply EditorCommand(const std::string& name, const Json& arguments) = 0;
    virtual void Finish() {} // after a command that ran without a Failure
};

// --- Shared by the hosts ---

// Entity by id ("1234567890123456789"), name or path of names ("Room/Table"). Throws a Failure when there
// is none or the name is not unique.
[[nodiscard]] Entity FindEntity(Scene& scene, const Json& reference);
[[nodiscard]] std::string EntityId(const Scene& scene, Entity entity);
[[nodiscard]] Json        EntitySummary(Host& host, Entity entity);
// Absolute, normalized path of an argument relative to the project folder. inside: a Failure when it
// leaves the project (also through links).
[[nodiscard]] std::filesystem::path ProjectPath(const Project& project, const std::string& path, bool inside = true);
// Every value of `patch` must be in `result`: settings that were not understood are a Failure.
void RequireApplied(const Json& patch, const Json& result, const std::string& path = {});
void ApplyPatch(Json& target, const Json& patch); // RFC 7396
[[nodiscard]] std::string AssetKind(const std::filesystem::path& file); // "scene", "blueprint", "model", ... "other"

} // namespace Engine::Automation
