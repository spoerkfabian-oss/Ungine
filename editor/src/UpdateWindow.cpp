#include "Editor/UpdateWindow.h"

#include "Engine/Core/Platform.h"
#include "Engine/Core/SelfUpdate.h"
#include "Engine/Core/Window.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

namespace Engine::Ui {

void CheckForUpdates(SelfUpdater& updater)
{
    updater.Check(true); // an update that was put off ("Later") shows again
    ImGui::SetWindowFocus("Update");
}

void UpdateMenuItems(SelfUpdater& updater)
{
    if (ImGui::MenuItem("Check for updates...", nullptr, false, updater.GetState() != SelfUpdater::State::Checking))
        CheckForUpdates(updater);
    if (bool check = updater.CheckAtStart(); ImGui::MenuItem("Check when the editor starts", nullptr, &check))
        updater.SetCheckAtStart(check);
}

void DrawUpdateWindow(SelfUpdater& updater, Window& window)
{
    using State = SelfUpdater::State;
    updater.Poll();
    const State state = updater.GetState();
    if (!updater.Visible() || state == State::Idle)
        return;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float          em       = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + viewport->WorkSize.y * 0.4f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(em * 24.0f, 0.0f), ImVec2(em * 40.0f, em * 30.0f));
    bool       open    = true;
    const bool closes  = state != State::Downloading && state != State::Checking;
    const bool visible = ImGui::Begin("Update", closes ? &open : nullptr,
                                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoDocking);
    if (visible) {
        const ImVec2 button(em * 10.0f, 0.0f);
        ImGui::PushTextWrapPos(em * 34.0f);
        const auto closeButton = [&](const char* label) {
            if (ImGui::Button(label, button))
                open = false;
        };
        switch (state) {
        case State::Available:
            ImGui::Text("%s is available.", updater.Release().title.c_str());
            ImGui::TextDisabled("Installed: %s", std::string(EngineVersion()).c_str());
            if (!updater.Release().notes.empty()) {
                ImGui::Spacing();
                ImGui::TextUnformatted(updater.Release().notes.c_str());
            }
            ImGui::Spacing();
            if (ImGui::Button("Download", button))
                updater.Download();
            ImGui::SameLine();
            closeButton("Later");
            break;
        case State::Downloading: {
            ImGui::Text("Downloading %s", updater.Release().title.c_str());
            const float progress = updater.Progress();
            ImGui::ProgressBar(progress, ImVec2(em * 28.0f, 0.0f), progress >= 1.0f ? "Checking and unpacking..." : nullptr);
            if (ImGui::Button("Cancel", button))
                updater.Cancel();
            break;
        }
        case State::Ready:
            ImGui::Text("%s is ready.", updater.Release().title.c_str());
            ImGui::TextUnformatted(updater.Kind() == InstallKind::Setup
                                       ? "Ungine closes, Windows asks for permission to install, then Ungine opens again."
                                   : updater.Kind() == InstallKind::LinuxPackage
                                       ? "Ungine closes, the system asks for your password, then Ungine opens again."
                                       : "Ungine closes, replaces its files and opens again.");
            ImGui::Spacing();
            if (ImGui::Button("Restart and update", button)) {
                updater.RequestInstall();
                window.RequestClose(); // asks about unsaved changes first
            }
            ImGui::SameLine();
            closeButton("Later");
            break;
        case State::UpToDate:
            ImGui::Text("Ungine is up to date (%s).", std::string(EngineVersion()).c_str());
            closeButton("OK");
            break;
        case State::Failed:
        case State::Unsupported:
            ImGui::TextUnformatted(updater.Message().c_str());
            ImGui::Spacing();
            if (state == State::Failed) {
                if (ImGui::Button("Try again", button))
                    updater.Check(true);
                ImGui::SameLine();
            }
            closeButton("Close");
            break;
        case State::Checking:
            ImGui::TextUnformatted("Looking for a new version...");
            if (ImGui::Button("Cancel", button))
                updater.Cancel();
            break;
        case State::Idle: break;
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
    if (!open)
        updater.Dismiss();
}

void DrawAboutWindow(bool& open)
{
    if (!open)
        return;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + viewport->WorkSize.y * 0.4f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::Begin("About Ungine", &open,
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking)) {
        ImGui::Text("Ungine %s", std::string(EngineVersion()).c_str());
        if (EngineBuildNumber() == 0)
            ImGui::TextDisabled("Built from source");
        ImGui::Spacing();
        ImGui::TextUnformatted("Licensed under MIT or Apache-2.0, at your option.");
        const std::filesystem::path licenses = ExecutableDirectory().parent_path() / "licenses";
        std::error_code             ec;
        if (std::filesystem::is_directory(licenses, ec) && ImGui::Button("Licenses of the libraries used"))
            (void)OpenInFileBrowser(licenses);
    }
    ImGui::End();
}

} // namespace Engine::Ui
