#include "Engine/Scene/SceneChanges.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <stdexcept>
#include <unordered_map>

namespace Engine {

namespace {
using Json = nlohmann::json;
constexpr std::size_t kMaxText = 48; // bytes of a value

// "halfExtents" -> "half extents"
std::string Words(std::string_view key)
{
    std::string out;
    for (const char c : key) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isupper(u) && !out.empty())
            out += ' ';
        out += static_cast<char>(std::tolower(u));
    }
    return out;
}

std::string Shortened(std::string text)
{
    if (text.size() <= kMaxText)
        return text;
    std::size_t end = kMaxText;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) // not inside a UTF-8 character
        --end;
    return text.substr(0, end) + "...";
}

bool IsVector(const Json& j)
{
    return j.is_array() && !j.empty() && j.size() <= 4 && std::ranges::all_of(j, [](const Json& v) { return v.is_number(); });
}

std::string Number(const Json& j)
{
    if (j.is_number_integer())
        return j.dump();
    char text[32];
    std::snprintf(text, sizeof text, "%.4g", j.get<double>());
    return std::string_view(text) == "-0" ? "0" : text;
}

std::string Value(const Json& j)
{
    if (j.is_boolean())
        return j.get<bool>() ? "on" : "off";
    if (j.is_number())
        return Number(j);
    if (j.is_string())
        return j.get_ref<const std::string&>().empty() ? "(empty)" : Shortened(j.get<std::string>());
    if (j.is_null())
        return "(none)";
    if (IsVector(j)) {
        std::string out;
        for (const Json& v : j)
            out += (out.empty() ? "" : ", ") + Number(v);
        return out;
    }
    return j.is_array() ? std::to_string(j.size()) + " entries" : "...";
}

bool Plain(const Json& j) { return !j.is_object() && (!j.is_array() || IsVector(j)); }

void Compare(const Json& before, const Json& after, const std::string& path, SceneChange& change)
{
    if (before == after)
        return;
    const auto add = [&](std::string text) {
        if (change.details.size() < kMaxChangeDetails)
            change.details.push_back(std::move(text));
        else
            ++change.more;
    };
    if (before.is_object() && after.is_object()) {
        const auto below = [&](const std::string& key) { return path.empty() ? Words(key) : path + ", " + Words(key); };
        for (const auto& [key, value] : after.items()) {
            if (const auto old = before.find(key); old != before.end())
                Compare(*old, value, below(key), change);
            else
                add(below(key) + (Plain(value) ? ": " + Value(value) : "") + " (new)");
        }
        for (const auto& [key, value] : before.items())
            if (!after.contains(key))
                add(below(key) + " (removed)");
        return;
    }
    std::string a = Value(before), b = Value(after);
    add(a == b ? path + " changed" : path + ": " + a + " -> " + b);
}

Json Parsed(std::string_view text)
{
    Json scene = Json::parse(text, nullptr, false);
    if (!scene.is_object() || !scene.contains("entities") || !scene["entities"].is_array())
        throw std::runtime_error("not a scene");
    for (const Json& e : scene["entities"])
        if (!e.is_object() || !e.contains("uuid") || !e["uuid"].is_number_unsigned())
            throw std::runtime_error("not a scene");
    return scene;
}

std::string NameOf(const Json& entity)
{
    const auto it = entity.find("name");
    return it != entity.end() && it->is_string() ? it->get<std::string>() : std::string();
}
} // namespace

std::vector<SceneChange> CompareScenes(std::string_view beforeText, std::string_view afterText)
{
    const Json before = Parsed(beforeText), after = Parsed(afterText);

    std::vector<SceneChange> out;
    SceneChange              settings;
    for (const char* part : {"renderer", "physics"}) {
        const Json a = before.value(part, Json::object()), b = after.value(part, Json::object());
        Compare(a, b, "", settings);
    }
    if (!settings.details.empty())
        out.push_back(std::move(settings));

    std::unordered_map<std::uint64_t, const Json*> old;
    for (const Json& e : before["entities"])
        old.emplace(e["uuid"].get<std::uint64_t>(), &e);
    std::unordered_map<std::uint64_t, std::string> names; // parents are written as names
    for (const Json* entities : {&after["entities"], &before["entities"]})
        for (const Json& e : *entities)
            names.emplace(e["uuid"].get<std::uint64_t>(), NameOf(e));
    const auto parentName = [&](const Json& e) -> std::string {
        const auto it = e.find("parent");
        if (it == e.end() || !it->is_number_unsigned() || it->get<std::uint64_t>() == 0)
            return "(none)";
        const auto found = names.find(it->get<std::uint64_t>());
        return found == names.end() ? "?" : found->second;
    };

    for (const Json& e : after["entities"]) {
        const auto  uuid = e["uuid"].get<std::uint64_t>();
        SceneChange change;
        change.uuid = uuid;
        change.name = NameOf(e);
        const auto  it = old.find(uuid);
        if (it == old.end()) {
            change.kind = SceneChange::Kind::Added;
            out.push_back(std::move(change));
            continue;
        }
        const Json& was = *it->second;
        old.erase(it);
        if (was == e)
            continue;
        if (was.value("parent", Json(0)) != e.value("parent", Json(0)))
            change.details.push_back("below: " + parentName(was) + " -> " + parentName(e));
        Json a = was, b = e;
        for (Json* j : {&a, &b})
            j->erase("parent");
        // Position, rotation and size stand for themselves.
        for (Json* j : {&a, &b})
            if (const auto t = j->find("transform"); t != j->end() && t->is_object()) {
                const Json parts = *t;
                j->erase("transform");
                for (const auto& [key, value] : parts.items())
                    (*j)[key == "rotation" ? "turned" : key == "scale" ? "size" : key] = value;
            }
        if (a.contains("turned") && b.contains("turned") && a["turned"] != b["turned"]) { // a quaternion says nothing to people
            change.details.push_back("turned");
            a["turned"] = b["turned"];
        }
        Compare(a, b, "", change);
        if (!change.details.empty())
            out.push_back(std::move(change));
    }
    for (const Json& e : before["entities"])
        if (const auto uuid = e["uuid"].get<std::uint64_t>(); old.contains(uuid)) {
            SceneChange change;
            change.kind = SceneChange::Kind::Removed;
            change.uuid = uuid;
            change.name = NameOf(e);
            out.push_back(std::move(change));
        }
    return out;
}

} // namespace Engine
