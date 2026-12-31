#pragma once
#include <imgui.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

// Points at a widget of any window, found by its label while ImGui draws it: no code in the windows
// themselves. Used by the learning book ("Show me").
namespace Engine::Ui {

// `window`: its title ("Hierarchy", "##MainMenuBar"), a * at the end stands for the rest. `labels`: one after the
// other, e.g. {"Add", "^Cube"}: the deepest one that is on the screen is marked, so opening the menu moves the mark
// on. ^: only in a menu that is open. A label matches without icon and ##id, or by its id ("play"); * as above.
void PointAt(std::string window, std::vector<std::string> labels);
void StopPointing();
[[nodiscard]] bool Pointing();

// Once per frame after all windows. Ends by itself when the last label is clicked, or after a while.
void DrawPointer();

// What the last frame marked: how many of the labels, and where (screen). Nothing: the window is not there.
struct Mark {
    std::size_t found = 0;
    ImVec2      min, max;
};
[[nodiscard]] std::optional<Mark> PointerMark();

} // namespace Engine::Ui
