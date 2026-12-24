// Scenes and prefabs: their entities and components. The files are changed as JSON, so everything
// a command does not touch stays as it is; the engine's own reader checks every change first.
#include "ProjectFiles.h"

#include "Engine/Assets/AssetPaths.h"
#include "Engine/Assets/Primitives.h"
#include "Engine/Core/Platform.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <charconv>
#include <iterator>
#include <optional>
#include <random>
#include <set>

namespace Cli {

using namespace Engine;
namespace fs = std::filesystem;

namespace {

struct ComponentInfo {
    const char* key;
    const char* description;
};

// Every component key of scene files (Cli_ComponentListIsComplete compares it with the serializer).
constexpr ComponentInfo kComponents[] = {
    {"mesh", "A visible model. {\"model\": {\"primitive\": {\"shape\": \"box|sphere|capsule|plane\", \"size\": 1, \"baseColor\": "
             "[r,g,b,a], \"metallic\": 0, \"roughness\": 0.5}}, \"index\": 0} or {\"model\": {\"file\": \"Content/Models/X.glb\"}, "
             "\"index\": <mesh in the file>}"},
    {"modelInstance", "A whole model file with its own nodes: {\"model\": {\"file\": \"Content/Models/X.glb\"}}. Its node entities "
                      "are made by the editor (drag the model into the scene); for one mesh use \"mesh\""},
    {"light", "type: point or spot; intensity, range in meters, cone angles in radians"},
    {"rigidBody", "type: static, kinematic or dynamic. Needs a collider"},
    {"collider", "shape: box, sphere, capsule or mesh; trigger: only reports touches; layer 0 to 15"},
    {"character", "Character controller. rotation: none, movement, camera or script"},
    {"player", "Player Controller: walking and looking with keyboard, mouse or gamepad. Needs a character; speeds in m/s, "
               "cameraDistance 0 is first person, fovY in radians"},
    {"joint", "type: fixed, hinge, slider, ball, distance, cone, swingTwist or sixDof; connectedBody is an entity id; motor: off, "
              "velocity or position; axes: free, limited or locked"},
    {"ragdoll", "Physics for a skinned model"},
    {"ragdollBone", "Marks a bone of a ragdoll (made by the editor)"},
    {"cameraComponent", "The game's view. fovY in radians; one entity should have primary: true. Looks along -Z"},
    {"script", "Runs a Blueprint: graph is its file, variables overrides exposed variables: {\"Speed\": {\"type\": \"float\", "
               "\"value\": 2}} or {\"Target\": {\"type\": \"entity\", \"uuid\": \"<entity id>\"}}"},
    {"tags", "A list of words that Blueprints search for"},
    {"audioSource", "Plays a sound file or sound cue"},
    {"audioListener", "The game is heard from here"},
    {"decal", "A picture projected onto surfaces"},
    {"fogVolume", "Local fog"},
    {"materialOverrides", "Material files used instead of the model's own"},
    {"terrain", "Terrain of a .uterrain file (made in the editor)"},
    {"particleSystem", "Plays a .uparticle effect"},
    {"animationController", "Runs an animation graph (.uanim)"},
    {"animator", "Plays the clips of a model directly"},
    {"morphWeights", "A list of blend shape weights"},
    {"modelNode", "Number of the model node the entity stands for (made by the editor)"},
    {"reverbZone", "Reverb inside a box"},
    {"navMeshBounds", "Where the navigation mesh is built"},
    {"navArea", "A box with another area type"},
    {"navLink", "A connection for agents, e.g. a jump"},
    {"navObstacle", "Moving obstacle for agents. shape: box or cylinder"},
    {"navAgent", "Finds its way on the navigation mesh. avoidance: off, low, medium or high"},
    {"uiCanvas", "Root of a 2D interface; widgets are its children"},
    {"uiWidget", "type: text, image, panel, button, checkbox, slider or progressBar; anchors 0 to 1, offsets in canvas pixels"},
    {"levelStreamingVolume", "Loads another scene while a streaming source is inside"},
    {"streamingSource", "Marks what level streaming volumes react to, usually the player"},
};

bool IsComponent(const std::string& key)
{
    return std::ranges::any_of(kComponents, [&](const ComponentInfo& c) { return key == c.key; });
}

// Made by the scene file reader, not by the engine's component code (no models without a window).
bool NeedsModel(const std::string& key) { return key == "mesh" || key == "modelInstance"; }

// What the engine makes of an entity's components.
json Understood(json entity)
{
    for (const char* key : {"mesh", "modelInstance", "prefab", "parent", "uuid"})
        entity.erase(key);
    Scene        scene;
    const Entity e = scene.CreateEntity("Entity");
    try {
        ApplyEntityState(scene, e, entity.dump());
    } catch (const json::exception& x) {
        throw CommandError(std::string("a component has the wrong form: ") + x.what());
    }
    return json::parse(SnapshotEntityState(scene, e));
}

json NoTransform() { return {{"position", {0, 0, 0}}, {"rotation", {0, 0, 0, 1}}, {"scale", {1, 1, 1}}}; }

std::uint64_t NewUuid()
{
    static std::mt19937_64 random{std::random_device{}()};
    return std::max<std::uint64_t>(random(), 1);
}

// --- Ids -------------------------------------------------------------------------------------------
// Entity ids are 64-bit numbers. JSON readers that use doubles would round them, so commands show
// and take them as strings.

std::optional<std::uint64_t> ParseId(const std::string& text)
{
    std::uint64_t id = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
    return error == std::errc() && end == text.data() + text.size() && !text.empty() ? std::optional(id) : std::nullopt;
}

template <class F>
void VisitIds(json& entity, F&& visit)
{
    if (!entity.is_object())
        return;
    if (const auto joint = entity.find("joint"); joint != entity.end() && joint->is_object())
        for (const char* key : {"connectedBody", "ownerBody"})
            if (const auto id = joint->find(key); id != joint->end())
                visit(*id);
    if (const auto script = entity.find("script"); script != entity.end() && script->is_object())
        if (const auto variables = script->find("variables"); variables != script->end() && variables->is_object())
            for (json& v : *variables)
                if (v.is_object())
                    if (const auto id = v.find("uuid"); id != v.end())
                        visit(*id);
}

void IdsToText(json& entity)
{
    VisitIds(entity, [](json& id) {
        if (id.is_number_unsigned())
            id = std::to_string(id.get<std::uint64_t>());
    });
}

void IdsFromText(json& entity)
{
    VisitIds(entity, [](json& id) {
        if (!id.is_string())
            return;
        const auto number = ParseId(id.get<std::string>());
        if (!number)
            throw CommandError("'" + id.get<std::string>() + "' is not an entity id");
        id = *number;
    });
}

// --- Documents -------------------------------------------------------------------------------------

struct Document {
    Project  project;
    fs::path file;
    json     root;

