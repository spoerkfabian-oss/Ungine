#include "Engine/Core/Platform.h"
#include "Engine/Material/MaterialGraph.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace Engine {

namespace {

constexpr std::size_t kMaxExpandedNodes = 20000; // functions calling functions grow quickly

std::string FileName(const std::string& path)
{
    return PathToUtf8(PathFromUtf8(path).filename());
}

const MaterialNode* FindPinNode(const MaterialGraph& function, bool input, std::string_view name)
{
    for (const MaterialNode& node : function.nodes)
        if ((input ? IsMaterialFunctionInput(node.type) : node.type == kMaterialFunctionOutputNode) && node.param == name)
            return &node;
    return nullptr;
}

// Replaces the Function.Call nodes of a graph by the nodes of their functions, one call at a time.
class Expander {
public:
    Expander(const MaterialGraph& graph, const MaterialFunctionLoader& load, std::vector<MaterialProblem>& problems)
        : m_Graph(graph), m_Load(load), m_Problems(problems)
    {
    }

    MaterialGraph Run(std::map<std::uint32_t, MaterialNodeOrigin>& origins)
    {
        for (;;) {
            const auto call = std::ranges::find(m_Graph.nodes, kMaterialFunctionCallNode, &MaterialNode::type);
            if (call == m_Graph.nodes.end())
                break;
            const MaterialNode node = *call; // the list grows below
            m_Graph.nodes.erase(call);
            Inline(node);
        }
        for (const auto& [id, chain] : m_Chains)
            if (m_Graph.FindNode(id))
                origins[id] = {.node = chain.node, .function = FileName(chain.files.back())};
        return std::move(m_Graph);
    }

private:
    struct Chain {
        std::uint32_t            node = 0; // the call in the outer graph
        std::vector<std::string> files;    // functions entered, outermost first
    };

    void Problem(std::uint32_t node, std::string message, bool error = true)
    {
        const bool known = std::ranges::any_of(m_Problems, [&](const MaterialProblem& p) {
            return p.node == node && p.message == message;
        });
        if (!known)
            m_Problems.push_back({node, std::move(message), error});
    }

    void Inline(const MaterialNode& call)
    {
        Chain chain{.node = call.id, .files = {}};
        if (const auto it = m_Chains.find(call.id); it != m_Chains.end())
            chain = it->second;
        const std::uint32_t outer = chain.node;

        // The links around the call leave the graph; those the function answers come back below.
        std::vector<MaterialLink> into, from;
        std::erase_if(m_Graph.links, [&](const MaterialLink& l) {
            if (l.toNode == call.id)
                into.push_back(l);
            else if (l.fromNode == call.id)
                from.push_back(l);
            return l.toNode == call.id || l.fromNode == call.id;
        });
        if (call.param.empty()) {
            Problem(outer, "no material function selected");
            return;
        }
        const std::string file = FileName(call.param);
        if (std::ranges::find(chain.files, call.param) != chain.files.end()) {
            Problem(outer, "material function '" + file + "' calls itself");
            return;
        }
        std::string                                error;
        const std::shared_ptr<const MaterialGraph> function = m_Load(call.param, &error);
        if (!function) {
            Problem(outer, "material function '" + file + "' cannot be loaded" + (error.empty() ? "" : ": " + error));
            return;
        }
        if (m_Graph.nodes.size() + function->nodes.size() > kMaxExpandedNodes) {
            Problem(outer, "the material functions expand to more than " + std::to_string(kMaxExpandedNodes) + " nodes");
            return;
        }
        chain.files.push_back(call.param);

        std::map<std::uint32_t, std::uint32_t> ids; // function node -> copy
        for (const MaterialNode& node : function->nodes) {
            if (node.type == kMaterialOutputNode) // only the function's own preview
                continue;
            if (const MaterialNodeDesc* desc = FindMaterialNodeType(node.type); desc && desc->param == MaterialNodeParam::Parameter) {
                Problem(outer, "material function '" + file + "' uses the parameter '" + node.param +
                                   "': give it an input instead");
                continue;
            }
            MaterialNode copy = node;
            copy.id           = m_Graph.nextId++;
            if (copy.type == kMaterialFunctionOutputNode)
                copy.type = kMaterialFunctionResultNode; // passes its value on
            ids[node.id]      = copy.id;
            m_Chains[copy.id] = chain;
            m_Graph.nodes.push_back(std::move(copy));
        }
        for (const MaterialLink& l : function->links)
            if (ids.contains(l.fromNode) && ids.contains(l.toNode))
                m_Graph.links.push_back({ids[l.fromNode], l.fromPin, ids[l.toNode], l.toPin});

        // Inputs: the caller's link, else the caller's value, else the function's default.
        const auto feed = [&](const std::string& pin) -> MaterialNode* {
            const MaterialNode* input = FindPinNode(*function, true, pin);
            if (!input) {
                Problem(outer, "material function '" + file + "' has no input '" + pin + "' (anymore)", false);
                return nullptr;
            }
            m_Graph.Disconnect(ids[input->id], kMaterialFunctionDefaultPin);
            return m_Graph.FindNode(ids[input->id]);
        };
        for (const MaterialPinValue& value : call.inputs)
            if (std::ranges::none_of(into, [&](const MaterialLink& l) { return l.toPin == value.pin; }))
                if (MaterialNode* input = feed(value.pin))
                    input->inputs = {{kMaterialFunctionDefaultPin, value.value}};
        for (const MaterialLink& l : into)
            if (const MaterialNode* input = feed(l.toPin))
                m_Graph.links.push_back({l.fromNode, l.fromPin, input->id, kMaterialFunctionDefaultPin});
        for (const MaterialLink& l : from) {
            if (const MaterialNode* output = FindPinNode(*function, false, l.fromPin))
                m_Graph.links.push_back({ids[output->id], "Value", l.toNode, l.toPin});
            else
                Problem(outer, "material function '" + file + "' has no output '" + l.fromPin + "'");
        }
    }

