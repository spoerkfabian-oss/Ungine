#include "Editor/WindowBar.h"
#include "Editor/UiTheme.h"

#include "Engine/Core/Window.h"

#include <imgui_internal.h> // key owners

#include <algorithm>
#include <cmath>
#include <utility>

namespace Engine {

namespace {
using Action = WindowBar::Action;

constexpr float kButton   = 42.0f; // width
constexpr float kEdge     = 5.0f;  // this close to the window's edge the mouse changes its size
constexpr float kCorner   = 14.0f; // the same along an edge from a corner
constexpr float kTipDelay = 0.6f;  // s

struct Color {
    int r, g, b;
};
Color Mix(Color a, Color b, float t)
{
    const auto channel = [t](int x, int y) { return static_cast<int>(std::lround(std::lerp(static_cast<float>(x), static_cast<float>(y), t))); };
    return {channel(a.r, b.r), channel(a.g, b.g), channel(a.b, b.b)};
}

// Upper left and lower right: soft at rest (a little deeper on light ground, where they would fade away).
std::pair<Color, Color> ColorsOf(Action action, bool hovered)
{
    std::pair<Color, Color> full{{255, 176, 46}, {224, 0, 45}}, soft{{255, 212, 138}, {255, 74, 102}}; // Close
    if (action == Action::Minimize) {
        full = {{255, 228, 92}, {255, 61, 139}};
        soft = {{255, 243, 168}, {255, 122, 176}};
    } else if (action == Action::Maximize) {
        full = {{47, 243, 224}, {122, 44, 255}};
        soft = {{157, 255, 245}, {168, 120, 255}};
    }
    if (hovered)
        return full;
    if (Ui::CurrentLook().theme == Ui::Theme::Light)
        return {Mix(soft.first, full.first, 0.5f), Mix(soft.second, full.second, 0.5f)};
    return soft;
}

// The picture is made of 4 x 4 cells.
bool Filled(Action action, int x, int y)
{
    switch (action) {
    case Action::Minimize: return y == 3;
    case Action::Maximize: return x == 0 || y == 0 || x == 3 || y == 3;
    default: return true;
    }
}

void Picture(ImDrawList& list, ImVec2 center, float cell, Action action, bool hovered)
{
    const auto   colors = ColorsOf(action, hovered);
    const ImVec2 at(std::round(center.x - 2.0f * cell), std::round(center.y - 2.0f * cell)), white = ImGui::GetFontTexUvWhitePixel();
    const float  top = action == Action::Minimize ? 3.0f : 0.0f; // the gradient runs over the filled part
    const auto   color = [&](int x, int y) {
        const float along = 0.5f * (static_cast<float>(x) / 4.0f + (static_cast<float>(y) - top) / (4.0f - top));
        const Color c     = Mix(colors.first, colors.second, along);
        return Ui::Rgb(c.r, c.g, c.b);
    };
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            if (!Filled(action, x, y))
                continue;
            list.PrimReserve(6, 4);
            const auto first = list._VtxCurrentIdx;
            for (const auto& [dx, dy] : {std::pair{0, 0}, std::pair{1, 0}, std::pair{1, 1}, std::pair{0, 1}})
                list.PrimWriteVtx(ImVec2(at.x + cell * static_cast<float>(x + dx), at.y + cell * static_cast<float>(y + dy)), white, color(x + dx, y + dy));
            for (const unsigned int i : {0u, 1u, 2u, 0u, 2u, 3u})
                list.PrimWriteIdx(static_cast<ImDrawIdx>(first + i));
        }
}

bool Inside(ImVec2 p, ImVec2 min, ImVec2 max) { return p.x >= min.x && p.y >= min.y && p.x < max.x && p.y < max.y; }
} // namespace

std::optional<std::array<WindowBar::Button, 3>> WindowBar::Buttons() const
{
    if (!m_State.shown || !m_Row)
        return std::nullopt;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float          width = Ui::Px(kButton), left = m_Row->z - 3.0f * width, top = viewport->Pos.y, bottom = m_Row->w;
    // Up to the window's corner: a mouse thrown there still hits Close.
    return std::array<Button, 3>{{{Action::Minimize, "Minimize", {left, top}, {left + width, bottom}},
                                  {Action::Maximize, m_State.maximized ? "Restore" : "Maximize", {left + width, top}, {left + 2.0f * width, bottom}},
                                  {Action::Close, "Close", {left + 2.0f * width, top}, {viewport->Pos.x + viewport->Size.x, bottom}}}};
}

