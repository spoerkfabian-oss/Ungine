#include "Editor/UiPointer.h"

#include "Editor/UiTheme.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace Engine::Ui {
namespace {
constexpr double kSeconds = 40.0;

struct Pointer {
    ImGuiContext*            context = nullptr; // null: off
    std::string              window;
    std::vector<std::string> labels;
    double                   start = 0.0;
    // This frame:
    ImGuiID             lastId = 0;
    ImRect              lastRect;
    std::size_t         scrolledTo = 0; // labels brought into view: once each, the user may scroll on
    int                 tries = 0;      // frames for the last one
    std::optional<Mark> mark;
    ImGuiViewport*      viewport = nullptr;
    // The frame before:
    std::optional<Mark> shown;
};
Pointer g_Pointer;

bool Matches(std::string_view wanted, std::string_view text)
{
    if (wanted.ends_with('*'))
        return text.starts_with(wanted.substr(0, wanted.size() - 1));
    return text == wanted;
}

std::string_view NameOf(const ImGuiWindow* window) // without what only makes it unique
{
    const std::string_view name(window->RootWindow->Name);
    return name.substr(0, name.find("###"));
}

bool MatchesLabel(std::string_view wanted, std::string_view label)
{
    const std::size_t id    = std::min(label.find("##"), label.size());
    std::string_view  shown = label.substr(0, id);
    while (!shown.empty() && (static_cast<unsigned char>(shown.front()) >= 128 || shown.front() == ' ')) // the icon before the text
        shown.remove_prefix(1);
    if (!shown.empty() && Matches(wanted, shown))
        return true;
    const std::string_view name = label.substr(std::min(label.find_first_not_of('#', id), label.size()));
    return !name.empty() && Matches(wanted, name);
}

// A label below or above what a window shows: scrolled there.
void Reveal(std::size_t found, ImGuiWindow* window, const ImRect& rect)
{
    if (found < g_Pointer.scrolledTo || (found == g_Pointer.scrolledTo && g_Pointer.tries == 0))
        return;
    // A window that just came to the front learns its height only while it is drawn: a few frames.
    g_Pointer.tries      = found > g_Pointer.scrolledTo ? 4 : g_Pointer.tries - 1;
    g_Pointer.scrolledTo = found;
    ImGui::ScrollToBringRectIntoView(window, rect);
}

void Take(std::size_t found, const ImRect& rect, ImGuiViewport* viewport)
{
    if (g_Pointer.mark && g_Pointer.mark->found >= found && found > 0)
        return; // the first one of this depth
    g_Pointer.mark     = Mark{found, rect.Min, rect.Max};
    g_Pointer.viewport = viewport;
}
} // namespace

void PointAt(std::string window, std::vector<std::string> labels)
{
    StopPointing();
    g_Pointer         = {};
    g_Pointer.context = ImGui::GetCurrentContext();
    g_Pointer.window  = std::move(window);
    g_Pointer.labels  = std::move(labels);
    g_Pointer.start   = ImGui::GetTime();
    g_Pointer.context->TestEngineHookItems = true;
}

void StopPointing()
{
    if (g_Pointer.context && g_Pointer.context == ImGui::GetCurrentContext())
        g_Pointer.context->TestEngineHookItems = false;
    g_Pointer = {};
}

bool                Pointing() { return g_Pointer.context && g_Pointer.context == ImGui::GetCurrentContext(); }
std::optional<Mark> PointerMark() { return Pointing() ? g_Pointer.shown : std::nullopt; }

