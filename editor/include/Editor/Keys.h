#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {
class Input;
}

// The editor's shortcuts and camera keys, chosen by the user (Edit > Keys). One per process, for all projects.
// Main thread only.
namespace Engine::Keys {

enum class Command : std::uint8_t {
    // Everywhere: the meaning depends on the window that has the focus.
    Save, Undo, Redo, Duplicate, Delete, Focus, Play, PlayHere,
    // Scene: any window but those of single files.
    NewScene, OpenScene, SaveAs, BuildAndRun,
    // Tools of the viewport.
    ToolMove, ToolRotate, ToolScale,
    // Camera of the viewport, while held.
    MoveForward, MoveBack, MoveLeft, MoveRight, MoveUp, MoveDown,
    // Blueprint window.
    Copy, Paste, Find, Comment, Minimap, AlignTop, AlignBottom, AlignLeft, AlignRight, Breakpoint, DebugContinue, DebugOver, DebugInto, DebugOut,
    Count
};
inline constexpr std::size_t kCommandCount = static_cast<std::size_t>(Command::Count);

enum class Area : std::uint8_t { Everywhere, Scene, Tools, Camera, Blueprint };
[[nodiscard]] const char* ToString(Area area);
[[nodiscard]] const char* Title(Command command);
[[nodiscard]] Area        AreaOf(Command command);

struct Chord {
    int  key  = 0; // Camera: a physical key (Key::W ...), else an ImGuiKey (what is printed on it); 0: none
    bool ctrl = false, shift = false, alt = false;

    bool operator==(const Chord&) const = default;
};
inline constexpr std::size_t kSlots = 2; // keys per command

// Ready-made sets to start from.
enum class Set : std::uint8_t { Ungine, Unreal, Unity };
inline constexpr std::array<const char*, 3> kSetNames{"Ungine", "Unreal", "Unity"};
void              UseSet(Set set); // own changes are gone
[[nodiscard]] Set CurrentSet();
[[nodiscard]] Chord Get(Command command, std::size_t slot);
void                Change(Command command, std::size_t slot, const Chord& chord); // an empty one removes it
void                Reset(Command command);                                        // as in the set
[[nodiscard]] bool  Changed(Command command);
// The camera keys work only while the right mouse button is held (Unreal, Unity): the same keys may choose tools.
[[nodiscard]] bool MoveOnlyWithMouse();
void               SetMoveOnlyWithMouse(bool on);
// Commands with the same key that can be meant at the same time.
[[nodiscard]] std::vector<Command> Conflicts(Command command, std::size_t slot);

// Pressed in this frame, with exactly its Ctrl / Shift / Alt. False while a new key is being chosen.
[[nodiscard]] bool Pressed(Command command);
// Camera commands: held now.
[[nodiscard]] bool Held(Command command, const Input& input);
void               BlockWhileChoosing(); // every frame in which the user chooses a key

// "Ctrl+S"; the first key of a command, "" without one (valid until a key changes).
[[nodiscard]] const char* Label(Command command);
[[nodiscard]] std::string Label(const Chord& chord, Area area);
// By the name in the file ("save"); null: no such command.
[[nodiscard]] const char* LabelOf(std::string_view id);
// "Save (Ctrl+S)".
[[nodiscard]] std::string WithKey(std::string_view text, Command command);

// The text of the file ("Ctrl+Shift+Z"); nothing: not a key.
[[nodiscard]] std::string          ToText(const Chord& chord, Area area);
[[nodiscard]] std::optional<Chord> FromText(std::string_view text, Area area);
// <folder>/keys.json: the set and what the user changed. Missing or damaged: the Ungine set / what can be read.
void Load(const std::filesystem::path& folder);
bool Save(const std::filesystem::path& folder);

} // namespace Engine::Keys
