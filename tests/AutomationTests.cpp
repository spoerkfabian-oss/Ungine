// The commands for programs outside the editor: on project files, over the socket and as MCP tools.
#include "Test.h"

#include "Automation/Book.h"
#include "Automation/Commands.h"
#include "Automation/FileHost.h"
#include "Automation/Mcp.h"
#include "Automation/Remote.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptRegistry.h"

#include <atomic>
#include <cmath>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>

using namespace Engine;
using namespace std::chrono_literals;
using Automation::Json;
namespace fs = std::filesystem;

namespace {

constexpr const char* kMain = "Content/Scenes/Main.scene.json";

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// A project made from a template, worked on through a router that sees no editor of this computer.
struct Workspace {
    fs::path                          folder;
    std::optional<Automation::Router> router;

    explicit Workspace(const char* name, const char* wanted = "Blank") : folder(fs::temp_directory_path() / "ungine_tests" / name)
    {
        std::error_code ec;
        fs::remove_all(folder, ec);
        fs::create_directories(folder);
        folder = fs::canonical(folder);
        for (const ProjectTemplate& t : ProjectTemplates())
            if (t.id == wanted) {
                std::string error;
                if (!Project::Create(folder, "Game", t, &error))
                    throw std::runtime_error(error);
            }
        router.emplace(Options());
    }
    [[nodiscard]] Automation::Router::Options Options() const
    {
        return {.project = File("Game.ungineproj"), .scene = {}, .sessions = folder / "editors", .workingDirectory = folder};
    }
    [[nodiscard]] fs::path File(const char* path) const { return folder / "Game" / path; }
    [[nodiscard]] std::string Text(const char* path) const { return Vfs::ReadText(File(path)).value_or(""); }

    Json Run(const char* command, const Json& arguments = Json::object()) { return router->Run(command, arguments); }
    // Why a command is refused; empty when it is not.
    std::string Refused(const char* command, const Json& arguments = Json::object())
    {
        try {
            (void)Run(command, arguments);
            return {};
        } catch (const std::exception& e) {
            return e.what();
        }
    }
};

struct LoadedScene {
    Scene scene;
    explicit LoadedScene(const fs::path& file) { (void)LoadSceneFile(file, scene, nullptr); }
    [[nodiscard]] Entity Find(const Json& id) const { return scene.FindByUuid(std::stoull(id.get<std::string>())); }
    template <class T>
    [[nodiscard]] const T& Get(const Json& id) const
    {
        return scene.GetRegistry().Get<T>(Find(id));
    }
};

} // namespace

TEST_CASE(Automation_CommandTable)
{
    std::set<std::string> names;
    const std::regex      allowed("[a-z][a-z_]{1,40}");
    for (const Automation::Command& c : Automation::Commands()) {
        CHECK(names.insert(c.name).second && std::regex_match(c.name, allowed));
        CHECK(!c.summary.empty() && c.parameters["type"] == "object" && c.parameters["additionalProperties"] == false);
        for (const auto& [name, schema] : c.parameters["properties"].items())
            CHECK(!schema.value("description", std::string()).empty() && schema.contains("type"));
        for (const Json& required : c.parameters.value("required", Json::array()))
            CHECK(c.parameters["properties"].contains(required.get<std::string>()));
        CHECK(!(c.readOnly && c.destructive));
    }
    CHECK(Automation::FindCommand("entity-list") == Automation::FindCommand("entity_list"));
    CHECK(Automation::FindCommand("nothing") == nullptr);
}

TEST_CASE(Automation_ArgumentsAreChecked)
{
    const auto check = [](const char* command, Json arguments) -> std::string {
        try {
            Automation::CheckArguments(*Automation::FindCommand(command), arguments);
            return "ok " + arguments.dump();
        } catch (const Automation::Failure& e) {
            return e.what();
        }
    };
    CHECK(Has(check("entity_get", Json::object()), "needs 'entity'"));
    CHECK(Has(check("entity_get", {{"entity", nullptr}}), "needs 'entity'"));
    CHECK(Has(check("entity_get", {{"entity", "A"}, {"entitty", 1}}), "'entitty'"));
    CHECK(Has(check("entity_get", {{"entity", true}}), "must be text"));
    CHECK(Has(check("entity_get", Json::array()), "must be an object"));
    CHECK(Has(check("entity_create", {{"kind", "cone"}}), "one of"));
    CHECK(Has(check("entity_create", {{"position", {1, 2}}}), "3 numbers"));
    CHECK(Has(check("entity_create", {{"position", {1, 2, "x"}}}), "position[2]"));
    CHECK(Has(check("entity_list", {{"limit", 0}}), "between"));
    CHECK(Has(check("entity_list", {{"limit", 1.5}}), "whole number"));
    // What clients often get wrong but is clear: numbers as ids, objects and lists as text, 5.0.
    CHECK(check("entity_get", {{"entity", 18446744073709551615u}}) == R"(ok {"entity":"18446744073709551615"})");
    CHECK(check("entity_set", {{"entity", "A"}, {"components", "{\"light\":{}}"}}) == R"(ok {"components":{"light":{}},"entity":"A"})");
    CHECK(check("entity_create", {{"position", "[1,2,3]"}}) == R"(ok {"position":[1,2,3]})");
    CHECK(check("entity_list", {{"limit", 5.0}}) == R"(ok {"limit":5})");
}

