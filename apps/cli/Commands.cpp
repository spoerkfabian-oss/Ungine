#include "Commands.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace Cli {

std::span<const Command> Commands()
{
    static const std::vector<Command> commands = [] {
        std::vector<Command> list;
        AddProjectCommands(list);
        AddSceneCommands(list);
        AddBlueprintCommands(list);
        return list;
    }();
    return commands;
}

const Command* FindCommand(std::string_view name)
{
    std::string wanted(name);
    std::ranges::replace(wanted, '-', '_');
    const auto commands = Commands();
    const auto it       = std::ranges::find(commands, wanted, &Command::name);
    return it == commands.end() ? nullptr : &*it;
}

json InputSchema(const Command& command)
{
    json properties = json::object(), required = json::array();
    for (const Parameter& p : command.parameters) {
        properties[p.name] = {{"type", p.type}, {"description", p.description}};
        if (p.required)
            required.push_back(p.name);
    }
    return {{"type", "object"}, {"properties", std::move(properties)}, {"required", std::move(required)},
            {"additionalProperties", false}};
}

namespace {

bool HasType(const json& value, const std::string& type)
{
    if (type == "string")
        return value.is_string();
    if (type == "integer")
        return value.is_number_integer();
    if (type == "number")
        return value.is_number();
    if (type == "boolean")
        return value.is_boolean();
    if (type == "object")
        return value.is_object();
    return value.is_array();
}

} // namespace

namespace {

// The engine's numbers are floats: 0.4 instead of 0.4000000059604645, which reads back as the same float.
void ShortenFloats(json& value)
{
    if (value.is_structured()) {
        for (json& inner : value)
            ShortenFloats(inner);
    } else if (value.is_number_float()) {
        const double number = value.get<double>();
        const float  narrow = static_cast<float>(number);
        if (!std::isfinite(number) || static_cast<double>(narrow) != number)
            return; // a real double keeps its digits
        std::array<char, 64> text{};
        const auto written = std::to_chars(text.data(), text.data() + text.size(), narrow);
        double     shorter = 0.0;
        if (std::from_chars(text.data(), written.ptr, shorter).ec == std::errc())
            value = shorter;
    }
}

} // namespace

Result Execute(const Command& command, const Context& context, const json& arguments)
{
    if (!arguments.is_object())
        throw CommandError("the arguments must be a JSON object");
    for (const auto& [name, value] : arguments.items()) {
        const auto it = std::ranges::find(command.parameters, name, &Parameter::name);
        if (it == command.parameters.end())
            throw CommandError(command.name + " has no argument '" + name + "'");
        if (!value.is_null() && !HasType(value, it->type))
            throw CommandError("argument '" + name + "' must be of type " + it->type);
    }
    for (const Parameter& p : command.parameters)
        if (p.required && (!arguments.contains(p.name) || arguments[p.name].is_null()))
            throw CommandError(command.name + " needs the argument '" + p.name + "'");
    Result result = command.run(context, arguments);
    ShortenFloats(result.data);
    return result;
}

} // namespace Cli
