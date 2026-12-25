#include "Engine/AI/Behavior.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/MathUtil.h"
#include "Engine/Core/Platform.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace Engine {

namespace fs = std::filesystem;
using json   = nlohmann::json;

namespace {

constexpr std::array<const char*, kBehaviorKindCount> kKinds{"first",      "sequence", "random", "move", "patrol", "wait",
                                                             "lookAround", "attack",   "face",   "flee", "event",  "setValue"};
constexpr std::array<const char*, kBehaviorGoalCount>  kGoals{"target", "noise", "home", "random"};
constexpr std::array<const char*, kBehaviorCheckCount> kChecks{"seesTarget",   "knowsTarget", "heardNoise", "wasHit",  "targetWithin",
                                                               "healthBelow",  "value",       "chance",     "cooldown"};
constexpr std::array<const char*, kBehaviorCompareCount> kCompares{"<", "<=", "==", "!=", ">=", ">"};

constexpr int         kMaxDepth = 32;
constexpr std::size_t kMaxNodes = 1000;
constexpr float       kMaxNumber = 1e6f;

template <class E, std::size_t N>
E Parse(const json& j, const char* key, const std::array<const char*, N>& names, E fallback)
{
    const auto it = j.find(key);
    if (it == j.end())
        return fallback;
    const std::string name = it->get<std::string>();
    for (std::size_t i = 0; i < N; ++i)
        if (name == names[i])
            return static_cast<E>(i);
    throw std::runtime_error("unknown " + std::string(key) + " '" + name + "'");
}

float Number(const json& j, const char* key, float fallback, float low, float high)
{
    return std::clamp(Finite(j.value(key, fallback), fallback), low, high);
}

BehaviorNode NodeFromJson(const json& j, int depth, std::size_t& count)
{
    if (!j.is_object())
        throw std::runtime_error("an entry is not an object");
    if (depth > kMaxDepth || ++count > kMaxNodes)
        throw std::runtime_error("too many entries");
    BehaviorNode node = MakeBehaviorNode(Parse(j, "kind", kKinds, BehaviorKind::Sequence));
    node.label        = j.value("label", std::string());
    node.enabled      = j.value("enabled", true);
    node.goal         = Parse(j, "goal", kGoals, node.goal);
    node.distance     = Number(j, "distance", node.distance, 0.0f, 10000.0f);
    node.speed        = Number(j, "speed", node.speed, 0.0f, 100.0f);
    node.seconds      = Number(j, "seconds", node.seconds, 0.0f, 3600.0f);
    node.damage       = Number(j, "damage", node.damage, 0.0f, kMaxNumber);
    node.number       = Number(j, "number", node.number, -kMaxNumber, kMaxNumber);
    node.name         = j.value("name", node.name);
    if (const auto list = j.find("conditions"); list != j.end())
        for (const json& c : *list) {
            if (!c.is_object())
                throw std::runtime_error("a condition is not an object");
            BehaviorCondition condition;
            condition.check   = Parse(c, "check", kChecks, BehaviorCheck::SeesTarget);
            condition.negate  = c.value("not", false);
            condition.name    = c.value("name", std::string());
            condition.compare = Parse(c, "compare", kCompares, BehaviorCompare::GreaterEqual);
            condition.number  = Number(c, "number", 0.0f, -kMaxNumber, kMaxNumber);
            node.conditions.push_back(std::move(condition));
        }
    if (const auto list = j.find("entries"); list != j.end() && !list->empty()) {
        if (!IsBehaviorGroup(node.kind))
            throw std::runtime_error(std::string("'") + ToString(node.kind) + "' cannot have entries");
        for (const json& child : *list)
            node.children.push_back(NodeFromJson(child, depth + 1, count));
    }
    return node;
}

json NodeToJson(const BehaviorNode& node)
{
    json j{{"kind", ToString(node.kind)}};
    if (!node.label.empty())
        j["label"] = node.label;
    if (!node.enabled)
        j["enabled"] = false;
    const BehaviorFields fields = BehaviorFieldsOf(node.kind);
    if (fields.goal)
        j["goal"] = ToString(node.goal);
    if (fields.distance)
        j["distance"] = node.distance;
    if (fields.speed)
        j["speed"] = node.speed;
    if (fields.seconds)
        j["seconds"] = node.seconds;
    if (fields.damage)
        j["damage"] = node.damage;
    if (fields.number)
        j["number"] = node.number;
    if (fields.name)
        j["name"] = node.name;
    if (!node.conditions.empty()) {
        json list = json::array();
        for (const BehaviorCondition& c : node.conditions) {
            json entry{{"check", ToString(c.check)}};
            if (c.negate)
                entry["not"] = true;
            if (c.check == BehaviorCheck::Value) {
                entry["name"]    = c.name;
                entry["compare"] = ToString(c.compare);
            }
            if (BehaviorCheckHasNumber(c.check))
                entry["number"] = c.number;
            list.push_back(std::move(entry));
        }
        j["conditions"] = std::move(list);
    }
    if (IsBehaviorGroup(node.kind)) {
        json list = json::array();
        for (const BehaviorNode& child : node.children)
            list.push_back(NodeToJson(child));
        j["entries"] = std::move(list);
    }
    return j;
}

} // namespace

