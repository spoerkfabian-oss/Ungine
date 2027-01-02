#include "Engine/Ai/BehaviorTree.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/MathUtil.h"
#include "Engine/Core/Platform.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <functional>
#include <set>
#include <system_error>

namespace Engine {

namespace fs = std::filesystem;
using json   = nlohmann::json;

namespace {

using Kind = BehaviorSettingDesc::Kind;
using Type = BehaviorNodeType;

constexpr std::array kValueTypes{"bool", "number", "text", "place", "entity"};
static_assert(kValueTypes.size() == static_cast<std::size_t>(AiValueType::Count));

BehaviorSettingDesc Number(std::string key, std::string label, float fallback, float min, float max, std::string unit,
                           std::string tooltip)
{
    return {std::move(key), std::move(label), std::move(tooltip), Kind::Number, fallback, min, max, std::move(unit), {}};
}
BehaviorSettingDesc Flag(std::string key, std::string label, bool fallback, std::string tooltip)
{
    return {std::move(key), std::move(label), std::move(tooltip), Kind::Bool, fallback, 0.0f, 0.0f, {}, {}};
}
BehaviorSettingDesc Text(std::string key, std::string label, std::string fallback, std::string tooltip)
{
    return {std::move(key), std::move(label), std::move(tooltip), Kind::Text, std::move(fallback), 0.0f, 0.0f, {}, {}};
}
BehaviorSettingDesc ValueName(std::string tooltip)
{
    return {"value", "Value", std::move(tooltip), Kind::ValueName, std::string(), 0.0f, 0.0f, {}, {}};
}
BehaviorSettingDesc Place(std::string fallback)
{
    return {"place", "Place", "Where to", Kind::Choice, std::move(fallback), 0.0f, 0.0f, {},
            {{"lastKnown", "Last known place"}, {"noise", "The noise"}, {"home", "Home (where it started)"},
             {"target", "The target"}, {"value", "A saved value"}}};
}
BehaviorSettingDesc Speed(float fallback)
{
    return Number("speed", "Speed", fallback, 0.0f, 50.0f, "m/s", "How fast it moves (0: the speed of its Nav Agent)");
}

std::vector<BehaviorNodeDesc> BuildTypes()
{
    std::vector<BehaviorNodeDesc> t;
    const auto add = [&](Type type, const char* id, const char* title, BehaviorNodeKind kind, const char* tooltip,
                         std::vector<BehaviorSettingDesc> settings = {}) {
        t.push_back({type, id, title, kind, tooltip, std::move(settings)});
    };
    using enum BehaviorNodeKind;
    add(Type::Selector, "selector", "First that works", Flow,
        "Tries its boxes from the top and does the first one that works. When a question further up becomes true, it switches to it at once");
    add(Type::Sequence, "sequence", "One after the other", Flow,
        "Does its boxes in order and stops when one does not work. Questions already answered must stay true meanwhile");
    add(Type::Parallel, "parallel", "At the same time", Flow,
        "Does all its boxes at once; done when the first one is done (the others start again until then)");
    add(Type::Random, "random", "One at random", Flow, "Picks one of its boxes at random and does it");

    add(Type::Invert, "invert", "Not", Wrapper, "Turns the answer of the box below around");
    add(Type::Succeed, "succeed", "Always fine", Wrapper, "Counts as worked, even when the box below did not");
    add(Type::Repeat, "repeat", "Repeat", Wrapper, "Does the box below several times",
        {Number("times", "Times", 0.0f, 0.0f, 1000.0f, "", "0: for ever")});
    add(Type::Cooldown, "cooldown", "Not again for a while", Wrapper, "After the box below ended it does not work for this long",
        {Number("seconds", "Pause", 5.0f, 0.0f, 3600.0f, "s", "How long")});
    add(Type::TimeLimit, "timeLimit", "Time limit", Wrapper, "Gives the box below up after this long",
        {Number("seconds", "At most", 10.0f, 0.1f, 3600.0f, "s", "How long")});

    add(Type::SeesTarget, "seesTarget", "Sees a target?", Question, "It sees somebody of another team right now");
    add(Type::RemembersTarget, "remembersTarget", "Remembers a target?", Question,
        "It noticed a target (seen, touched, hurt by it or told by its team) and has not forgotten it yet");
    add(Type::Suspicious, "suspicious", "Is suspicious?", Question, "It notices something but is not sure yet",
        {Number("level", "From", 0.4f, 0.05f, 1.0f, "", "0: nothing, 1: sure")});
    add(Type::HeardNoise, "heardNoise", "Heard a noise?", Question, "It heard a noise and has not forgotten it yet");
    add(Type::WasHurt, "wasHurt", "Was hurt?", Question, "Somebody hurt it a short time ago (Blueprint: Apply Damage)",
        {Number("seconds", "Within", 3.0f, 0.1f, 600.0f, "s", "How long ago at most")});
    add(Type::WasTouched, "wasTouched", "Was touched?", Question, "Somebody of another team touched it a short time ago",
        {Number("seconds", "Within", 2.0f, 0.1f, 600.0f, "s", "How long ago at most")});
    add(Type::Alarmed, "alarmed", "Was it alarmed?", Question, "Its team told it about the target");
    add(Type::TargetWithin, "targetWithin", "Is the target near?", Question, "The target it remembers is at most this far away",
        {Number("distance", "Distance", 5.0f, 0.1f, 1000.0f, "m", "At most this far")});
    add(Type::HealthBelow, "healthBelow", "Is its health low?", Question, "Its Health is below this part of the maximum (never without Health)",
        {Number("percent", "Below", 30.0f, 1.0f, 100.0f, "%", "Of its maximum")});
    add(Type::Value, "value", "Compare a value", Question, "Compares a value of the memory",
        {ValueName("The value to look at"),
         {"compare", "Is", "How to compare", Kind::Choice, std::string("equal"), 0.0f, 0.0f, {},
          {{"equal", "equal to"}, {"notEqual", "not equal to"}, {"greater", "greater than"}, {"less", "less than"}, {"set", "set (not empty)"}}},
         Text("with", "Than / to", "true", "true, a number or a text")});
    add(Type::Chance, "chance", "By chance", Question, "Works only sometimes",
        {Number("percent", "Works in", 50.0f, 0.0f, 100.0f, "%", "Of 100 tries")});

    add(Type::MoveTo, "moveTo", "Go to a place", Action, "Walks there on the navmesh; does not work when there is no way",
        {Place("lastKnown"), ValueName("The saved place or entity (Place: a saved value)"), Speed(0.0f),
         Number("distance", "Stop at", 0.6f, 0.05f, 100.0f, "m", "Arrived within this distance")});
    add(Type::Chase, "chase", "Chase the target", Action, "Follows the target; without seeing it, to the place it was last noticed",
        {Speed(4.5f), Number("distance", "Stop at", 1.5f, 0.1f, 100.0f, "m", "Done this close to the target"),
         Flag("keep", "Keep following", false, "Never done: stays behind the target")});
    add(Type::Flee, "flee", "Run away", Action, "Runs away from the target until it is far enough away",
        {Speed(5.0f), Number("distance", "Until", 12.0f, 1.0f, 500.0f, "m", "Safe at this distance")});
    add(Type::Patrol, "patrol", "Patrol", Action,
        "Walks from point to point of its patrol route (AI Controller: Patrol route), for ever. Without a route it goes home and stays there",
        {Speed(0.0f), Number("pause", "Pause", 2.0f, 0.0f, 600.0f, "s", "Wait at each point"),
         Flag("back", "Back and forth", false, "Walks the route back instead of starting again at the first point")});
    add(Type::Wander, "wander", "Walk around", Action, "Walks to random places around its home, for ever",
        {Speed(0.0f), Number("radius", "Radius", 8.0f, 0.5f, 500.0f, "m", "How far from home"),
         Number("pause", "Pause", 2.0f, 0.0f, 600.0f, "s", "Wait at each place")});
    add(Type::LookAround, "lookAround", "Look around", Action, "Stands and looks left and right",
        {Number("seconds", "For", 4.0f, 0.1f, 600.0f, "s", "How long"),
         Number("angle", "To each side", 70.0f, 5.0f, 180.0f, "deg", "How far it turns")});
    add(Type::Face, "face", "Turn to a place", Action, "Turns on the spot until it looks there",
        {Place("target"), ValueName("The saved place or entity (Place: a saved value)")});
    add(Type::Attack, "attack", "Attack the target", Action,
        "Hits the target when it is close enough: takes its Health, On Damage in its Blueprint. Does not work when it is too far away",
        {Number("damage", "Damage", 10.0f, 0.0f, 100000.0f, "", "Health it takes (also the Amount of On Damage)"),
         Number("reach", "Reach", 2.0f, 0.1f, 500.0f, "m", "How far it hits"),
         Number("windUp", "Wind up", 0.3f, 0.0f, 60.0f, "s", "Time before the hit (to dodge)"),
         Number("pause", "Pause", 0.7f, 0.0f, 60.0f, "s", "Time after the hit"),
         Text("event", "Blueprint event", "", "Custom event of its own Blueprint when it starts (animation, sound)")});
    add(Type::Wait, "wait", "Wait", Action, "Stands still for a while",
        {Number("seconds", "For", 2.0f, 0.0f, 3600.0f, "s", "How long"),
         Number("random", "Up to more", 0.0f, 0.0f, 3600.0f, "s", "Random extra time")});
    add(Type::Stop, "stop", "Stand still", Action, "Stops walking");
    add(Type::CallTeam, "callTeam", "Alarm the team", Action, "Tells its team where the target is",
        {Number("radius", "Radius", 20.0f, 0.5f, 1000.0f, "m", "How far the call reaches")});
    add(Type::MakeNoise, "makeNoise", "Make a noise", Action, "Others hear it (their own team does not mind)",
        {Number("radius", "Heard within", 10.0f, 0.5f, 1000.0f, "m", "Half of it through walls")});
    add(Type::Forget, "forget", "Forget", Action, "Forgets the target and the noise");
    add(Type::RunEvent, "runEvent", "Blueprint event", Action, "Runs a custom event of its Blueprint",
        {Text("event", "Event", "", "Name of the custom event"),
         Number("seconds", "Then wait", 0.0f, 0.0f, 600.0f, "s", "Time for what the event does")});
    add(Type::SetValue, "setValue", "Set a value", Action, "Writes a value of the memory",
        {ValueName("The value to write"), Text("to", "To", "true", "true / false, a number, a text or a place (1 0 3)")});
    add(Type::SavePlace, "savePlace", "Remember a place", Action, "Writes a place into a value of the memory",
        {Place("lastKnown"), ValueName("The value to write (a place, or an entity for The target)")});
    add(Type::SetAnimation, "setAnimation", "Set an animation value", Action,
        "Sets a parameter of the animation graph on it or below it",
        {Text("parameter", "Parameter", "", "Name in the animation graph"),
         Number("number", "To", 1.0f, -100000.0f, 100000.0f, "", "Switches: 0 is off, anything else on; triggers fire")});
    return t;
}

const BehaviorSettingDesc* FindSetting(BehaviorNodeType type, std::string_view key)
{
    const std::vector<BehaviorSettingDesc>& settings = Describe(type).settings;
    const auto it = std::ranges::find(settings, key, &BehaviorSettingDesc::key);
    return it == settings.end() ? nullptr : &*it;
}

template <class T>
const T* Setting(const BehaviorNode& node, std::string_view key)
{
    const auto it = std::ranges::find(node.settings, key, &std::pair<std::string, BehaviorSetting>::first);
    if (it != node.settings.end())
        if (const T* value = std::get_if<T>(&it->second))
            return value;
    const BehaviorSettingDesc* desc = FindSetting(node.type, key);
    return desc ? std::get_if<T>(&desc->fallback) : nullptr;
}

// Trimmed number text ("3.5", "2").
std::string Short(float value)
{
    std::string s = std::format("{:.2f}", value);
    while (s.back() == '0')
        s.pop_back();
    if (s.back() == '.')
        s.pop_back();
    return s == "-0" ? "0" : s;
}

template <class Node, class Fn>
void Walk(Node& node, Fn&& fn)
{
    fn(node);
    for (auto& child : node.children)
        Walk(child, fn);
}

std::size_t Depth(const BehaviorNode& node)
{
    std::size_t depth = 0;
    for (const BehaviorNode& child : node.children)
        depth = std::max(depth, Depth(child));
    return depth + 1;
}

// Boxes from the root down to `id` (1: the root itself); 0: not in the tree.
std::size_t Level(const BehaviorNode& node, std::uint32_t id)
{
    if (node.id == id)
        return 1;
    for (const BehaviorNode& child : node.children)
        if (const std::size_t level = Level(child, id))
            return level + 1;
    return 0;
}

std::optional<AiValue> ValueFromJson(const json& j, AiValueType type)
{
    switch (type) {
    case AiValueType::Bool:
        if (j.is_boolean())
            return AiValue(j.get<bool>());
        break;
    case AiValueType::Number:
        if (j.is_number() && std::isfinite(j.get<float>()))
            return AiValue(j.get<float>());
        break;
    case AiValueType::Text:
        if (j.is_string())
            return AiValue(j.get<std::string>());
        break;
    case AiValueType::Place:
        if (j.is_array() && j.size() == 3 && std::ranges::all_of(j, [](const json& c) { return c.is_number(); })) {
            const glm::vec3 v(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
            if (IsFinite(v))
                return AiValue(v);
        }
        break;
    case AiValueType::Entity:
    case AiValueType::Count: return AiValue(NullEntity);
    }
    return std::nullopt;
}

json ValueToJson(const AiValue& value)
{
    if (const auto* b = std::get_if<bool>(&value))
        return *b;
    if (const auto* f = std::get_if<float>(&value))
        return *f;
    if (const auto* s = std::get_if<std::string>(&value))
        return *s;
    if (const auto* v = std::get_if<glm::vec3>(&value))
        return json::array({v->x, v->y, v->z});
    return nullptr;
}

json NodeToJson(const BehaviorNode& node)
{
    json j{{"id", node.id}, {"type", Describe(node.type).id}};
    if (!node.note.empty())
        j["note"] = node.note;
    if (!node.enabled)
        j["enabled"] = false;
    if (!node.settings.empty()) {
        json settings = json::object();
        for (const auto& [key, value] : node.settings)
            settings[key] = std::visit([](const auto& v) { return json(v); }, value);
        j["settings"] = std::move(settings);
    }
    if (!node.children.empty()) {
        json children = json::array();
        for (const BehaviorNode& child : node.children)
            children.push_back(NodeToJson(child));
        j["children"] = std::move(children);
    }
    return j;
}

struct Reader {
    std::set<std::uint32_t>   ids{};
    std::size_t               count = 0;
    std::vector<std::string>* warnings = nullptr;

    void Warn(std::string text) const
    {
        if (warnings)
            warnings->push_back(std::move(text));
    }

    std::optional<BehaviorNode> Node(const json& j, std::size_t depth)
    {
        if (!j.is_object())
            return std::nullopt;
        const auto        typeIt = j.find("type");
        const std::string type   = typeIt != j.end() && typeIt->is_string() ? typeIt->get<std::string>() : std::string();
        const BehaviorNodeDesc* desc = FindBehaviorNodeType(type);
        if (!desc) {
            Warn("a box of the unknown type '" + type + "' was left out");
            return std::nullopt;
        }
        if (depth > BehaviorTree::kMaxDepth || ++count > BehaviorTree::kMaxNodes) {
            Warn(depth > BehaviorTree::kMaxDepth ? "boxes below the 32nd level were left out" : "boxes after the 1000th were left out");
            return std::nullopt;
        }
        BehaviorNode node;
        node.type = desc->type;
        if (const auto it = j.find("id"); it != j.end() && it->is_number_unsigned() && it->get<std::uint64_t>() < 1'000'000)
            node.id = it->get<std::uint32_t>();
        if (node.id != 0 && !ids.insert(node.id).second)
            node.id = 0; // twice: gets a new one
        if (const auto it = j.find("note"); it != j.end() && it->is_string())
            node.note = it->get<std::string>();
        if (const auto it = j.find("enabled"); it != j.end() && it->is_boolean())
            node.enabled = it->get<bool>();
        if (const auto it = j.find("settings"); it != j.end() && it->is_object())
            for (const auto& [key, value] : it->items()) {
                const BehaviorSettingDesc* setting = FindSetting(node.type, key);
                if (!setting) {
                    Warn("'" + desc->title + "' has no setting '" + key + "'");
                    continue;
                }
                if (std::holds_alternative<bool>(setting->fallback) && value.is_boolean())
                    node.Set(key, value.get<bool>());
                else if (std::holds_alternative<float>(setting->fallback) && value.is_number())
                    node.Set(key, static_cast<float>(std::clamp(value.get<double>(), double{setting->min}, double{setting->max})));
                else if (std::holds_alternative<std::string>(setting->fallback) && value.is_string())
                    node.Set(key, value.get<std::string>());
                else
                    Warn("'" + desc->title + "': the setting '" + key + "' has the wrong type");
            }
        if (const auto it = j.find("children"); it != j.end() && it->is_array())
            for (const json& child : *it) {
                if (node.children.size() >= MaxBehaviorChildren(desc->kind)) {
                    Warn("'" + desc->title + "' has too many boxes below it");
                    break;
                }
                if (auto read = Node(child, depth + 1))
                    node.children.push_back(std::move(*read));
            }
        return node;
    }
};

BehaviorNode Box(BehaviorNodeType type, std::vector<std::pair<std::string, BehaviorSetting>> settings = {},
                 std::vector<BehaviorNode> children = {}, std::string note = {})
{
    BehaviorNode node;
    node.type     = type;
    node.note     = std::move(note);
    node.children = std::move(children);
    for (auto& [key, value] : settings)
        node.Set(key, std::move(value));
    return node;
}

void NumberNodes(BehaviorNode& root, std::uint32_t next)
{
    Walk(root, [&](BehaviorNode& node) {
        if (node.id == 0)
            node.id = next++;
    });
}

} // namespace

bool IsBehaviorTreeFile(const fs::path& file)
{
    std::string extension = PathToUtf8(file.extension());
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == kBehaviorTreeExtension;
}

const char* ToString(AiValueType type)
{
    const auto index = static_cast<std::size_t>(type);
    return index < kValueTypes.size() ? kValueTypes[index] : kValueTypes[0];
}

AiValue DefaultAiValue(AiValueType type)
{
    switch (type) {
    case AiValueType::Number: return 0.0f;
    case AiValueType::Text: return std::string();
    case AiValueType::Place: return glm::vec3(0.0f);
    case AiValueType::Entity: return NullEntity;
    case AiValueType::Bool:
    case AiValueType::Count: break;
    }
    return false;
}

AiValueType TypeOf(const AiValue& value) { return static_cast<AiValueType>(value.index()); }

std::string AiValueText(const AiValue& value)
{
    if (const auto* b = std::get_if<bool>(&value))
        return *b ? "true" : "false";
    if (const auto* f = std::get_if<float>(&value))
        return Short(*f);
    if (const auto* s = std::get_if<std::string>(&value))
        return *s;
    if (const auto* v = std::get_if<glm::vec3>(&value))
        return Short(v->x) + " " + Short(v->y) + " " + Short(v->z);
    return std::get<Entity>(value) == NullEntity ? "(none)" : std::format("entity {}", EntityIndex(std::get<Entity>(value)));
}

std::optional<AiValue> ParseAiValue(std::string_view text, AiValueType type)
{
    const auto skip = [&] {
        while (!text.empty() && (text.front() == ' ' || text.front() == ','))
            text.remove_prefix(1);
    };
    const auto number = [&](float& out) {
        skip();
        const auto [end, code] = std::from_chars(text.data(), text.data() + text.size(), out);
        if (code != std::errc{} || !std::isfinite(out))
            return false;
        text.remove_prefix(static_cast<std::size_t>(end - text.data()));
        return true;
    };
    const auto done = [&] {
        skip();
        return text.empty();
    };
    switch (type) {
    case AiValueType::Bool:
        if (text == "true" || text == "yes" || text == "on" || text == "1")
            return AiValue(true);
        if (text == "false" || text == "no" || text == "off" || text == "0")
            return AiValue(false);
        return std::nullopt;
    case AiValueType::Number: {
        float value = 0.0f;
        return number(value) && done() ? std::optional<AiValue>(value) : std::nullopt;
    }
    case AiValueType::Text: return AiValue(std::string(text));
    case AiValueType::Place: {
        glm::vec3 v(0.0f);
        return number(v.x) && number(v.y) && number(v.z) && done() ? std::optional<AiValue>(v) : std::nullopt;
    }
    case AiValueType::Entity:
    case AiValueType::Count: break;
    }
    return std::nullopt;
}

std::span<const BehaviorNodeDesc> BehaviorNodeTypes()
{
    static const std::vector<BehaviorNodeDesc> types = BuildTypes();
    return types;
}

const BehaviorNodeDesc& Describe(BehaviorNodeType type)
{
    const std::span<const BehaviorNodeDesc> types = BehaviorNodeTypes();
    return types[std::min(static_cast<std::size_t>(type), types.size() - 1)];
}

const BehaviorNodeDesc* FindBehaviorNodeType(std::string_view id)
{
    const std::span<const BehaviorNodeDesc> types = BehaviorNodeTypes();
    const auto it = std::ranges::find(types, id, &BehaviorNodeDesc::id);
    return it == types.end() ? nullptr : &*it;
}

const char* ToString(BehaviorNodeKind kind)
{
    switch (kind) {
    case BehaviorNodeKind::Flow: return "Flow";
    case BehaviorNodeKind::Wrapper: return "Wrapper";
    case BehaviorNodeKind::Question: return "Question";
    case BehaviorNodeKind::Action: return "Action";
    }
    return "Action";
}

float BehaviorNode::Number(std::string_view key) const
{
    const float* value = Setting<float>(*this, key);
    return value ? *value : 0.0f;
}

bool BehaviorNode::Flag(std::string_view key) const
{
    const bool* value = Setting<bool>(*this, key);
    return value && *value;
}

const std::string& BehaviorNode::Text(std::string_view key) const
{
    static const std::string empty;
    const std::string*       value = Setting<std::string>(*this, key);
    return value ? *value : empty;
}

void BehaviorNode::Set(std::string_view key, BehaviorSetting value)
{
    const BehaviorSettingDesc* desc = FindSetting(type, key);
    if (!desc || value.index() != desc->fallback.index())
        return;
    if (float* number = std::get_if<float>(&value))
        *number = std::clamp(Finite(*number, std::get<float>(desc->fallback)), desc->min, desc->max);
    if (desc->kind == Kind::Choice &&
        std::ranges::none_of(desc->choices, [&](const auto& c) { return c.first == std::get<std::string>(value); }))
        value = desc->fallback;
    const auto it = std::ranges::find(settings, key, &std::pair<std::string, BehaviorSetting>::first);
    if (value == desc->fallback) {
        if (it != settings.end())
            settings.erase(it);
    } else if (it != settings.end()) {
        it->second = std::move(value);
    } else { // sorted: the order of edits does not matter
        settings.insert(std::ranges::lower_bound(settings, key, {}, &std::pair<std::string, BehaviorSetting>::first),
                        {std::string(key), std::move(value)});
    }
}

std::string BehaviorNode::Title() const { return note.empty() ? Describe(type).title : note; }

std::string BehaviorNode::Summary() const
{
    std::string out = note.empty() ? std::string() : Describe(type).title;
    const auto  add = [&](const std::string& text) {
        if (!text.empty())
            out += (out.empty() ? "" : ", ") + text;
    };
    for (const BehaviorSettingDesc& s : Describe(type).settings) {
        switch (s.kind) {
        case Kind::Bool:
            if (Flag(s.key))
                add(s.label);
            break;
        case Kind::Number: {
            const float value = Number(s.key);
            if (s.key == "times")
                add(value <= 0.0f ? "for ever" : Short(value) + " times");
            else if (value != 0.0f || s.key != "speed")
                add(Short(value) + (s.unit.empty() ? "" : " " + s.unit));
            break;
        }
        case Kind::Text: add(Text(s.key)); break;
        case Kind::Choice:
            for (const auto& [stored, label] : s.choices)
                if (stored == Text(s.key))
                    add(label);
            break;
        case Kind::ValueName:
            if (Text("place").empty() || Text("place") == "value" || type == Type::SavePlace)
                add(Text(s.key));
            break;
        }
    }
    return out;
}

BehaviorNode* BehaviorTree::Find(std::uint32_t id)
{
    return const_cast<BehaviorNode*>(std::as_const(*this).Find(id));
}

const BehaviorNode* BehaviorTree::Find(std::uint32_t id) const
{
    const BehaviorNode* found = nullptr;
    if (id != 0)
        Walk(root, [&](const BehaviorNode& node) {
            if (node.id == id)
                found = &node;
        });
    return found;
}

BehaviorNode* BehaviorTree::Parent(std::uint32_t id)
{
    BehaviorNode* found = nullptr;
    Walk(root, [&](BehaviorNode& node) {
        if (std::ranges::any_of(node.children, [&](const BehaviorNode& c) { return c.id == id; }))
            found = &node;
    });
    return found;
}

std::uint32_t BehaviorTree::NextId() const
{
    std::uint32_t highest = 0;
    Walk(root, [&](const BehaviorNode& node) { highest = std::max(highest, node.id); });
    return highest + 1;
}

std::size_t BehaviorTree::Count() const
{
    std::size_t count = 0;
    Walk(root, [&](const BehaviorNode&) { ++count; });
    return count;
}

const BehaviorValue* BehaviorTree::FindValue(std::string_view name) const
{
    const auto it = std::ranges::find(values, name, &BehaviorValue::name);
    return it == values.end() ? nullptr : &*it;
}

std::uint32_t BehaviorTree::Add(std::uint32_t parent, BehaviorNodeType type, std::size_t index)
{
    BehaviorNode node;
    node.type = type;
    return Insert(parent, std::move(node), index);
}

std::uint32_t BehaviorTree::Insert(std::uint32_t parent, BehaviorNode node, std::size_t index)
{
    BehaviorNode* into = Find(parent);
    std::size_t   added = 0;
    Walk(node, [&](const BehaviorNode&) { ++added; });
    if (!into || into->children.size() >= MaxBehaviorChildren(Describe(into->type).kind) || Count() + added > kMaxNodes ||
        Level(root, parent) + Depth(node) > kMaxDepth)
        return 0;
    std::uint32_t next = NextId();
    Walk(node, [&](BehaviorNode& n) { n.id = next++; });
    const std::uint32_t id = node.id;
    index                  = std::min(index, into->children.size());
    into->children.insert(into->children.begin() + static_cast<std::ptrdiff_t>(index), std::move(node));
    return id;
}

bool BehaviorTree::Remove(std::uint32_t id)
{
    BehaviorNode* parent = Parent(id);
    return parent && std::erase_if(parent->children, [&](const BehaviorNode& c) { return c.id == id; }) > 0;
}

bool BehaviorTree::Move(std::uint32_t id, std::uint32_t parentId, std::size_t index)
{
    BehaviorNode*       from = Parent(id);
    const BehaviorNode* node = Find(id);
    BehaviorNode*       into = Find(parentId);
    if (!from || !node || !into)
        return false;
    bool below = false;
    Walk(*node, [&](const BehaviorNode& n) { below |= n.id == parentId; });
    if (below || Level(root, parentId) + Depth(*node) > kMaxDepth ||
        (from != into && into->children.size() >= MaxBehaviorChildren(Describe(into->type).kind)))
        return false;
    const auto at  = std::ranges::find(from->children, id, &BehaviorNode::id);
    const auto old = static_cast<std::size_t>(at - from->children.begin());
    index          = std::min(index, into->children.size());
    if (from == into) {
        if (index == old || index == old + 1)
            return false; // stays where it is
        if (index > old)
            --index;
    }
    BehaviorNode moved = std::move(*at);
    from->children.erase(at); // may move `into`, when it lies behind in the same list
    into = Find(parentId);
    into->children.insert(into->children.begin() + static_cast<std::ptrdiff_t>(index), std::move(moved));
    return true;
}

bool BehaviorTree::Wrap(std::uint32_t id, BehaviorNodeType type)
{
    BehaviorNode* parent = Parent(id);
    BehaviorNode* node   = Find(id);
    if (!parent || !node || MaxBehaviorChildren(Describe(type).kind) == 0 || Count() >= kMaxNodes ||
        Level(root, id) + Depth(*node) > kMaxDepth)
        return false;
    BehaviorNode box;
    box.id   = NextId();
    box.type = type;
    box.children.push_back(std::move(*node));
    *node = std::move(box);
    return true;
}

const char* ToString(BehaviorPreset preset)
{
    switch (preset) {
    case BehaviorPreset::Guard: return "Guard";
    case BehaviorPreset::Timid: return "Timid animal";
    case BehaviorPreset::Follower: return "Follower";
    case BehaviorPreset::Empty:
    case BehaviorPreset::Count: break;
    }
    return "Empty";
}

BehaviorTree MakeBehaviorTree(BehaviorPreset preset)
{
    BehaviorTree tree;
    tree.root.note = "Start";
    std::vector<BehaviorNode>& root = tree.root.children;
    const auto then = [](std::string note, std::vector<BehaviorNode> children) {
        return Box(Type::Sequence, {}, std::move(children), std::move(note));
    };
    switch (preset) {
    case BehaviorPreset::Guard:
        root.push_back(then("Fight", {Box(Type::SeesTarget), Box(Type::Chase), Box(Type::Attack)}));
        root.push_back(then("Search", {Box(Type::RemembersTarget), Box(Type::Succeed, {}, {Box(Type::MoveTo, {{"speed", 3.5f}})}),
                                       Box(Type::LookAround), Box(Type::Forget)}));
        root.push_back(then("Check a noise", {Box(Type::HeardNoise), Box(Type::Face, {{"place", std::string("noise")}}),
                                              Box(Type::Wait, {{"seconds", 0.6f}}),
                                              Box(Type::Succeed, {}, {Box(Type::MoveTo, {{"place", std::string("noise")}, {"speed", 2.5f}})}),
                                              Box(Type::LookAround, {{"seconds", 3.0f}}), Box(Type::Forget)}));
        root.push_back(then("Look closer", {Box(Type::Suspicious), Box(Type::Face), Box(Type::Wait, {{"seconds", 1.0f}})}));
        root.push_back(Box(Type::Patrol, {{"speed", 1.8f}}));
        break;
    case BehaviorPreset::Timid:
        root.push_back(then("Run away", {Box(Type::RemembersTarget), Box(Type::TargetWithin, {{"distance", 12.0f}}), Box(Type::Flee)}));
        root.push_back(then("Listen", {Box(Type::HeardNoise), Box(Type::Face, {{"place", std::string("noise")}}),
                                       Box(Type::Wait, {{"seconds", 2.0f}}), Box(Type::Forget)}));
        root.push_back(Box(Type::Wander, {{"speed", 1.2f}}));
        break;
    case BehaviorPreset::Follower:
        root.push_back(then("Follow", {Box(Type::RemembersTarget), Box(Type::Chase, {{"distance", 2.5f}, {"keep", true}})}));
        root.push_back(Box(Type::LookAround));
        break;
    case BehaviorPreset::Empty:
    case BehaviorPreset::Count: break;
    }
    NumberNodes(tree.root, 2);
    return tree;
}

std::optional<BehaviorTree> ParseBehaviorTree(std::string_view text, std::string* error, std::vector<std::string>* warnings)
{
    const auto fail = [&](const char* why) -> std::optional<BehaviorTree> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    const json document = json::parse(text, nullptr, false);
    if (document.is_discarded() || !document.is_object())
        return fail("not a behavior tree (no JSON object)");
    if (const auto it = document.find("version"); it != document.end() && it->is_number() && it->get<double>() > BehaviorTree::kVersion)
        return fail("written by a newer version of the engine");
    const auto root = document.find("root");
    if (root == document.end())
        return fail("not a behavior tree (no \"root\")");
    BehaviorTree tree;
    Reader       reader{.warnings = warnings};
    auto         node = reader.Node(*root, 1);
    if (!node || Describe(node->type).kind != BehaviorNodeKind::Flow)
        return fail("the first box must be a flow box (selector, sequence, parallel, random)");
    tree.root = std::move(*node);
    NumberNodes(tree.root, tree.NextId());
    if (const auto values = document.find("values"); values != document.end() && values->is_array())
        for (const json& j : *values) {
            if (!j.is_object() || !j.contains("name") || !j["name"].is_string())
                continue;
            BehaviorValue     value{.name = j["name"].get<std::string>()};
            const std::string type = j.contains("type") && j["type"].is_string() ? j["type"].get<std::string>() : std::string("bool");
            const auto        kind = std::ranges::find(kValueTypes, type);
            if (value.name.empty() || tree.FindValue(value.name) || kind == kValueTypes.end()) {
                reader.Warn("the value '" + value.name + "' was left out");
                continue;
            }
            const auto valueType = static_cast<AiValueType>(kind - kValueTypes.begin());
            value.value          = DefaultAiValue(valueType);
            if (const auto it = j.find("value"); it != j.end())
                value.value = ValueFromJson(*it, valueType).value_or(value.value);
            tree.values.push_back(std::move(value));
        }
    return tree;
}

std::string BehaviorTreeToJson(const BehaviorTree& tree)
{
    json document{{"version", BehaviorTree::kVersion}, {"root", NodeToJson(tree.root)}};
    if (!tree.values.empty()) {
        json values = json::array();
        for (const BehaviorValue& v : tree.values) {
            json j{{"name", v.name}, {"type", ToString(TypeOf(v.value))}};
            if (TypeOf(v.value) != AiValueType::Entity)
                j["value"] = ValueToJson(v.value);
            values.push_back(std::move(j));
        }
        document["values"] = std::move(values);
    }
    return document.dump(2, ' ', false, json::error_handler_t::replace) + '\n';
}

std::optional<BehaviorTree> LoadBehaviorTree(const fs::path& file, std::string* error)
{
    const std::optional<std::string> text = Vfs::ReadText(file);
    std::string                      why  = "cannot read";
    std::optional<BehaviorTree>      tree;
    if (text)
        tree = ParseBehaviorTree(*text, &why);
    if (!tree && error)
        *error = "'" + PathToUtf8(file) + "': " + why;
    return tree;
}

bool SaveBehaviorTree(const fs::path& file, const BehaviorTree& tree, std::string* error)
{
    std::error_code ec;
    if (file.has_parent_path())
        fs::create_directories(file.parent_path(), ec);
    return WriteFileAtomic(file, BehaviorTreeToJson(tree), error);
}

std::vector<BehaviorProblem> ValidateBehaviorTree(const BehaviorTree& tree)
{
    std::vector<BehaviorProblem> problems;
    const auto add = [&](const BehaviorNode& node, std::string text) { problems.push_back({node.id, std::move(text)}); };
    // Never ends by itself: what follows it in a list is never done.
    const std::function<bool(const BehaviorNode&)> endless = [&](const BehaviorNode& n) -> bool {
        switch (n.type) {
        case Type::Patrol:
        case Type::Wander: return true;
        case Type::Chase: return n.Flag("keep");
        case Type::Repeat: return n.Number("times") <= 0.0f;
        case Type::Invert:
        case Type::Succeed:
        case Type::Cooldown: return !n.children.empty() && n.children[0].enabled && endless(n.children[0]);
        default: return false;
        }
    };
    Walk(tree.root, [&](const BehaviorNode& node) {
        const BehaviorNodeDesc& desc = Describe(node.type);
        const bool parent = desc.kind == BehaviorNodeKind::Flow || desc.kind == BehaviorNodeKind::Wrapper;
        if (parent && std::ranges::none_of(node.children, &BehaviorNode::enabled))
            add(node, "'" + node.Title() + "' has no boxes below it");
        for (const BehaviorSettingDesc& s : desc.settings) {
            if (s.kind != Kind::ValueName || (node.type != Type::SavePlace && !node.Text("place").empty() && node.Text("place") != "value"))
                continue;
            const std::string&   name  = node.Text(s.key);
            const BehaviorValue* value = tree.FindValue(name);
            if (!value) {
                add(node, "'" + node.Title() + "': " + (name.empty() ? "no value chosen" : "there is no value '" + name + "'"));
                continue;
            }
            const AiValueType type = TypeOf(value->value);
            if (!node.Text("place").empty() && type != AiValueType::Place && type != AiValueType::Entity)
                add(node, "'" + node.Title() + "': the value '" + name + "' is no place");
            const std::string& given = node.type == Type::SetValue ? node.Text("to") : node.Text("with");
            if ((node.type == Type::SetValue || (node.type == Type::Value && node.Text("compare") != "set")) && !ParseAiValue(given, type))
                add(node, "'" + node.Title() + "': '" + given + "' does not fit the value '" + name + "' (" + ToString(type) + ")");
        }
        if (node.type == Type::RunEvent && node.Text("event").empty())
            add(node, "'" + node.Title() + "': no event name");
        if (node.type == Type::SetAnimation && node.Text("parameter").empty())
            add(node, "'" + node.Title() + "': no parameter name");
        if (node.type == Type::Selector || node.type == Type::Sequence)
            for (std::size_t i = 0; i + 1 < node.children.size(); ++i)
                if (node.children[i].enabled && endless(node.children[i])) {
                    add(node.children[i], "'" + node.children[i].Title() + "' never ends: the boxes after it are not reached");
                    break;
                }
    });
    std::set<std::string> names;
    for (const BehaviorValue& v : tree.values)
        if (v.name.empty() || !names.insert(v.name).second)
            problems.push_back({0, v.name.empty() ? "a value has no name" : "two values are called '" + v.name + "'"});
    return problems;
}

} // namespace Engine
