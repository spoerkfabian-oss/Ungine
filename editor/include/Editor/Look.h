#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace Engine::Ui {

// What the user chooses (Edit > Appearance), for the project browser and the editor alike.
enum class Theme : std::uint8_t { Dark, Light, Contrast };
inline constexpr std::array<const char*, 3> kThemeNames{"Dark", "Light", "High contrast"};
struct Look {
    Theme         theme    = Theme::Dark;
    std::uint32_t accent   = 0x0070E0; // 0xRRGGBB: buttons, selection
    float         fontSize = 16.0f;    // at 100 % display scaling; everything grows with it
    bool          ownTitleBar = true;  // the menu row is the title bar (WindowBar); false: the system's

    bool operator==(const Look&) const = default;
};
inline constexpr float kSmallestFont = 12.0f, kLargestFont = 32.0f;
[[nodiscard]] const Look& CurrentLook();
void                      SetLook(const Look& look); // shown from the next SetScale (every frame) on
// <folder>/look.json. Missing or damaged: nothing / the default of the value.
[[nodiscard]] std::optional<Look> LoadLook(const std::filesystem::path& folder);
bool                              SaveLook(const std::filesystem::path& folder, const Look& look);

} // namespace Engine::Ui