bool BehaviorNode::operator==(const BehaviorNode& o) const
{
    return kind == o.kind && label == o.label && enabled == o.enabled && conditions == o.conditions && children == o.children &&
           goal == o.goal && distance == o.distance && speed == o.speed && seconds == o.seconds && damage == o.damage &&
           number == o.number && name == o.name;
}

BehaviorFields BehaviorFieldsOf(BehaviorKind kind)
{
    switch (kind) {
    case BehaviorKind::Move: return {.goal = true, .distance = true, .speed = true};
    case BehaviorKind::Patrol: return {.distance = true, .speed = true, .seconds = true, .name = true};
    case BehaviorKind::Wait:
    case BehaviorKind::LookAround: return {.seconds = true};
    case BehaviorKind::Attack: return {.distance = true, .seconds = true, .damage = true};
    case BehaviorKind::Flee: return {.distance = true, .speed = true};
    case BehaviorKind::Event: return {.name = true};
    case BehaviorKind::SetValue: return {.number = true, .name = true};
    default: return {};
    }
}

bool BehaviorCheckHasNumber(BehaviorCheck check)
{
    return check != BehaviorCheck::SeesTarget && check != BehaviorCheck::KnowsTarget && check != BehaviorCheck::HeardNoise;
}

bool IsBehaviorGroup(BehaviorKind kind)
{
    return kind == BehaviorKind::First || kind == BehaviorKind::Sequence || kind == BehaviorKind::Random;
}

BehaviorNode MakeBehaviorNode(BehaviorKind kind)
{
    BehaviorNode node;
    node.kind = kind;
    switch (kind) {
    case BehaviorKind::Move: node.distance = 1.0f; break;
    case BehaviorKind::Patrol: node.distance = 8.0f; break;
    case BehaviorKind::LookAround: node.seconds = 3.0f; break;
    case BehaviorKind::Attack:
        node.distance = 1.8f;
        node.seconds  = 1.0f;
        break;
    case BehaviorKind::Flee: node.distance = 12.0f; break;
    default: break;
    }
    return node;
}

const char* ToString(BehaviorKind kind) { return kKinds[std::min(static_cast<std::size_t>(kind), kKinds.size() - 1)]; }
const char* ToString(BehaviorGoal goal) { return kGoals[std::min(static_cast<std::size_t>(goal), kGoals.size() - 1)]; }
const char* ToString(BehaviorCheck check) { return kChecks[std::min(static_cast<std::size_t>(check), kChecks.size() - 1)]; }
const char* ToString(BehaviorCompare compare)
{
    return kCompares[std::min(static_cast<std::size_t>(compare), kCompares.size() - 1)];
}

const BehaviorNode* FindBehaviorNode(const BehaviorNode& root, const BehaviorPath& path)
{
    const BehaviorNode* node = &root;
    for (const std::size_t i : path) {
        if (i >= node->children.size())
            return nullptr;
        node = &node->children[i];
    }
    return node;
}

BehaviorNode* FindBehaviorNode(BehaviorNode& root, const BehaviorPath& path)
{
    return const_cast<BehaviorNode*>(FindBehaviorNode(std::as_const(root), path));
}

std::optional<BehaviorPath> InsertBehaviorNode(BehaviorNode& root, const BehaviorPath& group, std::size_t index, BehaviorNode node)
{
    BehaviorNode* parent = FindBehaviorNode(root, group);
    if (!parent || !IsBehaviorGroup(parent->kind))
        return std::nullopt;
    index = std::min(index, parent->children.size());
    parent->children.insert(parent->children.begin() + static_cast<std::ptrdiff_t>(index), std::move(node));
    BehaviorPath path = group;
    path.push_back(index);
    return path;
}

bool RemoveBehaviorNode(BehaviorNode& root, const BehaviorPath& path)
{
    if (path.empty() || !FindBehaviorNode(root, path))
        return false;
    BehaviorNode& parent = *FindBehaviorNode(root, BehaviorPath(path.begin(), path.end() - 1));
    parent.children.erase(parent.children.begin() + static_cast<std::ptrdiff_t>(path.back()));
    return true;
}

