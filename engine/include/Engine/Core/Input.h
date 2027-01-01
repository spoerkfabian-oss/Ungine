#pragma once
#include "Engine/Events/EventBus.h"
#include "Engine/Events/Events.h"

#include <glm/glm.hpp>

#include <bitset>
#include <array>

namespace Engine {

// Polling-style input state built from events. Call NewFrame() before polling OS events.
class Input {
public:
    explicit Input(EventBus& events);

    void NewFrame();              // clears per-frame deltas/edges
    void SuppressNextMouseDelta() { m_FirstMove = true; } // after cursor capture/warp

    [[nodiscard]] bool IsKeyDown(int key) const;
    [[nodiscard]] bool WasKeyPressed(int key) const;      // pressed this frame
    [[nodiscard]] bool WasKeyReleased(int key) const;     // released this frame
    [[nodiscard]] bool IsMouseDown(int button) const;
    [[nodiscard]] bool WasMousePressed(int button) const;
    [[nodiscard]] bool WasMouseReleased(int button) const;
    [[nodiscard]] bool IsGamepadButtonDown(int button) const;
    [[nodiscard]] bool WasGamepadButtonPressed(int button) const;
    [[nodiscard]] bool WasGamepadButtonReleased(int button) const;
    // How far a button (0 or 1), a trigger or a stick direction is pushed, 0..1; small stick movements count as 0.
    [[nodiscard]] float GamepadStrength(int button) const;
    [[nodiscard]] float GamepadAxisValue(int axis) const;

    [[nodiscard]] glm::vec2 MousePosition() const { return m_MousePos; }
    [[nodiscard]] glm::vec2 MouseDelta()    const { return m_MouseDelta; }
    [[nodiscard]] float     ScrollDelta()   const { return m_Scroll; }

private:
    std::bitset<Key::Last + 1>         m_Keys, m_KeysPressed, m_KeysReleased;
    std::bitset<MouseButton::Last + 1> m_Buttons, m_ButtonsPressed, m_ButtonsReleased;
    std::bitset<GamepadButton::LastMade + 1> m_GamepadButtons, m_GamepadPressed, m_GamepadReleased;
    std::array<float, GamepadAxis::Last + 1> m_GamepadAxes{};
    bool                                     m_GamepadConnected = false; // without one its triggers rest at 0, not at -1
    glm::vec2 m_MousePos{0.0f}, m_MouseDelta{0.0f};
    float     m_Scroll    = 0.0f;
    bool      m_FirstMove = true;

    Subscription m_KeySub, m_ButtonSub, m_MoveSub, m_ScrollSub, m_FocusSub;
    Subscription m_GamepadSub;
};

} // namespace Engine
