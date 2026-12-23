#include "Editor/UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace Engine {
namespace EditorFonts { // generated: cmake/EmbedFiles.cmake
extern const unsigned char RobotoRegular[];
extern const unsigned int  RobotoRegularSize;
extern const unsigned char RobotoBold[];
extern const unsigned int  RobotoBoldSize;
extern const unsigned char Icons[];
extern const unsigned int  IconsSize;
} // namespace EditorFonts

namespace Ui {
namespace {
constexpr float kFontSize = 16.0f;

float SrgbToLinear(float c)
{
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// ImGui's colors are authored for a UNORM target; ours is sRGB (the hardware encodes on write).
ImVec4 Srgb(int hex, float alpha = 1.0f)
{
    const auto channel = [&](int shift) { return SrgbToLinear(static_cast<float>((hex >> shift) & 0xFF) / 255.0f); };
    return {channel(16), channel(8), channel(0), alpha};
}

ImFont* AddFont(const unsigned char* data, unsigned int size, const char* name)
{
    ImGuiIO&     io = ImGui::GetIO();
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH          = 2;
    std::snprintf(config.Name, sizeof(config.Name), "%s", name);
    // The atlas only reads it (not owned, not modified).
    ImFont* font = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(data), static_cast<int>(size), kFontSize, &config);
    ImFontConfig icons;
    icons.FontDataOwnedByAtlas = false;
    icons.MergeMode            = true;
    icons.GlyphOffset          = ImVec2(0.0f, 3.0f); // centered on the capital letters
    icons.GlyphMinAdvanceX     = kFontSize;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(EditorFonts::Icons), static_cast<int>(EditorFonts::IconsSize), kFontSize, &icons);
    return font;
}
} // namespace