TEST_CASE(Automation_EntitiesOnFiles)
{
    Workspace  w("automation_entities");
    const int  before = w.Run("entity_list")["total"];
    const Json crate  = w.Run("entity_create", {{"name", "Crate"},
                                                {"kind", "cube"},
                                                {"position", {1, 2, 3}},
                                                {"rotationDegrees", {0, 90, 0}},
                                                {"components", {{"rigidBody", {{"type", "dynamic"}, {"mass", 4}}}}},
                                                {"children", {{{"name", "Lamp"}, {"kind", "spot_light"}}}}});
    // The answer names what it was about, not every field.
    CHECK(crate["components"].size() == 2 && crate["components"].contains("transform") && crate["children"].size() == 1);
    const Json id = crate["id"], lamp = crate["children"][0]["id"];
    CHECK(id.is_string());
    {
        const LoadedScene s(w.File(kMain));
        CHECK(s.Find(id) != NullEntity && s.Find(lamp) != NullEntity);
        CHECK(s.Get<RigidBody>(id).type == BodyType::Dynamic && s.Get<RigidBody>(id).mass == 4.0f);
        CHECK(s.Get<Collider>(id).shape == ColliderShape::Box && s.scene.GetRegistry().Has<MeshRenderer>(s.Find(id)));
        CHECK(std::abs(s.scene.GetTransform(s.Find(id)).rotation.y - 0.70710678f) < 1e-4f);
        CHECK(s.Get<Hierarchy>(lamp).parent == s.Find(id));
    }

    // Fields left out stay, null removes.
    (void)w.Run("entity_set", {{"entity", "Crate"}, {"components", {{"name", "Box"}, {"collider", {{"friction", 0.25}}}, {"rigidBody", nullptr}}}});
    const Json box = w.Run("entity_get", {{"entity", id}});
    CHECK(box["name"] == "Box" && box["components"]["collider"]["friction"] == 0.25 && box["components"]["collider"]["halfExtents"][0] == 0.5);
    CHECK(!box["components"].contains("rigidBody") && box["components"]["transform"]["rotationDegrees"][1] == 90.0);

    // Rotations read as they were written, also beyond a quarter turn.
    for (const Json& degrees : {Json{0, 180, 0}, Json{0, -135, 0}, Json{30, 120, 0}, Json{-90, 0, 0}, Json{0, 0, 180}}) {
        const Json shown = w.Run("entity_set", {{"entity", id}, {"components", {{"transform", {{"rotationDegrees", degrees}}}}}})["components"]["transform"]["rotationDegrees"];
        for (int axis = 0; axis < 3; ++axis)
            CHECK(std::abs(shown[axis].get<double>() - degrees[axis].get<double>()) < 0.05);
    }

    // Names, paths of names, ids.
    const Json twin = w.Run("entity_create", {{"name", "Lamp"}, {"position", {5, 0, 0}}});
    CHECK(Has(w.Refused("entity_get", {{"entity", "Lamp"}}), twin["id"].get<std::string>().c_str()));
    CHECK(w.Run("entity_get", {{"entity", "Box/Lamp"}})["id"] == lamp);
    CHECK(w.Run("entity_list", {{"component", "light"}, {"parent", "Box"}})["total"] == 1);

    // Below another entity, at the same place; references to entities are ids as text.
    (void)w.Run("entity_parent", {{"entity", twin["id"]}, {"parent", "Box"}});
    {
        LoadedScene s(w.File(kMain));
        s.scene.UpdateTransforms();
        CHECK(glm::length(glm::vec3(s.Get<WorldTransform>(twin["id"]).matrix[3]) - glm::vec3(5.0f, 0.0f, 0.0f)) < 1e-4f);
    }
    CHECK(Has(w.Refused("entity_parent", {{"entity", "Box"}, {"parent", twin["id"]}}), "below itself"));
    const Json joint = w.Run("entity_set", {{"entity", twin["id"]}, {"components", {{"joint", {{"type", "hinge"}, {"connectedBody", "Box"}}}}}});
    CHECK(joint["components"]["joint"]["connectedBody"] == id);

    const Json copy = w.Run("entity_duplicate", {{"entity", "Box"}, {"name", "Copy"}, {"position", {9, 9, 9}}});
    CHECK(copy["id"] != id && copy["children"].size() == 2 && copy["components"]["transform"]["position"][0] == 9.0);
    // With everything below; naming a child as well changes nothing.
    CHECK(w.Run("entity_delete", {{"entities", {"Copy", "Box", lamp}}})["deleted"].size() == 2);
    CHECK(w.Run("entity_list")["total"] == before);
}

TEST_CASE(Automation_TileMaps)
{
    Workspace w("automation_tiles");
    CHECK(Has(w.Refused("tilemap_edit", {{"entity", w.Run("entity_create", {{"name", "Rock"}})["id"]}}), "no tileMap"));
    (void)w.Run("entity_create", {{"name", "Level"}, {"kind", "tile_map"}, {"components", {{"tileMap", {{"columns", 4}, {"rows", 2}}}}}});
    const Json painted = w.Run("tilemap_edit", {{"entity", "Level"},
                                                {"rects", {{{"x", -5}, {"y", -2}, {"width", 20}, {"height", 2}, {"tile", 1}}}},
                                                {"rows", {{0, 3}, {4, 8}}},
                                                {"y", 0},
                                                {"solid", {8, 1, 1}}});
    CHECK(painted["painted"] == 43 && painted["solid"] == Json({1, 8}));
    CHECK(painted["cells"] == Json({{"x", -5}, {"y", -2}, {"width", 20}, {"height", 4}}));
    {
        LoadedScene s(w.File(kMain));
        s.scene.GetRegistry().ViewOf<TileMap>().Each([](Entity, TileMap& map) {
            CHECK(map.tiles.Get({0, 0}) == 4 && map.tiles.Get({1, 1}) == 3 && map.tiles.Get({0, 1}) == 0 && map.tiles.Get({-5, -2}) == 1);
        });
    }
    // Refused as a whole.
    CHECK(Has(w.Refused("tilemap_edit", {{"entity", "Level"}, {"clear", true}, {"rows", {{9}}}}), "from 0 to 8"));
    CHECK(Has(w.Refused("tilemap_edit", {{"entity", "Level"}, {"solid", {0}}}), "from 1 to 8"));
    CHECK(Has(w.Refused("tilemap_edit", {{"entity", "Level"}, {"rects", {{{"x", 0}, {"y", 0}}}}}), "needs 'tile'"));
    CHECK(Has(w.Refused("tilemap_edit", {{"entity", "Level"}, {"rects", {{{"x", 0}, {"y", 0}, {"tile", 1}, {"width", 60000}, {"height", 60000}}}}}), "at most"));
    CHECK(w.Run("tilemap_edit", {{"entity", "Level"}})["painted"] == 43);
}

