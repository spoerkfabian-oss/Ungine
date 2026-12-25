#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

inline constexpr std::string_view kBehaviorExtension = ".ubehavior";

// What an entry of a behavior does. First / Sequence / Random run the entries below them.
enum class BehaviorKind : std::uint8_t {
    First,      // from top to bottom, the first entry that works; a higher one interrupts a lower one
    Sequence,   // one entry after another, until one fails
    Random,     // one entry by chance
    Move,       // walks to `goal`
    Patrol,     // walks between places for ever
    Wait,       // stands still
    LookAround, // turns left and right
    Attack,     // turns to the target and hits it
    Face,       // turns to the target
    Flee,       // walks away from the target
    Event,      // runs a custom event of the entity's Blueprint
    SetValue,   // remembers a number
};
inline constexpr std::size_t kBehaviorKindCount = 12;

enum class BehaviorGoal : std::uint8_t {
    Target, // where the target is, or was seen last
    Noise,  // the last noise heard
    Home,   // where the entity stood at the beginning
    Random, // somewhere around home
};
inline constexpr std::size_t kBehaviorGoalCount = 4;

enum class BehaviorCheck : std::uint8_t {
    SeesTarget,
    KnowsTarget,  // sees it, or has not forgotten where it was
    HeardNoise,
    WasHit,       // within the last `number` seconds
    TargetWithin, // `number` metres
    HealthBelow,  // `number` percent
    Value,        // the number `name` compared with `number`
    Chance,       // `number` percent
    Cooldown,     // `number` seconds since the entry ended
};
inline constexpr std::size_t kBehaviorCheckCount = 9;

enum class BehaviorCompare : std::uint8_t { Less, LessEqual, Equal, NotEqual, GreaterEqual, Greater };
inline constexpr std::size_t kBehaviorCompareCount = 6;

// An entry works only while all of its conditions hold (Chance and Cooldown: when it starts).
struct BehaviorCondition {
    BehaviorCheck   check   = BehaviorCheck::SeesTarget;
    bool            negate  = false;
    std::string     name{};
    BehaviorCompare compare = BehaviorCompare::GreaterEqual;
    float           number  = 0.0f;

    bool operator==(const BehaviorCondition&) const = default;
};

// One line of the list. Which numbers count depends on the kind (see BehaviorFieldsOf).
struct BehaviorNode {
    BehaviorKind                   kind = BehaviorKind::Sequence;
    std::string                    label{}; // the user's own words ("" shows what it does)
    bool                           enabled = true;
    std::vector<BehaviorCondition> conditions{};
    std::vector<BehaviorNode>      children{}; // First, Sequence, Random

    BehaviorGoal goal     = BehaviorGoal::Target;
    float        distance = 1.5f;  // m: arrives within, patrols around, reaches, flees this far
    float        speed    = 0.0f;  // m/s; 0: the entity's own
    float        seconds  = 2.0f;  // waits, looks around, one attack
    float        damage   = 10.0f;
    float        number   = 0.0f;  // SetValue
    std::string  name{};           // Event, SetValue; Patrol: the entity whose children are the places

    bool operator==(const BehaviorNode&) const;
};

struct BehaviorAsset {
    BehaviorNode root{.kind = BehaviorKind::First};

    bool operator==(const BehaviorAsset&) const = default;
};

// Which of a node's fields its kind uses (editor, documentation).
struct BehaviorFields {
    bool goal = false, distance = false, speed = false, seconds = false, damage = false, number = false, name = false;
};
[[nodiscard]] BehaviorFields BehaviorFieldsOf(BehaviorKind kind);
[[nodiscard]] bool           IsBehaviorGroup(BehaviorKind kind); // has entries below it
[[nodiscard]] bool           BehaviorCheckHasNumber(BehaviorCheck check);
[[nodiscard]] BehaviorNode   MakeBehaviorNode(BehaviorKind kind); // with values that suit it

// Names in files.
[[nodiscard]] const char* ToString(BehaviorKind kind);
[[nodiscard]] const char* ToString(BehaviorGoal goal);
[[nodiscard]] const char* ToString(BehaviorCheck check);
[[nodiscard]] const char* ToString(BehaviorCompare compare); // "<", "<=", ...

// A place in the list: the numbers of the entries on the way from the root ({} is the root).
using BehaviorPath = std::vector<std::size_t>;
[[nodiscard]] BehaviorNode*       FindBehaviorNode(BehaviorNode& root, const BehaviorPath& path); // null: no such place
[[nodiscard]] const BehaviorNode* FindBehaviorNode(const BehaviorNode& root, const BehaviorPath& path);
// Puts the entry before the `index`th of the group (at its end when there are fewer); where it is now.
std::optional<BehaviorPath> InsertBehaviorNode(BehaviorNode& root, const BehaviorPath& group, std::size_t index, BehaviorNode node);
bool                        RemoveBehaviorNode(BehaviorNode& root, const BehaviorPath& path); // not the root
// Takes the entry (with what is below it) to another place, given as the list is before; where it is
// now. Not into itself.
std::optional<BehaviorPath> MoveBehaviorNode(BehaviorNode& root, const BehaviorPath& from, BehaviorPath group, std::size_t index);

// Entries of the list, the root included.
[[nodiscard]] std::size_t CountBehaviorNodes(const BehaviorNode& node);

// Attacks what it sees, follows and searches it, looks after noises, else patrols.
[[nodiscard]] BehaviorAsset DefaultBehavior();

[[nodiscard]] bool IsBehaviorFile(const std::filesystem::path& file); // by extension
// Text of a file; unknown entries and numbers out of range are reported or limited.
[[nodiscard]] std::optional<BehaviorAsset> ParseBehavior(std::string_view text, std::string* error = nullptr);
[[nodiscard]] std::string                  WriteBehavior(const BehaviorAsset& behavior);
[[nodiscard]] std::optional<BehaviorAsset> LoadBehavior(const std::filesystem::path& file, std::string* error = nullptr);
bool SaveBehavior(const std::filesystem::path& file, const BehaviorAsset& behavior, std::string* error = nullptr);

} // namespace Engine
