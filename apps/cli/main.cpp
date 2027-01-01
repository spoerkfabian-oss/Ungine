// UngineCli: Ungine from the command line and for AI assistants.
//   ungine-cli <command> [value] [--name value ...] [--json '{...}'] [--project P] [--scene S]
//   ungine-cli help [command]
//   ungine-cli book <folder>  writes the learning book as web pages
//   ungine-cli mcp            MCP server on stdin / stdout (Claude Code and other clients start it)
//   ungine-cli setup-claude   adds that server to Claude Code
// The answer goes to stdout as JSON, messages go to stderr.
// Exit code 0: done; 1: the command failed; 2: wrong usage.
#include "Automation/Book.h"
#include "Automation/Commands.h"
#include "Automation/Mcp.h"
#include "Automation/Remote.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using namespace Engine;
using namespace Engine::Automation;

namespace {

struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string Dashes(std::string name)
{
    std::ranges::replace(name, '_', '-');
    return name;
}

void PrintHelp()
{
    std::printf("Ungine from the command line. Works in the open editor (Edit > Remote control must be on), else on the project's files.\n\n"
                "  ungine-cli <command> [--name value ...]\n"
                "  ungine-cli <command> --json '{\"name\": value, ...}'   all arguments as JSON (- reads them from stdin)\n"
                "  ungine-cli help <command>                             its arguments\n"
                "  ungine-cli setup-claude                               lets Claude Code use Ungine\n"
                "  ungine-cli book <folder>                              writes the learning book as web pages\n"
                "  ungine-cli mcp                                        MCP server on stdin/stdout (for any MCP client)\n\n"
                "  --project <folder or file>   default: the project of the current folder, else the one open in the editor\n\n");
    for (const Command& c : Commands())
        std::printf("  %-18s %s%s\n", Dashes(c.name).c_str(), c.summary.c_str(), c.needs == Needs::Editor ? " (editor)" : "");
}

void PrintHelp(const Command& c)
{
    std::printf("%s\n\n  ungine-cli %s", c.summary.c_str(), Dashes(c.name).c_str());
    const Json required = c.parameters.value("required", Json::array());
    for (const Json& name : required)
        std::printf(" --%s ...", name.get<std::string>().c_str());
    std::printf("\n\n");
    const Json& properties = c.parameters.at("properties");
    for (auto it = properties.begin(); it != properties.end(); ++it) {
        std::string choices;
        if (it->contains("enum"))
            for (const Json& choice : (*it)["enum"])
                choices += (choices.empty() ? " [" : " | ") + choice.get<std::string>();
        std::printf("  --%-16s %-8s %s%s\n", it.key().c_str(), it->value("type", std::string()).c_str(), it->value("description", std::string()).c_str(),
                    choices.empty() ? "" : (choices + "]").c_str());
    }
}

// "--position 1,2,3", "--entities Lamp,Door", "--components '{...}'", "--discard".
Json ParseValue(const Json& schema, const std::string& name, const std::string& text)
{
    const std::string type = schema.value("type", std::string());
    if (type == "string")
        return text;
    if (Json parsed = Json::parse(text, nullptr, false); !parsed.is_discarded() && (type != "array" || parsed.is_array()))
        return parsed;
    if (type != "array")
        throw UsageError("--" + name + " cannot be '" + text + "'");
    Json list = Json::array();
    for (std::size_t begin = 0; begin <= text.size();) {
        const std::size_t end = std::min(text.find(',', begin), text.size());
        if (end > begin)
            list.push_back(ParseValue(schema.at("items"), name, text.substr(begin, end - begin)));
        begin = end + 1;
    }
    return list;
}

Json ParseArguments(const Command& command, const std::vector<std::string>& args)
{
    Json        out        = Json::object();
    const Json& properties = command.parameters.at("properties");
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string name = args[i], value;
        bool        given = false;
        if (!name.starts_with("--")) { // the first required argument needs no name
            const Json required = command.parameters.value("required", Json::array());
            if (i != 0 || required.empty())
                throw UsageError("'" + name + "' is not expected here");
            value = std::exchange(name, required[0].get<std::string>());
            given = true;
        } else {
            name.erase(0, 2);
            if (const std::size_t equals = name.find('='); equals != std::string::npos) {
                value = name.substr(equals + 1);
                name.resize(equals);
                given = true;
            }
        }
        if (name == "json") {
            if (!given && ++i < args.size())
                value = args[i];
            if (value == "-")
                value.assign(std::istreambuf_iterator<char>(std::cin), {});
            const Json all = Json::parse(value, nullptr, false);
            if (!all.is_object())
                throw UsageError("--json needs a JSON object");
            out.update(all);
            continue;
        }
        auto schema = properties.find(name);
        if (schema == properties.end()) // --rotation-degrees for rotationDegrees
            for (auto it = properties.begin(); it != properties.end(); ++it) {
                std::string dashed;
                for (const char c : it.key())
                    dashed += c >= 'A' && c <= 'Z' ? std::string{'-', static_cast<char>(c - 'A' + 'a')} : std::string(1, c);
                if (dashed == name)
                    schema = it;
            }
        if (schema == properties.end())
            throw UsageError("there is no --" + name);
        if (schema->value("type", std::string()) == "boolean" && !given) {
            out[schema.key()] = true;
            continue;
        }
        if (!given && ++i >= args.size())
            throw UsageError("--" + name + " needs a value");
        out[schema.key()] = ParseValue(*schema, name, given ? value : args[i]);
    }
    return out;
}