TEST_CASE(Automation_RefusedChangesLeaveTheFileAlone)
{
    Workspace w("automation_refused");
    (void)w.Run("entity_create", {{"name", "A"}});
    const std::string before = w.Text(kMain);
    const auto        create = [&](Json components) { return w.Refused("entity_create", {{"name", "X"}, {"components", std::move(components)}}); };
    CHECK(Has(create({{"collider", {{"shape", "blob"}}}}), "blob"));
    CHECK(Has(create({{"collider", {{"radius", "big"}}}}), "radius"));
    CHECK(Has(create({{"collider", {{"raduis", 1}}}}), "raduis"));
    CHECK(Has(create({{"colider", Json::object()}}), "colider"));
    CHECK(Has(create({{"light", "bright"}}), "light"));
    CHECK(!create({{"mesh", {{"model", {{"primitive", {{"shape", "cone"}}}}}}}}).empty());
    CHECK(!create({{"mesh", {{"model", {{"file", "Content/None.glb"}}}}}}).empty());
    CHECK(!create({{"joint", {{"connectedBody", "Nobody"}}}}).empty());
    // A child that fails takes the whole tree with it.
    CHECK(!w.Refused("entity_create", {{"name", "P"}, {"children", {{{"name", "C"}, {"components", {{"nope", 1}}}}}}}).empty());
    CHECK(Has(w.Refused("entity_create", {{"children", {{{"parent", "A"}}}}}), "'parent'"));
    CHECK(Has(w.Refused("entity_set", {{"entity", "None"}, {"components", Json::object()}}), "None"));
    CHECK(Has(w.Refused("entity_list", {{"scene", "../x.scene.json"}}), "outside"));
    CHECK(!w.Refused("asset_write", {{"file", kMain}, {"content", Json::object()}}).empty());
    CHECK(Has(w.Refused("play"), "editor"));
    CHECK(Has(w.Refused("scene_set", {{"physics", {{"gravty", 1}}}}), "gravty"));
    CHECK(Has(w.Refused("scene_set", {{"physics", {{"gravity", {0, -1e39, 0}}}}}), "too large")); // infinite as a float
    CHECK(!w.Refused("scene_set", {{"physics", {{"gravity", {0, -1}}}}}).empty());
    CHECK(Has(w.Refused("entity_duplicate", {{"entity", "A"}, {"position", {1e39, 0, 0}}}), "too large"));
    CHECK(w.Text(kMain) == before);
    for (const fs::directory_entry& e : fs::directory_iterator(w.File("Content/Scenes"))) // no temporary files left
        CHECK(e.path().filename() == "Main.scene.json");
}

TEST_CASE(Automation_TemplatesSurviveARoundTrip)
{
    for (const char* name : {"Blank", "Basic", "Physics"}) {
        Workspace  w((std::string("automation_template_") + name).c_str(), name);
        const Json written = Json::parse(w.Text(kMain)); // by hand: saving adds the defaults
        (void)w.Run("scene_save");
        const Json before = Json::parse(w.Text(kMain));
        for (const auto& [section, content] : written.items()) // what the editor keeps there (renderer, camera)
            CHECK(section == "entities" || section == "version" || before[section] == content);
        const Json made   = w.Run("entity_create", {{"name", "Temporary"}});
        (void)w.Run("entity_delete", {{"entities", {made["id"]}}});
        CHECK(Json::parse(w.Text(kMain)) == before);
        // Every entity can be set to what is shown.
        const Json entities = w.Run("entity_list")["entities"];
        for (const Json& e : entities) {
            const Json        shown   = w.Run("entity_get", {{"entity", e["id"]}});
            const std::string refused = w.Refused("entity_set", {{"entity", e["id"]}, {"components", shown["components"]}});
            CHECK(refused.empty());
            if (!refused.empty())
                std::fprintf(stderr, "%s: %s: %s\n", name, e["name"].dump().c_str(), refused.c_str());
            const Json again = w.Run("entity_get", {{"entity", e["id"]}});
            CHECK(again == shown);
            if (again != shown)
                std::fprintf(stderr, "%s\n%s\n", shown.dump().c_str(), again.dump().c_str());
        }
        const Json files = w.Run("asset_list", {{"limit", 5000}})["assets"];
        for (const Json& file : files) {
            const std::string kind = file["kind"];
            if (kind != "blueprint" && kind != "material" && kind != "particle_effect" && kind != "scene" && kind != "anim_graph" && kind != "behavior_tree")
                continue;
            const Json check = w.Run("asset_check", {{"file", file["file"]}});
            CHECK(check["ok"] == true);
            if (check["ok"] != true)
                std::fprintf(stderr, "%s: %s\n", name, check.dump().c_str());
        }
    }
}

// A component the scene files know but component_list does not would be invisible to every client.
TEST_CASE(Automation_ComponentListIsComplete)
{
    std::ifstream     in(PathFromUtf8(ENGINE_TEST_SOURCE_DIR) / "engine/src/Scene/SceneSerializer.cpp"); // text: CRLF on Windows
    const std::string source{std::istreambuf_iterator<char>(in), {}};
    const std::size_t start = source.find("json EntityToJson(const Registry& r, Entity e, ModelRefs& models)\n{");
    CHECK(start != std::string::npos);
    if (start == std::string::npos)
        return;
    const std::string     body = source.substr(start, source.find("\n}\n", start) - start);
    std::set<std::string> written, listed;
    const std::regex      key("\\bj\\[\"([A-Za-z]+)\"\\]");
    for (std::sregex_iterator it(body.begin(), body.end(), key), end; it != end; ++it)
        written.insert((*it)[1]);
    for (const char* internal : {"uuid", "name", "prefabInstance", "prefabLink", "constructionOwned", "modelInstance", "modelNode", "ragdollBone"}) // kept by the engine
        written.erase(internal);
    Workspace  w("automation_components");
    const Json all = w.Run("component_list");
    for (const auto& [name, fields] : all["components"].items())
        listed.insert(name);
    CHECK(listed.erase("transform") == 1);
    listed.erase("name");
    for (const std::string& name : written)
        if (!listed.contains(name))
            std::fprintf(stderr, "not listed: %s\n", name.c_str());
    for (const std::string& name : listed)
        if (!written.contains(name))
            std::fprintf(stderr, "not written: %s\n", name.c_str());
    CHECK(!written.empty() && written == listed);
    CHECK(Has(w.Refused("component_list", {{"component", "nope"}}), "nope"));
    CHECK(w.Run("component_list", {{"component", "light"}})["components"].size() == 1);
}