    [[nodiscard]] json& Entities() { return root["entities"]; }
    [[nodiscard]] bool  IsPrefab() const { return root.value("prefab", false); }

    [[nodiscard]] json& Find(const std::string& entity)
    {
        json* found = nullptr;
        for (json& e : Entities())
            if (const auto id = ParseId(entity); id && e.value("uuid", std::uint64_t{0}) == *id)
                return e;
        std::string ids;
        for (json& e : Entities())
            if (e.value("name", std::string()) == entity) {
                found = &e;
                ids += (ids.empty() ? "" : ", ") + std::to_string(e.value("uuid", std::uint64_t{0}));
            }
        if (!found)
            throw CommandError("there is no entity '" + entity + "' in this scene");
        if (ids.find(',') != std::string::npos)
            throw CommandError("several entities are called '" + entity + "': use the id (" + ids + ")");
        return *found;
    }

    void Save() { WriteChecked(file, root.dump(2) + '\n', CheckAsset); }

    // Stored paths <-> paths from the project folder.
    void PathsToProject(json& entity) const
    {
        VisitEntityPaths(entity, [&](json& value, const StoredPathInfo& info) {
            if (json* path = PathOf(value, info))
                *path = ToProjectPath(project, path->get<std::string>(), file);
        });
    }
    void PathsToStored(json& entity) const
    {
        VisitEntityPaths(entity, [&](json& value, const StoredPathInfo& info) {
            if (json* path = PathOf(value, info))
                *path = ToStoredPath(project, path->get<std::string>(), file);
        });
    }

private:
    static json* PathOf(json& value, const StoredPathInfo& info)
    {
        if (info.base != StoredPathBase::File)
            return nullptr;
        json* path = &value;
        if (info.kind == StoredPathKind::Model) {
            const auto it = value.find("file");
            path          = it == value.end() ? nullptr : &*it;
        }
        return path && path->is_string() && !path->get_ref<const std::string&>().empty() ? path : nullptr;
    }
};

Document OpenDocument(const Context& context, const json& a)
{
    Project        project = OpenProject(context, a);
    const fs::path file    = ContentPath(project, a.at("scene"));
    if (StoredPathDocumentOf(file) != StoredPathDocument::Scene)
        throw CommandError("'" + a.at("scene").get<std::string>() + "' is not a scene (.scene.json) or prefab (.uprefab)");
    CheckAsset(file); // a damaged scene is refused, not changed further
    json root = ReadJsonFile(file);
    for (const json& e : root["entities"])
        if (!e.is_object())
            throw CommandError("the scene is damaged: an entity is not an object");
    return {std::move(project), file, std::move(root)};
}

json Shown(const Document& document, json entity)
{
    IdsToText(entity);
    document.PathsToProject(entity);
    json shown{{"id", std::to_string(entity.value("uuid", std::uint64_t{0}))}, {"name", entity.value("name", std::string())}};
    if (const auto parent = entity.value("parent", std::uint64_t{0}))
        shown["parent"] = std::to_string(parent);
    if (const auto transform = entity.find("transform"); transform != entity.end())
        shown["transform"] = *transform;
    if (const auto prefab = entity.find("prefab"); prefab != entity.end() && prefab->is_object()) {
        shown["prefab"] = ToProjectPath(document.project, prefab->value("file", std::string()), document.file);
        if (const auto overrides = prefab->find("overrides"); overrides != prefab->end() && !overrides->empty())
            shown["prefabOverrides"] = *overrides;
    }
    json components = json::object();
    for (const auto& [key, value] : entity.items())
        if (IsComponent(key))
            components[key] = value;
    shown["components"] = std::move(components);
    return shown;
}

// --- Changing an entity ----------------------------------------------------------------------------

// {"position", "rotation" (quaternion x, y, z, w) or "euler" (degrees), "scale"}
void ChangeTransform(json& entity, json change)
{
    if (const auto euler = change.find("euler"); euler != change.end()) {
        if (!euler->is_array() || euler->size() != 3 || !std::ranges::all_of(*euler, [](const json& v) { return v.is_number(); }))
            throw CommandError("transform.euler must be [x, y, z] in degrees");
        const glm::quat q(glm::radians(glm::vec3((*euler)[0].get<float>(), (*euler)[1].get<float>(), (*euler)[2].get<float>())));
        change["rotation"] = {q.x, q.y, q.z, q.w};
        change.erase("euler");
    }
    for (const auto& [key, value] : change.items())
        if (key != "position" && key != "rotation" && key != "scale")
            throw CommandError("transform has position, rotation or euler, and scale, not '" + key + "'");
    entity["transform"].merge_patch(change);
    std::vector<std::string> problems;
    CompareAccepted(change, Understood(entity)["transform"], "transform", problems);
    if (!problems.empty())
        throw CommandError("not changed: " + json(problems).dump());
}

void CheckModel(const std::string& key, const json& component)
{
    const auto model = component.find("model");
    if (model == component.end() || !model->is_object() || model->contains("primitive") == model->contains("file"))
        throw CommandError(key + ".model must be {\"file\": ...} or {\"primitive\": ...} (see component_types)");
    for (const auto& [name, value] : component.items())
        if (name != "model" && (name != "index" || key != "mesh" || !value.is_number_integer() || value < 0))
            throw CommandError(key + "." + name + " is not known or has the wrong type");
    const auto primitive = model->find("primitive");
    if (primitive == model->end())
        return;
    if (key == "modelInstance" || !primitive->is_object())
        throw CommandError(key + ".model: a primitive only goes into \"mesh\" and is an object");
    if (!PrimitiveShapeFromString(primitive->value("shape", std::string("box"))))
        throw CommandError("mesh.model.primitive.shape must be box, sphere, capsule or plane");
    for (const auto& [name, value] : primitive->items()) {
        const bool color = value.is_array() && value.size() == 4 && std::ranges::all_of(value, [](const json& v) { return v.is_number(); });
        const bool ok    = name == "shape" || (name == "baseColor" ? color : (name == "size" || name == "metallic" || name == "roughness") && value.is_number());
        if (!ok)
            throw CommandError("mesh.model.primitive." + name + " is not known or has the wrong type");
    }
}

// Merges the components: null removes one, a missing value keeps its old or default value.
void ChangeComponents(const Document& document, json& entity, json change)
{
    if (entity.contains("prefab"))
        throw CommandError("this entity is a prefab instance: change the prefab file itself, or its overrides in the editor");
    for (const auto& [key, value] : change.items()) {
        if (!IsComponent(key))
            throw CommandError("there is no component '" + key + "' (see component_types)");
        if (NeedsModel(key) && value.is_object() && value.contains("model") && entity.contains(key))
            entity[key].erase("model"); // file and primitive must not mix
    }
    IdsFromText(change);
    document.PathsToStored(change);
    entity.merge_patch(change);
    std::vector<std::string> problems;
    json                     rest = change;
    for (const char* key : {"mesh", "modelInstance"})
        if (const auto it = change.find(key); it != change.end()) {
            if (!it->is_null())
                CheckModel(key, entity[key]);
            rest.erase(key);
        }
    CompareAccepted(rest, Understood(entity), "", problems);
    if (!problems.empty())
        throw CommandError("not changed: " + json(problems).dump());
}

void SetParent(Document& document, json& entity, const std::string& parent)
{
    const std::uint64_t own = entity.value("uuid", std::uint64_t{0});
    // Everything in a prefab is below its root.
    const std::uint64_t root = document.IsPrefab() ? document.root.value("root", std::uint64_t{0}) : 0;
    std::uint64_t       id   = root == own ? 0 : root;
    if (!parent.empty()) {
        if (document.IsPrefab() && root == own)
            throw CommandError("the root of a prefab has no parent");
        id = document.Find(parent).value("uuid", std::uint64_t{0});
        for (std::uint64_t above = id; above != 0;) { // no circles
            if (above == own)
                throw CommandError("an entity cannot be below itself");
            const auto it = std::ranges::find_if(document.Entities(), [&](const json& e) { return e.value("uuid", std::uint64_t{0}) == above; });
            above         = it == document.Entities().end() ? 0 : it->value("parent", std::uint64_t{0});
        }
    }
    entity["parent"] = id;
}

// Parents must come before their children in the file.
void SortByParent(Document& document)
{
    json                    sorted = json::array(), rest = std::move(document.Entities());
    std::set<std::uint64_t> all, placed{0};
    for (const json& e : rest)
        all.insert(e.value("uuid", std::uint64_t{0}));
    while (!rest.empty()) {
        json later = json::array();
        for (json& e : rest) {
            const std::uint64_t parent = e.value("parent", std::uint64_t{0});
            // A parent that is not in the list is a member of a prefab instance above it.
            if (placed.contains(parent) || !all.contains(parent)) {
                placed.insert(e.value("uuid", std::uint64_t{0}));
                sorted.push_back(std::move(e));
            } else {
                later.push_back(std::move(e));
            }
        }
        if (later.size() == rest.size())
            throw CommandError("the scene is damaged: entities are parents of each other");
        rest = std::move(later);
    }
    document.Entities() = std::move(sorted);
}

// The record of a new prefab instance, with fixed ids for its members.
json PrefabRecord(const Document& document, const std::string& path)
{
    const fs::path file = ProjectPath(document.project, path);
    Scene                    scene;
    std::vector<ModelHandle> models;
    (void)InstantiatePrefab(scene, nullptr, file, NullEntity, Transform{}, models);
    json record;
    // Written next to the scene, so that its paths fit.
    const fs::path temporary = document.file.parent_path() / (".prefab-" + std::to_string(NewUuid()) + ".scene.json");
    try {
        SaveSceneFile(temporary, scene, nullptr);
        record = ReadJsonFile(temporary)["entities"].at(0).at("prefab");
    } catch (...) {
        std::error_code ec;
        fs::remove(temporary, ec);
        throw;
    }
    std::error_code ec;
    fs::remove(temporary, ec);
    record["overrides"] = json::object();
    return record;
}

// --- Commands --------------------------------------------------------------------------------------

Result ComponentTypes(const Context&, const json& a)
{
    const std::string wanted = Argument<std::string>(a, "component", {});
    json              list   = json::array();
    for (const ComponentInfo& c : kComponents) {
        if (!wanted.empty() && wanted != c.key)
            continue;
        json entry{{"component", c.key}, {"description", c.description}};
        if (!wanted.empty() && !NeedsModel(c.key)) {
            const bool list_ = wanted == "tags" || wanted == "morphWeights";
            const json value = list_ ? json::array() : wanted == "modelNode" ? json(0) : json::object();
            entry["defaults"] = Understood({{c.key, value}}).value(c.key, json());
        }
        list.push_back(std::move(entry));
    }
    if (list.empty())
        throw CommandError("there is no component '" + wanted + "'");
    return {wanted.empty() ? json{{"components", std::move(list)}} : list[0], {}};
}

Result CreateScene(const Context& context, const json& a)
{
    const Project  project = OpenProject(context, a);
    const fs::path file    = ContentPath(project, a.at("scene"));
    const bool     prefab  = file.extension() == ".uprefab";
    if (!prefab && !PathToUtf8(file.filename()).ends_with(".scene.json"))
        throw CommandError("a scene's name ends with .scene.json, a prefab's with .uprefab");
    if (fs::exists(file))
        throw CommandError("'" + project.Relative(file) + "' exists already");
    if (prefab) { // one empty root entity
        const std::uint64_t root = NewUuid();
        const json document{{"version", 1},
                            {"prefab", true},
                            {"root", root},
                            {"entities", json::array({{{"uuid", root},
                                                       {"parent", 0u},
                                                       {"name", PathToUtf8(file.stem())},
                                                       {"transform", NoTransform()}}})}};
        WriteChecked(file, document.dump(2) + '\n', CheckAsset);
        return {{{"scene", project.Relative(file)}, {"root", std::to_string(root)}}, {}};
    }
    const fs::path blank = TemplateDirectory() / "Blank" / "Content" / "Scenes" / "Main.scene.json";
    WriteChecked(file, ReadJsonFile(blank).dump(2) + '\n', CheckAsset);
    return {{{"scene", project.Relative(file)}}, {}};
}

Result ListEntities(const Context& context, const json& a)
{
    Document          document = OpenDocument(context, a);
    const std::string search   = Argument<std::string>(a, "search", {});
    json              list     = json::array();
    for (const json& e : document.Entities()) {
        const std::string name = e.value("name", std::string());
        json              components = json::array();
        for (const auto& [key, value] : e.items())
            if (IsComponent(key))
                components.push_back(key);
        if (!search.empty() && name.find(search) == std::string::npos && std::ranges::find(components, json(search)) == components.end())
            continue;
        json entry{{"id", std::to_string(e.value("uuid", std::uint64_t{0}))}, {"name", name}, {"components", std::move(components)}};
        if (const auto parent = e.value("parent", std::uint64_t{0}))
            entry["parent"] = std::to_string(parent);
        if (const auto t = e.find("transform"); t != e.end() && t->is_object())
            entry["position"] = t->value("position", json());
        if (const auto prefab = e.find("prefab"); prefab != e.end() && prefab->is_object())
            entry["prefab"] = ToProjectPath(document.project, prefab->value("file", std::string()), document.file);
        list.push_back(std::move(entry));
    }
    return {{{"scene", document.project.Relative(document.file)}, {"entities", std::move(list)}}, {}};
}

Result GetEntity(const Context& context, const json& a)
{
    Document document = OpenDocument(context, a);
    return {Shown(document, document.Find(a.at("entity"))), {}};
}

Result AddEntity(const Context& context, const json& a)
{
    Document document = OpenDocument(context, a);
    json     entity{{"uuid", NewUuid()},
                {"parent", 0u},
                {"name", a.at("name")},
                {"transform", NoTransform()}};
    SetParent(document, entity, Argument<std::string>(a, "parent", {}));
    if (const auto it = a.find("transform"); it != a.end() && it->is_object())
        ChangeTransform(entity, *it);
    if (const auto it = a.find("components"); it != a.end() && it->is_object())
        ChangeComponents(document, entity, *it);
    if (const std::string prefab = Argument<std::string>(a, "prefab", {}); !prefab.empty()) {
        if (std::ranges::any_of(entity.items(), [](const auto& item) { return IsComponent(item.key()); }))
            throw CommandError("a prefab instance takes its components from the prefab");
        entity["prefab"] = PrefabRecord(document, prefab);
    }
    document.Entities().push_back(entity);
    document.Save();
    return {Shown(document, entity), {}};
}

Result SetEntity(const Context& context, const json& a)
{
    Document document = OpenDocument(context, a);
    json     entity   = document.Find(a.at("entity"));
    if (const std::string name = Argument<std::string>(a, "name", {}); !name.empty())
        entity["name"] = name;
    if (const auto it = a.find("parent"); it != a.end() && it->is_string())
        SetParent(document, entity, *it);
    if (const auto it = a.find("transform"); it != a.end() && it->is_object())
        ChangeTransform(entity, *it);
    if (const auto it = a.find("components"); it != a.end() && it->is_object())
        ChangeComponents(document, entity, *it);
    document.Find(a.at("entity")) = entity;
    SortByParent(document);
    document.Save();
    return {Shown(document, entity), {}};
}

Result RemoveEntity(const Context& context, const json& a)
{
    Document document = OpenDocument(context, a);
    // The entity, everything below it, and what hangs on members of prefab instances among them.
    std::set<std::uint64_t> gone{document.Find(a.at("entity")).value("uuid", std::uint64_t{0})};
    if (document.IsPrefab() && gone.contains(document.root.value("root", std::uint64_t{0})))
        throw CommandError("the root of a prefab cannot be removed");
    json                    kept = json::array(), removed = json::array();
    for (json& e : document.Entities()) { // parents come first
        const std::uint64_t id = e.value("uuid", std::uint64_t{0});
        if (!gone.contains(id) && !gone.contains(e.value("parent", std::uint64_t{0}))) {
            kept.push_back(std::move(e));
            continue;
        }
        gone.insert(id);
        if (const auto prefab = e.find("prefab"); prefab != e.end() && prefab->is_object())
            for (const json& member : prefab->value("members", json::array()))
                if (member.is_array() && member.size() == 2 && member[1].is_number_unsigned())
                    gone.insert(member[1].get<std::uint64_t>());
        removed.push_back({{"id", std::to_string(id)}, {"name", e.value("name", std::string())}});
    }
    document.Entities() = std::move(kept);
    document.Save();
    return {{{"removed", std::move(removed)}}, {}};
}

Result SceneSettings(const Context& context, const json& a)
{
    Document   document = OpenDocument(context, a);
    const json change   = a.value("settings", json::object());
    for (const auto& [key, value] : change.items())
        if ((key != "renderer" && key != "physics" && key != "camera") || !value.is_object())
            throw CommandError("settings has the objects renderer, physics and camera");
    if (!change.empty()) {
        document.root.merge_patch(change);
        document.Save();
    }
    json shown = json::object();
    for (const char* key : {"renderer", "physics", "camera"})
        if (const auto it = document.root.find(key); it != document.root.end())
            shown[key] = *it;
    return {std::move(shown), {}};
}

} // namespace

void AddSceneCommands(std::vector<Command>& commands)
{
    const Parameter project{"project", "string", "The .ungineproj file or its folder; not needed inside a project folder or when the server was started with one"};
    const Parameter scene{"scene", "string", "Scene or prefab file, e.g. Content/Scenes/Main.scene.json", true};
    const Parameter entity{"entity", "string", "Its id, or its name if only one entity has it", true};
    const Parameter transform{"transform", "object",
                              "position [x,y,z] in meters, rotation as quaternion [x,y,z,w] or euler [x,y,z] in degrees, scale "
                              "[x,y,z]; relative to the parent"};

    commands.push_back({"component_types",
                        "Lists the components an entity can have; with \"component\" all fields of one with their defaults.",
                        {{"component", "string", "e.g. rigidBody"}},
                        true,
                        ComponentTypes});
    commands.push_back({"create_scene", "Creates a scene like the one of the Blank template, or a prefab (.uprefab) with an empty root entity. All entity "
                        "commands work on both.",
                        {{"scene", "string", "e.g. Content/Scenes/Level2.scene.json", true}, project}, false, CreateScene});
    commands.push_back({"list_entities",
                        "Lists the entities of a scene or prefab with position and component names.",
                        {scene, {"search", "string", "Only entities with this text in their name or with this component"}, project},
                        true,
                        ListEntities});
    commands.push_back({"get_entity", "Shows one entity with all components.", {scene, entity, project}, true, GetEntity});
    commands.push_back({"add_entity",
                        "Adds an entity to a scene. Files in components are given from the project folder.",
                        {scene,
                         {"name", "string", "Its name", true},
                         {"parent", "string", "Id or name of the entity it belongs to"},
                         transform,
                         {"components", "object", "By name, see component_types; missing fields get their defaults"},
                         {"prefab", "string", "Make it an instance of this .uprefab file instead of giving components"},
                         project},
                        false,
                        AddEntity});
    commands.push_back({"set_entity",
                        "Changes an entity. Only what is given changes; a component set to null is removed.",
                        {scene, entity,
                         {"name", "string", "New name"},
                         {"parent", "string", "New parent; empty text for none"},
                         transform,
                         {"components", "object", "By name, see component_types"},
                         project},
                        false,
                        SetEntity});
    commands.push_back({"remove_entity", "Removes an entity and everything below it.", {scene, entity, project}, false, RemoveEntity});
    commands.push_back({"scene_settings",
                        "Shows a scene's renderer (sun, sky, fog, effects), physics and editor camera settings, and changes "
                        "them. Wrong names here are not noticed, so change only what is shown or stored in other scenes.",
                        {scene, {"settings", "object", "Only what changes: {\"renderer\": {...}, \"physics\": {...}, \"camera\": {...}}"}, project},
                        false,
                        SceneSettings});
}

} // namespace Cli
