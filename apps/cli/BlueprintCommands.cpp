// Blueprints (.ugraph): node types, reading, editing and checking.
#include "ProjectFiles.h"

#include "Engine/Assets/AssetPaths.h"
#include "Engine/Core/Platform.h"
#include "Engine/Script/ScriptGraph.h"
#include "Engine/Script/ScriptNodes.h"
#include "Engine/Script/ScriptRegistry.h"
#include "Script/ScriptJson.h" // engine-private: values in JSON

#include <algorithm>
#include <map>

namespace Cli {

using namespace Engine;
namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMostNodeTypes = 40; // in one answer

// Enums, structs, interfaces and libraries of the project: node types and pins depend on them.
void LoadTypes(const Project& project)
{
    ScriptRegistry::Clear();
    (void)ScriptRegistry::LoadDirectory(project.ContentDirectory()); // check_project reports problems
}

const char* KindName(NodeKind kind)
{
    switch (kind) {
    case NodeKind::Event: return "event";
    case NodeKind::Impure: return "impure";
    case NodeKind::Pure: return "pure";
    }
    return "";
}

json PinsToJson(const ScriptNode& node, const NodeDesc* desc, const std::vector<PinInfo>& pins)
{
    json inputs = json::array(), outputs = json::array();
    for (const PinInfo& pin : pins) {
        json p{{"pin", pin.name}, {"type", ToString(pin.type)}};
        if (!pin.output && pin.type != PinType::Exec) {
            const auto own = node.defaults.find(pin.name);
            p["default"]   = ScriptValueToJson(own != node.defaults.end() ? own->second : PinDefault(node, desc, pin));
        }
        (pin.output ? outputs : inputs).push_back(std::move(p));
    }
    return {{"inputs", std::move(inputs)}, {"outputs", std::move(outputs)}};
}

std::string Lower(std::string text)
{
    std::ranges::transform(text, text.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
    return text;
}

Result NodeTypes(const Context&, const json& a)
{
    const std::string search = Lower(Argument<std::string>(a, "search", {}));
    if (search.empty()) {
        std::map<std::string, json> categories;
        for (const NodeDesc& d : ScriptNodeTypes())
            if (!d.hidden)
                categories[d.category].push_back(d.type);
        return {{{"categories", categories}}, {}};
    }
    json        list  = json::array();
    std::size_t found = 0;
    for (const NodeDesc& d : ScriptNodeTypes()) {
        if (Lower(d.type + ' ' + d.title + ' ' + d.category).find(search) == std::string::npos || ++found > kMostNodeTypes)
            continue;
        ScriptGraph graph;
        ScriptNode  node;
        node.type  = d.type;
        node.param = d.paramDefault;
        json entry{{"type", d.type}, {"title", d.title}, {"category", d.category}, {"kind", KindName(d.kind)}, {"about", d.tooltip}};
        entry.update(PinsToJson(node, &d, NodePins(graph, node)));
        if (d.paramKind != ParamKind::None) {
            entry["param"] = {{"meaning", d.paramLabel}, {"default", d.paramDefault}};
            if (!d.paramChoices.empty())
                entry["param"]["choices"] = d.paramChoices;
        }
        list.push_back(std::move(entry));
    }
    return {{{"found", found}, {"nodeTypes", std::move(list)}}, {}};
}

json Diagnostics(ScriptGraph graph, const fs::path& file)
{
    json list = json::array();
    if (const std::string error = ResolveScriptParent(graph, file); !error.empty())
        list.push_back({{"severity", "error"}, {"message", error}});
    for (const ScriptDiagnostic& d : ValidateScriptGraph(graph)) {
        json entry{{"severity", d.error ? "error" : "warning"}, {"message", d.message}};
        if (d.node)
            entry["node"] = d.node;
        list.push_back(std::move(entry));
    }
    return list;
}

fs::path BlueprintPath(const Project& project, const json& a)
{
    const fs::path file = ContentPath(project, a.at("file"));
    if (file.extension() != ".ugraph")
        throw CommandError("a Blueprint's name ends with .ugraph");
    return file;
}

json Shown(const Project& project, const fs::path& file, const ScriptGraph& graph)
{
    json content = json::parse(ScriptGraphToJson(graph));
    return {{"file", project.Relative(file)}, {"content", std::move(content)}, {"problems", Diagnostics(graph, file)}};
}

Result ReadBlueprint(const Context& context, const json& a)
{
    const Project project = OpenProject(context, a);
    LoadTypes(project);
    const fs::path file = BlueprintPath(project, a);
    return {Shown(project, file, LoadScriptGraph(file)), {}};
}

// --- Editing ---------------------------------------------------------------------------------------

class Editor {
public:
    explicit Editor(ScriptGraph& graph) : m_Graph(graph) {}

    void Run(const json& operation)
    {
        m_Operation = &operation;
        if (!operation.is_object())
            throw CommandError("an operation is an object with \"op\"");
        const std::string op = Text("op");
        if (op == "add_node")
            AddNode();
        else if (op == "remove_node")
            m_Graph.RemoveNode(Node("node").id);
        else if (op == "move_node")
            Node("node").position = {Number("x"), Number("y")};
        else if (op == "set_param") {
            Node("node").param = Text("param");
            m_Graph.RemoveDanglingLinks();
        } else if (op == "set_default")
            SetDefault(Node("node"), Text("pin"), Value("value"));
        else if (op == "connect") {
            if (const std::string error = m_Graph.Connect(Node("from").id, Text("from_pin"), Node("to").id, Text("to_pin")); !error.empty())
                throw CommandError(error);
        } else if (op == "disconnect")
            m_Graph.Disconnect(Node("node").id, Text("pin"), Value("output") == true);
        else if (op == "add_variable")
            AddVariable();
        else if (op == "remove_variable")
            RemoveNamed(m_Graph.variables, "variable");
        else if (op == "add_function")
            AddFunction();
        else if (op == "remove_function") {
            if (!m_Graph.FindFunction(Text("name")))
                throw CommandError("there is no function '" + Text("name") + "'");
            m_Graph.RemoveFunction(Text("name"));
        } else if (op == "add_event")
            m_Graph.events.push_back({NewName(m_Graph.events), Params("params")});
        else if (op == "remove_event")
            RemoveNamed(m_Graph.events, "event");
        else if (op == "add_dispatcher")
            m_Graph.dispatchers.push_back({NewName(m_Graph.dispatchers), Params("params")});
        else if (op == "remove_dispatcher")
            RemoveNamed(m_Graph.dispatchers, "dispatcher");
        else if (op == "set_parent")
            m_Graph.parent = Text("parent");
        else
            throw CommandError("there is no operation '" + op + "'");
    }

    [[nodiscard]] const json& NewNodes() const { return m_NewNodes; }

private:
    [[nodiscard]] const json& Value(const char* key) const
    {
        static const json none;
        const auto        it = m_Operation->find(key);
        return it == m_Operation->end() ? none : *it;
    }
    [[nodiscard]] std::string Text(const char* key) const
    {
        if (!Value(key).is_string())
            throw CommandError(std::string("needs the text \"") + key + "\"");
        return Value(key).get<std::string>();
    }
    [[nodiscard]] std::string TextOr(const char* key, std::string fallback) const { return Value(key).is_null() ? fallback : Text(key); }
    [[nodiscard]] float Number(const char* key) const
    {
        if (!Value(key).is_number())
            throw CommandError(std::string("needs the number \"") + key + "\"");
        return Value(key).get<float>();
    }

    // By id, or by the "as" name of a node added before in the same call.
    ScriptNode& Node(const char* key)
    {
        const json&   value = Value(key);
        std::uint32_t id    = 0;
        if (value.is_number_unsigned())
            id = value.get<std::uint32_t>();
        else if (value.is_string() && m_NewNodes.contains(value.get<std::string>()))
            id = m_NewNodes[value.get<std::string>()].get<std::uint32_t>();
        ScriptNode* node = m_Graph.FindNode(id);
        if (!node)
            throw CommandError(std::string("\"") + key + "\": there is no node " + value.dump());
        return *node;
    }

    [[nodiscard]] static PinType Type(const std::string& name)
    {
        const auto type = PinTypeFromString(name);
        if (!type)
            throw CommandError("there is no type '" + name + "' (bool, int, float, vec3, string, entity, enum:Name, struct:Name, "
                               "floatArray, map:string:int, ...)");
        return *type;
    }

    [[nodiscard]] static ScriptValue Converted(const json& value, PinType type, const std::string& what)
    {
        ScriptValue              result = ScriptValueFromJson(value, type);
        std::vector<std::string> problems;
        CompareAccepted(value, ScriptValueToJson(result), what, problems);
        if (!problems.empty())
            throw CommandError("not a " + ToString(type) + ": " + problems.front());
        return result;
    }

    void SetDefault(ScriptNode& node, const std::string& pin, const json& value)
    {
        const auto info = FindPin(m_Graph, node, pin, false);
        if (!info || info->type == PinType::Exec)
            throw CommandError("node " + std::to_string(node.id) + " (" + node.type + ") has no input value '" + pin + "'");
        node.defaults[pin] = Converted(value, info->type, pin);
    }

    void AddNode()
    {
        const std::string type = Text("type");
        if (!FindScriptNodeType(type))
            throw CommandError("there is no node type '" + type + "' (see blueprint_node_types)");
        const std::string function = TextOr("function", {});
        if (!function.empty() && !m_Graph.HasScope(function))
            throw CommandError("there is no function '" + function + "'");
        // Without a place: a new column to the right of everything.
        glm::vec2 position{0.0f};
        for (const ScriptNode& n : m_Graph.nodes)
            if (n.function == function)
                position = {std::max(position.x, n.position.x + 260.0f), n.position.y};
        if (!Value("x").is_null())
            position = {Number("x"), Number("y")};
        const std::uint32_t id = m_Graph.AddNode(type, position, TextOr("param", {}), function);
        if (const std::string name = TextOr("as", {}); !name.empty())
            m_NewNodes[name] = id;
        else
            m_NewNodes[type + "#" + std::to_string(id)] = id;
        if (const json& defaults = Value("defaults"); defaults.is_object())
            for (const auto& [pin, value] : defaults.items())
                SetDefault(*m_Graph.FindNode(id), pin, value);
    }

    template <class T>
    [[nodiscard]] std::string NewName(const std::vector<T>& list) const
    {
        const std::string name = Text("name");
        if (!IsValidScriptName(name))
            throw CommandError("'" + name + "' is not a valid name (letters, digits, '_', ' ')");
        if (std::ranges::find(list, name, &T::name) != list.end())
            throw CommandError("'" + name + "' exists already");
        return name;
    }

    template <class T>
    void RemoveNamed(std::vector<T>& list, const char* what)
    {
        const std::string name = Text("name");
        if (std::erase_if(list, [&](const T& item) { return item.name == name; }) == 0)
            throw CommandError(std::string("there is no ") + what + " '" + name + "'");
    }

    void AddVariable()
    {
        ScriptVariable variable;
        variable.name  = NewName(m_Graph.variables);
        variable.type  = Type(Text("type"));
        variable.value = Value("value").is_null() ? DefaultValue(variable.type) : Converted(Value("value"), variable.type, "value");
        variable.exposed = Value("exposed") == true;
        m_Graph.variables.push_back(std::move(variable));
    }

    [[nodiscard]] std::vector<ScriptParam> Params(const char* key) const
    {
        std::vector<ScriptParam> params;
        const json&              list = Value(key);
        if (list.is_null())
            return params;
        for (const json& p : list) {
            if (!p.is_object() || !p.value("name", json()).is_string() || !p.value("type", json()).is_string())
                throw CommandError(std::string("\"") + key + "\" is a list of {\"name\", \"type\"}");
            params.push_back({p["name"].get<std::string>(), Type(p["type"].get<std::string>())});
        }
        return params;
    }

    void AddFunction()
    {
        const std::string name = Text("name");
        if (!IsValidScriptName(name) || !m_Graph.AddFunction(name))
            throw CommandError("'" + name + "' is not a valid name or exists already");
        ScriptFunction& function = *m_Graph.FindFunction(name);
        function.inputs          = Params("inputs");
        function.outputs         = Params("outputs");
        m_Graph.FunctionSignatureChanged(name);
        if (Value("pure") == true)
            m_Graph.SetFunctionPure(name, true);
        for (const ScriptNode& n : m_Graph.nodes) // its entry and return nodes
            if (n.function == name)
                m_NewNodes[name + "/" + n.type] = n.id;
    }

    ScriptGraph& m_Graph;
    const json*  m_Operation = nullptr;
    json         m_NewNodes  = json::object();
};

Result EditBlueprint(const Context& context, const json& a)
{
    const Project project = OpenProject(context, a);
    LoadTypes(project);
    const fs::path file = BlueprintPath(project, a);
    ScriptGraph    graph;
    if (fs::exists(file))
        graph = LoadScriptGraph(file);
    else if (!Argument(a, "create", false))
        throw CommandError("'" + project.Relative(file) + "' does not exist (\"create\" makes it)");
    if (const std::string error = ResolveScriptParent(graph, file); !error.empty())
        throw CommandError(error);
    Editor      editor(graph);
    std::size_t number = 0;
    for (const json& operation : a.at("operations")) {
        try {
            editor.Run(operation);
        } catch (const CommandError& e) {
            throw CommandError("nothing changed; operation " + std::to_string(number) + " " + operation.dump() + ": " + e.what());
        }
        ++number;
    }
    WriteChecked(file, ScriptGraphToJson(graph), CheckAsset);
    json nodes = json::array();
    for (const ScriptNode& n : graph.nodes)
        nodes.push_back({{"id", n.id}, {"type", n.type}});
    return {{{"file", project.Relative(file)}, {"newNodes", editor.NewNodes()}, {"nodes", std::move(nodes)},
             {"problems", Diagnostics(graph, file)}},
            {}};
}

Result DescribeNode(const Context& context, const json& a)
{
    const Project project = OpenProject(context, a);
    LoadTypes(project);
    const fs::path file  = BlueprintPath(project, a);
    ScriptGraph    graph = LoadScriptGraph(file);
    (void)ResolveScriptParent(graph, file);
    const ScriptNode* node = graph.FindNode(a.at("node").get<std::uint32_t>());
    if (!node)
        throw CommandError("there is no such node");
    json shown{{"id", node->id}, {"type", node->type}, {"param", node->param}};
    shown.update(PinsToJson(*node, FindScriptNodeType(node->type), NodePins(graph, *node)));
    json links = json::array();
    for (const ScriptLink& l : graph.links)
        if (l.fromNode == node->id || l.toNode == node->id)
            links.push_back({{"from", l.fromNode}, {"from_pin", l.fromPin}, {"to", l.toNode}, {"to_pin", l.toPin}});
    shown["links"] = std::move(links);
    return {std::move(shown), {}};
}

} // namespace

void AddBlueprintCommands(std::vector<Command>& commands)
{
    const Parameter project{"project", "string", "The .ungineproj file or its folder; not needed inside a project folder or when the server was started with one"};
    const Parameter file{"file", "string", "e.g. Content/Scripts/Door.ugraph", true};
    commands.push_back({"blueprint_node_types",
                        "Lists the node types for Blueprints: without \"search\" only their names by category, with it the pins, "
                        "defaults and meaning of the matching ones.",
                        {{"search", "string", "Text in type, title or category, e.g. BeginPlay or Physics"}},
                        true,
                        NodeTypes});
    commands.push_back({"read_blueprint", "Shows a Blueprint's nodes, links, variables and functions, and its problems.", {file, project}, true, ReadBlueprint});
    commands.push_back({"blueprint_node", "Shows one node of a Blueprint with its pins, values and links.",
                        {file, {"node", "integer", "Its id", true}, project}, true, DescribeNode});
    commands.push_back(
        {"edit_blueprint",
         "Changes a Blueprint with a list of operations; if one fails, nothing changes. Returns the ids of new nodes and the "
         "problems left. Attach it to an entity with the component \"script\". Operations: "
         "{op:add_node, type, as?, param?, defaults?:{pin:value}, function?, x?, y?} | {op:remove_node, node} | "
         "{op:move_node, node, x, y} | {op:set_param, node, param} | {op:set_default, node, pin, value} | "
         "{op:connect, from, from_pin, to, to_pin} | {op:disconnect, node, pin, output:true|false} | "
         "{op:add_variable, name, type, value?, exposed?} | {op:remove_variable, name} | "
         "{op:add_function, name, inputs?:[{name,type}], outputs?, pure?} | {op:remove_function, name} | "
         "{op:add_event|add_dispatcher, name, params?} | {op:remove_event|remove_dispatcher, name} | "
         "{op:set_parent, parent}. Nodes are named by id or by the \"as\" of an add_node in the same call.",
         {file, {"operations", "array", "The operations in order", true}, {"create", "boolean", "Make the file if it does not exist"}, project},
         false,
         EditBlueprint});
}

} // namespace Cli