TEST_CASE(Automation_ScenesAndProjectSettings)
{
    Workspace w("automation_scenes");
    CHECK(w.Run("scene_new", {{"file", "Content/Scenes/Two"}})["scene"] == "Content/Scenes/Two.scene.json");
    CHECK(Has(w.Refused("scene_new", {{"file", "Content/Scenes/Two"}}), "exists"));
    (void)w.Run("entity_create", {{"name", "OnlyInTwo"}}); // the new scene is the one in use now
    CHECK(w.Run("entity_list", {{"name", "OnlyInTwo"}})["total"] == 1);
    CHECK(w.Run("entity_list", {{"name", "OnlyInTwo"}, {"scene", kMain}})["total"] == 0);
    CHECK(w.Run("status")["scene"] == "Content/Scenes/Two.scene.json");
    CHECK(w.Run("scene_open", {{"file", kMain}})["file"] == kMain);

    (void)w.Run("scene_set", {{"physics", {{"gravity", {0, -3, 0}}}}});
    CHECK(w.Run("scene_info")["settings"]["physics"]["gravity"][1] == -3.0);
    CHECK(Has(w.Refused("scene_set", {{"renderer", {{"post", Json::object()}}}}), "editor"));

    (void)w.Run("project_set", {{"settings", {{"startScene", "Content/Scenes/Two.scene.json"}}}});
    CHECK(w.Run("project_info").dump().find("Two.scene.json") != std::string::npos);
    CHECK(Project::Load(w.File("Game.ungineproj"))->settings.startScene == "Content/Scenes/Two.scene.json");
    const std::string before = w.Text("Game.ungineproj");
    CHECK(Has(w.Refused("project_set", {{"settings", {{"startSceen", "x"}}}}), "startSceen"));
    CHECK(!w.Refused("project_set", {{"settings", {{"input", {{"actions", {{{"name", "Jump"}, {"kyes", {"Space"}}}}}}}}}}).empty()); // inside a list
    CHECK(w.Text("Game.ungineproj") == before);
    (void)w.Run("project_set", {{"settings", {{"input", {{"actions", {{{"name", "Jump"}, {"keys", {"Space"}}}}}}}}}});
    CHECK(Project::Load(w.File("Game.ungineproj"))->settings.input.actions.size() == 1);

    // Another scene is not overwritten by accident.
    const std::string two = w.Text("Content/Scenes/Two.scene.json");
    CHECK(Has(w.Refused("scene_save", {{"scene", kMain}, {"file", "Content/Scenes/Two"}}), "exists"));
    CHECK(w.Text("Content/Scenes/Two.scene.json") == two);
    CHECK(w.Run("scene_save", {{"scene", kMain}, {"file", "Content/Scenes/Two"}, {"overwrite", true}})["saved"] == "Content/Scenes/Two.scene.json");
    CHECK(w.Text("Content/Scenes/Two.scene.json") != two);
}

// Variables of the project's own struct types survive changes to other entities.
TEST_CASE(Automation_StructVariablesAreKept)
{
    Workspace   w("automation_structs");
    const char* blueprint = "Content/Scripts/Bag.ugraph";
    (void)w.Run("asset_write", {{"file", "Content/Types/Item.ustruct"}, {"content", w.Run("asset_example", {{"kind", "struct"}})["content"]}});
    (void)w.Run("blueprint_edit", {{"file", blueprint},
                                   {"create", true},
                                   {"operations", {{{"op", "add_variable"}, {"name", "First"}, {"type", "struct:Item"}, {"exposed", true}}}}});
    const Json made = w.Run("entity_create", {{"name", "Bag"},
                                              {"components", {{"script", {{"graph", blueprint},
                                                                          {"variables", {{"First", {{"type", "struct:Item"}, {"value", {{"Count", 7}}}}}}}}}}}});
    CHECK(made["components"]["script"]["variables"]["First"]["value"]["Count"] == 7);
    ScriptRegistry::Clear(); // a new program
    (void)w.Run("entity_create", {{"name", "Other"}});
    const Json bag = w.Run("entity_get", {{"entity", "Bag"}});
    CHECK(bag["components"]["script"]["variables"]["First"]["value"].value("Count", 0) == 7);
    ScriptRegistry::Clear();
}

TEST_CASE(Automation_AssetExamplesAreValid)
{
    Workspace  w("automation_examples");
    const Json kinds = Automation::FindCommand("asset_example")->parameters["properties"]["kind"]["enum"];
    for (const Json& kind : kinds) {
        const Json        example = w.Run("asset_example", {{"kind", kind}});
        const std::string file    = example["file"];
        const Json        written = w.Run("asset_write", {{"file", file}, {"content", example["content"]}});
        const Json        check   = w.Run("asset_check", {{"file", file}});
        CHECK(check["ok"] == true); // (warnings: its clips and sounds do not exist)
        if (check["ok"] != true)
            std::fprintf(stderr, "%s: %s\n%s\n", kind.dump().c_str(), check.dump().c_str(), written.dump().c_str());
        CHECK(w.Run("asset_read", {{"file", file}})["content"] == example["content"]);
    }
    const Json enumeration = w.Run("asset_example", {{"kind", "enum"}});
    const std::string before = w.Text(enumeration["file"].get<std::string>().c_str());
    CHECK(!w.Refused("asset_write", {{"file", enumeration["file"]}, {"content", {{"values", 5}}}}).empty());
    CHECK(w.Text(enumeration["file"].get<std::string>().c_str()) == before);
    CHECK(!w.Refused("asset_write", {{"file", "Game.ungineproj"}, {"content", Json::object()}}).empty());
    CHECK(Has(w.Refused("asset_write", {{"file", "../x.uenum"}, {"content", enumeration["content"]}}), "outside"));
}

