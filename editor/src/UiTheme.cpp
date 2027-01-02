#include "Editor/UiTheme.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"

#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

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
Look  g_Look;
float g_Dpi     = 0.0f; // of the applied style
bool  g_Changed = false;
Theme g_Shown   = Theme::Dark; // the colors in use: the look's, or dark in a DarkArea

struct Palette { // sRGB
    int recess, chrome, panel, header, control, hover, popup, frameHover, border, text, disabled, strong, scroll, scrollHover, scrollActive, slider;
};
// Dark: grays that an 8-bit linear vertex color can represent (13, 22, 28, 34, 38, 42, 46, 50, 56, ...).
constexpr Palette kDark{0x0D0D0D, 0x161616, 0x222222, 0x2E2E2E, 0x383838, 0x575757, 0x262626, 0x1C1C1C,
                        0x383838, 0xD4D4D4, 0x858585, 0xFFFFFF, 0x4A4A4A, 0x6E6E6E, 0x8A8A8A, 0x5E5E5E};
constexpr Palette kLight{0xFFFFFF, 0xDADADA, 0xF0F0F0, 0xDADADA, 0xD0D0D0, 0xBCBCBC, 0xFAFAFA, 0xE6E6E6,
                         0xB4B4B4, 0x1A1A1A, 0x5C5C5C, 0x000000, 0xB0B0B0, 0x909090, 0x707070, 0x8A8A8A};
constexpr Palette kContrast{0x000000, 0x000000, 0x000000, 0x262626, 0x262626, 0x4A4A4A, 0x0D0D0D, 0x262626,
                            0xA0A0A0, 0xFFFFFF, 0xC8C8C8, 0xFFFFFF, 0x8A8A8A, 0xB0B0B0, 0xFFFFFF, 0xB0B0B0};

const Palette& Colors(Theme theme) { return theme == Theme::Light ? kLight : theme == Theme::Contrast ? kContrast : kDark; }

