// blueprint_edit: changes a Blueprint step by step.
#include "CommandImpl.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Project.h"
#include "Engine/Script/ScriptGraph.h"
#include "Engine/Script/ScriptNodes.h"
#include "Script/ScriptJson.h" // engine-private: values in JSON

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace Engine::Automation {

namespace fs = std::filesystem;

namespace {

// One operation after the other on a graph; the caller throws the graph away when one fails.
class GraphEdit {
public:
    explicit GraphEdit(ScriptGraph& graph) : m_Graph(graph) {}

    void Run(const Json& operation)
    {
        m_Operation = &operation;
        if (!operation.is_object())
            throw Failure("an operation is an object with \"op\"");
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
                throw Failure(error);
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
                throw Failure("there is no function '" + Text("name") + "'");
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
            throw Failure("there is no operation '" + op + "'");
    }

    [[nodiscard]] const Json& NewNodes() const { return m_NewNodes; }

private:
    [[nodiscard]] const Json& Value(const char* key) const
    {
        static const Json none;
        const auto        it = m_Operation->find(key);
        return it == m_Operation->end() ? none : *it;
    }
    [[nodiscard]] std::string Text(const char* key) const
    {
        if (!Value(key).is_string())
            throw Failure(std::string("needs the text \"") + key + "\"");
        return Value(key).get<std::string>();
    }
    [[nodiscard]] std::string TextOr(const char* key, std::string fallback) const { return Value(key).is_null() ? fallback : Text(key); }
    [[nodiscard]] float Number(const char* key) const
    {
        if (!Value(key).is_number())
            throw Failure(std::string("needs the number \"") + key + "\"");
        return Value(key).get<float>();
    }

    // By id, or by the "as" name of a node added before in the same call.
    ScriptNode& Node(const char* key)
    {
        const Json&   value = Value(key);
        std::uint32_t id    = 0;
        if (value.is_number_unsigned())
            id = value.get<std::uint32_t>();
        else if (value.is_string() && m_NewNodes.contains(value.get<std::string>()))
            id = m_NewNodes[value.get<std::string>()].get<std::uint32_t>();
        ScriptNode* node = m_Graph.FindNode(id);
        if (!node)
            throw Failure(std::string("\"") + key + "\": there is no node " + value.dump());
        return *node;
    }

    [[nodiscard]] static PinType Type(const std::string& name)
    {
        const auto type = PinTypeFromString(name);
        if (!type)
            throw Failure("there is no type '" + name + "' (bool, int, float, vec3, string, entity, enum:Name, struct:Name, "
                               "floatArray, map:string:int, ...)");
        return *type;
    }

    [[nodiscard]] static ScriptValue Converted(const Json& value, PinType type, const std::string& what)
    {
        ScriptValue result = ScriptValueFromJson(value, type);
        try {
            const Json read = ScriptValueToJson(result);
            if (type.container == PinContainer::Map && value.is_array() && value.size() == read.size())
                return result; // pairs, sorted by their key
            RequireApplied(value, read, what);
        } catch (const Failure& e) {
            throw Failure(std::string(e.what()) + ": " + ToString(type) + " is needed");
        }
        return result;
    }

    void SetDefault(ScriptNode& node, const std::string& pin, const Json& value)
    {
        const auto info = FindPin(m_Graph, node, pin, false);
        if (!info || info->type == PinType::Exec)
            throw Failure("node " + std::to_string(node.id) + " (" + node.type + ") has no input value '" + pin + "'");
        node.defaults[pin] = Converted(value, info->type, pin);
    }

    void AddNode()
    {
        const std::string type = Text("type");
        if (!FindScriptNodeType(type)) {
            std::string similar; // "BeginPlay" for "Event.BeginPlay"
            for (const NodeDesc& desc : ScriptNodeTypes())
                if (type.size() > 2 && desc.type.find(type) != std::string::npos && similar.size() < 200)
                    similar += (similar.empty() ? "; did you mean " : ", ") + desc.type;
            throw Failure("there is no node type '" + type + "' (node_list shows them" + similar + ")");
        }
        const std::string function = TextOr("function", {});
        if (!function.empty() && !m_Graph.HasScope(function))
            throw Failure("there is no function '" + function + "'");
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
        if (const Json& defaults = Value("defaults"); defaults.is_object())
            for (const auto& [pin, value] : defaults.items())
                SetDefault(*m_Graph.FindNode(id), pin, value);
    }

    template <class T>
    [[nodiscard]] std::string NewName(const std::vector<T>& list) const
    {
        const std::string name = Text("name");
        if (!IsValidScriptName(name))
            throw Failure("'" + name + "' is not a valid name (letters, digits, '_', ' ')");
        if (std::ranges::find(list, name, &T::name) != list.end())
            throw Failure("'" + name + "' exists already");
        return name;
    }

    template <class T>
    void RemoveNamed(std::vector<T>& list, const char* what)
    {
        const std::string name = Text("name");
        if (std::erase_if(list, [&](const T& item) { return item.name == name; }) == 0)
            throw Failure(std::string("there is no ") + what + " '" + name + "'");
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
        const Json&              list = Value(key);
        if (list.is_null())
            return params;
        for (const Json& p : list) {
            if (!p.is_object() || !p.value("name", Json()).is_string() || !p.value("type", Json()).is_string())
                throw Failure(std::string("\"") + key + "\" is a list of {\"name\", \"type\"}");
            params.push_back({p["name"].get<std::string>(), Type(p["type"].get<std::string>())});
        }
        return params;
    }

    void AddFunction()
    {
        const std::string name = Text("name");
        if (!IsValidScriptName(name) || !m_Graph.AddFunction(name))
            throw Failure("'" + name + "' is not a valid name or exists already");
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
    const Json*  m_Operation = nullptr;
    Json         m_NewNodes  = Json::object();
};

} // namespace

Reply BlueprintEdit(Host& host, const Json& args)
{
    const Project& project = host.GetProject();
    const fs::path file    = ProjectPath(project, args.at("file").get<std::string>());
    if (AssetKind(file) != "blueprint")
        throw Failure("the name of a blueprint ends with .ugraph");
    host.LoadScriptTypes();
    ScriptGraph     graph;
    std::error_code ec;
    if (fs::exists(file, ec))
        graph = LoadScriptGraph(file);
    else if (!args.value("create", false))
        throw Failure("there is no file '" + project.Relative(file) + "' (create makes it)");
    if (const std::string error = ResolveScriptParent(graph, file); !error.empty())
        throw Failure(error);
    GraphEdit   edit(graph);
    std::size_t number = 0;
    for (const Json& operation : args.at("operations")) {
        try {
            edit.Run(operation);
        } catch (const std::exception& e) {
            throw Failure("nothing was changed; operation " + std::to_string(number) + " " + operation.dump() + ": " + e.what());
        }
        ++number;
    }
    // Written with its problems: a blueprint grows in several steps.
    Json result        = WriteAsset(host, file, ScriptGraphToJson(graph), /*force=*/true);
    result["newNodes"] = edit.NewNodes();
    return {result};
}

} // namespace Engine::Automation