// An enemy from outside: behavior file, entity, what is wrong with a behavior.
TEST_CASE(Automation_BehaviorTreesAndGuards)
{
    Workspace   w("automation_behavior");
    const char* file    = "Content/AI/Guard.ubt";
    Json        content = w.Run("asset_example", {{"kind", "behavior_tree"}})["content"];
    CHECK(w.Run("asset_write", {{"file", file}, {"content", content}})["problems"].empty());
    (void)w.Run("entity_create", {{"name", "Guard"}, {"kind", "guard"}, {"components", {{"aiController", {{"behavior", file}, {"sightRange", 9}}}}}});
    const Json guard = w.Run("entity_get", {{"entity", "Guard"}});
    CHECK(guard["components"]["aiController"]["behavior"] == file && guard["components"]["aiController"]["sightRange"] == 9.0);
    (void)w.Run("entity_create", {{"name", "Hero"}, {"kind", "player"}});
    const Json hero = w.Run("entity_get", {{"entity", "Hero"}})["components"];
    CHECK(hero.contains("player") && hero["character"]["rotation"] == "movement" && !hero.contains("navAgent"));
    CHECK(guard["components"]["character"]["rotation"] == "movement");
    CHECK(guard["components"].contains("navAgent") && !guard["components"].contains("player") && guard["children"].size() == 2);
    CHECK(Has(w.Refused("entity_set", {{"entity", "Guard"}, {"components", {{"aiController", {{"sightRnage", 9}}}}}}), "sightRnage"));

    const Json boxes = w.Run("node_list", {{"graph", "behavior"}, {"find", "chase"}});
    CHECK(boxes["total"].get<int>() >= 1 && boxes["nodes"][0]["type"] == "chase" && !boxes["nodes"][0]["settings"].empty());

    // An unknown box is an error with the reason, an unreachable one a warning that names it.
    content["root"]["children"].push_back({{"type", "dance"}});
    const std::string before = w.Text(file);
    CHECK(Has(w.Refused("asset_write", {{"file", file}, {"content", content}}), "dance"));
    CHECK(w.Text(file) == before);
    content["root"]["children"].back() = {{"id", 77}, {"type", "wait"}};
    const Json written = w.Run("asset_write", {{"file", file}, {"content", content}});
    CHECK(written["problems"].size() == 1 && written["problems"][0]["severity"] == "warning" && written["problems"][0].contains("node"));
}

TEST_CASE(Automation_BlueprintEdit)
{
    Workspace   w("automation_blueprint");
    const char* file       = "Content/Scripts/Spin.ugraph";
    const Json  operations = {{{"op", "add_variable"}, {"name", "Speed"}, {"type", "float"}, {"value", 2.5}, {"exposed", true}},
                              {{"op", "add_node"}, {"type", "Event.BeginPlay"}, {"as", "begin"}},
                              {{"op", "add_node"}, {"type", "Debug.Print"}, {"as", "print"}, {"defaults", {{"Text", "Hello"}}}},
                              {{"op", "connect"}, {"from", "begin"}, {"from_pin", "Out"}, {"to", "print"}, {"to_pin", "In"}}};
    CHECK(Has(w.Refused("blueprint_edit", {{"file", file}, {"operations", operations}}), "create"));
    const Json made = w.Run("blueprint_edit", {{"file", file}, {"create", true}, {"operations", operations}});
    CHECK(made["newNodes"].size() == 2 && made["problems"].empty());
    const Json content = w.Run("asset_read", {{"file", file}})["content"];
    CHECK(content["nodes"].size() == 2 && content["links"].size() == 1 && content["variables"][0]["value"] == 2.5);

    // One wrong operation: nothing of the list happens.
    const std::string before = w.Text(file);
    const Json        wrong  = {{{"op", "add_variable"}, {"name", "Other"}, {"type", "int"}},
                                {{"op", "set_default"}, {"node", made["newNodes"]["print"]}, {"pin", "Text"}, {"value", 5}}};
    CHECK(Has(w.Refused("blueprint_edit", {{"file", file}, {"operations", wrong}}), "operation 1"));
    CHECK(Has(w.Refused("blueprint_edit", {{"file", file}, {"operations", {{{"op", "add_node"}, {"type", "BeginPlay"}}}}}), "Event.BeginPlay"));
    CHECK(Has(w.Refused("blueprint_edit", {{"file", file}, {"operations", {{{"op", "explode"}}}}}), "explode"));
    CHECK(w.Text(file) == before);

    // Functions get their entry node; what is removed is gone with its links.
    const Json more = w.Run("blueprint_edit", {{"file", file},
                                               {"operations",
                                                {{{"op", "add_function"}, {"name", "Double"}, {"inputs", {{{"name", "X"}, {"type", "float"}}}},
                                                  {"outputs", {{{"name", "Y"}, {"type", "float"}}}}},
                                                 {{"op", "remove_node"}, {"node", made["newNodes"]["print"]}},
                                                 {{"op", "remove_variable"}, {"name", "Speed"}}}}});
    CHECK(!more["newNodes"].empty());
    const Json after = w.Run("asset_read", {{"file", file}})["content"];
    for (const Json& link : after["links"]) // (the function's own nodes are connected)
        CHECK(link["from"][0] != made["newNodes"]["begin"]);
    CHECK(after.value("variables", Json::array()).empty() && after["functions"].size() == 1);

    // On an entity, with a value for its exposed variable.
    (void)w.Run("blueprint_edit", {{"file", file}, {"operations", {operations[0]}}});
    const Json entity = w.Run("entity_create", {{"name", "Spinner"}, {"components", {{"script", {{"graph", file}, {"variables", {{"Speed", {{"type", "float"}, {"value", 9}}}}}}}}}});
    CHECK(entity["components"]["script"]["graph"] == file && entity["components"]["script"]["variables"]["Speed"]["value"] == 9.0);
    CHECK(w.Run("node_list", {{"find", "print"}})["total"].get<int>() >= 1);
    CHECK(!w.Run("node_list", {{"graph", "material"}})["nodes"].empty());
}