WindowBar::Action WindowBar::EdgeAt(ImVec2 mouse) const
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2         min = viewport->Pos, max(min.x + viewport->Size.x, min.y + viewport->Size.y);
    if (m_State.maximized || !Inside(mouse, min, max))
        return Action::None;
    const float edge = Ui::Px(kEdge), corner = Ui::Px(kCorner);
    const bool  left = mouse.x < min.x + edge, right = mouse.x >= max.x - edge, top = mouse.y < min.y + 0.5f * edge, bottom = mouse.y >= max.y - edge;
    if (!left && !right && !top && !bottom)
        return Action::None;
    const bool nearLeft = mouse.x < min.x + corner, nearRight = mouse.x >= max.x - corner, nearTop = mouse.y < min.y + corner, nearBottom = mouse.y >= max.y - corner;
    if (nearTop && (nearLeft || nearRight))
        return nearLeft ? Action::TopLeft : Action::TopRight;
    if (nearBottom && (nearLeft || nearRight))
        return nearLeft ? Action::BottomLeft : Action::BottomRight;
    return left ? Action::Left : right ? Action::Right : top ? Action::Top : Action::Bottom;
}

WindowBar::Action WindowBar::TakeMouse(const State& state)
{
    m_State              = state;
    const Action before  = std::exchange(m_Hovered, Action::None);
    m_Edge               = Action::None;
    const ImGuiIO& io    = ImGui::GetIO();
    if (!state.shown || (io.ConfigFlags & ImGuiConfigFlags_NoMouse) || !ImGui::IsMousePosValid() ||
        (GImGui->MouseViewport && GImGui->MouseViewport != ImGui::GetMainViewport() && m_Pressed == Action::None)) { // over another window of ours
        m_Pressed  = Action::None;
        m_Dragging = false;
        return Action::None;
    }
    const bool   down = io.MouseDown[ImGuiMouseButton_Left], clicked = down && io.MouseDownDuration[ImGuiMouseButton_Left] == 0.0f;
    const ImVec2 mouse = io.MousePos;
    // (Not while something of the editor is being dragged.)
    if (!down || clicked || m_Pressed != Action::None) {
        if (const auto buttons = Buttons())
            for (const Button& b : *buttons)
                if (Inside(mouse, b.min, b.max))
                    m_Hovered = b.action;
        if (m_Hovered == Action::None && m_Pressed == Action::None)
            m_Edge = EdgeAt(mouse);
    }
    m_HoverTime = m_Hovered != Action::None && m_Hovered == before ? m_HoverTime + io.DeltaTime : 0.0f;

    if (m_Pressed != Action::None) {
        if (down)
            return Action::None;
        const Action pressed = std::exchange(m_Pressed, Action::None);
        return pressed == m_Hovered ? pressed : Action::None; // moved away: does nothing
    }
    // Nobody else sees this press.
    const auto take = [] { ImGui::SetKeyOwner(ImGuiKey_MouseLeft, ImHashStr("##windowbar"), ImGuiInputFlags_LockUntilRelease); };
    if (clicked && m_Hovered != Action::None) {
        take();
        m_Pressed = m_Hovered;
        return Action::None;
    }
    if (clicked && m_Edge != Action::None) {
        take();
        return m_Edge;
    }
    if (clicked) {
        const ImGuiWindow* over = GImGui->HoveredWindow; // null: a dialog blocks the rest, the window can be moved all the same
        m_Dragging = m_Row && Inside(mouse, {m_Row->x, m_Row->y}, {m_Row->z, m_Row->w}) && (!over || over->ID == m_RowWindow);
        if (m_Dragging && io.MouseClickedCount[ImGuiMouseButton_Left] == 2) {
            m_Dragging = false;
            return Action::Maximize;
        }
    }
    if (!down)
        m_Dragging = false;
    if (m_Dragging && ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left)) {
        m_Dragging = false;
        return Action::Move;
    }
    return Action::None;
}

