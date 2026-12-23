#pragma once
// Self-update in the editor and the project browser (Engine/Core/SelfUpdate.h does the work).

namespace Engine {
class SelfUpdater;
class Window;
} // namespace Engine

namespace Engine::Ui {

// The user asked: every outcome is shown. An update that is already known comes back into view.
void CheckForUpdates(SelfUpdater& updater);

// "Check for updates..." and the switch for the check at the start.
void UpdateMenuItems(SelfUpdater& updater);

// Once per frame: takes the updater's results and shows the offer, the download, "Restart and update"
// (requests the install and asks `window` to close) and problems.
void DrawUpdateWindow(SelfUpdater& updater, Window& window);

// Version, build and licenses.
void DrawAboutWindow(bool& open);

} // namespace Engine::Ui
