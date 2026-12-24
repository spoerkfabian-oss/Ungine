#pragma once
#include "Automation/Commands.h"

#include <functional>
#include <iosfwd>
#include <optional>
#include <string>

namespace Engine::Automation {

// Model Context Protocol server (JSON-RPC 2.0, one message per line): every command is a tool.
class McpServer {
public:
    using Dispatch = std::function<Json(const std::string& command, const Json& arguments)>; // throws a Failure
    explicit McpServer(Dispatch dispatch) : m_Dispatch(std::move(dispatch)) {}

    // The answer to one message; nullopt for notifications.
    [[nodiscard]] std::optional<Json> Handle(const Json& message);
    // Reads until the input ends.
    void Run(std::istream& in, std::ostream& out);

private:
    [[nodiscard]] Json CallTool(const Json& parameters);
    Dispatch           m_Dispatch;
};

[[nodiscard]] std::string Base64(std::string_view bytes);

} // namespace Engine::Automation
