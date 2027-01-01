#pragma once
#include "Engine/ECS/Entity.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace Engine {

// Behavior tree (.ubt, JSON): what an AI character does. A tree of boxes read from the top: flow
// boxes (first that works, one after the other, ...) choose between their children, wrappers change
// their only child (repeat, cooldown, ...), questions ask the senses and actions do something.
// AiSystem runs it for every entity with an AiController; the editor's behavior window edits it.

inline constexpr std::string_view kBehaviorTreeExtension = ".ubt";
[[nodiscard]] bool IsBehaviorTreeFile(const std::filesystem::path& file);

// A value of the tree's memory ("blackboard"): the tree, blueprints and the editor read and write it.
enum class AiValueType : std::uint8_t { Bool, Number, Text, Place, Entity, Count };
[[nodiscard]] const char* ToString(AiValueType type);
using AiValue = std::variant<bool, float, std::string, glm::vec3, Entity>; // index = AiValueType
[[nodiscard]] AiValue     DefaultAiValue(AiValueType type);
[[nodiscard]] AiValueType TypeOf(const AiValue& value);
[[nodiscard]] std::string AiValueText(const AiValue& value);
// The text as a value of that type ("true", "2.5", "1 0 3"); nullopt: it is none.
[[nodiscard]] std::optional<AiValue> ParseAiValue(std::string_view text, AiValueType type);

struct BehaviorValue {
    std::string name{};
    AiValue     value = false; // at the start (entities: none)

    bool operator==(const BehaviorValue&) const = default;
};

enum class BehaviorNodeKind : std::uint8_t { Flow, Wrapper, Question, Action };

enum class BehaviorNodeType : std::uint8_t {
    // Flow
    Selector, Sequence, Parallel, Random,
    // Wrappers
    Invert, Succeed, Repeat, Cooldown, TimeLimit,
    // Questions
    SeesTarget, RemembersTarget, Suspicious, HeardNoise, WasHurt, WasTouched, Alarmed, TargetWithin, HealthBelow, Value, Chance,
    // Actions
    MoveTo, Chase, Flee, Patrol, Wander, LookAround, Face, Attack, Wait, Stop, CallTeam, MakeNoise, Forget, RunEvent,
    SetValue, SavePlace, SetAnimation,
    Count
};

using BehaviorSetting = std::variant<bool, float, std::string>;

struct BehaviorSettingDesc {
    enum class Kind : std::uint8_t { Bool, Number, Text, Choice, ValueName };
    std::string     key;   // in the file
    std::string     label; // in the editor
    std::string     tooltip;
    Kind            kind = Kind::Number;
    BehaviorSetting fallback = 0.0f;
    float           min = 0.0f, max = 1000.0f;
    std::string     unit;                                    // "m", "s", ...
    std::vector<std::pair<std::string, std::string>> choices; // stored text, label
};

struct BehaviorNodeDesc {
    BehaviorNodeType type = BehaviorNodeType::Selector;
    std::string      id;    // in the file
    std::string      title; // in the editor
    BehaviorNodeKind kind = BehaviorNodeKind::Flow;
    std::string      tooltip;
    std::vector<BehaviorSettingDesc> settings;
};

[[nodiscard]] std::span<const BehaviorNodeDesc> BehaviorNodeTypes(); // indexed by BehaviorNodeType
[[nodiscard]] const BehaviorNodeDesc&           Describe(BehaviorNodeType type);
[[nodiscard]] const BehaviorNodeDesc*           FindBehaviorNodeType(std::string_view id);
[[nodiscard]] const char*                       ToString(BehaviorNodeKind kind);

struct BehaviorNode {
    std::uint32_t    id   = 0; // unique in the tree
    BehaviorNodeType type = BehaviorNodeType::Selector;
    std::string      note{}; // the author's name for it (shown instead of the title)
    bool             enabled = true;
    std::vector<std::pair<std::string, BehaviorSetting>> settings{}; // those that differ from the defaults
    std::vector<BehaviorNode>                            children{};

