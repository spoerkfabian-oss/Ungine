#pragma once
#include <imgui.h>

#include <array>
#include <optional>
#include <string>

namespace Engine {

class Window;

// The window's own title bar: the rest of the menu row moves the window (double-click: full size and back), three
// buttons at its right end minimize, maximize and close, the window's edges change its size. The same buttons as in
// the owner's other programs: a bar, a frame and a square, each with a gradient of two colors, soft at rest and full
// under the mouse.
//
// Once per frame: TakeMouse right after ImGui::NewFrame (before anybody else gets the click), Row inside the main menu
// bar after the last menu, Draw at the end. Nothing happens while the window has the system's title bar.
class WindowBar {
public:
    enum class Action { None, Minimize, Maximize, Close, Move, Top, Bottom, Left, Right, TopLeft, TopRight, BottomLeft, BottomRight };
    struct State { // of the window
        bool shown     = false; // it has its own frame
        bool maximized = false;
    };

    // What the user does now. `Maximize`: full size or back.
    [[nodiscard]] Action TakeMouse(const State& state);
    void                 Row(const std::string& title);
    void                 Draw();

    // The same with a real window.
    void TakeMouse(Window& window);

    struct Button {
        Action      action;
        const char* name;
        ImVec2      min, max; // takes the mouse
    };
    // Empty before the first Row (and while the system draws the title bar).
    [[nodiscard]] std::optional<std::array<Button, 3>> Buttons() const;

private:
    [[nodiscard]] Action EdgeAt(ImVec2 mouse) const;

    State                 m_State;
    std::optional<ImVec4> m_Row; // min, max of the last frame: the part without menus
    ImGuiID               m_RowWindow = 0;
    Action                m_Pressed = Action::None, m_Hovered = Action::None, m_Edge = Action::None;
    bool                  m_Dragging = false; // pressed on the row: a longer way moves the window
    float                 m_HoverTime = 0.0f;
};

} // namespace Engine