std::optional<BehaviorPath> MoveBehaviorNode(BehaviorNode& root, const BehaviorPath& from, BehaviorPath group, std::size_t index)
{
    const BehaviorNode* node   = FindBehaviorNode(root, from);
    const BehaviorNode* target = FindBehaviorNode(root, group);
    if (from.empty() || !node || !target || !IsBehaviorGroup(target->kind) ||
        (group.size() >= from.size() && std::equal(from.begin(), from.end(), group.begin())))
        return std::nullopt;
    BehaviorNode moved = *node;
    (void)RemoveBehaviorNode(root, from);
    // Everything behind the old place moved up by one.
    const std::size_t level = from.size() - 1;
    if (group.size() >= level && std::equal(from.begin(), from.end() - 1, group.begin())) {
        std::size_t& behind = group.size() == level ? index : group[level];
        if (behind > from.back())
            --behind;
    }
    return InsertBehaviorNode(root, group, index, std::move(moved));
}

std::size_t CountBehaviorNodes(const BehaviorNode& node)
{
    std::size_t count = 1;
    for (const BehaviorNode& child : node.children)
        count += CountBehaviorNodes(child);
    return count;
}

BehaviorAsset DefaultBehavior()
{
    const auto node = [](BehaviorKind kind, std::string label, std::vector<BehaviorCondition> conditions = {},
                         std::vector<BehaviorNode> children = {}) {
        BehaviorNode n = MakeBehaviorNode(kind);
        n.label        = std::move(label);
        n.conditions   = std::move(conditions);
        n.children     = std::move(children);
        return n;
    };
    const auto moveTo = [&](BehaviorGoal goal, float within, float speed) {
        BehaviorNode n = MakeBehaviorNode(BehaviorKind::Move);
        n.goal         = goal;
        n.distance     = within;
        n.speed        = speed;
        return n;
    };
    BehaviorAsset asset;
    asset.root.children.push_back(node(BehaviorKind::Attack, {},
                                       {{.check = BehaviorCheck::SeesTarget}, {.check = BehaviorCheck::TargetWithin, .number = 1.8f}}));
    asset.root.children.push_back(node(BehaviorKind::Sequence, "Chase and search", {{.check = BehaviorCheck::KnowsTarget}},
                                       {moveTo(BehaviorGoal::Target, 1.4f, 4.5f), MakeBehaviorNode(BehaviorKind::LookAround)}));
    asset.root.children.push_back(node(BehaviorKind::Sequence, "Look after a noise", {{.check = BehaviorCheck::HeardNoise}},
                                       {moveTo(BehaviorGoal::Noise, 1.0f, 0.0f), MakeBehaviorNode(BehaviorKind::LookAround)}));
    asset.root.children.push_back(MakeBehaviorNode(BehaviorKind::Patrol));
    return asset;
}

bool IsBehaviorFile(const fs::path& file)
{
    std::string ext = PathToUtf8(file.extension());
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == kBehaviorExtension;
}

std::optional<BehaviorAsset> ParseBehavior(std::string_view text, std::string* error)
{
    try {
        const json    document = json::parse(text);
        BehaviorAsset asset;
        std::size_t   count = 0;
        asset.root          = NodeFromJson(document.at("root"), 0, count);
        if (!IsBehaviorGroup(asset.root.kind))
            throw std::runtime_error("the first entry must be a group");
        return asset;
    } catch (const std::exception& e) {
        if (error)
            *error = e.what();
        return std::nullopt;
    }
}

std::string WriteBehavior(const BehaviorAsset& behavior)
{
    return json{{"version", 1}, {"root", NodeToJson(behavior.root)}}.dump(2) + '\n';
}

std::optional<BehaviorAsset> LoadBehavior(const fs::path& file, std::string* error)
{
    const std::optional<std::string> text = Vfs::ReadText(file);
    std::string                      why  = "cannot read";
    std::optional<BehaviorAsset>     asset;
    if (text)
        asset = ParseBehavior(*text, &why);
    if (!asset && error)
        *error = "'" + PathToUtf8(file) + "': " + why;
    return asset;
}

bool SaveBehavior(const fs::path& file, const BehaviorAsset& behavior, std::string* error)
{
    std::error_code ec;
    if (file.has_parent_path())
        fs::create_directories(file.parent_path(), ec);
    return WriteFileAtomic(file, WriteBehavior(behavior), error);
}

} // namespace Engine
