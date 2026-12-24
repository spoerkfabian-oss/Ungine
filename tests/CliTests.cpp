// UngineCli: its commands and the MCP server (apps/cli), without a window.
#include "Test.h"

#include "Mcp.h"

#include "Engine/Core/Platform.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"

#include <fstream>
#include <functional>
#include <iterator>
#include <regex>
#include <set>
#include <string>

using namespace Engine;
using Cli::json;
namespace fs = std::filesystem;

namespace {

constexpr const char* kMain = "Content/Scenes/Main.scene.json";

// A project made from a template by the command itself.
struct TestProject {
    fs::path     folder;
    Cli::Context context;

    TestProject(const char* name, const char* projectTemplate)
        : folder(fs::temp_directory_path() / "ungine_tests" / name)
    {
        std::error_code ec;
        fs::remove_all(folder, ec);
        fs::create_directories(folder);
        (void)Run("create_project", {{"location", PathToUtf8(folder)}, {"name", "Game"}, {"template", projectTemplate}});
        context.project = folder / "Game" / "Game.ungineproj";
    }

    [[nodiscard]] json Run(const char* command, const json& arguments = json::object()) const
    {
        return Cli::Execute(*Cli::FindCommand(command), context, arguments).data;
    }
    // The reason a command is refused, empty when it is not.
    [[nodiscard]] std::string Refused(const char* command, const json& arguments) const
    {
        try {
            (void)Run(command, arguments);
            return {};
        } catch (const std::exception& e) {
            return e.what();
        }
    }
    [[nodiscard]] fs::path    File(const char* path) const { return folder / "Game" / path; }
    [[nodiscard]] std::string Text(const char* path) const
    {
        std::ifstream in(File(path), std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
};

bool Contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

} // namespace

TEST_CASE(Cli_EntitiesRoundTrip)
{
    const TestProject p("cli_entities", "Blank");
    const std::size_t before = p.Run("list_entities", {{"scene", kMain}})["entities"].size();
    const json floor = p.Run("add_entity", {{"scene", kMain},
                                            {"name", "Crate"},
                                            {"transform", {{"position", {1, 2, 3}}, {"euler", {0, 90, 0}}}},
                                            {"components",
                                             {{"mesh", {{"model", {{"primitive", {{"shape", "box"}, {"size", 2}}}}}, {"index", 0}}},
                                              {"collider", {{"shape", "sphere"}, {"radius", 2.5}}},
                                              {"rigidBody", {{"type", "dynamic"}}},
                                              {"tags", {"Loot"}}}}});
    CHECK(floor["components"]["collider"]["radius"] == 2.5);
    CHECK(std::abs(floor["transform"]["rotation"][1].get<double>() - 0.7071) < 1e-3);
    const std::string id = floor["id"]; // a string: JSON readers with doubles would round it
    const json child = p.Run("add_entity", {{"scene", kMain}, {"name", "Lamp"}, {"parent", "Crate"}, {"components", {{"light", {{"type", "spot"}}}}}});
    CHECK(child["parent"] == id);

    // The engine reads what was written.
    Scene scene;
    (void)LoadSceneFile(p.File(kMain), scene, nullptr);
    const Entity crate = scene.FindByUuid(std::stoull(id));
    CHECK(crate != NullEntity);
    CHECK(scene.GetRegistry().Get<Collider>(crate).shape == ColliderShape::Sphere);
    CHECK(scene.GetRegistry().Get<RigidBody>(crate).type == BodyType::Dynamic);

    // Merging keeps what is not named; null removes.
    const json changed = p.Run("set_entity", {{"scene", kMain}, {"entity", id}, {"name", "Box"},
                                              {"components", {{"collider", {{"friction", 0.25}}}, {"rigidBody", nullptr}}}});
    CHECK(changed["components"]["collider"]["radius"] == 2.5 && changed["components"]["collider"]["friction"] == 0.25);
    CHECK(!changed["components"].contains("rigidBody") && changed["components"].contains("mesh"));
    CHECK(p.Run("get_entity", {{"scene", kMain}, {"entity", "Box"}}) == changed);

    CHECK(p.Run("remove_entity", {{"scene", kMain}, {"entity", id}})["removed"].size() == 2); // with the lamp
    CHECK(p.Run("list_entities", {{"scene", kMain}})["entities"].size() == before);
}

TEST_CASE(Cli_WrongValuesChangeNothing)
{
    const TestProject p("cli_refused", "Blank");
    (void)p.Run("add_entity", {{"scene", kMain}, {"name", "A"}});
    (void)p.Run("add_entity", {{"scene", kMain}, {"name", "B"}, {"parent", "A"}});
    const std::string before = p.Text(kMain);
    const auto add = [&](json components) {
        return p.Refused("add_entity", {{"scene", kMain}, {"name", "X"}, {"components", std::move(components)}});
    };
    CHECK(Contains(add({{"collider", {{"shape", "blob"}}}}), "blob"));
    CHECK(Contains(add({{"collider", {{"radius", "big"}}}}), "radius"));
    CHECK(Contains(add({{"collider", {{"raduis", 1}}}}), "raduis"));
    CHECK(Contains(add({{"colider", json::object()}}), "component_types"));
    CHECK(Contains(add({{"mesh", {{"model", {{"primitive", {{"shape", "cone"}}}}}}}}), "shape"));
    CHECK(Contains(add({{"mesh", {{"model", {{"file", "Content/Models/None.glb"}}}}}}), "no file"));
    CHECK(Contains(add({{"script", {{"graph", "../../outside.ugraph"}}}}), "outside"));
    CHECK(Contains(p.Refused("set_entity", {{"scene", kMain}, {"entity", "A"}, {"parent", "B"}}), "below itself"));
    CHECK(Contains(p.Refused("set_entity", {{"scene", kMain}, {"entity", "None"}, {"name", "C"}}), "no entity"));
    CHECK(Contains(p.Refused("list_entities", {{"scene", "../x.scene.json"}}), "outside"));
    CHECK(Contains(p.Refused("list_entities", {{"scene", 5}}), "string"));
    CHECK(Contains(p.Refused("list_entities", json::object()), "scene"));
    CHECK(Contains(p.Refused("list_entities", {{"scene", kMain}, {"sceen", "x"}}), "sceen"));
    CHECK(Contains(p.Refused("write_asset", {{"file", kMain}, {"content", json::object()}, {"overwrite", true}}), "version"));
    CHECK(p.Text(kMain) == before);
    for (const fs::directory_entry& e : fs::directory_iterator(p.File("Content/Scenes")))
        CHECK(e.path().filename() == "Main.scene.json"); // no temporary files left
}

TEST_CASE(Cli_NamesAndIds)
{
    const TestProject p("cli_names", "Blank");
    const json first = p.Run("add_entity", {{"scene", kMain}, {"name", "Twin"}});
    const json other = p.Run("add_entity", {{"scene", kMain}, {"name", "Twin"}});
    CHECK(Contains(p.Refused("get_entity", {{"scene", kMain}, {"entity", "Twin"}}), first["id"].get<std::string>().c_str()));
    // Moving the first below the second puts it behind it in the file.
    (void)p.Run("set_entity", {{"scene", kMain}, {"entity", first["id"]}, {"parent", other["id"]}});
    Scene scene;
    (void)LoadSceneFile(p.File(kMain), scene, nullptr);
    const Entity child = scene.FindByUuid(std::stoull(first["id"].get<std::string>()));
    CHECK(scene.GetRegistry().Get<Hierarchy>(child).parent == scene.FindByUuid(std::stoull(other["id"].get<std::string>())));
    // References between entities are ids as text, too.
    const json joint = p.Run("set_entity", {{"scene", kMain}, {"entity", first["id"]},
                                            {"components", {{"joint", {{"type", "hinge"}, {"connectedBody", other["id"]}}}}}});
    CHECK(joint["components"]["joint"]["connectedBody"] == other["id"]);
}

TEST_CASE(Cli_TemplatesStayAsTheyAreAndPassTheCheck)
{
    for (const char* name : {"Blank", "Basic", "Physics"}) {
        const TestProject p((std::string("cli_template_") + name).c_str(), name);
        const json check = p.Run("check_project");
        CHECK(check["ok"] == true);
        if (check["ok"] != true)
            std::fprintf(stderr, "%s\n", check.dump(1).c_str());
        // Adding and removing an entity gives the same scene again.
        const json before = json::parse(p.Text(kMain));
        (void)p.Run("add_entity", {{"scene", kMain}, {"name", "Temporary 1"}});
        (void)p.Run("remove_entity", {{"scene", kMain}, {"entity", "Temporary 1"}});
        CHECK(json::parse(p.Text(kMain)) == before);
        // Every entity can be shown and set to what is shown.
        const json list = p.Run("list_entities", {{"scene", kMain}});
        for (const json& e : list["entities"]) {
            const json shown = p.Run("get_entity", {{"scene", kMain}, {"entity", e["id"]}});
            if (shown.contains("prefab"))
                continue;
            const std::string refused = p.Refused("set_entity", {{"scene", kMain}, {"entity", e["id"]}, {"components", shown["components"]}});
            CHECK(refused.empty());
            if (!refused.empty())
                std::fprintf(stderr, "%s: %s\n", name, refused.c_str());
        }
        CHECK(p.Run("check_project")["ok"] == true);
    }
}

TEST_CASE(Cli_ComponentListIsComplete)
{
    std::ifstream     in(PathFromUtf8(ENGINE_TEST_SOURCE_DIR) / "engine/src/Scene/SceneSerializer.cpp"); // text: CRLF on Windows
    const std::string source{std::istreambuf_iterator<char>(in), {}};
    const std::size_t start = source.find("json EntityToJson(const Registry& r, Entity e, ModelRefs& models)\n{");
    CHECK(start != std::string::npos);
    const std::string     body = source.substr(start, source.find("\n}\n", start) - start);
    std::set<std::string> written, listed;
    const std::regex      key("\\bj\\[\"([A-Za-z]+)\"\\]");
    for (std::sregex_iterator it(body.begin(), body.end(), key), end; it != end; ++it)
        written.insert((*it)[1]);
    for (const char* internal : {"prefabInstance", "prefabLink", "constructionOwned"}) // snapshots only
        written.erase(internal);
    const Cli::Command& types = *Cli::FindCommand("component_types");
    const json          all   = Cli::Execute(types, {}, json::object()).data;
    for (const json& c : all["components"]) {
        listed.insert(c["component"].get<std::string>());
        CHECK(!Cli::Execute(types, {}, {{"component", c["component"]}}).data.empty());
    }
    CHECK(written == listed);
    for (const std::string& name : written)
        if (!listed.contains(name))
            std::fprintf(stderr, "not listed: %s\n", name.c_str());
    for (const std::string& name : listed)
        if (!written.contains(name))
            std::fprintf(stderr, "not written: %s\n", name.c_str());
}

TEST_CASE(Cli_Blueprints)
{
    const TestProject p("cli_blueprints", "Blank");
    const char*       file  = "Content/Scripts/Spin.ugraph";
    const json        found = p.Run("blueprint_node_types", {{"search", "BeginPlay"}});
    CHECK(found["found"].get<int>() >= 1);
    const std::string begin = found["nodeTypes"][0]["type"];
    const json print = p.Run("blueprint_node_types", {{"search", "Print"}})["nodeTypes"][0];
    std::string text, exec;
    for (const json& pin : print["inputs"]) {
        if (pin["type"] == "exec")
            exec = pin["pin"];
        else if (pin["type"] == "string")
            text = pin["pin"];
    }
    std::string out;
    for (const json& pin : found["nodeTypes"][0]["outputs"])
        if (pin["type"] == "exec")
            out = pin["pin"];
    const json operations = {{{"op", "add_variable"}, {"name", "Speed"}, {"type", "float"}, {"value", 2.5}, {"exposed", true}},
                             {{"op", "add_node"}, {"type", begin}, {"as", "begin"}},
                             {{"op", "add_node"}, {"type", print["type"]}, {"as", "print"}, {"defaults", {{text, "Hello"}}}},
                             {{"op", "connect"}, {"from", "begin"}, {"from_pin", out}, {"to", "print"}, {"to_pin", exec}}};
    CHECK(Contains(p.Refused("edit_blueprint", {{"file", file}, {"operations", operations}}), "create"));
    const json made = p.Run("edit_blueprint", {{"file", file}, {"create", true}, {"operations", operations}});
    CHECK(made["problems"].empty() && made["nodes"].size() == 2);
    const json node = p.Run("blueprint_node", {{"file", file}, {"node", made["newNodes"]["print"]}});
    CHECK(node["links"].size() == 1);

    // One wrong operation: nothing of the list happens.
    const std::string before = p.Text(file);
    const json        wrong  = {{{"op", "add_variable"}, {"name", "Other"}, {"type", "int"}},
                                {{"op", "set_default"}, {"node", made["newNodes"]["print"]}, {"pin", text}, {"value", 5}}};
    CHECK(Contains(p.Refused("edit_blueprint", {{"file", file}, {"operations", wrong}}), "operation 1"));
    CHECK(Contains(p.Refused("edit_blueprint", {{"file", file}, {"operations", {{{"op", "add_node"}, {"type", "Nope"}}}}}), "Nope"));
    CHECK(p.Text(file) == before);

    // On an entity, with the exposed variable; the path is stored relative to the scene.
    const json entity = p.Run("add_entity", {{"scene", kMain}, {"name", "Spinner"},
                                             {"components", {{"script", {{"graph", file}, {"variables", {{"Speed", {{"type", "float"}, {"value", 9}}}}}}}}}});
    CHECK(entity["components"]["script"]["graph"] == file);
    CHECK(Contains(p.Text(kMain), "../Scripts/Spin.ugraph"));
    CHECK(p.Run("check_project")["ok"] == true);
    fs::remove(p.File(file));
    CHECK(p.Run("check_project")["ok"] == false); // the scene uses a missing file
}

TEST_CASE(Cli_ProjectSettingsAndAssets)
{
    const TestProject p("cli_settings", "Blank");
    const json axes = {{"input", {{"actions", {{{"name", "Jump"}, {"keys", {"Space"}}}}}}}, {"window", nullptr}};
    (void)p.Run("create_scene", {{"scene", "Content/Scenes/Two.scene.json"}});
    (void)p.Run("set_project", {{"settings", {{"startScene", "Content/Scenes/Two.scene.json"}, {"input", axes["input"]}}}});
    const json settings = p.Run("project_info")["settings"];
    CHECK(settings["startScene"] == "Content/Scenes/Two.scene.json" && settings["input"]["actions"][0]["name"] == "Jump");
    const std::string before = p.Text("Game.ungineproj");
    CHECK(Contains(p.Refused("set_project", {{"settings", {{"startScene", "Content/Scenes/None.scene.json"}}}}), "None"));
    CHECK(Contains(p.Refused("set_project", {{"settings", {{"startSceen", "x"}}}}), "startSceen"));
    CHECK(p.Text("Game.ungineproj") == before);

    const json type = {{"version", 1}, {"enum", "Color"}, {"values", {"Red", "Green"}}};
    (void)p.Run("write_asset", {{"file", "Content/Types/Color.uenum"}, {"content", type}});
    CHECK(p.Run("read_asset", {{"file", "Content/Types/Color.uenum"}})["content"] == type);
    CHECK(Contains(p.Refused("write_asset", {{"file", "Content/Types/Color.uenum"}, {"content", type}}), "exists"));
    CHECK(Contains(p.Refused("write_asset", {{"file", "Game.ungineproj"}, {"content", type}}), "Content"));
    CHECK(Contains(p.Refused("import_file", {{"source", PathToUtf8(p.File("Game.ungineproj"))}, {"target", "Saved/x.json"}}), "Content"));
}

TEST_CASE(Cli_PrefabInstancesKeepTheirMemberIds)
{
    const TestProject p("cli_prefab", "Blank");
    const char* prefab = "Content/Prefabs/Lamp.uprefab";
    const json  root   = p.Run("create_scene", {{"scene", prefab}})["root"];
    CHECK(p.Run("add_entity", {{"scene", prefab}, {"name", "Arm"}, {"components", {{"light", {{"intensity", 3}}}}}})["parent"] == root);
    CHECK(Contains(p.Refused("remove_entity", {{"scene", prefab}, {"entity", root}}), "root"));
    CHECK(Contains(p.Refused("add_entity", {{"scene", prefab}, {"name", "Self"}, {"prefab", prefab}}), "itself"));
    const json made = p.Run("add_entity", {{"scene", kMain}, {"name", "Lamp"}, {"prefab", "Content/Prefabs/Lamp.uprefab"}});
    CHECK(made["prefab"] == "Content/Prefabs/Lamp.uprefab" && !made.contains("prefabOverrides"));
    const auto arms = [&] {
        Scene scene;
        (void)LoadSceneFile(p.File(kMain), scene, nullptr);
        std::set<std::uint64_t> ids;
        scene.GetRegistry().ViewOf<Light>().Each([&](Entity e, Light& light) {
            if (light.intensity == 3.0f)
                ids.insert(scene.GetRegistry().Get<Uuid>(e).value);
        });
        return ids;
    };
    CHECK(arms().size() == 1);
    CHECK(arms() == arms());
    CHECK(Contains(p.Refused("set_entity", {{"scene", kMain}, {"entity", "Lamp"}, {"components", {{"light", json::object()}}}}), "prefab"));
}

TEST_CASE(Cli_McpProtocol)
{
    const Cli::Context none;
    const auto ask = [&](const json& message) { return *Cli::AnswerMcp(none, message.dump()); };
    const json hello = ask({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", {{"protocolVersion", "2025-03-26"}}}});
    CHECK(hello["id"] == 1 && hello["result"]["protocolVersion"] == "2025-03-26");
    CHECK(hello["result"]["capabilities"].contains("tools"));
    CHECK(!Cli::AnswerMcp(none, R"({"jsonrpc":"2.0","method":"notifications/initialized"})"));
    const json tools = ask({{"jsonrpc", "2.0"}, {"id", "a"}, {"method", "tools/list"}})["result"]["tools"];
    CHECK(tools.size() == Cli::Commands().size());
    std::set<std::string> names;
    const std::regex      allowed("[a-z_]{1,64}");
    for (const json& tool : tools) {
        CHECK(names.insert(tool["name"].get<std::string>()).second && std::regex_match(tool["name"].get<std::string>(), allowed));
        CHECK(tool["inputSchema"]["type"] == "object" && tool["inputSchema"]["required"].is_array());
        CHECK(!tool["description"].get<std::string>().empty());
    }
    const auto call = [&](const char* name, const json& arguments) {
        return ask({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"}, {"params", {{"name", name}, {"arguments", arguments}}}});
    };
    CHECK(call("project_templates", json::object())["result"]["isError"] == false);
    // Refusals are results the assistant can read, unknown tools and methods protocol errors.
    const json refused = call("project_info", {{"project", "/no/such.ungineproj"}});
    CHECK(refused["result"]["isError"] == true && !refused["result"]["content"][0]["text"].get<std::string>().empty());
    CHECK(call("nothing", json::object())["error"]["code"] == -32602);
    CHECK(ask({{"jsonrpc", "2.0"}, {"id", 3}, {"method", "nothing"}})["error"]["code"] == -32601);
    CHECK((*Cli::AnswerMcp(none, "{broken"))["error"]["code"] == -32700);
    CHECK((*Cli::AnswerMcp(none, "[1]"))["error"]["code"] == -32600);
    // Any nonsense gets an answer, not a crash.
    for (const char* text : {R"({"id":1,"method":"tools/call"})", R"({"id":1,"method":"tools/call","params":[]})",
                             R"({"id":1,"method":"tools/call","params":{"name":5}})",
                             R"({"id":1,"method":"tools/call","params":{"name":"project_info","arguments":[]}})",
                             R"({"id":null,"method":"initialize","params":{"protocolVersion":7}})"})
        CHECK(Cli::AnswerMcp(none, text).has_value());
}