    bool operator==(const BehaviorNode&) const = default;

    // A setting: the stored one, else the default. Unknown keys: 0 / false / "".
    [[nodiscard]] float              Number(std::string_view key) const;
    [[nodiscard]] bool               Flag(std::string_view key) const;
    [[nodiscard]] const std::string& Text(std::string_view key) const;
    void                             Set(std::string_view key, BehaviorSetting value); // clamped to its range
    [[nodiscard]] std::string        Title() const;   // note, else the type's title
    [[nodiscard]] std::string        Summary() const; // the settings in a few words ("Last known place, 3.5 m/s")
};

// How many children a box of that kind may have.
[[nodiscard]] constexpr std::size_t MaxBehaviorChildren(BehaviorNodeKind kind) noexcept
{
    return kind == BehaviorNodeKind::Flow ? 64 : kind == BehaviorNodeKind::Wrapper ? 1 : 0;
}

struct BehaviorTree {
    static constexpr std::uint32_t kVersion  = 1;
    static constexpr std::size_t   kMaxNodes = 1000;
    static constexpr std::size_t   kMaxDepth = 32;

    std::vector<BehaviorValue> values{};
    BehaviorNode               root{.id = 1}; // a flow box; starts again when it ends

    bool operator==(const BehaviorTree&) const = default;

    [[nodiscard]] BehaviorNode*       Find(std::uint32_t id);
    [[nodiscard]] const BehaviorNode* Find(std::uint32_t id) const;
    [[nodiscard]] BehaviorNode*       Parent(std::uint32_t id); // null: the root (or no such box)
    [[nodiscard]] std::uint32_t       NextId() const;
    [[nodiscard]] std::size_t         Count() const;
    [[nodiscard]] const BehaviorValue* FindValue(std::string_view name) const;

    // --- Edits (editor, automation); false / 0: not possible, nothing changed. ---
    // A new box below `parent` before its child number `index` (past the end: last).
    std::uint32_t Add(std::uint32_t parent, BehaviorNodeType type, std::size_t index = SIZE_MAX);
    std::uint32_t Insert(std::uint32_t parent, BehaviorNode node, std::size_t index = SIZE_MAX); // new ids
    bool          Remove(std::uint32_t id); // with everything below it
    bool          Move(std::uint32_t id, std::uint32_t parent, std::size_t index); // index: before the removal
    bool          Wrap(std::uint32_t id, BehaviorNodeType type); // a flow / wrapper box around it
};

// Ready-made trees.
enum class BehaviorPreset : std::uint8_t { Guard, Timid, Follower, Empty, Count };
[[nodiscard]] const char*  ToString(BehaviorPreset preset); // "Guard", "Timid animal", ...
[[nodiscard]] BehaviorTree MakeBehaviorTree(BehaviorPreset preset);

// Files. Parse accepts what older versions wrote; boxes of unknown types, too deep or too many ones
// are left out with a message in `warnings`. nullopt with `error` when it is no behavior tree.
[[nodiscard]] std::optional<BehaviorTree> ParseBehaviorTree(std::string_view text, std::string* error = nullptr,
                                                            std::vector<std::string>* warnings = nullptr);
[[nodiscard]] std::string                 BehaviorTreeToJson(const BehaviorTree& tree);
[[nodiscard]] std::optional<BehaviorTree> LoadBehaviorTree(const std::filesystem::path& file, std::string* error = nullptr);
bool SaveBehaviorTree(const std::filesystem::path& file, const BehaviorTree& tree, std::string* error = nullptr);

struct BehaviorProblem {
    std::uint32_t node = 0; // 0: the tree
    std::string   message;
};
// What an author should know: empty flow boxes, unknown values, boxes never reached, ...
[[nodiscard]] std::vector<BehaviorProblem> ValidateBehaviorTree(const BehaviorTree& tree);

} // namespace Engine
