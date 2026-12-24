// UngineCli: edit, check, run and package projects from the command line, or serve the same
// commands to AI assistants over the Model Context Protocol.
//   UngineCli help [command]
//   UngineCli <command> [--argument value ...] [--json '{...}' | --json @file]
//   UngineCli mcp [--project <project.ungineproj>]
// The result is JSON on stdout; log messages go to stderr. Exit code 0: done; 1: refused or
// failed; 2: wrong command line.
#include "Mcp.h"
#include "ProjectFiles.h"

#include "Engine/Core/Platform.h"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace Cli;

namespace {

// The engine logs to stdout, which must hold only the result: whatever writes there from now on
// goes to stderr, and the returned stream is the real stdout.
std::FILE* TakeStdout()
{
    std::fflush(stdout);
#ifdef _WIN32
    const int real = _dup(1);
    _dup2(2, 1);
    _setmode(real, _O_BINARY);
    return _fdopen(real, "wb");
#else
    const int real = fcntl(1, F_DUPFD_CLOEXEC, 3); // not for the programs we start: a reader would wait for them
    dup2(2, 1);
    return fdopen(real, "wb");
#endif
}

void PrintHelp(std::FILE* out)
{
    std::fputs("UngineCli <command> [--argument value ...] [--json '{...}' | --json @file]\n"
               "UngineCli help <command>              what a command does and its arguments\n"
               "UngineCli mcp [--project <file>]      MCP server on stdin / stdout\n\nCommands:\n",
               out);
    for (const Command& c : Commands())
        std::fprintf(out, "  %-24s %s\n", c.name.c_str(), c.description.substr(0, c.description.find(". ")).c_str());
}

void PrintHelp(std::FILE* out, const Command& command)
{
    std::fprintf(out, "%s\n\n%s\n\n", command.name.c_str(), command.description.c_str());
    for (const Parameter& p : command.parameters)
        std::fprintf(out, "  --%s <%s>%s\n      %s\n", p.name.c_str(), p.type.c_str(), p.required ? " (needed)" : "",
                     p.description.c_str());
}

json ParseJson(const std::string& text, const std::string& what)
{
    json value = json::parse(text, nullptr, false);
    if (value.is_discarded())
        throw CommandError(what + " is not valid JSON");
    return value;
}

json ParseArguments(const Command& command, const std::vector<std::string>& args)
{
    json arguments = json::object();
    for (std::size_t i = 2; i < args.size(); ++i) {
        if (!args[i].starts_with("--"))
            throw CommandError("unexpected '" + args[i] + "' (arguments are --name value)");
        std::string name = args[i].substr(2);
        for (char& c : name)
            c = c == '-' ? '_' : c;
        const Parameter* parameter = nullptr;
        for (const Parameter& p : command.parameters)
            if (p.name == name)
                parameter = &p;
        const bool last = i + 1 >= args.size();
        if (parameter && parameter->type == "boolean" && (last || args[i + 1].starts_with("--"))) {
            arguments[name] = true;
            continue;
        }
        if (last)
            throw CommandError("--" + name + " needs a value");
        const std::string& value = args[++i];
        if (name == "json") {
            std::string text = value;
            if (value.starts_with('@')) {
                std::ifstream file(Engine::PathFromUtf8(value.substr(1)), std::ios::binary);
                if (!file)
                    throw CommandError("cannot read '" + value.substr(1) + "'");
                text.assign(std::istreambuf_iterator<char>(file), {});
            }
            const json more = ParseJson(text, "--json");
            if (!more.is_object())
                throw CommandError("--json must be an object");
            arguments.update(more);
        } else if (!parameter) {
            throw CommandError(command.name + " has no argument --" + name);
        } else {
            arguments[name] = parameter->type == "string" ? json(value) : ParseJson(value, "--" + name);
        }
    }
    return arguments;
}

} // namespace

int main(int argc, char** argv)
{
    std::FILE*                     out  = TakeStdout();
    const std::vector<std::string> args = Engine::CommandLineUtf8(argc, argv);
    if (!out)
        return 1;
    const std::string name = args.size() > 1 ? args[1] : "help";
    if (name == "help" || name == "--help" || name == "-h") {
        const Command* command = args.size() > 2 ? FindCommand(args[2]) : nullptr;
        if (command)
            PrintHelp(out, *command);
        else
            PrintHelp(out);
        std::fclose(out);
        return 0;
    }
    if (name == "mcp") {
        Context context;
        if (args.size() == 4 && args[2] == "--project")
            context.project = Engine::PathFromUtf8(args[3]);
        else if (args.size() != 2) {
            std::fputs("usage: UngineCli mcp [--project <project.ungineproj>]\n", stderr);
            return 2;
        }
        std::ios::sync_with_stdio(false);
        ServeMcp(context, std::cin, out);
        std::fclose(out);
        return 0;
    }
    const Command* command = FindCommand(name);
    if (!command) {
        std::fprintf(stderr, "UngineCli has no command '%s' (see: UngineCli help)\n", name.c_str());
        return 2;
    }
    json arguments;
    try {
        arguments = ParseArguments(*command, args);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 2;
    }
    try {
        const Result      result = Execute(*command, {}, arguments);
        const std::string text   = result.data.dump(2, ' ', false, json::error_handler_t::replace) + '\n';
        std::fwrite(text.data(), 1, text.size(), out);
        const bool written = std::fclose(out) == 0;
        return written ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
