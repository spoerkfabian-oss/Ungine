#pragma once
// The commands of UngineCli: one list, used by the command line (main.cpp) and by the MCP server
// (Mcp.cpp), so both can do the same. Commands work on the files of a project, without a window and
// without Vulkan (run_project starts the player as its own process).
#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace Cli {

using json = nlohmann::json;

// A problem the caller can fix (wrong name, wrong value, file missing): the message says how.
struct CommandError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Context {
    std::filesystem::path project; // used when a command has no "project" argument; may be empty
};

struct Result {
    json                               data;
    std::vector<std::filesystem::path> images; // PNG files (the MCP server sends their content)
};

struct Parameter {
    std::string name;
    std::string type; // JSON schema type: string, integer, number, boolean, object, array
    std::string description;
    bool        required = false;
};

struct Command {
    std::string            name; // snake_case
    std::string            description;
    std::vector<Parameter> parameters;
    bool                   readOnly = false;
    std::function<Result(const Context&, const json& arguments)> run;
};

[[nodiscard]] std::span<const Command> Commands();
[[nodiscard]] const Command*           FindCommand(std::string_view name); // '-' and '_' are the same
[[nodiscard]] json                     InputSchema(const Command& command);
// Checks the arguments (unknown, missing, wrong type), then runs. Throws CommandError or
// std::runtime_error.
[[nodiscard]] Result Execute(const Command& command, const Context& context, const json& arguments);

// The parts of the list, one per file.
void AddProjectCommands(std::vector<Command>& commands);
void AddSceneCommands(std::vector<Command>& commands);
void AddBlueprintCommands(std::vector<Command>& commands);

} // namespace Cli
