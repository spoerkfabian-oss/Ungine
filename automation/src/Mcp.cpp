#include "Automation/Mcp.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"

#include <algorithm>
#include <array>
#include <istream>
#include <ostream>
#include <string_view>

namespace Engine::Automation {

namespace {

constexpr std::array<std::string_view, 4> kVersions{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"}; // newest first

constexpr const char* kInstructions =
    "Ungine is a 3D game engine with an editor. These tools work on the project that is open in the running editor (the user sees every change "
    "at once; changes to the scene can be undone, written files cannot), or on the project's files when no editor is running. Start with `status`. Paths are relative to the project "
    "folder, entities are named by id or name, positions are meters with y up, forward is -z.\n"
    "Building a scene: component_list explains the components, entity_create and entity_set make and change entities, entity_list and "
    "entity_get show them. In the editor, look at the result with `camera` and `screenshot`, and save with scene_save.\n"
    "Game logic: write a blueprint with asset_write (asset_example shows the format, node_list the nodes), attach it with "
    "entity_set {\"components\":{\"script\":{\"graph\":\"Content/Scripts/X.ugraph\"}}}, then `play`, `log`, `screenshot` and `stop`.\n"
    "If changes are refused because remote control is off, ask the user to switch it on in the editor under Edit > Remote control.";

Json Error(const Json& id, int code, const std::string& message)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

std::string Dump(const Json& j) { return j.dump(-1, ' ', false, Json::error_handler_t::replace); }

} // namespace

std::string Base64(std::string_view bytes)
{
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string           out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const auto     at   = [&](std::size_t k) { return k < bytes.size() ? static_cast<unsigned char>(bytes[k]) : 0u; };
        const unsigned bits = at(i) << 16 | at(i + 1) << 8 | at(i + 2);
        out += kDigits[bits >> 18 & 63];
        out += kDigits[bits >> 12 & 63];
        out += i + 1 < bytes.size() ? kDigits[bits >> 6 & 63] : '=';
        out += i + 2 < bytes.size() ? kDigits[bits & 63] : '=';
    }
    return out;
}

Json McpServer::CallTool(const Json& parameters)
{
    const std::string name    = parameters.at("name").get<std::string>();
    Json              content = Json::array();
    try {
        const Json result = m_Dispatch(name, parameters.value("arguments", Json::object()));
        if (const auto image = result.is_object() ? result.find("image") : result.end(); result.is_object() && image != result.end() && image->is_string())
            if (const auto bytes = Vfs::ReadText(PathFromUtf8(image->get<std::string>())))
                content.push_back({{"type", "image"}, {"data", Base64(*bytes)}, {"mimeType", "image/png"}});
        content.push_back({{"type", "text"}, {"text", Dump(result)}});
        return {{"content", std::move(content)}, {"isError", false}};
    } catch (const std::exception& e) { // the model reads it and can try again
        content.push_back({{"type", "text"}, {"text", e.what()}});
        return {{"content", std::move(content)}, {"isError", true}};
    }
}

std::optional<Json> McpServer::Handle(const Json& message)
{
    if (!message.is_object() || message.value("jsonrpc", Json()) != "2.0")
        return Error(nullptr, -32600, "not a JSON-RPC 2.0 message");
    const auto method = message.find("method");
    if (method == message.end() || !method->is_string())
        return message.contains("result") || message.contains("error") ? std::nullopt // an answer: we never ask
                                                                       : std::optional(Error(message.value("id", Json()), -32600, "no method"));
    if (!message.contains("id"))
        return std::nullopt; // a notification
    const Json         id         = message["id"];
    const Json         parameters = message.value("params", Json::object());
    const std::string& name       = method->get_ref<const std::string&>();
    const auto         result     = [&](Json value) { return Json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(value)}}; };

    if (name == "initialize") {
        const Json        wanted  = parameters.is_object() ? parameters.value("protocolVersion", Json()) : Json();
        const std::string asked   = wanted.is_string() ? wanted.get<std::string>() : std::string();
        const std::string version = std::ranges::find(kVersions, asked) != kVersions.end() ? asked : std::string(kVersions.front());
        return result({{"protocolVersion", version},
                       {"capabilities", {{"tools", Json::object()}}},
                       {"serverInfo", {{"name", "ungine"}, {"title", "Ungine"}, {"version", UNGINE_VERSION}}},
                       {"instructions", kInstructions}});
    }
    if (name == "ping")
        return result(Json::object());
    if (name == "tools/list") {
        Json tools = Json::array();
        for (const Command& c : Commands())
            tools.push_back({{"name", c.name},
                             {"description", c.summary + (c.needs == Needs::Editor ? ". Needs the open editor" : "")},
                             {"inputSchema", c.parameters},
                             {"annotations", {{"readOnlyHint", c.readOnly}, {"destructiveHint", c.destructive}, {"openWorldHint", false}}}});
        return result({{"tools", std::move(tools)}});
    }
    if (name == "tools/call") {
        if (!parameters.is_object() || !parameters.contains("name") || !parameters["name"].is_string() || !FindCommand(parameters["name"].get<std::string>()))
            return Error(id, -32602, "unknown tool");
        return result(CallTool(parameters));
    }
    return Error(id, -32601, "unknown method '" + name + "'");
}

void McpServer::Run(std::istream& in, std::ostream& out)
{
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        const Json                message = Json::parse(line, nullptr, false);
        const std::optional<Json> answer  = message.is_discarded() ? Error(nullptr, -32700, "not valid JSON") : Handle(message);
        if (answer)
            out << Dump(*answer) << '\n' << std::flush;
    }
}

} // namespace Engine::Automation