float Luminance(const ImVec4& c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; } // linear colors
float Contrast(float a, float b) { return (std::max(a, b) + 0.05f) / (std::min(a, b) + 0.05f); }
ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t)
{
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w};
}
// `color` as the ground of `text`: moved away from it until it can be read.
ImVec4 Behind(ImVec4 color, const ImVec4& text, float contrast)
{
    const float  lum = Luminance(text);
    const ImVec4 far = lum > 0.2f ? ImVec4(0.0f, 0.0f, 0.0f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    for (int i = 0; i < 40 && Contrast(Luminance(color), lum) < contrast; ++i)
        color = Mix(color, far, 0.08f);
    return color;
}
ImVec4 MarkOn(const ImVec4& ground) // black or white
{
    return Luminance(ground) > 0.3f ? ImVec4(0.0f, 0.0f, 0.0f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
}
ImVec4 Accent() { return Srgb(static_cast<int>(g_Look.accent)); }

void ApplyColors(ImVec4* c, Theme theme)
{
    const Palette& p      = Colors(theme);
    const ImVec4   text   = Srgb(p.text);
    const ImVec4   accent = Accent(), bright = Mix(accent, Srgb(theme == Theme::Light ? 0x000000 : 0xFFFFFF), 0.12f);
    const float    needed  = theme == Theme::Dark ? 3.0f : 4.5f;
    const ImVec4   pressed = Behind(accent, text, needed);
    const ImVec4   row     = Behind(theme == Theme::Light ? Mix(accent, Srgb(0xFFFFFF), 0.5f) : Mix(accent, Srgb(0), 0.42f), text, needed);
    const ImVec4   link    = Readable(Srgb(0x35A0FF));
    c[ImGuiCol_Text]                      = text;
    c[ImGuiCol_TextDisabled]              = Srgb(p.disabled);
    c[ImGuiCol_WindowBg]                  = Srgb(p.panel);
    c[ImGuiCol_ChildBg]                   = Srgb(0, 0.0f);
    c[ImGuiCol_PopupBg]                   = Srgb(p.popup);
    c[ImGuiCol_Border]                    = Srgb(p.border);
    c[ImGuiCol_BorderShadow]              = Srgb(0, 0.0f);
    c[ImGuiCol_FrameBg]                   = Srgb(p.recess);
    c[ImGuiCol_FrameBgHovered]            = Srgb(p.frameHover);
    c[ImGuiCol_FrameBgActive]             = Srgb(p.frameHover);
    c[ImGuiCol_TitleBg]                   = Srgb(p.chrome);
    c[ImGuiCol_TitleBgActive]             = Srgb(p.chrome);
    c[ImGuiCol_TitleBgCollapsed]          = Srgb(p.chrome);
    c[ImGuiCol_MenuBarBg]                 = Srgb(p.chrome);
    c[ImGuiCol_ScrollbarBg]               = Srgb(0, 0.0f);
    c[ImGuiCol_ScrollbarGrab]             = Srgb(p.scroll);
    c[ImGuiCol_ScrollbarGrabHovered]      = Srgb(p.scrollHover);
    c[ImGuiCol_ScrollbarGrabActive]       = Srgb(p.scrollActive);
    c[ImGuiCol_CheckMark]                 = MarkOn(accent);
    c[ImGuiCol_CheckboxSelectedBg]        = accent;
    c[ImGuiCol_SliderGrab]                = Srgb(p.slider);
    c[ImGuiCol_SliderGrabActive]          = bright;
    c[ImGuiCol_Button]                    = Srgb(p.control);
    c[ImGuiCol_ButtonHovered]             = Srgb(p.hover);
    c[ImGuiCol_ButtonActive]              = pressed;
    c[ImGuiCol_Header]                    = row; // selected rows; sections: Header()
    c[ImGuiCol_HeaderHovered]             = Srgb(p.control);
    c[ImGuiCol_HeaderActive]              = pressed;
    c[ImGuiCol_Separator]                 = Srgb(p.border);
    c[ImGuiCol_SeparatorHovered]          = accent;
    c[ImGuiCol_SeparatorActive]           = bright;
    c[ImGuiCol_ResizeGrip]                = Srgb(p.control);
    c[ImGuiCol_ResizeGripHovered]         = accent;
    c[ImGuiCol_ResizeGripActive]          = bright;
    c[ImGuiCol_InputTextCursor]           = Srgb(p.strong);
    c[ImGuiCol_Tab]                       = Srgb(p.chrome);
    c[ImGuiCol_TabHovered]                = Srgb(p.control);
    c[ImGuiCol_TabSelected]               = Srgb(p.panel);
    c[ImGuiCol_TabSelectedOverline]       = accent;
    c[ImGuiCol_TabDimmed]                 = Srgb(p.chrome);
    c[ImGuiCol_TabDimmedSelected]         = Srgb(p.panel);
    c[ImGuiCol_TabDimmedSelectedOverline] = Srgb(p.scroll);
    c[ImGuiCol_DockingPreview]            = ImVec4(accent.x, accent.y, accent.z, 0.6f);
    c[ImGuiCol_DockingEmptyBg]            = Srgb(p.chrome);
    c[ImGuiCol_PlotLines]                 = link;
    c[ImGuiCol_PlotLinesHovered]          = Srgb(p.strong);
    c[ImGuiCol_PlotHistogram]             = accent;
    c[ImGuiCol_PlotHistogramHovered]      = bright;
    c[ImGuiCol_TableHeaderBg]             = Srgb(p.header);
    c[ImGuiCol_TableBorderStrong]         = Srgb(p.border);
    c[ImGuiCol_TableBorderLight]          = Srgb(p.chrome);
    c[ImGuiCol_TableRowBg]                = Srgb(0, 0.0f);
    c[ImGuiCol_TableRowBgAlt]             = Srgb(p.strong, theme == Theme::Light ? 0.04f : 0.01f);
    c[ImGuiCol_TextLink]                  = link;
    c[ImGuiCol_TextSelectedBg]            = ImVec4(accent.x, accent.y, accent.z, theme == Theme::Light ? 0.35f : 0.6f);
    c[ImGuiCol_TreeLines]                 = Srgb(p.scroll);
    c[ImGuiCol_DragDropTarget]            = bright;
    c[ImGuiCol_NavCursor]                 = accent;
    c[ImGuiCol_ModalWindowDimBg]          = Srgb(0, theme == Theme::Light ? 0.35f : 0.55f);
}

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

    g_Shown = g_Look.theme;
    ApplyColors(s.Colors, g_Shown);

    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale; // dynamic fonts: sharp at every size
}
} // namespace

void ApplyTheme()
{
    ImGuiIO& io    = ImGui::GetIO();
    io.FontDefault = AddFont(EditorFonts::RobotoRegular, EditorFonts::RobotoRegularSize, "Roboto");
    (void)AddFont(EditorFonts::RobotoBold, EditorFonts::RobotoBoldSize, "Roboto Bold"); // Fonts[1]
    g_Dpi = 0.0f; // a new context
    SetScale(1.0f);
}

void SetScale(float scale)
{
    if (scale == g_Dpi && !g_Changed)
        return;
    g_Dpi     = scale;
    g_Changed = false;
    ApplyStyle(scale * g_Look.fontSize / kFontSize);
}

const Look& CurrentLook() { return g_Look; }

void SetLook(const Look& look)
{
    g_Look          = look;
    g_Look.accent   = look.accent & 0xFFFFFF;
    g_Look.fontSize = std::isfinite(look.fontSize) ? std::clamp(look.fontSize, kSmallestFont, kLargestFont) : Look{}.fontSize;
    if (g_Look.theme > Theme::Contrast)
        g_Look.theme = Theme::Dark;
    g_Changed = true;
}

namespace {
constexpr std::array<const char*, 3> kThemeKeys{"dark", "light", "contrast"};
} // namespace

std::optional<Look> LoadLook(const std::filesystem::path& folder)
{
    const std::optional<std::string> text = Vfs::ReadText(folder / "look.json");
    const nlohmann::json             j    = text ? nlohmann::json::parse(*text, nullptr, false) : nlohmann::json();
    if (!j.is_object())
        return std::nullopt;
    Look look;
    if (const auto t = j.find("theme"); t != j.end() && t->is_string())
        for (std::size_t i = 0; i < kThemeKeys.size(); ++i)
            if (*t == kThemeKeys[i])
                look.theme = static_cast<Theme>(i);
    if (const auto a = j.find("accent"); a != j.end() && a->is_number_unsigned() && a->get<std::uint64_t>() <= 0xFFFFFF)
        look.accent = a->get<std::uint32_t>();
    if (const auto f = j.find("fontSize"); f != j.end() && f->is_number())
        look.fontSize = std::clamp(f->get<float>(), kSmallestFont, kLargestFont);
    if (const auto t = j.find("ownTitleBar"); t != j.end() && t->is_boolean())
        look.ownTitleBar = t->get<bool>();
    return look;
}

bool SaveLook(const std::filesystem::path& folder, const Look& look)
{
    const nlohmann::json j{{"version", 1}, {"theme", kThemeKeys[static_cast<std::size_t>(look.theme)]}, {"accent", look.accent}, {"fontSize", look.fontSize},
                           {"ownTitleBar", look.ownTitleBar}};
    std::string          error;
    if (WriteFileAtomic(folder / "look.json", j.dump(2) + '\n', &error))
        return true;
    ENGINE_WARN("The appearance could not be saved: {}", error);
    return false;
}

ImVec4 Readable(ImVec4 color)
{
    const float lum = Luminance(color);
    if (g_Shown == Theme::Light && lum > 0.12f) {
        const float k = 0.12f / lum;
        return {color.x * k, color.y * k, color.z * k, color.w};
    }
    if (g_Shown == Theme::Contrast && lum < 0.35f)
        return Mix(color, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), (0.35f - lum) / (1.0f - lum));
    return color;
}

ImU32 Readable(ImU32 color) { return g_Shown == Theme::Dark ? color : ImGui::ColorConvertFloat4ToU32(Readable(ImGui::ColorConvertU32ToFloat4(color))); }

ImU32 Surface(int gray)
{
    const int shown = g_Shown == Theme::Light ? 252 - gray / 2 : g_Shown == Theme::Contrast ? gray / 2 : gray;
    return Rgb(shown, shown, shown);
}

DarkArea::DarkArea() : m_Theme(g_Shown)
{
    ImVec4* colors = ImGui::GetStyle().Colors;
    std::copy_n(colors, m_Colors.size(), m_Colors.begin());
    if (m_Theme == Theme::Light) { // the high contrast is dark as it is
        g_Shown = Theme::Dark;
        ApplyColors(colors, g_Shown);
    }
}

DarkArea::~DarkArea()
{
    std::ranges::copy(m_Colors, ImGui::GetStyle().Colors);
    g_Shown = m_Theme;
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

void PlaceWindow(ImVec2 corner, ImVec2 size)
{
    const ImGuiViewport* main = ImGui::GetMainViewport();
    const ImVec2         min = main->WorkPos, max(min.x + main->WorkSize.x, min.y + main->WorkSize.y);
    size                     = {std::min(size.x, main->WorkSize.x), std::min(size.y, main->WorkSize.y)};
    ImGui::SetNextWindowPos({std::clamp(corner.x, min.x, max.x - size.x), std::clamp(corner.y, min.y, max.y - size.y)}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
}

void PlaceWindow(ImVec2 size)
{
    const ImGuiViewport* main = ImGui::GetMainViewport();
    PlaceWindow({main->WorkPos.x + Px(60.0f), main->WorkPos.y + Px(30.0f)}, size);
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

float SrgbToLinear(float c)
{
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float LinearToSrgb(float c)
{
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

bool RadioButton(const char* label, bool active)
{
    if (active)
        for (const ImGuiCol color : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive})
            ImGui::PushStyleColor(color, Accent());
    const bool pressed = ImGui::RadioButton(label, active);
    if (active)
        ImGui::PopStyleColor(3);
    return pressed;
}

bool RadioButton(const char* label, int* value, int button)
{
    const bool pressed = RadioButton(label, *value == button);
    if (pressed)
        *value = button;
    return pressed;
}

void SameLineIfFits(const char* label, bool withMark)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float       extra = withMark ? ImGui::GetFrameHeight() + style.ItemInnerSpacing.x : style.FramePadding.x * 2.0f;
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(label, nullptr, true).x + extra)
        ImGui::NewLine();
}

void Hint(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

bool Header(const char* label, ImGuiTreeNodeFlags flags)
{
    const Palette& p = Colors(g_Shown);
    ImGui::PushStyleColor(ImGuiCol_Header, Srgb(p.header));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, Srgb(p.control));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, Srgb(p.hover));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushFont(BoldFont(), 0.0f);
    const bool open = ImGui::CollapsingHeader(label, flags);
    ImGui::PopFont();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    return open;
}

namespace {
// Sections and More rows that differ from how they start; [Inspector][Sections] in the layout file.
struct Sections {
    std::map<std::string, bool, std::less<>> open; // "Light", "Light/More"
    std::optional<bool>                      all;  // a right click: for the sections from the next one on
    int                                      allFrame = 0;
};
Sections& Folds()
{
    static Sections folds;
    return folds;
}
bool Remembered(const std::string& key, bool first)
{
    const auto it = Folds().open.find(key);
    return it != Folds().open.end() ? it->second : first;
}
void Remember(const std::string& key, bool open, bool before)
{
    if (open == before)
        return;
    Folds().open[key] = open;
    ImGui::MarkIniSettingsDirty();
}
} // namespace

bool Section(const char* label)
{
    Sections& folds = Folds();
    bool      was   = Remembered(label, true);
    if (folds.all && ImGui::GetFrameCount() == folds.allFrame) { // the whole next frame
        Remember(label, *folds.all, was);
        was = *folds.all;
    }
    ImGui::SetNextItemOpen(was, ImGuiCond_Always);
    const bool open = Header(label, ImGuiTreeNodeFlags_DefaultOpen);
    Remember(label, open, was);
    if (ImGui::BeginPopupContextItem((std::string("fold##") + label).c_str())) {
        const auto fold = [&](const char* text, bool value) {
            if (ImGui::MenuItem(text)) {
                folds.all      = value;
                folds.allFrame = ImGui::GetFrameCount() + 1;
            }
        };
        fold("Fold all", false);
        fold("Unfold all", true);
        ImGui::EndPopup();
    }
    return open;
}

bool MoreRow(const char* section)
{
    const std::string key = std::string(section) + "/More";
    const bool        was = Remembered(key, false);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::SetNextItemOpen(was, ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    const bool open = ImGui::TreeNodeEx(("More##" + key).c_str(), ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_NoTreePushOnOpen);
    ImGui::PopStyleColor();
    Remember(key, open, was);
    return open;
}

void RegisterSectionSettings()
{
    Folds() = {};
    ImGuiSettingsHandler handler;
    handler.TypeName   = "Inspector";
    handler.TypeHash   = ImHashStr("Inspector");
    handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler*, const char*) -> void* { return &Folds(); };
    handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void*, const char* line) {
        const std::string_view text(line);
        if (const auto equals = text.rfind('='); equals != std::string_view::npos && equals > 0 && Folds().open.size() < 200)
            Folds().open[std::string(text.substr(0, equals))] = text.substr(equals + 1) == "1";
    };
    handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* out) {
        if (Folds().open.empty())
            return;
        out->appendf("[%s][Sections]\n", h->TypeName);
        for (const auto& [key, open] : Folds().open)
            out->appendf("%s=%d\n", key.c_str(), open ? 1 : 0);
        out->append("\n");
    };
    ImGui::AddSettingsHandler(&handler);
}

bool IconButton(const char* icon, const char* id, const char* tooltip, bool active, ImU32 color)
{
    ImGui::PushStyleColor(ImGuiCol_Button, active ? Accent() : Srgb(0, 0.0f));
    if (color != 0)
        ImGui::PushStyleColor(ImGuiCol_Text, Readable(color));
    else if (active)
        ImGui::PushStyleColor(ImGuiCol_Text, MarkOn(Accent()));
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