int SetupClaude()
{
    const std::string self   = PathToUtf8(ExecutablePath());
    const auto        claude = FindProgram("claude");
    const std::string manual = "claude mcp add --scope user ungine -- \"" + self + "\" mcp";
    if (claude.empty()) {
        std::printf("Claude Code was not found in the PATH. Run this where it is installed:\n  %s\n", manual.c_str());
        return 1;
    }
    (void)RunProcess(claude, {"mcp", "remove", "--scope", "user", "ungine"}); // an older entry
    if (RunProcess(claude, {"mcp", "add", "--scope", "user", "ungine", "--", self, "mcp"}) != 0) {
        std::printf("Claude Code did not take the server. Try it by hand:\n  %s\n", manual.c_str());
        return 1;
    }
    std::printf("Claude Code can use Ungine now (start a new session; /mcp shows it).\n"
                "To let it work in the open editor, switch on Edit > Remote control there.\n");
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    Log::g_ConsoleToStderr = true; // stdout is the answer
    std::vector<std::string> args = CommandLineUtf8(argc, argv);
    args.erase(args.begin());
    const std::string name = args.empty() ? "help" : args.front();
    if (!args.empty())
        args.erase(args.begin());
    try {
        if (name == "help" || name == "--help" || name == "-h") {
            if (args.empty()) {
                PrintHelp();
                return 0;
            }
            const Command* command = FindCommand(args.front());
            if (!command)
                throw UsageError("there is no command '" + args.front() + "'");
            PrintHelp(*command);
            return 0;
        }
        if (name == "setup-claude")
            return SetupClaude();
        if (name == "book") {
            if (args.size() != 1)
                throw UsageError("ungine-cli book <folder>");
            std::string error;
            if (!WriteBookPages(BookDirectory(), PathFromUtf8(args.front()), &error))
                throw Failure(error);
            std::printf("%s\n", PathToUtf8(PathFromUtf8(args.front()) / "index.html").c_str());
            return 0;
        }
        if (name == "mcp") {
#ifdef _WIN32 // no \r\n
            (void)_setmode(_fileno(stdin), _O_BINARY);
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            std::ios::sync_with_stdio(false);
            Router::Options options;
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (args[i] != "--project" || i + 1 >= args.size())
                    throw UsageError("mcp only takes --project <folder or file>");
                options.project = PathFromUtf8(args[++i]);
            }
            Router router(std::move(options));
            McpServer([&](const std::string& command, const Json& arguments) { return router.Run(command, arguments); }).Run(std::cin, std::cout);
            return 0;
        }
        const Command* command = FindCommand(name);
        if (!command)
            throw UsageError("there is no command '" + name + "'");
        if (std::ranges::find(args, "--help") != args.end()) {
            PrintHelp(*command);
            return 0;
        }
        const Json        result = Router({}).Run(command->name, ParseArguments(*command, args));
        const std::string text   = result.dump(2, ' ', false, Json::error_handler_t::replace);
        std::printf("%s\n", text.c_str());
        return 0;
    } catch (const UsageError& e) {
        std::fprintf(stderr, "%s (ungine-cli help%s)\n", e.what(), FindCommand(name) ? (" " + name).c_str() : "");
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
