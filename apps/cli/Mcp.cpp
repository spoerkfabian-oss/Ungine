#include "Mcp.h"

#include "Engine/Core/SelfUpdate.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <istream>
#include <iterator>
#include <string_view>

namespace Cli {

namespace {

constexpr int kParseError = -32700, kInvalidRequest = -32600, kMethodNotFound = -32601, kInvalidParams = -32602;

// Newest first: answered when the client asks for a version not listed here.
constexpr std::array<std::string_view, 4> kProtocolVersions{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

constexpr const char* kInstructions =
    "Ungine is a game engine. These tools edit the files of a project (.ungineproj) without the editor. Start with "
    "project_info. Paths are relative to the project folder (\"Content/Scenes/Main.scene.json\"). Units: meters, "
    "Y is up, -Z is forward. Look up components with component_types and Blueprint nodes with "
    "blueprint_node_types before using them; wrong values are refused with the reason. After changes: "
    "check_project, then run_project with a screenshot to see the result. An open editor does not notice changed "
    "scenes and Blueprints until they are opened again, and saving there overwrites them.";

std::string Base64(const std::string& bytes)
{
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string           out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const auto     at    = [&](std::size_t k) { return k < bytes.size() ? static_cast<unsigned char>(bytes[k]) : 0u; };
        const unsigned group = at(i) << 16 | at(i + 1) << 8 | at(i + 2);
        out += kDigits[group >> 18];
        out += kDigits[group >> 12 & 63];
        out += i + 1 < bytes.size() ? kDigits[group >> 6 & 63] : '=';
        out += i + 2 < bytes.size() ? kDigits[group & 63] : '=';
    }
    return out;
}

json Text(std::string text) { return {{"type", "text"}, {"text", std::move(text)}}; }

// Text that is not UTF-8 (a damaged file) must not stop the server.
std::string Dump(const json& value, int indent = -1)
{
    return value.dump(indent, ' ', false, json::error_handler_t::replace);
}

json CallTool(const Context& context, const Command& command, const json& arguments)
{
    json content = json::array();
    try {
        const Result result = Execute(command, context, arguments);
        content.push_back(Text(Dump(result.data, 1)));
        for (const std::filesystem::path& image : result.images) {
            std::ifstream     file(image, std::ios::binary);
            const std::string bytes{std::istreambuf_iterator<char>(file), {}};
            content.push_back({{"type", "image"}, {"data", Base64(bytes)}, {"mimeType", "image/png"}});
        }
    } catch (const std::exception& e) {
        return {{"content", json::array({Text(e.what())})}, {"isError", true}};
    }
    return {{"content", std::move(content)}, {"isError", false}};
}

json ToolList()
{
    json tools = json::array();
    for (const Command& c : Commands())
        tools.push_back({{"name", c.name},
                         {"description", c.description},
                         {"inputSchema", InputSchema(c)},
                         {"annotations", {{"readOnlyHint", c.readOnly}, {"openWorldHint", false}}}});
    return tools;
}

json Error(const json& id, int code, const std::string& message)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

} // namespace

std::optional<json> AnswerMcp(const Context& context, const std::string& message)
{
    const json request = json::parse(message, nullptr, false);
    if (request.is_discarded())
        return Error(nullptr, kParseError, "not valid JSON");
    if (!request.is_object() || !request.contains("method") || !request["method"].is_string()) {
        // A response to a request of ours: we send none.
        if (request.is_object() && (request.contains("result") || request.contains("error")))
            return std::nullopt;
        return Error(nullptr, kInvalidRequest, "not a JSON-RPC request");
    }
    if (!request.contains("id"))
        return std::nullopt; // a notification
    const json        id     = request["id"];
    const std::string method = request["method"];
    const json        params = request.contains("params") && request["params"].is_object() ? request["params"] : json::object();
    const auto        answer = [&](json result) { return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}; };

    if (method == "initialize") {
        std::string version(kProtocolVersions.front());
        if (const auto it = params.find("protocolVersion"); it != params.end() && it->is_string())
            if (const std::string wanted = *it; std::ranges::find(kProtocolVersions, wanted) != kProtocolVersions.end())
                version = wanted;
        return answer({{"protocolVersion", version},
                       {"capabilities", {{"tools", json::object()}}},
                       {"serverInfo", {{"name", "ungine"}, {"version", std::to_string(Engine::EngineBuildNumber())}}},
                       {"instructions", kInstructions}});
    }
    if (method == "ping")
        return answer(json::object());
    if (method == "tools/list")
        return answer({{"tools", ToolList()}});
    if (method == "tools/call") {
        const auto     name    = params.find("name");
        const Command* command = name != params.end() && name->is_string() ? FindCommand(name->get<std::string>()) : nullptr;
        if (!command)
            return Error(id, kInvalidParams, "unknown tool");
        const auto arguments = params.find("arguments");
        return answer(CallTool(context, *command, arguments == params.end() || arguments->is_null() ? json::object() : *arguments));
    }
    return Error(id, kMethodNotFound, "unknown method '" + method + "'");
}

void ServeMcp(const Context& context, std::istream& in, std::FILE* out)
{
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        if (const std::optional<json> answer = AnswerMcp(context, line)) {
            const std::string text = Dump(*answer) + '\n';
            std::fwrite(text.data(), 1, text.size(), out);
            std::fflush(out);
        }
    }
}

} // namespace Cli