TEST_CASE(Automation_PrefabsAndModels)
{
    Workspace w("automation_prefabs");
    (void)w.Run("entity_create", {{"name", "Lamp"}, {"children", {{{"name", "Bulb"}, {"kind", "point_light"}}}}});
    CHECK(w.Run("prefab_create", {{"entity", "Lamp"}, {"file", "Content/Prefabs/Lamp"}})["prefab"] == "Content/Prefabs/Lamp.uprefab");
    CHECK(Has(w.Refused("prefab_create", {{"entity", "Lamp"}, {"file", "Content/Prefabs/Lamp"}}), "exists"));
    const Json second = w.Run("prefab_place", {{"file", "Content/Prefabs/Lamp.uprefab"}, {"name", "Second"}, {"position", {4, 0, 0}}});
    CHECK(second["prefab"]["file"] == "Content/Prefabs/Lamp.uprefab" && second["children"].size() == 1);
    const Json bulb = second["children"][0]["id"];
    CHECK(w.Run("entity_set", {{"entity", bulb}, {"components", {{"light", {{"intensity", 3}}}}}})["prefab"]["changed"] == Json::array({"light"}));
    const auto intensity = [&](const char* entity) { return w.Run("entity_get", {{"entity", entity}})["components"]["light"]["intensity"].get<double>(); };
    CHECK(intensity("Second/Bulb") == 3.0 && intensity("Lamp/Bulb") == 20.0); // the same entity after every save
    (void)w.Run("prefab_edit", {{"entity", "Second/Bulb"}, {"action", "apply"}});
    CHECK(intensity("Lamp/Bulb") == 3.0);
    (void)w.Run("prefab_edit", {{"entity", "Second"}, {"action", "unlink"}});
    CHECK(!w.Run("entity_get", {{"entity", "Second"}}).contains("prefab"));
    CHECK(Has(w.Refused("prefab_edit", {{"entity", "Second"}, {"action", "revert"}}), "not part of a prefab"));

    // Models: imported with the files they need, placed with their entities.
    const fs::path assets = PathFromUtf8(ENGINE_ASSET_DIR) / "models";
    const Json     box    = w.Run("asset_import", {{"source", PathToUtf8(assets / "BoxTextured.glb")}, {"folder", "Content/Models"}});
    CHECK(box["file"] == "Content/Models/BoxTextured.glb" && box["kind"] == "model");
    CHECK(Has(w.Refused("asset_import", {{"source", PathToUtf8(assets / "BoxTextured.glb")}, {"folder", "Content/Models"}}), "exists"));
    CHECK(!w.Refused("asset_import", {{"source", "relative.glb"}}).empty());
    CHECK(Has(w.Refused("asset_import", {{"source", PathToUtf8(assets / "BoxTextured.glb")}, {"folder", "Saved"}}), "Content"));
    const Json placed = w.Run("entity_create", {{"model", "Content/Models/BoxTextured.glb"}, {"name", "Placed"}, {"position", {0, 1, 0}}});
    CHECK(placed["name"] == "Placed" && placed["components"]["transform"]["position"][1] == 1.0);
    CHECK(w.Run("entity_list", {{"component", "mesh"}, {"limit", 2000}})["total"].get<int>() >= 1);
    CHECK(Has(w.Text(kMain), "BoxTextured.glb"));
    CHECK(w.Run("asset_read", {{"file", "Content/Models/BoxTextured.glb"}}).dump().find("triangles") != std::string::npos);

    // A .gltf comes with its files (names in URI encoding) or not at all.
    const fs::path source = w.folder / "source";
    fs::create_directories(source / "tex tures");
    Json gltf = {{"asset", {{"version", "2.0"}}}, {"images", {{{"uri", "tex%20tures/a.png"}}}}, {"buffers", {{{"uri", "data:application/octet-stream;base64,AAAA"}, {"byteLength", 3}}}}};
    std::ofstream(source / "Thing.gltf") << gltf.dump();
    CHECK(Has(w.Refused("asset_import", {{"source", PathToUtf8(source / "Thing.gltf")}}), "tex%20tures"));
    CHECK(!fs::exists(w.File("Content/Thing")));
    std::ofstream(source / "tex tures" / "a.png") << "x";
    CHECK(w.Run("asset_import", {{"source", PathToUtf8(source / "Thing.gltf")}})["file"] == "Content/Thing/Thing.gltf");
    CHECK(fs::exists(w.File("Content/Thing/tex tures/a.png")));
    gltf["images"][0]["uri"] = "../../outside.png";
    std::ofstream(source / "Evil.gltf") << gltf.dump();
    CHECK(Has(w.Refused("asset_import", {{"source", PathToUtf8(source / "Evil.gltf")}}), "outside"));
    std::ofstream(w.folder / "private.txt") << "x"; // a link beside the model that leads out of its folder
    std::error_code ec;
    fs::create_symlink(w.folder / "private.txt", source / "link.png", ec);
    if (!ec) { // (Windows: only with the developer mode)
        gltf["images"][0]["uri"] = "link.png";
        std::ofstream(source / "Link.gltf") << gltf.dump();
        CHECK(Has(w.Refused("asset_import", {{"source", PathToUtf8(source / "Link.gltf")}}), "outside"));
    }
}