void WindowBar::TakeMouse(Window& window)
{
    const State  state{.shown = window.HasOwnFrame() && !window.IsFullscreen(), .maximized = window.IsMaximized()};
    const Action action = TakeMouse(state);
    switch (action) {
    case Action::None: break;
    case Action::Minimize: window.Minimize(); break;
    case Action::Maximize: window.SetMaximized(!state.maximized); break;
    case Action::Close: window.Close(); break;
    case Action::Move: window.BeginDrag(WindowDrag::Move); break;
    case Action::Top: window.BeginDrag(WindowDrag::Top); break;
    case Action::Bottom: window.BeginDrag(WindowDrag::Bottom); break;
    case Action::Left: window.BeginDrag(WindowDrag::Left); break;
    case Action::Right: window.BeginDrag(WindowDrag::Right); break;
    case Action::TopLeft: window.BeginDrag(WindowDrag::TopLeft); break;
    case Action::TopRight: window.BeginDrag(WindowDrag::TopRight); break;
    case Action::BottomLeft: window.BeginDrag(WindowDrag::BottomLeft); break;
    case Action::BottomRight: window.BeginDrag(WindowDrag::BottomRight); break;
    }
}

void WindowBar::Row(const std::string& title)
{
    if (!m_State.shown) {
        m_Row.reset();
        return;
    }
    const ImGuiWindow* row = ImGui::GetCurrentWindow();
    const float        left = ImGui::GetCursorScreenPos().x, right = row->Pos.x + row->Size.x;
    m_RowWindow             = row->ID;
    m_Row                   = ImVec4(left, row->Pos.y, right, row->Pos.y + row->Size.y);

    // In the middle of the window if there is room, else in the middle of what is left.
    const ImVec2 size = ImGui::CalcTextSize(title.c_str());
    const float  from = left + Ui::Px(8.0f), to = right - (3.0f * kButton + 8.0f) * Ui::Px(1.0f);
    if (to <= from)
        return;
    const float middle = row->Pos.x + 0.5f * (row->Size.x - size.x);
    const float x      = middle >= from && middle + size.x <= to ? middle : std::max(0.5f * (from + to - size.x), from);
    const float y      = row->Pos.y + 0.5f * (row->Size.y - size.y);
    ImDrawList* list   = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(from, row->Pos.y), ImVec2(to, m_Row->w), true);
    list->AddText(ImVec2(std::round(x), std::round(y)), ImGui::GetColorU32(ImGuiCol_TextDisabled), title.c_str());
    list->PopClipRect();
}

void WindowBar::Draw()
{
    const auto buttons = Buttons();
    if (!buttons)
        return;
    // On top of everything, dialogs included.
    ImDrawList& list = *ImGui::GetForegroundDrawList();
    const float cell = std::max(std::floor(std::min(Ui::Px(4.0f), (m_Row->w - m_Row->y) * 0.7f / 4.0f)), 1.0f);
    for (const Button& b : *buttons) {
        const bool lit = m_Hovered == b.action && (m_Pressed == Action::None || m_Pressed == b.action);
        if (lit)
            list.AddRectFilled(b.min, b.max, ImGui::GetColorU32(ImGuiCol_Text, 0.09f));
        Picture(list, ImVec2(b.min.x + 0.5f * Ui::Px(kButton), 0.5f * (m_Row->y + m_Row->w)), cell, b.action, lit);
        if (lit && m_HoverTime > kTipDelay)
            ImGui::SetTooltip("%s", b.name);
    }
    if (!m_State.maximized) {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        list.AddRect(viewport->Pos, ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y), ImGui::GetColorU32(ImGuiCol_Border));
    }
    switch (m_Edge) {
    case Action::Top:
    case Action::Bottom: ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS); break;
    case Action::Left:
    case Action::Right: ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW); break;
    case Action::TopLeft:
    case Action::BottomRight: ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE); break;
    case Action::TopRight:
    case Action::BottomLeft: ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNESW); break;
    default: break;
    }
}

} // namespace Engine
