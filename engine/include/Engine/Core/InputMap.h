#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

// Named input actions and axes of a project (.ungineproj "input"): blueprints use them (Input
// Action events, Is Action Down, Get Axis) so key bindings live in one place. Keys by name (see
// BindableKeyNames(): "A".."Z", "0".."9", "Space", "Left", ..., "MouseLeft", ..., "GamepadA", ...).
struct InputActionBinding {
    std::string              name;
    std::vector<std::string> keys;
    bool operator==(const InputActionBinding&) const = default;
};

struct InputAxisKey {
    std::string key;
    float       scale = 1.0f; // contribution while held (axis value = clamped sum); sticks and triggers: as far as pushed
    bool operator==(const InputAxisKey&) const = default;
};

struct InputAxisBinding {
    std::string               name;
    std::vector<InputAxisKey> keys;
    bool operator==(const InputAxisBinding&) const = default;
};

struct InputMap {
    std::vector<InputActionBinding> actions;
    std::vector<InputAxisBinding>   axes;

    [[nodiscard]] const InputActionBinding* FindAction(std::string_view name) const
    {
        const auto it = std::ranges::find(actions, name, &InputActionBinding::name);
        return it != actions.end() ? &*it : nullptr;
    }
    [[nodiscard]] const InputAxisBinding* FindAxis(std::string_view name) const
    {
        const auto it = std::ranges::find(axes, name, &InputAxisBinding::name);
        return it != axes.end() ? &*it : nullptr;
    }
    bool operator==(const InputMap&) const = default;
};

// The keys of the ready-made figure (Player Controller): ordinary actions with fixed names ("Figure Forward", "Figure
// Back", "Figure Left", "Figure Right", "Figure Jump", "Figure Run", "Figure Crouch",
// "Figure Attack"). A project that lists one of
// them itself chooses other keys. The sticks always walk and look.
[[nodiscard]] const std::vector<InputActionBinding>& FigureActions();
[[nodiscard]] bool                                   IsFigureAction(std::string_view name);
// `map` with the figure's actions it does not have.
[[nodiscard]] InputMap WithFigureActions(InputMap map);

} // namespace Engine