// An editor stand-in: the server of this process, polled by the test's main thread.
TEST_CASE(Automation_RemoteControlOverTheSocket)
{
    Workspace          w("automation_remote");
    const fs::path     sessions = w.folder / "editors";
    Automation::Server server(w.File("Game.ungineproj"), sessions);
    CHECK(Automation::EditorSessions(sessions).size() == 1 && Automation::EditorSessions(sessions)[0].port == 0);

    // Open in an editor that may not be controlled: files can be read but not changed behind its back.
    CHECK(w.Run("entity_list")["total"].get<int>() >= 0);
    CHECK(Has(w.Refused("entity_create", {{"name", "X"}}), "remote control is off"));
    CHECK(Has(w.Refused("play"), "remote control is off"));
    CHECK(w.Run("status")["editors"][0]["remoteControl"] == false);

    std::string error;
    CHECK(server.SetEnabled(true, &error) && server.Enabled());
    const Automation::EditorSession session = Automation::EditorSessions(sessions).at(0);
    CHECK(session.port != 0 && session.token.size() >= 32);
#ifndef _WIN32
    CHECK((fs::status(session.file).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
#endif

    int                                 commands = 0;
    const Automation::Server::Handler   handler  = [&](const std::string& command, const Json& arguments) -> Automation::Reply {
        ++commands;
        if (command == "entity_get")
            throw Automation::Failure("no such thing");
        if (command == "play") // takes a few frames
            return {{}, [left = 3](Json& result) mutable {
                        result = {{"frames", 3}};
                        return --left == 0;
                    }};
        if (command == "stop")
            return {{}, [](Json&) -> bool { throw Automation::Failure("stopped halfway"); }};
        return {{{"command", command}, {"arguments", arguments}, {"text", std::string(std::size_t{1} << 20, 'x')}}};
    };
    // Runs `call` on another thread while this one is the editor's main loop.
    const auto ask = [&](const auto& call) {
        std::string       answer;
        std::atomic<bool> done{false};
        std::jthread      client([&] {
            try {
                answer = call().dump();
            } catch (const std::exception& e) {
                answer = std::string("refused: ") + e.what();
            }
            done.store(true, std::memory_order_release);
        });
        while (!done.load(std::memory_order_acquire)) {
            (void)server.Poll(handler);
            std::this_thread::sleep_for(1ms);
        }
        return answer;
    };
    const std::string answer = ask([&] { return w.Run("entity_list", {{"limit", 7}}); }); // through the router
    CHECK(Has(answer, R"("command":"entity_list")") && Has(answer, R"("limit":7)") && answer.size() > (std::size_t{1} << 20));
    CHECK(ask([&] { return w.Run("entity_get", {{"entity", "A"}}); }) == "refused: no such thing");
    CHECK(ask([&] { return w.Run("play"); }) == R"({"frames":3})");
    CHECK(ask([&] { return w.Run("stop"); }) == "refused: stopped halfway");

    // The wrong token gets no answer and runs nothing.
    Automation::EditorSession stranger = session;
    stranger.token.back()              = stranger.token.back() == '0' ? '1' : '0';
    const int before = commands;
    CHECK(ask([&] { return Automation::CallEditor(stranger, "entity_list", Json::object(), 5s); }).starts_with("refused: "));
    CHECK(commands == before);

    // Off again: the port is closed and the token is gone from the file.
    CHECK(server.SetEnabled(false));
    CHECK(Automation::EditorSessions(sessions)[0].port == 0 && Automation::EditorSessions(sessions)[0].token.empty());
    CHECK(ask([&] { return Automation::CallEditor(session, "status", Json::object(), 2s); }).starts_with("refused: "));
    CHECK(server.SetEnabled(true) && Automation::EditorSessions(sessions)[0].token != session.token);

    // The file of an editor that crashed does not lock the project.
    std::ofstream(sessions / "999999999.json") << R"({"process": 999999999, "project": "x", "port": 1, "token": "t"})";
    std::ofstream(sessions / "other.json") << "[]";
    CHECK(Automation::EditorSessions(sessions).size() == 1 && !fs::exists(sessions / "999999999.json"));
}

TEST_CASE(Automation_SwitchIsOffByDefault)
{
    const Workspace w("automation_switch");
    const fs::path  file = w.folder / "config" / "remote_control.json";
    CHECK(!Automation::RemoteControlEnabled(file));
    fs::create_directories(file.parent_path());
    CHECK(Automation::SetRemoteControlEnabled(true, file) && Automation::RemoteControlEnabled(file));
    CHECK(Automation::SetRemoteControlEnabled(false, file) && !Automation::RemoteControlEnabled(file));
    std::ofstream(file) << "{broken";
    CHECK(!Automation::RemoteControlEnabled(file));
}

TEST_CASE(Automation_McpServer)
{
    Workspace             w("automation_mcp");
    Automation::McpServer server([&](const std::string& command, const Json& arguments) -> Json {
        if (command == "screenshot")
            return {{"image", PathToUtf8(w.File("picture.png"))}};
        return w.router->Run(command, arguments);
    });
    const auto ask = [&](const Json& message) { return server.Handle(message).value(); };
    const Json hello = ask({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", {{"protocolVersion", "2025-03-26"}}}});
    CHECK(hello["id"] == 1 && hello["result"]["protocolVersion"] == "2025-03-26" && hello["result"]["capabilities"].contains("tools"));
    CHECK(ask({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", {{"protocolVersion", "1999-01-01"}}}})["result"]["protocolVersion"] !=
          "1999-01-01");
    CHECK(!server.Handle({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
    CHECK(ask({{"jsonrpc", "2.0"}, {"id", "a"}, {"method", "tools/list"}})["result"]["tools"].size() == Automation::Commands().size());
    const auto call = [&](const char* name, const Json& arguments) {
        return ask({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"}, {"params", {{"name", name}, {"arguments", arguments}}}});
    };
    CHECK(call("entity_create", {{"name", "FromMcp"}})["result"]["isError"] == false);
    CHECK(w.Run("entity_list", {{"name", "FromMcp"}})["total"] == 1);
    // Refusals are results the assistant can read; unknown tools and methods are protocol errors.
    const Json refused = call("entity_get", {{"entity", "Nobody"}});
    CHECK(refused["result"]["isError"] == true && Has(refused["result"]["content"][0]["text"].get<std::string>(), "Nobody"));
    CHECK(call("nothing", Json::object())["error"]["code"] == -32602);
    CHECK(ask({{"jsonrpc", "2.0"}, {"id", 3}, {"method", "nothing"}})["error"]["code"] == -32601);
    // Pictures come as pictures.
    std::ofstream(w.File("picture.png"), std::ios::binary) << "abcd";
    const Json picture = call("screenshot", Json::object())["result"]["content"];
    CHECK(picture.size() == 2 && picture[0]["type"] == "image" && picture[0]["data"] == "YWJjZA==");
    CHECK(Automation::Base64("abc") == "YWJj" && Automation::Base64("ab") == "YWI=" && Automation::Base64("").empty());

    // Any nonsense gets an answer, not a crash; one line each.
    std::istringstream in("{broken\n[1]\n\n{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\"}\r\n"
                          "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":[]}\n"
                          "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"status\",\"arguments\":[]}}\n"
                          "{\"jsonrpc\":\"2.0\",\"id\":null,\"method\":\"initialize\",\"params\":7}\n"
                          "{\"jsonrpc\":\"2.0\",\"id\":9,\"result\":{}}\n");
    std::ostringstream out;
    server.Run(in, out);
    std::istringstream lines(out.str());
    std::size_t        count = 0;
    for (std::string line; std::getline(lines, line); ++count)
        CHECK(Json::parse(line)["jsonrpc"] == "2.0");
    CHECK(count == 6);
}

TEST_CASE(Book_Format)
{
    using Automation::BookBlock;
    using Style = Automation::BookText::Style;
    const auto c = Automation::ParseBookChapter("x", "# Title\r\n@part One\n\nText goes\non **bold** and `Add` with {key:save|Ctrl+S}.\n\n1. first\n@show hierarchy > Add >> Cube > More\n"
                                                     "@do play\n@do camera {\"position\":[1,2,3]}\n2. second\n\n@do stop\n@see other\n![a **b**](p.png)\n> tip\n");
    CHECK(c.problems.empty() && c.title == "Title" && c.part == "One" && c.blocks.size() == 9);
    if (c.blocks.size() != 9)
        return;
    const auto& text = c.blocks[0].text;
    CHECK(text.size() == 7 && text[0].text == "Text goes on " && text[1].style == Style::Bold && text[3].style == Style::Name);
    CHECK(text[5].style == Style::Key && text[5].command == "save" && text[5].text == "Ctrl+S");
    CHECK((c.blocks[2].path == std::vector<std::string>{"hierarchy", "Add", "^Cube", "More"}));
    CHECK(Automation::BookPlace("de", c.blocks[2].path) == "Hierarchy > Add > Cube > More" && Automation::BookPlace("de", {"menu", "File"}) == "Menü > File");
    CHECK(c.blocks[3].commands.size() == 2 && c.blocks[3].commands[1].arguments["position"][2] == 3); // lines in a row: one button
    CHECK(c.blocks[4].number == 2 && c.blocks[5].commands.size() == 1 && c.blocks[6].target == "other");
    CHECK(c.blocks[7].target == "p.png" && Automation::PlainText(c.blocks[7].text) == "a b" && c.blocks[8].kind == BookBlock::Kind::Tip);
    CHECK(Automation::BookMatches(c, "CUBE  bold") && !Automation::BookMatches(c, "bold nothing"));
    CHECK(Automation::BookMatches(Automation::ParseBookChapter("x", "# \xC3\x84pfel"), "\xC3\xA4PF"));
    // Mistakes are told with their line; nothing breaks.
    for (const char* bad : {"no title", "# a\n**open", "# a\n@do play [1]", "# a\n@do play {", "# a\n@what x", "# a\n@show", "# a\n![x", "# a\n{key:save}", "# a\n# b"})
        CHECK(Automation::ParseBookChapter("x", bad).problems.size() == 1);
}

TEST_CASE(Book_BothLanguagesTellTheSame)
{
    using Kind = Automation::BookBlock::Kind;
    const fs::path directory = Automation::BookDirectory();
    const auto     english = Automation::LoadBook(directory, "en"), german = Automation::LoadBook(directory, "de");
    CHECK(english.chapters.size() >= 11 && english.chapters.size() == german.chapters.size());
    for (const auto& c : english.chapters) {
        const auto* other = german.Find(c.id);
        for (const auto* chapter : {&c, other})
            for (const std::string& problem : chapter ? chapter->problems : std::vector<std::string>{"is missing in German"}) {
                std::fprintf(stderr, "  %s: %s\n", c.id.c_str(), problem.c_str());
                CHECK(false);
            }
        if (!other)
            continue;
        CHECK(c.part.empty() == other->part.empty() && c.blocks.size() == other->blocks.size());
        for (std::size_t i = 0; i < std::min(c.blocks.size(), other->blocks.size()); ++i) {
            const auto &a = c.blocks[i], &b = other->blocks[i];
            bool        same = a.kind == b.kind && a.number == b.number && a.target == b.target && a.path == b.path && a.commands.size() == b.commands.size();
            std::multiset<std::string> keys[2];
            for (const auto* block : {&a, &b})
                for (const auto& t : block->text)
                    if (t.style == Automation::BookText::Style::Key)
                        keys[block == &b].insert(t.command + '|' + t.text);
            same &= keys[0] == keys[1];
            for (std::size_t k = 0; same && k < a.commands.size(); ++k) {
                same = a.commands[k].name == b.commands[k].name && a.commands[k].arguments == b.commands[k].arguments;
                CHECK(Automation::FindCommand(a.commands[k].name) != nullptr);
            }
            if (!same)
                std::fprintf(stderr, "  %s: block %zu differs: %s\n", c.id.c_str(), i, Automation::PlainText(a.text).c_str());
            CHECK(same);
            CHECK(a.kind != Kind::See || english.Find(a.target));
            CHECK(a.kind != Kind::Picture || fs::exists(directory / "images" / a.target));
        }
    }
    // The web page: every link leads somewhere, text is escaped.
    const fs::path  out = fs::temp_directory_path() / "ungine_tests" / "book";
    std::error_code ec;
    fs::remove_all(out, ec);
    std::string error;
    CHECK(Automation::WriteBookPages(directory, out, &error) && error.empty());
    for (const auto& c : english.chapters)
        for (const char* language : {"en", "de"}) {
            const fs::path file = out / language / (c.id + ".html");
            const auto     html = Vfs::ReadText(file);
            CHECK(html.has_value());
            static const std::regex kLink("(?:href|src)=\"([^\"]+)\"");
            for (std::sregex_iterator it(html->begin(), html->end(), kLink), end; it != end; ++it)
                if (!fs::exists(file.parent_path() / (*it)[1].str())) {
                    std::fprintf(stderr, "  %s: %s\n", c.id.c_str(), (*it)[1].str().c_str());
                    CHECK(false);
                }
        }
    CHECK(!Automation::WriteBookPages(out / "nothing", out, &error) && !error.empty());
}