namespace {
void ApplyStyle(float scale)
{
    ImGuiStyle& s              = ImGui::GetStyle();
    s                          = ImGuiStyle(); // ScaleAllSizes is cumulative: from the defaults every time
    s.FontSizeBase             = kFontSize;
    s.WindowPadding            = ImVec2(8.0f, 8.0f);
    s.FramePadding             = ImVec2(8.0f, 4.0f);
    s.CellPadding              = ImVec2(6.0f, 2.0f);
    s.ItemSpacing              = ImVec2(6.0f, 5.0f);
    s.ItemInnerSpacing         = ImVec2(5.0f, 4.0f);
    s.IndentSpacing            = 14.0f;
    s.ScrollbarSize            = 12.0f;
    s.GrabMinSize              = 8.0f;
    s.WindowRounding           = 5.0f;
    s.ChildRounding            = 4.0f;
    s.FrameRounding            = 4.0f;
    s.PopupRounding            = 5.0f;
    s.ScrollbarRounding        = 6.0f;
    s.GrabRounding             = 3.0f;
    s.TabRounding              = 5.0f;
    s.WindowBorderSize         = 1.0f;
    s.ChildBorderSize          = 1.0f;
    s.PopupBorderSize          = 1.0f;
    s.FrameBorderSize          = 1.0f;
    s.TabBarBorderSize         = 0.0f;
    s.TabBarOverlineSize       = 2.0f;
    s.DockingSeparatorSize     = 3.0f;
    s.WindowTitleAlign         = ImVec2(0.0f, 0.5f);
    s.WindowMenuButtonPosition = ImGuiDir_None;
    s.SeparatorTextBorderSize  = 1.0f;

    // Grays that an 8-bit linear vertex color can represent (13, 22, 28, 34, 38, 42, 46, 50, 56, ...).
    constexpr int kRecess = 0x0D0D0D, kChrome = 0x161616, kPanel = 0x222222, kHeader = 0x2E2E2E, kControl = 0x383838,
                  kHover = 0x575757, kAccent = 0x0070E0, kAccentHover = 0x0E86FD, kText = 0xD4D4D4;
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                      = Srgb(kText);
    c[ImGuiCol_TextDisabled]              = Srgb(0x858585);
    c[ImGuiCol_WindowBg]                  = Srgb(kPanel);
    c[ImGuiCol_ChildBg]                   = Srgb(0, 0.0f);
    c[ImGuiCol_PopupBg]                   = Srgb(0x262626);
    c[ImGuiCol_Border]                    = Srgb(kControl);
    c[ImGuiCol_BorderShadow]              = Srgb(0, 0.0f);
    c[ImGuiCol_FrameBg]                   = Srgb(kRecess);
    c[ImGuiCol_FrameBgHovered]            = Srgb(0x1C1C1C);
    c[ImGuiCol_FrameBgActive]             = Srgb(0x1C1C1C);
    c[ImGuiCol_TitleBg]                   = Srgb(kChrome);
    c[ImGuiCol_TitleBgActive]             = Srgb(kChrome);
    c[ImGuiCol_TitleBgCollapsed]          = Srgb(kChrome);
    c[ImGuiCol_MenuBarBg]                 = Srgb(kChrome);
    c[ImGuiCol_ScrollbarBg]               = Srgb(0, 0.0f);
    c[ImGuiCol_ScrollbarGrab]             = Srgb(0x4A4A4A);
    c[ImGuiCol_ScrollbarGrabHovered]      = Srgb(0x6E6E6E);
    c[ImGuiCol_ScrollbarGrabActive]       = Srgb(0x8A8A8A);
    c[ImGuiCol_CheckMark]                 = Srgb(0xFFFFFF);
    c[ImGuiCol_CheckboxSelectedBg]        = Srgb(kAccent);
    c[ImGuiCol_SliderGrab]                = Srgb(0x5E5E5E);
    c[ImGuiCol_SliderGrabActive]          = Srgb(kAccentHover);
    c[ImGuiCol_Button]                    = Srgb(kControl);
    c[ImGuiCol_ButtonHovered]             = Srgb(kHover);
    c[ImGuiCol_ButtonActive]              = Srgb(kAccent);
    c[ImGuiCol_Header]                    = Srgb(0x0A57A8); // selected rows; sections: Header()
    c[ImGuiCol_HeaderHovered]             = Srgb(kControl);
    c[ImGuiCol_HeaderActive]              = Srgb(kAccent);
    c[ImGuiCol_Separator]                 = Srgb(kControl);
    c[ImGuiCol_SeparatorHovered]          = Srgb(kAccent);
    c[ImGuiCol_SeparatorActive]           = Srgb(kAccentHover);
    c[ImGuiCol_ResizeGrip]                = Srgb(kControl);
    c[ImGuiCol_ResizeGripHovered]         = Srgb(kAccent);
    c[ImGuiCol_ResizeGripActive]          = Srgb(kAccentHover);
    c[ImGuiCol_InputTextCursor]           = Srgb(0xFFFFFF);
    c[ImGuiCol_Tab]                       = Srgb(kChrome);
    c[ImGuiCol_TabHovered]                = Srgb(kControl);
    c[ImGuiCol_TabSelected]               = Srgb(kPanel);
    c[ImGuiCol_TabSelectedOverline]       = Srgb(kAccent);
    c[ImGuiCol_TabDimmed]                 = Srgb(kChrome);
    c[ImGuiCol_TabDimmedSelected]         = Srgb(kPanel);
    c[ImGuiCol_TabDimmedSelectedOverline] = Srgb(0x4A4A4A);
    c[ImGuiCol_DockingPreview]            = Srgb(kAccent, 0.6f);
    c[ImGuiCol_DockingEmptyBg]            = Srgb(kChrome);
    c[ImGuiCol_PlotLines]                 = Srgb(0x35A0FF);
    c[ImGuiCol_PlotLinesHovered]          = Srgb(0xFFFFFF);
    c[ImGuiCol_PlotHistogram]             = Srgb(kAccent);
    c[ImGuiCol_PlotHistogramHovered]      = Srgb(kAccentHover);
    c[ImGuiCol_TableHeaderBg]             = Srgb(kHeader);
    c[ImGuiCol_TableBorderStrong]         = Srgb(kControl);
    c[ImGuiCol_TableBorderLight]          = Srgb(kChrome);
    c[ImGuiCol_TableRowBg]                = Srgb(0, 0.0f);
    c[ImGuiCol_TableRowBgAlt]             = Srgb(0xFFFFFF, 0.01f);
    c[ImGuiCol_TextLink]                  = Srgb(0x35A0FF);
    c[ImGuiCol_TextSelectedBg]            = Srgb(kAccent, 0.6f);
    c[ImGuiCol_TreeLines]                 = Srgb(0x4A4A4A);
    c[ImGuiCol_DragDropTarget]            = Srgb(kAccentHover);
    c[ImGuiCol_NavCursor]                 = Srgb(kAccent);
    c[ImGuiCol_ModalWindowDimBg]          = Srgb(0, 0.55f);

    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
}
} // namespace

