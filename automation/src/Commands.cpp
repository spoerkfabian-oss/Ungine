// The table of commands: names, descriptions and argument schemas (command line help, MCP tools),
// argument checks and dispatch. What the commands do: SceneCommands.cpp, AssetCommands.cpp.
#include "CommandImpl.h"

#include "Engine/Core/Project.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <initializer_list>
#include <limits>
#include <utility>

namespace Engine::Automation {
namespace {

using Properties = std::initializer_list<std::pair<const char*, Json>>;

Json Typed(const char* type, const char* description)
{
    return {{"type", type}, {"description", description}};
}
Json Text(const char* description) { return Typed("string", description); }
Json Flag(const char* description) { return Typed("boolean", description); }
Json Object(const char* description) { return Typed("object", description); }
Json Choice(const char* description, std::initializer_list<const char*> names)
{
    Json j    = Text(description);
    j["enum"] = Json::array();
    for (const char* name : names)
        j["enum"].push_back(name);
    return j;
}
Json Whole(const char* description, int minimum, int maximum)
{
    Json j       = Typed("integer", description);
    j["minimum"] = minimum;
    j["maximum"] = maximum;
    return j;
}
Json Number(const char* description, double minimum, double maximum)
{
    Json j       = Typed("number", description);
    j["minimum"] = minimum;
    j["maximum"] = maximum;
    return j;
}
Json List(const char* description, Json items)
{
    Json j     = Typed("array", description);
    j["items"] = std::move(items);
    return j;
}
Json Vector(const char* description)
{
    Json j        = List(description, {{"type", "number"}});
    j["minItems"] = j["maxItems"] = 3;
    return j;
}

Json Parameters(Needs needs, Properties properties, std::initializer_list<const char*> required = {})
{
    Json all = Json::object();
    for (const auto& [name, schema] : properties)
        all[name] = schema;
    if (needs != Needs::Nothing)
        all["project"] = Text("Project folder or .ungineproj file (default: the one in use or open in the editor)");
    if (needs == Needs::Scene)
        all["scene"] = Text("Scene file, relative to the project folder (default: the open one, else the start scene)");
    Json j{{"type", "object"}, {"properties", std::move(all)}, {"additionalProperties", false}};
    if (required.size() > 0) {
        j["required"] = Json::array();
        for (const char* name : required)
            j["required"].push_back(name);
    }
    return j;
}

constexpr const char* kEntityHelp = "Entity: id, name if it is unique, or path of names (Room/Table)";
constexpr const char* kComponentsHelp =
    "Changes by component (component_list names them), e.g. {\"transform\":{\"position\":[0,1,0],\"rotationDegrees\":[0,90,0]},"
    "\"light\":{\"intensity\":5}}. Fields left out stay as they are, null removes a component. File paths are relative to the project "
    "folder; fields that point to an entity take its id or name";

std::vector<Command> BuildCommands()
{
    std::vector<Command> all;
    enum Access : std::uint8_t { Read, Write, Overwrite };
    const auto add = [&](const char* name, const char* summary, Needs needs, Access access, Properties properties,
                         std::initializer_list<const char*> required = {}, std::function<Reply(Host&, const Json&)> run = {}) {
        all.push_back({.name        = name,
                       .summary     = summary,
                       .parameters  = Parameters(needs, properties, required),
                       .needs       = needs,
                       .readOnly    = access == Read,
                       .destructive = access == Overwrite,
                       .run         = std::move(run)});
    };

    // --- Projects ---
    add("status", "What is open: project, scene, unsaved changes, play state, selection, and which editors are running", Needs::Nothing, Read,
        {{"project", Text("Project folder or .ungineproj file (default: the one in use)")}});
    add("project_list", "Recently opened projects and the templates for new ones", Needs::Nothing, Read, {});
    add("project_create", "Creates a project from a template", Needs::Nothing, Write,
        {{"folder", Text("Folder the project's own folder is created in")},
         {"name", Text("Letters, digits, spaces, '-' and '_'")},
         {"template", Text("Template id of project_list (default: Basic)")}},
        {"folder", "name"});
    add("project_use", "Chooses the project the following commands work on", Needs::Nothing, Read,
        {{"project", Text("Project folder or .ungineproj file")}}, {"project"});
    add("editor_open", "Starts the editor with the project and waits until it can be controlled", Needs::Nothing, Write,
        {{"project", Text("Project folder or .ungineproj file (default: the one in use)")}});
    add("project_info", "Name, folder, scenes and settings of the project", Needs::Project, Read, {}, {}, ProjectInfo);
    add("project_set", "Changes project settings (project_info shows them) and saves the project file", Needs::Project, Write,
        {{"settings", Object("Only what changes, e.g. {\"startScene\":\"Content/Scenes/Main.scene.json\"}")}}, {"settings"}, ProjectSet);

    // --- Scenes ---
    add("scene_info", "The scene: file, number of entities, its top-level entities, renderer and physics settings", Needs::Scene, Read, {}, {},
        SceneInfo);
    add("scene_open", "Opens a scene; the following commands work on it", Needs::Project, Write,
        {{"file", Text("Scene file, relative to the project folder")},
         {"discard", Flag("Editor: throw away unsaved changes of the open scene")}},
        {"file"}, SceneOpen);
    add("scene_new", "Creates an empty scene", Needs::Project, Write,
        {{"file", Text("Where to save it, e.g. Content/Scenes/Level2.scene.json (needed without the editor)")},
         {"discard", Flag("Editor: throw away unsaved changes of the open scene")}},
        {}, SceneNew);
    add("scene_save", "Editor: saves the open scene. Without the editor every change is saved at once, and `file` makes a copy", Needs::Scene,
        Overwrite, {{"file", Text("Save under this name")}, {"overwrite", Flag("Replace another scene of that name")}}, {}, SceneSave);
    add("scene_set", "Changes renderer or physics settings of the scene (scene_info shows them). Renderer settings need the editor", Needs::Scene,
        Write, {{"renderer", Object("Only what changes")}, {"physics", Object("Only what changes, e.g. {\"gravity\":[0,-9.81,0]}")}}, {}, SceneSet);

    // --- Entities ---
    add("component_list", "The components entities can have, with their fields, defaults and the names choice fields take", Needs::Project, Read,
        {{"component", Text("Only this one")}}, {}, ComponentList);
    add("entity_list", "Entities with id, name, parent, position and component names", Needs::Scene, Read,
        {{"name", Text("Only names containing this text")},
         {"component", Text("Only entities with this component, e.g. light")},
         {"parent", Text("Only direct children of this entity")},
         {"limit", Whole("At most this many (default 100)", 1, 2000)},
         {"offset", Whole("Skip this many", 0, 10000000)}},
        {}, EntityList);
    add("entity_get", "Everything about one entity: components with all fields, parent, children, prefab", Needs::Scene, Read,
        {{"entity", Text(kEntityHelp)}}, {"entity"}, EntityGet);
    add("entity_create", "Creates an entity, with children if wanted. One undo step", Needs::Scene, Write,
        {{"name", Text("Its name")},
         {"kind", Choice("Starting point (default empty). Shapes get a static collider; player is a playable figure (player.view: side, above or isometric for 2D); sprite is a picture (sprite.image, for example a PNG in Content); tile_map is a 2D level (tileMap.image, columns, rows; paint it with tilemap_edit); guard is an enemy that needs aiController.behavior and nav mesh bounds",
                         {"empty", "cube", "sphere", "plane", "capsule", "point_light", "spot_light", "camera", "sprite", "tile_map", "player", "guard"})},
         {"model", Text("glTF model file to place instead of a kind")},
         {"parent", Text("Entity it goes below")},
         {"position", Vector("Position in meters, y up")},
         {"rotationDegrees", Vector("Rotation around x, y, z")},
         {"scale", Vector("Scale")},
         {"components", Object(kComponentsHelp)},
         {"children", List("Entities below it, with the same fields (without parent)", {{"type", "object"}})}},
        {}, EntityCreate);
    add("entity_set", "Changes components of an entity (also its name and transform)", Needs::Scene, Write,
        {{"entity", Text(kEntityHelp)}, {"components", Object(kComponentsHelp)}}, {"entity", "components"}, EntitySet);
    add("tilemap_edit", "Paints tiles of an entity with a tileMap component (a 2D level). Tiles are numbered from 1, row by row from the upper left of the image; 0 is empty. Cells: x to the right, y up. Order: clear, rects, rows. Answers with what is painted",
        Needs::Scene, Write,
        {{"entity", Text(kEntityHelp)},
         {"clear", Flag("Start with an empty map")},
         {"rects", List("Filled rectangles, e.g. {\"x\":0,\"y\":-3,\"width\":40,\"height\":3,\"tile\":2} (x, y: lower left cell)", {{"type", "object"}})},
         {"rows", List("A picture of tile numbers, upper row first, e.g. [[0,1,1],[2,2,2]]; its lower left cell is x, y", {{"type", "array"}, {"items", {{"type", "integer"}}}})},
         {"x", Whole("Of `rows` (default 0)", -32768, 32767)},
         {"y", Whole("Of `rows` (default 0)", -32768, 32767)},
         {"solid", List("Tile numbers that block characters and bodies (replaces the list)", {{"type", "integer"}})}},
        {"entity"}, TileMapEdit);
    add("entity_delete", "Deletes entities with everything below them", Needs::Scene, Overwrite,
        {{"entities", List("Ids or names", {{"type", "string"}})}}, {"entities"}, EntityDelete);
    add("entity_duplicate", "Copies an entity with everything below it", Needs::Scene, Write,
        {{"entity", Text(kEntityHelp)}, {"name", Text("Name of the copy")}, {"position", Vector("Position of the copy")}}, {"entity"},
        EntityDuplicate);
    add("entity_parent", "Moves an entity below another one; it stays where it is in the world", Needs::Scene, Write,
        {{"entity", Text(kEntityHelp)}, {"parent", Text("The new parent; leave it out to make the entity a top-level one")}}, {"entity"},
        EntityParent);

    // --- Prefabs ---
    add("prefab_create", "Saves an entity with its children as a prefab; the entity becomes an instance of it", Needs::Scene, Overwrite,
        {{"entity", Text(kEntityHelp)},
         {"file", Text("Prefab file, e.g. Content/Prefabs/Crate.uprefab")},
         {"overwrite", Flag("Replace an existing prefab")}},
        {"entity", "file"}, PrefabCreate);
    add("prefab_place", "Places an instance of a prefab", Needs::Scene, Write,
        {{"file", Text("Prefab file")},
         {"name", Text("Name of the instance")},
         {"parent", Text("Entity it goes below")},
         {"position", Vector("Position")},
         {"rotationDegrees", Vector("Rotation around x, y, z")},
         {"scale", Vector("Scale")}},
        {"file"}, PrefabPlace);
    add("prefab_edit", "apply: writes the changes of an instance into its prefab. revert: drops them. unlink: makes the instance ordinary entities",
        Needs::Scene, Overwrite,
        {{"entity", Text("An entity of the instance")},
         {"action", Choice("What to do", {"apply", "revert", "unlink"})},
         {"component", Text("revert: only this component of the entity")},
         {"level", Whole("apply: 0 the instance's prefab, higher: the nested prefab the entity comes from", 0, 32)}},
        {"entity", "action"}, PrefabEdit);

    // --- Assets ---
    add("asset_list", "Files below the project's Content folder with their kind and size", Needs::Project, Read,
        {{"folder", Text("Only below this folder")},
         {"kind", Text("Only this kind: scene, prefab, blueprint, model, texture, sound, material, particle_effect, anim_graph, behavior_tree, ...")},
         {"name", Text("Only paths containing this text")},
         {"limit", Whole("At most this many (default 200)", 1, 5000)}},
        {}, AssetList);
    add("asset_read", "Content of a text asset (blueprint, material, effect, scene, ...) as JSON, or the facts about a model", Needs::Project, Read,
        {{"file", Text("File, relative to the project folder")}}, {"file"}, AssetRead);
    add("asset_check", "Finds problems of an asset file: wrong format, broken links, unknown nodes, missing files", Needs::Project, Read,
        {{"file", Text("File, relative to the project folder")}}, {"file"}, AssetCheck);
    add("asset_write",
        "Writes a blueprint, material, material instance or function, particle effect, animation graph, sound cue, physics material, enum, struct "
        "or interface after checking it. asset_example shows the format, node_list the nodes",
        Needs::Project, Overwrite,
        {{"file", Text("File, relative to the project folder; its extension says what it is (.ugraph, .umat, .uparticle, ...)")},
         {"content", Object("The whole content")},
         {"force", Flag("Write it although the check finds errors")}},
        {"file", "content"}, AssetWrite);
    add("asset_import", "Copies a file from anywhere into the project (.gltf with the files it needs)", Needs::Project, Write,
        {{"source", Text("Absolute path of the file")}, {"folder", Text("Target folder (default Content)")}}, {"source"});
    add("asset_example", "A small valid asset of a kind: the format for asset_write", Needs::Project, Read,
        {{"kind", Choice("Kind of asset", {"blueprint", "material", "material_function", "material_instance", "particle_effect", "anim_graph", "behavior_tree",
                                           "sound_cue", "physics_material", "enum", "struct", "interface"})}},
        {"kind"}, AssetExample);
    add("node_list", "The nodes of blueprints or materials with their pins, parameters and defaults, or the boxes of behavior trees with their settings", Needs::Project, Read,
        {{"graph", Choice("Which nodes (default blueprint)", {"blueprint", "material", "behavior"})},
         {"find", Text("Words in the name, category or description; without it only names are listed")},
         {"limit", Whole("At most this many with details (default 25)", 1, 500)}},
        {}, NodeList);
    add("blueprint_edit",
        "Changes a blueprint with a list of operations; if one fails, nothing changes. Answers with the ids of new nodes and the problems that are left. "
        "Operations: {op:add_node, type, as?, param?, defaults?:{pin:value}, function?, x?, y?} | {op:remove_node, node} | {op:move_node, node, x, y} | "
        "{op:set_param, node, param} | {op:set_default, node, pin, value} | {op:connect, from, from_pin, to, to_pin} | "
        "{op:disconnect, node, pin, output:true|false} | {op:add_variable, name, type, value?, exposed?} | {op:remove_variable, name} | "
        "{op:add_function, name, inputs?:[{name,type}], outputs?, pure?} | {op:remove_function, name} | {op:add_event|add_dispatcher, name, params?} | "
        "{op:remove_event|remove_dispatcher, name} | {op:set_parent, parent}. Nodes are named by id, or by the `as` of an add_node in the same call",
        Needs::Project, Write,
        {{"file", Text("Blueprint, e.g. Content/Scripts/Door.ugraph")},
         {"operations", List("The operations in order", {{"type", "object"}})},
         {"create", Flag("Make the file if there is none")}},
        {"file", "operations"}, BlueprintEdit);
    add("test_game", "Plays the saved game in its own window for some frames, then closes it: messages, errors and a picture of the last frame",
        Needs::Project, Write,
        {{"frames", Whole("How many frames (default 120, about 2 seconds)", 1, 100000)},
         {"start", Text("Scene to start with (default: the start scene)")},
         {"timeout", Whole("Seconds after which it is stopped (default 120)", 1, 3600)}},
        {}, TestGame);
    add("package", "Builds the game: a folder that runs without Ungine. An open editor saves everything first", Needs::Project, Overwrite,
        {{"output", Text("Output folder (outside the project's Content)")},
         {"mode", Choice("game (default), patch: only what changed since the game in that folder, dlc: one folder of Content/DLC",
                         {"game", "patch", "dlc"})},
         {"dlc", Text("Name of the DLC folder")}},
        {"output"}, PackageGame);

    // --- Only in the running editor ---
    add("play", "Starts the game in the editor (or resumes it)", Needs::Editor, Write,
        {{"seconds", Number("Wait this long before answering", 0.0, 60.0)},
         {"fromCamera", Flag("The figure starts on the ground below the editor camera (see camera) instead of at its place")}});
    add("pause", "Pauses the running game", Needs::Editor, Write,
        {{"steps", Whole("Then run this many physics steps (1/60 s each)", 1, 600)}});
    add("stop", "Stops the game; the scene is as it was before play", Needs::Editor, Write, {});
    add("screenshot", "Picture of the viewport without icons and handles. While playing: what the player sees", Needs::Editor, Read,
        {{"width", Whole("Width in pixels (default 1024, at most what is on the screen)", 64, 4096)},
         {"window", Flag("The whole editor window with all panels instead")},
         {"file", Text("Also save it here: a .png below Saved/")}});
    add("camera", "Shows or moves the editor's camera", Needs::Editor, Write,
        {{"position", Vector("Where it is")},
         {"lookAt", Vector("Point it looks at")},
         {"focus", Text("Entity to show in full; with position: seen from there")}});
    add("select", "Selects entities in the editor", Needs::Editor, Write, {{"entities", List("Ids or names; empty: none", {{"type", "string"}})}},
        {"entities"});
    add("undo", "Takes back the last changes in the editor", Needs::Editor, Write, {{"steps", Whole("How many (default 1)", 1, 100)}});
    add("redo", "Does undone changes again", Needs::Editor, Write, {{"steps", Whole("How many (default 1)", 1, 100)}});
    add("log", "The latest messages of the editor and the game", Needs::Editor, Read,
        {{"level", Choice("Only this and worse (default info)", {"info", "warning", "error"})},
         {"after", Whole("Only messages after this number (an earlier answer's `last`)", 0, 2000000000)},
         {"limit", Whole("At most this many (default 50)", 1, 500)}});
    add("asset_open", "Opens a blueprint, material, effect or other asset in its window of the editor (scenes: scene_open)", Needs::Editor, Write,
        {{"file", Text("File, relative to the project folder")}}, {"file"});
    add("asset_move", "Moves or renames a file or folder; everything that uses it follows", Needs::Editor, Write,
        {{"file", Text("File or folder")}, {"target", Text("Its new path")}}, {"file", "target"});
    add("asset_delete", "Moves a file or folder to the project's trash (undo brings it back)", Needs::Editor, Overwrite,
        {{"file", Text("File or folder")}}, {"file"});
    add("navigation_bake", "Builds the navigation mesh of the open scene and saves it", Needs::Editor, Write, {});
    add("run_game", "Saves everything and starts the game in its own window", Needs::Editor, Overwrite, {});
    return all;
}

std::string TypeName(const Json& value)
{
    return value.is_string() ? "text" : value.is_boolean() ? "true or false" : value.is_number() ? "a number" : value.is_array() ? "a list" : "an object";
}

void CheckValue(const Json& schema, Json& value, const std::string& name)
{
    const std::string type = schema.value("type", std::string());
    if (value.is_string() && (type == "object" || type == "array")) // some clients pass them as text
        if (Json parsed = Json::parse(value.get_ref<const std::string&>(), nullptr, false); !parsed.is_discarded())
            value = std::move(parsed);
    if (value.is_number() && type == "string") // an id or a name made of digits
        value = value.dump();
    if (value.is_number_float() && type == "integer" && value.get<double>() == std::floor(value.get<double>()) && std::abs(value.get<double>()) < 1e15)
        value = static_cast<std::int64_t>(value.get<double>());
    const bool fits = type == "string" ? value.is_string() : type == "boolean" ? value.is_boolean() : type == "integer" ? value.is_number_integer()
                      : type == "number" ? value.is_number() : type == "array" ? value.is_array() : type == "object" ? value.is_object() : true;
    if (!fits) {
        const char* wanted = type == "string" ? "text" : type == "boolean" ? "true or false" : type == "integer" ? "a whole number"
                             : type == "number" ? "a number" : type == "array" ? "a list" : "an object";
        throw Failure(std::format("'{}' must be {}, not {}", name, wanted, TypeName(value)));
    }
    if (const auto choices = schema.find("enum"); choices != schema.end() && std::ranges::find(*choices, value) == choices->end()) {
        std::string names;
        for (const Json& choice : *choices)
            names += (names.empty() ? "" : ", ") + choice.get<std::string>();
        throw Failure(std::format("'{}' must be one of: {}", name, names));
    }
    if (value.is_number() && schema.contains("minimum") &&
        !(value.get<double>() >= schema["minimum"].get<double>() && value.get<double>() <= schema["maximum"].get<double>()))
        throw Failure(std::format("'{}' must be between {} and {}", name, schema["minimum"].dump(), schema["maximum"].dump()));
    if (value.is_array()) {
        if (schema.contains("minItems") && value.size() != schema["minItems"].get<std::size_t>())
            throw Failure(std::format("'{}' needs {} numbers", name, schema["minItems"].dump()));
        for (std::size_t i = 0; i < value.size(); ++i)
            CheckValue(schema.at("items"), value[i], std::format("{}[{}]", name, i));
    }
}

// The engine stores floats: 1e39 would become infinity.
void CheckNumbers(const Json& value, const std::string& name)
{
    if (value.is_number_float() && !(std::abs(value.get<double>()) <= static_cast<double>(std::numeric_limits<float>::max())))
        throw Failure("a number in '" + name + "' is too large");
    if (value.is_structured())
        for (const Json& item : value)
            CheckNumbers(item, name);
}

} // namespace

const std::vector<Command>& Commands()
{
    static const std::vector<Command> commands = BuildCommands();
    return commands;
}

const Command* FindCommand(std::string_view name)
{
    std::string key(name);
    std::ranges::replace(key, '-', '_');
    const auto it = std::ranges::find(Commands(), key, &Command::name);
    return it != Commands().end() ? &*it : nullptr;
}

void CheckArguments(const Command& command, Json& arguments)
{
    if (arguments.is_null())
        arguments = Json::object();
    if (!arguments.is_object())
        throw Failure("the arguments must be an object");
    const Json& properties = command.parameters.at("properties");
    for (auto it = arguments.begin(); it != arguments.end();) {
        const auto schema = properties.find(it.key());
        if (schema == properties.end()) {
            std::string names;
            for (auto p = properties.begin(); p != properties.end(); ++p)
                names += (names.empty() ? "" : ", ") + p.key();
            throw Failure(std::format("{} has no argument '{}' (there are: {})", command.name, it.key(), names));
        }
        if (it->is_null()) { // left out
            it = arguments.erase(it);
            continue;
        }
        CheckValue(*schema, *it, it.key());
        CheckNumbers(*it, it.key());
        ++it;
    }
    if (const auto required = command.parameters.find("required"); required != command.parameters.end())
        for (const Json& name : *required)
            if (!arguments.contains(name.get_ref<const std::string&>()))
                throw Failure(std::format("{} needs '{}'", command.name, name.get<std::string>()));
}

Reply Run(Host& host, std::string_view name, Json arguments)
{
    const Command* command = FindCommand(name);
    if (!command)
        throw Failure("there is no command '" + std::string(name) + "'");
    CheckArguments(*command, arguments);
    if (command->name == "status")
        return {host.Status()};
    if (command->needs == Needs::Nothing)
        throw Failure("'" + command->name + "' is not a command for the editor");
    if (command->needs == Needs::Scene) {
        if (const std::string scene = arguments.value("scene", std::string()); !scene.empty())
            host.SelectScene(scene);
    }
    Reply reply = command->run ? command->run(host, arguments) : host.EditorCommand(command->name, arguments);
    host.Finish();
    return reply;
}

void RequireApplied(const Json& patch, const Json& result, const std::string& path)
{
    if (patch.is_array() && result.is_array() && patch.size() == result.size()) {
        for (std::size_t i = 0; i < patch.size(); ++i)
            RequireApplied(patch[i], result[i], std::format("{}[{}]", path, i));
        return;
    }
    if (!patch.is_object()) {
        const bool same = patch.is_number() && result.is_number()
                              ? std::abs(patch.get<double>() - result.get<double>()) <= 1e-4 * std::max(1.0, std::abs(patch.get<double>()))
                              : patch == result;
        if (!same)
            throw Failure(std::format("'{}' cannot be {} (it stays {})", path, patch.dump(), result.dump()));
        return;
    }
    if (!result.is_object())
        throw Failure(std::format("'{}' must be {}", path, TypeName(result)));
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        const std::string name  = path.empty() ? it.key() : path + "." + it.key();
        const auto        found = result.find(it.key());
        if (it->is_null())
            continue; // back to the default
        if (found == result.end()) {
            std::string names;
            for (auto r = result.begin(); r != result.end(); ++r)
                names += (names.empty() ? "" : ", ") + r.key();
            throw Failure(std::format("there is no setting '{}' (there are: {})", name, names));
        }
        RequireApplied(*it, *found, name);
    }
}

void ApplyPatch(Json& target, const Json& patch) { target.merge_patch(patch); }

} // namespace Engine::Automation