void DrawPointer()
{
    if (!Pointing())
        return;
    if (!g_Pointer.mark) // no label is there: the window itself
        for (const ImGuiWindow* w : g_Pointer.context->Windows)
            if (w->WasActive && !w->Hidden && w->RootWindow == w && Matches(g_Pointer.window, NameOf(w)))
                Take(0, w->Rect(), w->Viewport);
    g_Pointer.shown = std::exchange(g_Pointer.mark, std::nullopt);
    g_Pointer.lastId = 0;
    bool done = ImGui::GetTime() - g_Pointer.start > kSeconds;
    if (g_Pointer.shown) {
        const Mark& m = *g_Pointer.shown;
        done |= m.found == g_Pointer.labels.size() && m.found > 0 && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::IsMouseHoveringRect(m.min, m.max, false);
        const float  pulse = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime() - g_Pointer.start) * 6.0f);
        const float  gap   = Px(m.found > 0 ? 2.0f + 3.0f * pulse : -2.0f);
        const ImVec2 min(m.min.x - gap, m.min.y - gap), max(m.max.x + gap, m.max.y + gap);
        ImDrawList*  list = ImGui::GetForegroundDrawList(g_Pointer.viewport);
        list->AddRectFilled(min, max, Rgb(255, 170, 0, m.found > 0 ? 50 : 12), Px(5.0f));
        if (m.found < g_Pointer.labels.size()) { // not on the screen yet (or scrolled away): what to look for
            std::string next = g_Pointer.labels[m.found];
            next.erase(0, next.starts_with('^') ? 1 : 0);
            if (next.ends_with('*'))
                next.pop_back();
            const ImVec2 size = ImGui::CalcTextSize(next.c_str()), pad = Px(ImVec2(8.0f, 4.0f));
            const bool   above = max.y + size.y + 3.0f * pad.y > g_Pointer.viewport->Pos.y + g_Pointer.viewport->Size.y;
            const ImVec2 at(std::max(min.x, max.x - size.x - 2.0f * pad.x), m.found == 0 ? min.y + 3.0f * pad.y : above ? min.y - size.y - 3.0f * pad.y : max.y + pad.y);
            list->AddRectFilled(at, ImVec2(at.x + size.x + 2.0f * pad.x, at.y + size.y + 2.0f * pad.y), Rgb(255, 170, 0), Px(4.0f));
            list->AddText(ImVec2(at.x + pad.x, at.y + pad.y), Rgb(20, 20, 20), next.c_str());
        }
        list->AddRect(min, max, Rgb(255, 150, 0, 170 + static_cast<int>(85.0f * pulse)), Px(5.0f), Px(3.0f));
    }
    if (done)
        StopPointing();
}

// Called by ImGui for every widget while TestEngineHookItems is on.
void SeeItem(ImGuiContext* context, ImGuiID id, const ImRect& rect)
{
    if (context == g_Pointer.context) {
        g_Pointer.lastId   = id;
        g_Pointer.lastRect = rect;
        // Buttons outside the visible part do not tell their label; without an icon it can be told from the id.
        ImGuiWindow* window = context->CurrentWindow;
        if (id != 0 && window && !window->ClipRect.Overlaps(rect) && Matches(g_Pointer.window, NameOf(window)))
            for (std::size_t i = 0; i < g_Pointer.labels.size(); ++i)
                if (window->GetID(g_Pointer.labels[i].c_str()) == id)
                    Reveal(i + 1, window, rect);
    }
}

void SeeLabel(ImGuiContext* context, ImGuiID id, const char* label)
{
    if (context != g_Pointer.context || !label)
        return;
    ImGuiWindow* window = context->CurrentWindow;
    if (!window)
        return;
    const ImGuiWindow* root  = window->RootWindow;
    const bool         popup = (root->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_ChildMenu)) != 0;
    const bool         own   = !popup && Matches(g_Pointer.window, NameOf(window));
    if (!own && !popup)
        return;
    const ImRect rect = id == context->LastItemData.ID ? context->LastItemData.Rect : id == g_Pointer.lastId ? g_Pointer.lastRect : ImRect();
    if (rect.GetWidth() <= 0.0f)
        return;
    for (std::size_t i = g_Pointer.labels.size(); i-- > 0;) {
        const std::string_view wanted = g_Pointer.labels[i];
        const bool             inMenu = wanted.starts_with('^');
        if (inMenu == popup && MatchesLabel(wanted.substr(inMenu ? 1 : 0), label)) {
            if (window->ClipRect.Overlaps(rect))
                Take(i + 1, rect, window->Viewport);
            else
                Reveal(i + 1, window, rect);
            return;
        }
    }
}
} // namespace Engine::Ui

// The names ImGui expects (IMGUI_ENABLE_TEST_ENGINE); its test engine itself is not used.
void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData*) { Engine::Ui::SeeItem(ctx, id, bb); }
void ImGuiTestEngineHook_ItemInfo(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags) { Engine::Ui::SeeLabel(ctx, id, label); }
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }
