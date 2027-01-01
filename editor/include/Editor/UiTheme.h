#pragma once
// The editor's look: fonts (Roboto, Material Icons), colors and the few widgets shared by its windows.
#include "Editor/Look.h"

#include <imgui.h>

#include <array>
#include <string>

namespace Engine::Ui {

// Fonts and style of the current ImGui context.
void ApplyTheme();
// Size of the UI (1 = 100 %, the display scaling of the OS): text, spacing and everything sized with Px.
void                SetScale(float scale);
[[nodiscard]] float Px(float size); // a length designed at 100 %
[[nodiscard]] ImVec2 Px(ImVec2 size);
[[nodiscard]] ImVec2 WindowSize(float width, float height); // first size of a window: scaled, fits the main window
// The next window's first place and size: wholly inside the main window (what sticks out becomes a window of its own).
void PlaceWindow(ImVec2 corner, ImVec2 size);
void PlaceWindow(ImVec2 size); // near the upper left corner
[[nodiscard]] ImFont* BoldFont(); // the default font before ApplyTheme

// Colors as designed (sRGB) for a draw list: the target encodes on write, IM_COL32 comes out brighter.
[[nodiscard]] ImU32 Rgb(int r, int g, int b, int a = 255);

// A color made for text on dark ground, so that it can be read in the current theme.
[[nodiscard]] ImVec4 Readable(ImVec4 color);
[[nodiscard]] ImU32  Readable(ImU32 color);
// Ground of a list or a card: `gray` (0..255) in the dark theme, the fitting one in the others.
[[nodiscard]] ImU32 Surface(int gray);
// While it lives the dark colors are used: for areas that stay dark in every theme (graphs, bars over the scene).
class DarkArea {
public:
    DarkArea();
    ~DarkArea();
    DarkArea(const DarkArea&)            = delete;
    DarkArea& operator=(const DarkArea&) = delete;

private:
    std::array<ImVec4, ImGuiCol_COUNT> m_Colors;
    Theme                              m_Theme;
};

// The chosen one is filled with the accent color (visible in every theme).
bool RadioButton(const char* label, bool active);
bool RadioButton(const char* label, int* value, int button);
// Goes on in the same line when a button (or radio button / checkbox) with this label still fits into the window.
void SameLineIfFits(const char* label, bool withMark = false);
// Grey text that wraps at the edge of the window.
void Hint(const char* text);
// sRGB <-> linear, one channel 0..1.
[[nodiscard]] float SrgbToLinear(float c);
[[nodiscard]] float LinearToSrgb(float c);

// Section header of a panel (bold, neutral). The result of ImGui::CollapsingHeader.
[[nodiscard]] bool Header(const char* label, ImGuiTreeNodeFlags flags = 0);

// Icon with a tooltip; `active` highlights it. `color` 0: the text color.
// Inspector: a foldable part of an object. What the user folds stays folded, for every object and after a restart;
// a right click folds or unfolds all of them.
bool Section(const char* label);
// A row of a property table that unfolds the rarely used values (closed until the user opens it once).
bool MoreRow(const char* section);
void RegisterSectionSettings();
bool IconButton(const char* icon, const char* id, const char* tooltip, bool active = false, ImU32 color = 0);

// "<icon> text", for labels.
#define UNGINE_ICON_TEXT(icon, text) (std::string(icon) + "  " + (text))

// Material Icons (resources/fonts/MaterialIcons-Subset.ttf), UTF-8.
namespace Icon {
inline constexpr const char* Folder           = "\xEE\x8B\x87"; // folder
inline constexpr const char* FolderOpen       = "\xEE\x8B\x88"; // folder_open
inline constexpr const char* Play             = "\xEE\x80\xB7"; // play_arrow
inline constexpr const char* Pause            = "\xEE\x80\xB4"; // pause
inline constexpr const char* Stop             = "\xEE\x81\x87"; // stop
inline constexpr const char* Step             = "\xEE\x81\x84"; // skip_next
inline constexpr const char* Save             = "\xEE\x85\xA1"; // save
inline constexpr const char* Move             = "\xEE\xA2\x9F"; // open_with
inline constexpr const char* Rotate           = "\xEE\x90\x9A"; // rotate_right
inline constexpr const char* Scale            = "\xEF\x87\x8E"; // open_in_full
inline constexpr const char* World            = "\xEE\xA0\x8B"; // public
inline constexpr const char* Local            = "\xEE\x95\x9C"; // my_location
inline constexpr const char* Show             = "\xEE\xA3\xB4"; // visibility
inline constexpr const char* Camera           = "\xEE\x81\x8B"; // videocam
inline constexpr const char* Add              = "\xEE\x85\x85"; // add
inline constexpr const char* Search           = "\xEE\xA2\xB6"; // search
inline constexpr const char* Refresh          = "\xEE\x97\x95"; // refresh
inline constexpr const char* Up               = "\xEE\x97\x98"; // arrow_upward
inline constexpr const char* Import           = "\xEE\x8B\x86"; // file_upload
inline constexpr const char* Reset            = "\xEE\x85\xA6"; // undo
inline constexpr const char* Build            = "\xEE\xA1\xA9"; // build
inline constexpr const char* Settings         = "\xEE\xA2\xB8"; // settings
inline constexpr const char* ChevronRight     = "\xEE\x97\x8C"; // chevron_right
inline constexpr const char* ExpandMore       = "\xEE\x97\x8F"; // expand_more
inline constexpr const char* Warning          = "\xEE\x80\x82"; // warning
inline constexpr const char* Error            = "\xEE\x80\x80"; // error
inline constexpr const char* Scene            = "\xEE\x8F\xB7"; // landscape
inline constexpr const char* Blueprint        = "\xEE\xA5\xBA"; // account_tree
inline constexpr const char* Prefab           = "\xEE\x86\xA1"; // inventory_2
inline constexpr const char* Model            = "\xEE\xA7\xBE"; // view_in_ar
inline constexpr const char* Texture          = "\xEE\x8F\xB4"; // image
inline constexpr const char* Sound            = "\xEE\x90\x85"; // music_note
inline constexpr const char* Type             = "\xEE\x95\xB4"; // category
inline constexpr const char* Physics          = "\xEE\xA8\xA8"; // sports_esports
inline constexpr const char* SoundCue         = "\xEE\x86\xB8"; // graphic_eq
inline constexpr const char* Particles        = "\xEE\x99\x9F"; // auto_awesome
inline constexpr const char* AnimGraph        = "\xEE\x94\xB6"; // directions_walk
inline constexpr const char* Terrain          = "\xEE\x95\xA4"; // terrain
inline constexpr const char* Material         = "\xEE\x8F\xBA"; // lens
inline constexpr const char* MaterialInstance = "\xEE\x90\xA9"; // tune
inline constexpr const char* MaterialFunction = "\xEE\xA1\xAF"; // code
inline constexpr const char* File             = "\xEE\x89\x8D"; // insert_drive_file
inline constexpr const char* Light            = "\xEE\x83\xB0"; // lightbulb
inline constexpr const char* Entity           = "\xEE\x86\xBD"; // widgets
inline constexpr const char* Layers           = "\xEE\x94\xBB"; // layers
inline constexpr const char* Close            = "\xEE\x97\x8D"; // close
inline constexpr const char* Redo             = "\xEE\x85\x9A"; // redo
inline constexpr const char* Ok               = "\xEE\xA1\xAC"; // check_circle
inline constexpr const char* Frame            = "\xEE\x8E\xB4"; // center_focus_strong
inline constexpr const char* Map              = "\xEE\x95\x9B"; // map
inline constexpr const char* Beginner         = "\xEE\xA0\x8C"; // school
inline constexpr const char* More             = "\xEE\x97\x94"; // more_vert
inline constexpr const char* Recent           = "\xEE\xA2\x89"; // history
inline constexpr const char* Favorite         = "\xEE\xA0\xB8"; // star
inline constexpr const char* Event            = "\xEE\xA8\x8B"; // bolt
inline constexpr const char* Function         = "\xEE\x89\x8A"; // functions
inline constexpr const char* Help             = "\xEE\xA3\xBD"; // help_outline
inline constexpr const char* Debug            = "\xEE\xA1\xA8"; // bug_report
} // namespace Icon

} // namespace Engine::Ui