    MaterialGraph                  m_Graph;
    const MaterialFunctionLoader&  m_Load;
    std::vector<MaterialProblem>&  m_Problems;
    std::map<std::uint32_t, Chain> m_Chains; // copied nodes
};

} // namespace

bool IsMaterialFunctionInput(std::string_view type) { return type.starts_with("Function.Input"); }

bool IsMaterialFunctionFile(const std::filesystem::path& path)
{
    std::string e = PathToUtf8(path.extension());
    std::ranges::transform(e, e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return e == ".umatfn";
}

MaterialGraph MakeDefaultMaterialFunction()
{
    // Result = Color * Strength; the preview shows the first output.
    MaterialGraph       graph;
    const std::uint32_t preview  = graph.AddNode(kMaterialOutputNode, {560.0f, 0.0f});
    const std::uint32_t color    = graph.AddNode("Function.InputVector3", {0.0f, 0.0f}, "Color");
    const std::uint32_t strength = graph.AddNode("Function.InputScalar", {0.0f, 80.0f}, "Strength");
    const std::uint32_t multiply = graph.AddNode("Math.Multiply", {220.0f, 0.0f});
    const std::uint32_t result   = graph.AddNode(kMaterialFunctionOutputNode, {440.0f, 240.0f}, "Result");
    graph.SetInputValue(*graph.FindNode(color), kMaterialFunctionDefaultPin, glm::vec4(0.8f, 0.8f, 0.8f, 0.0f));
    graph.SetInputValue(*graph.FindNode(strength), kMaterialFunctionDefaultPin, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
    graph.Connect(color, "Value", multiply, "A");
    graph.Connect(strength, "Value", multiply, "B");
    graph.Connect(multiply, "Result", result, "Value");
    graph.Connect(multiply, "Result", preview, "BaseColor");
    return graph;
}

MaterialNodeDesc MaterialFunctionDesc(const std::string& path, const MaterialGraph* function)
{
    const MaterialNodeDesc* call = FindMaterialNodeType(kMaterialFunctionCallNode);
    MaterialNodeDesc        desc = call ? *call : MaterialNodeDesc{};
    if (!path.empty())
        desc.title = FileName(path);
    if (!function)
        return desc;
    // Pins from top to bottom, as the function's author placed them.
    std::vector<const MaterialNode*> nodes;
    for (const MaterialNode& node : function->nodes)
        if (IsMaterialFunctionInput(node.type) || node.type == kMaterialFunctionOutputNode)
            nodes.push_back(&node);
    std::ranges::stable_sort(nodes, [](const MaterialNode* a, const MaterialNode* b) {
        return a->position.y != b->position.y ? a->position.y < b->position.y : a->position.x < b->position.x;
    });
    for (const MaterialNode* node : nodes) {
        const bool input = IsMaterialFunctionInput(node->type);
        auto&      pins  = input ? desc.inputs : desc.outputs;
        if (node->param.empty() || std::ranges::any_of(pins, [&](const MaterialPinDesc& p) { return p.name == node->param; }))
            continue; // reported when the function itself is checked
        MaterialPinDesc pin{.name = node->param, .width = 0};
        if (input) {
            const MaterialNodeDesc* type = FindMaterialNodeType(node->type);
            pin.width    = type && !type->outputs.empty() ? type->outputs.front().width : 1;
            pin.fallback = function->InputValue(*node, kMaterialFunctionDefaultPin, glm::vec4(0.0f));
            if (function->LinkInto(node->id, kMaterialFunctionDefaultPin))
                pin.implicit = "the function's default";
        }
        pins.push_back(std::move(pin));
    }
    return desc;
}

MaterialGraph ExpandMaterialFunctions(const MaterialGraph& graph, const MaterialFunctionLoader& load,
                                      std::vector<MaterialProblem>& problems,
                                      std::map<std::uint32_t, MaterialNodeOrigin>& origins)
{
    // Files are read once per expansion, however often a function is called.
    std::map<std::string, std::shared_ptr<const MaterialGraph>> loaded;
    const MaterialFunctionLoader once = [&](const std::string& path, std::string* error) {
        if (const auto it = loaded.find(path); it != loaded.end())
            return it->second;
        std::shared_ptr<const MaterialGraph> function;
        if (load) {
            function = load(path, error);
        } else if (auto file = LoadMaterialGraph(PathFromUtf8(path), error)) {
            function = std::make_shared<const MaterialGraph>(std::move(*file));
        }
        loaded[path] = function;
        return function;
    };
    return Expander(graph, once, problems).Run(origins);
}

} // namespace Engine