void ApplyTheme()
{
    ImGuiIO& io    = ImGui::GetIO();
    io.FontDefault = AddFont(EditorFonts::RobotoRegular, EditorFonts::RobotoRegularSize, "Roboto");
    (void)AddFont(EditorFonts::RobotoBold, EditorFonts::RobotoBoldSize, "Roboto Bold"); // Fonts[1]
    ApplyStyle(1.0f);
}

void SetScale(float scale)
{
    if (scale != ImGui::GetStyle().FontScaleDpi)
        ApplyStyle(scale);
}

float Px(float size)
{
    return size * ImGui::GetStyle().FontScaleDpi;
}

ImVec2 Px(ImVec2 size)
{
    return {Px(size.x), Px(size.y)};
}

ImVec2 WindowSize(float width, float height)
{
    const ImVec2 work = ImGui::GetMainViewport()->WorkSize;
    const ImVec2 size = Px(ImVec2(width, height));
    const float  scale = ImGui::GetStyle().FontScaleDpi;
    if (scale <= 1.0f)
        return size;
    return {std::min(size.x, std::max(work.x * 0.9f, width)), std::min(size.y, std::max(work.y * 0.9f, height))};
}

ImFont* BoldFont()
{
    const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    return atlas->Fonts.Size > 1 ? atlas->Fonts[1] : ImGui::GetFont();
}

ImU32 Rgb(int r, int g, int b, int a)
{
    const auto channel = [](int v) { return static_cast<int>(SrgbToLinear(static_cast<float>(std::clamp(v, 0, 255)) / 255.0f) * 255.0f + 0.5f); };
    return IM_COL32(channel(r), channel(g), channel(b), std::clamp(a, 0, 255));
}

bool Header(const char* label, ImGuiTreeNodeFlags flags)
{
    ImGui::PushStyleColor(ImGuiCol_Header, Srgb(0x2E2E2E));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, Srgb(0x383838));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, Srgb(0x424242));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushFont(BoldFont(), 0.0f);
    const bool open = ImGui::CollapsingHeader(label, flags);
    ImGui::PopFont();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    return open;
}

bool IconButton(const char* icon, const char* id, const char* tooltip, bool active, ImU32 color)
{
    ImGui::PushStyleColor(ImGuiCol_Button, active ? Srgb(0x0070E0) : Srgb(0, 0.0f));
    if (color != 0)
        ImGui::PushStyleColor(ImGuiCol_Text, color);
    else if (active)
        ImGui::PushStyleColor(ImGuiCol_Text, Srgb(0xFFFFFF));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, Px(ImVec2(6.0f, 4.0f)));
    const bool pressed = ImGui::Button((std::string(icon) + "##" + id).c_str());
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(color != 0 || active ? 2 : 1);
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tooltip);
    return pressed;
}

} // namespace Ui
} // namespace Engine
