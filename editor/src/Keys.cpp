#include "Editor/Keys.h"
#include "Editor/Editor.h"
#include "Editor/UiTheme.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Input.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Script/ScriptNodes.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <utility>

namespace Engine {

namespace Keys {
namespace {
struct Info {
    Command     command;
    const char* id; // in the file
    const char* title;
    Area        area;
    const char* ungine; // keys, separated by blanks
    const char* unreal = nullptr; // nullptr: as Ungine
    const char* unity  = nullptr;
};

constexpr std::array<Info, kCommandCount> kCommands{{
    {Command::Save, "save", "Save", Area::Everywhere, "Ctrl+S"},
    {Command::Undo, "undo", "Undo", Area::Everywhere, "Ctrl+Z"},
    {Command::Redo, "redo", "Redo", Area::Everywhere, "Ctrl+Y Ctrl+Shift+Z"},
    {Command::Duplicate, "duplicate", "Duplicate", Area::Everywhere, "Ctrl+D"},
    {Command::Delete, "delete", "Delete", Area::Everywhere, "Delete"},
    {Command::Focus, "focus", "Focus selection / show all nodes", Area::Everywhere, "F"},
    {Command::Play, "play", "Play / Stop", Area::Everywhere, "Ctrl+P", "Alt+P"},
    {Command::PlayHere, "play-here", "Play from here (the camera)", Area::Everywhere, "Ctrl+Shift+P", "Alt+Shift+P"},
    {Command::NewScene, "new-scene", "New scene", Area::Scene, "Ctrl+N"},
    {Command::OpenScene, "open-scene", "Open scene", Area::Scene, "Ctrl+O"},
    {Command::SaveAs, "save-as", "Save scene as", Area::Scene, "Ctrl+Shift+S", "Ctrl+Alt+S"},
    {Command::BuildAndRun, "build-and-run", "Build & Run", Area::Scene, "Ctrl+B"},
    {Command::ToolMove, "tool-move", "Move tool", Area::Tools, "1", "W", "W"},
    {Command::ToolRotate, "tool-rotate", "Rotate tool", Area::Tools, "2", "E", "E"},
    {Command::ToolScale, "tool-scale", "Scale tool", Area::Tools, "3", "R", "R"},
    {Command::MoveForward, "camera-forward", "Forward (2D: up)", Area::Camera, "W"},
    {Command::MoveBack, "camera-back", "Back (2D: down)", Area::Camera, "S"},
    {Command::MoveLeft, "camera-left", "Left", Area::Camera, "A"},
    {Command::MoveRight, "camera-right", "Right", Area::Camera, "D"},
    {Command::MoveUp, "camera-up", "Up", Area::Camera, "E"},
    {Command::MoveDown, "camera-down", "Down", Area::Camera, "Q"},
    {Command::Copy, "copy", "Copy", Area::Blueprint, "Ctrl+C"},
    {Command::Paste, "paste", "Paste", Area::Blueprint, "Ctrl+V"},
    {Command::Find, "find", "Find in Blueprints", Area::Blueprint, "Ctrl+F"},
    {Command::Comment, "comment", "Comment around the selection", Area::Blueprint, "C"},
    {Command::Minimap, "minimap", "Show / hide the overview", Area::Blueprint, "M"},
    {Command::AlignTop, "align-top", "Align top", Area::Blueprint, "Shift+W"},
    {Command::AlignBottom, "align-bottom", "Align bottom", Area::Blueprint, "Shift+S"},
    {Command::AlignLeft, "align-left", "Align left", Area::Blueprint, "Shift+A"},
    {Command::AlignRight, "align-right", "Align right", Area::Blueprint, "Shift+D"},
    {Command::Breakpoint, "breakpoint", "Breakpoint on / off", Area::Blueprint, "F9"},
    {Command::DebugContinue, "debug-continue", "Breakpoint reached: continue", Area::Blueprint, "F5"},
    {Command::DebugOver, "debug-over", "Breakpoint reached: next node", Area::Blueprint, "F10"},
    {Command::DebugInto, "debug-into", "Breakpoint reached: into the function", Area::Blueprint, "F11"},
    {Command::DebugOut, "debug-out", "Breakpoint reached: out of the function", Area::Blueprint, "Shift+F11", "Alt+Shift+F11"},
}};
static_assert([] { // in the order of the enum
    for (std::size_t i = 0; i < kCommands.size(); ++i)
        if (static_cast<std::size_t>(kCommands[i].command) != i)
            return false;
    return true;
}());
constexpr std::array<const char*, 3> kSetIds{"ungine", "unreal", "unity"};

using Slots = std::array<Chord, kSlots>;

const Info& Of(Command command) { return kCommands[static_cast<std::size_t>(command)]; }

Slots FromSet(Command command, Set set)
{
    const Info& info = Of(command);
    const char* own  = set == Set::Unreal ? info.unreal : set == Set::Unity ? info.unity : nullptr;
    Slots       out{};
    std::size_t slot = 0;
    for (std::string_view text = own ? own : info.ungine; !text.empty() && slot < kSlots; ++slot) {
        const std::size_t end = std::min(text.find(' '), text.size());
        out[slot]             = FromText(text.substr(0, end), info.area).value_or(Chord{});
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return out;
}

struct State {
    Set                                    set = Set::Ungine;
    bool                                   onlyWithMouse = false;
    std::array<Slots, kCommandCount>       keys{};
    std::array<std::string, kCommandCount> labels; // of the first key
    int                                    blockedFrame = -10;

    State() { Use(Set::Ungine); }
    void Use(Set chosen)
    {
        set           = chosen;
        onlyWithMouse = chosen != Set::Ungine;
        for (const Info& info : kCommands)
            keys[static_cast<std::size_t>(info.command)] = FromSet(info.command, set);
        for (std::string& label : labels)
            label.clear();
    }
};
State& Current()
{
    static State state;
    return state;
}

bool Overlap(Area a, Area b)
{
    if (a == b || a == Area::Everywhere || b == Area::Everywhere)
        return true;
    if (a == Area::Blueprint || b == Area::Blueprint)
        return false; // another window
    return a == Area::Scene || b == Area::Scene || !MoveOnlyWithMouse(); // tools and camera
}

bool IsModifier(ImGuiKey key) { return key >= ImGuiKey_LeftCtrl && key <= ImGuiKey_RightSuper; }

bool Usable(int key)
{
    return key >= ImGuiKey_NamedKey_BEGIN && key < ImGuiKey_GamepadStart && !IsModifier(static_cast<ImGuiKey>(key)) && key != ImGuiKey_Escape;
}

// Held keys the camera has other uses for: arrow keys look, Shift is faster, Ctrl and Alt are shortcuts and orbit.
bool UsableForCamera(std::string_view name)
{
    return !name.ends_with("Shift") && !name.ends_with("Control") && !name.ends_with("Alt") && name != "Escape" && name != "Left" && name != "Right" &&
           name != "Up" && name != "Down";
}
} // namespace

const char* ToString(Area area)
{
    switch (area) {
    case Area::Everywhere: return "Everywhere";
    case Area::Scene: return "Scene";
    case Area::Tools: return "Viewport tools";
    case Area::Camera: return "Camera (hold)";
    case Area::Blueprint: return "Blueprint window";
    }
    return "";
}

const char* Title(Command command) { return Of(command).title; }
Area        AreaOf(Command command) { return Of(command).area; }
void        UseSet(Set set) { Current().Use(set); }
Set         CurrentSet() { return Current().set; }
bool        MoveOnlyWithMouse() { return Current().onlyWithMouse; }
void        SetMoveOnlyWithMouse(bool on) { Current().onlyWithMouse = on; }

Chord Get(Command command, std::size_t slot) { return slot < kSlots ? Current().keys[static_cast<std::size_t>(command)][slot] : Chord{}; }

void Change(Command command, std::size_t slot, const Chord& chord)
{
    if (slot >= kSlots)
        return;
    Slots& slots = Current().keys[static_cast<std::size_t>(command)];
    slots[slot]  = chord.key != 0 ? chord : Chord{};
    if (slots[0].key == 0) // the first one is shown in menus
        std::swap(slots[0], slots[1]);
    if (slots[0] == slots[1])
        slots[1] = {};
    Current().labels[static_cast<std::size_t>(command)].clear();
}

void Reset(Command command)
{
    Current().keys[static_cast<std::size_t>(command)] = FromSet(command, Current().set);
    Current().labels[static_cast<std::size_t>(command)].clear();
}

bool Changed(Command command) { return Current().keys[static_cast<std::size_t>(command)] != FromSet(command, Current().set); }

std::vector<Command> Conflicts(Command command, std::size_t slot)
{
    std::vector<Command> out;
    const Chord          chord = Get(command, slot);
    if (chord.key == 0)
        return out;
    const std::string label = Label(chord, AreaOf(command)); // camera keys are physical ones: compare what is printed on them
    for (const Info& info : kCommands)
        if (info.command != command && Overlap(info.area, AreaOf(command)))
            for (const Chord& other : Current().keys[static_cast<std::size_t>(info.command)])
                if (other.key != 0 && Label(other, info.area) == label) {
                    out.push_back(info.command);
                    break;
                }
    return out;
}

void BlockWhileChoosing() { Current().blockedFrame = ImGui::GetFrameCount(); }

bool Pressed(Command command)
{
    if (ImGui::GetFrameCount() - Current().blockedFrame <= 1 && ImGui::GetFrameCount() >= Current().blockedFrame) // the chosen key is not a command yet
        return false;
    const ImGuiIO& io = ImGui::GetIO();
    return std::ranges::any_of(Current().keys[static_cast<std::size_t>(command)], [&](const Chord& c) {
        return c.key != 0 && ImGui::IsKeyPressed(static_cast<ImGuiKey>(c.key), false) && io.KeyCtrl == c.ctrl && io.KeyShift == c.shift && io.KeyAlt == c.alt;
    });
}

bool Held(Command command, const Input& input)
{
    return std::ranges::any_of(Current().keys[static_cast<std::size_t>(command)], [&](const Chord& c) { return c.key != 0 && input.IsKeyDown(c.key); });
}

const char* Label(Command command)
{
    std::string& label = Current().labels[static_cast<std::size_t>(command)];
    if (label.empty())
        label = Label(Get(command, 0), AreaOf(command));
    return label.c_str();
}

const char* LabelOf(std::string_view id)
{
    const auto it = std::ranges::find_if(kCommands, [&](const Info& info) { return id == info.id; });
    return it != kCommands.end() ? Label(it->command) : nullptr;
}

std::string Label(const Chord& chord, Area area)
{
    if (area == Area::Camera) {
        if (chord.key > 32 && chord.key <= 96) // printable: as on this keyboard
            if (const char* name = glfwGetKeyName(chord.key, 0); name && *name) {
                std::string text = name;
                if (text.size() == 1)
                    text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
                return text;
            }
        return KeyLabel(ToText(chord, area));
    }
    std::string text = ToText(chord, area);
    for (const auto& [name, shown] : {std::pair{"Delete", "Del"}, std::pair{"LeftArrow", "Left"}, std::pair{"RightArrow", "Right"},
                                      std::pair{"UpArrow", "Up"}, std::pair{"DownArrow", "Down"}})
        if (text.ends_with(name))
            text.replace(text.size() - std::string_view(name).size(), std::string::npos, shown);
    return text;
}

std::string WithKey(std::string_view text, Command command)
{
    const std::string_view key = Label(command);
    return key.empty() ? std::string(text) : std::format("{} ({})", text, key);
}

std::string ToText(const Chord& chord, Area area)
{
    if (chord.key == 0)
        return {};
    if (area == Area::Camera) {
        for (const std::string& name : KeyNames())
            if (KeyFromName(name) == chord.key)
                return name;
        return {};
    }
    return std::string(chord.ctrl ? "Ctrl+" : "") + (chord.alt ? "Alt+" : "") + (chord.shift ? "Shift+" : "") + ImGui::GetKeyName(static_cast<ImGuiKey>(chord.key));
}

std::optional<Chord> FromText(std::string_view text, Area area)
{
    if (area == Area::Camera) {
        const int key = UsableForCamera(text) ? KeyFromName(text) : -1;
        return key > 0 ? std::optional(Chord{.key = key}) : std::nullopt;
    }
    Chord chord;
    for (bool more = true; more;) {
        more = false;
        for (const auto& [name, flag] : {std::pair{std::string_view("Ctrl+"), &Chord::ctrl}, std::pair{std::string_view("Shift+"), &Chord::shift},
                                         std::pair{std::string_view("Alt+"), &Chord::alt}})
            if (text.starts_with(name) && !(chord.*flag)) {
                chord.*flag = true;
                text.remove_prefix(name.size());
                more = true;
            }
    }
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_GamepadStart; ++key)
        if (Usable(key) && text == ImGui::GetKeyName(static_cast<ImGuiKey>(key))) {
            chord.key = key;
            return chord;
        }
    return std::nullopt;
}

void Load(const std::filesystem::path& folder)
{
    UseSet(Set::Ungine);
    const std::optional<std::string> text = Vfs::ReadText(folder / "keys.json");
    const nlohmann::json             j    = text ? nlohmann::json::parse(*text, nullptr, false) : nlohmann::json();
    if (!j.is_object())
        return;
    if (const auto set = j.find("set"); set != j.end() && set->is_string())
        for (std::size_t i = 0; i < kSetIds.size(); ++i)
            if (*set == kSetIds[i])
                UseSet(static_cast<Set>(i));
    if (const auto only = j.find("moveOnlyWithMouse"); only != j.end() && only->is_boolean())
        SetMoveOnlyWithMouse(only->get<bool>());
    const auto changes = j.find("changes");
    if (changes == j.end() || !changes->is_object())
        return;
    for (const Info& info : kCommands)
        if (const auto keys = changes->find(info.id); keys != changes->end() && keys->is_array()) {
            Slots       slots{};
            std::size_t slot = 0;
            bool        good = true;
            for (const nlohmann::json& key : *keys) {
                const auto chord = key.is_string() ? FromText(key.get<std::string>(), info.area) : std::nullopt;
                good &= chord.has_value();
                if (chord && slot < kSlots)
                    slots[slot++] = *chord;
            }
            if (!good && slot == 0)
                continue; // nothing of it can be read: as in the set (an empty list is a choice)
            for (std::size_t i = kSlots; i-- > 0;)
                Change(info.command, i, {});
            for (std::size_t i = 0; i < slot; ++i)
                Change(info.command, i, slots[i]);
        }
}

bool Save(const std::filesystem::path& folder)
{
    nlohmann::json changes = nlohmann::json::object();
    for (const Info& info : kCommands)
        if (Changed(info.command)) {
            nlohmann::json keys = nlohmann::json::array();
            for (std::size_t slot = 0; slot < kSlots; ++slot)
                if (const Chord chord = Get(info.command, slot); chord.key != 0)
                    keys.push_back(ToText(chord, info.area));
            changes[info.id] = std::move(keys);
        }
    const nlohmann::json j{{"version", 1}, {"set", kSetIds[static_cast<std::size_t>(CurrentSet())]}, {"moveOnlyWithMouse", MoveOnlyWithMouse()}, {"changes", std::move(changes)}};
    std::string          error;
    if (WriteFileAtomic(folder / "keys.json", j.dump(2) + '\n', &error))
        return true;
    ENGINE_WARN("The keys could not be saved: {}", error);
    return false;
}

} // namespace Keys

// --- Edit > Keys --------------------------------------------------------------------------------

void Editor::KeysChanged()
{
    m_KeyChoice.reset();
    if (!m_Ctx.remoteControl.empty() && !Keys::Save(m_Ctx.remoteControl))
        m_Status = "The keys could not be saved (see log)";
}

void Editor::ChooseKey(Keys::Command command, std::size_t slot)
{
    m_ShowKeys  = true;
    m_FocusKeys = true;
    m_KeyChoice = {command, slot};
}

// Camera keys are physical ones (W A S D stay where they are on every keyboard): from the engine's input.
void Editor::ChooseCameraKey(const Input& input)
{
    if (!m_KeyChoice || Keys::AreaOf(m_KeyChoice->first) != Keys::Area::Camera)
        return;
    for (const std::string& name : KeyNames())
        if (QueryKey(input, name, KeyQuery::Pressed))
            if (const auto chord = Keys::FromText(name, Keys::Area::Camera)) {
                Keys::Change(m_KeyChoice->first, m_KeyChoice->second, *chord);
                KeysChanged();
                return;
            }
}

void Editor::DrawKeys()
{
    if (!m_ShowKeys) {
        m_KeyChoice.reset();
        return;
    }
    if (m_KeyChoice)
        Keys::BlockWhileChoosing();
    ImGui::SetNextWindowSize(Ui::Px(ImVec2(620.0f, 640.0f)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    if (std::exchange(m_FocusKeys, false))
        ImGui::SetNextWindowFocus();
    if (!ImGui::Begin("Keys", &m_ShowKeys, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        m_KeyChoice.reset();
        ImGui::End();
        return;
    }
    if (m_KeyChoice && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))) { // the user went on elsewhere
        m_KeyChoice.reset();
    } else if (m_KeyChoice && Keys::AreaOf(m_KeyChoice->first) != Keys::Area::Camera) {
        const ImGuiIO& io = ImGui::GetIO();
        for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_GamepadStart; ++key)
            if (Keys::Usable(key) && ImGui::IsKeyPressed(static_cast<ImGuiKey>(key), false)) {
                Keys::Change(m_KeyChoice->first, m_KeyChoice->second, {.key = key, .ctrl = io.KeyCtrl, .shift = io.KeyShift, .alt = io.KeyAlt});
                KeysChanged();
                break;
            }
    }

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Start from");
    for (std::size_t i = 0; i < Keys::kSetNames.size(); ++i) {
        ImGui::SameLine();
        if (Ui::RadioButton(Keys::kSetNames[i], Keys::CurrentSet() == static_cast<Keys::Set>(i))) {
            Keys::UseSet(static_cast<Keys::Set>(i));
            KeysChanged();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", i == 0 ? "The keys of this program. Your own changes are taken back."
                                           : "The usual keys of that program. Your own changes are taken back.");
    }
    bool only = Keys::MoveOnlyWithMouse();
    if (ImGui::Checkbox("Camera keys only while the right mouse button is held", &only)) {
        Keys::SetMoveOnlyWithMouse(only);
        KeysChanged();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##search", "Search: a command or a key", m_KeySearch.data(), m_KeySearch.size());
    if (ImGui::IsItemActive())
        m_KeyChoice.reset(); // typing
    if (m_KeyChoice)
        ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.8f, 0.3f, 1.0f)), "Press the new key for '%s' (Esc: cancel)", Keys::Title(m_KeyChoice->first));
    else
        ImGui::TextDisabled("Click a key to choose another one, right-click to remove it.");

    const auto lower = [](std::string text) {
        std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    const std::string search = lower(m_KeySearch.data());
    if (ImGui::BeginChild("list")) {
        std::optional<std::pair<Keys::Command, std::size_t>> remove;
        std::optional<Keys::Command>                         reset;
        for (int a = 0; a <= static_cast<int>(Keys::Area::Blueprint); ++a) {
            const auto                 area = static_cast<Keys::Area>(a);
            std::vector<Keys::Command> shown;
            for (std::size_t i = 0; i < Keys::kCommandCount; ++i) {
                const auto command = static_cast<Keys::Command>(i);
                if (Keys::AreaOf(command) != area)
                    continue;
                std::string text = Keys::Title(command);
                for (std::size_t slot = 0; slot < Keys::kSlots; ++slot)
                    text += ' ' + Keys::Label(Keys::Get(command, slot), area);
                if (lower(text).find(search) != std::string::npos)
                    shown.push_back(command);
            }
            if (shown.empty())
                continue;
            ImGui::SeparatorText(Keys::ToString(area));
            if (!ImGui::BeginTable(Keys::ToString(area), 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
                continue;
            ImGui::TableSetupColumn("command", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("first", ImGuiTableColumnFlags_WidthFixed, Ui::Px(140.0f));
            ImGui::TableSetupColumn("second", ImGuiTableColumnFlags_WidthFixed, Ui::Px(140.0f));
            ImGui::TableSetupColumn("reset", ImGuiTableColumnFlags_WidthFixed, Ui::Px(28.0f));
            for (const Keys::Command command : shown) {
                ImGui::PushID(static_cast<int>(command));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(Keys::Title(command));
                for (std::size_t slot = 0; slot < Keys::kSlots; ++slot) {
                    ImGui::TableNextColumn();
                    ImGui::PushID(static_cast<int>(slot));
                    const bool                       choosing  = m_KeyChoice == std::pair{command, slot};
                    const std::string                key       = Keys::Label(Keys::Get(command, slot), area);
                    const std::vector<Keys::Command> conflicts = Keys::Conflicts(command, slot);
                    if (!conflicts.empty())
                        ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(ImVec4(1.0f, 0.55f, 0.3f, 1.0f)));
                    if (ImGui::Button(((choosing ? std::string("...") : key.empty() ? std::string("-") : key) + "###key").c_str(), ImVec2(-FLT_MIN, 0.0f)))
                        m_KeyChoice = {command, slot};
                    if (!conflicts.empty())
                        ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered()) {
                        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                            remove = {command, slot};
                        if (!conflicts.empty()) {
                            std::string names;
                            for (const Keys::Command other : conflicts)
                                names += std::format("\n{}: {}", Keys::ToString(Keys::AreaOf(other)), Keys::Title(other));
                            ImGui::SetTooltip("Also used by%s", names.c_str());
                        }
                    }
                    ImGui::PopID();
                }
                ImGui::TableNextColumn();
                if (Keys::Changed(command)) {
                    if (ImGui::SmallButton("x"))
                        reset = command;
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Back to the key of the set");
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (remove)
            Keys::Change(remove->first, remove->second, {});
        if (reset)
            Keys::Reset(*reset);
        if (remove || reset)
            KeysChanged();
    }
    ImGui::EndChild();
    ImGui::End();
}

} // namespace Engine
