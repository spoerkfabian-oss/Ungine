#pragma once
#include "Engine/Renderer/Renderer.h"

#include <imgui.h>

#include <optional>
#include <string>
#include <vector>

namespace Engine {

class Window;

// Dear ImGui context + GLFW/Vulkan backends (dynamic rendering, volk). Main thread only.
class ImGuiLayer {
public:
    // iniFile: layout settings (empty: not saved).
    ImGuiLayer(Window& window, Renderer& renderer, std::string iniFile = "editor.ini");
    ~ImGuiLayer(); // waits for the device: the backend frees its resources immediately

    ImGuiLayer(const ImGuiLayer&)            = delete;
    ImGuiLayer& operator=(const ImGuiLayer&) = delete;

    void NewFrame();

    // ImGui::Render() and draw into `target` (cleared first; COLOR_ATTACHMENT_OPTIMAL in and out).
    void Render(VkCommandBuffer cmd, VkImageView target, VkExtent2D extent);

    // Whether windows may leave the main window and become windows of the system (another monitor). Off where the system
    // does not allow it (Wayland) whatever is set. Of the current context: the layout file is still written while this goes.
    static void               SetWindowsLeave(bool leave);
    [[nodiscard]] static bool WindowsLeave();
    [[nodiscard]] static bool CanWindowsLeave();

    // UI automation (tests): from now on the mouse is over the window at this place, wherever the real pointer is.
    void SetSimulatedMouse(ImVec2 position) { m_SimulatedMouse = position; }

    // Sampled image for ImGui::Image (must be in `layout` whenever the UI is drawn).
    [[nodiscard]] ImTextureID AddTexture(VkImageView view, VkImageLayout layout);
    // Freed once the frames in flight that may draw it are done (or at shutdown).
    void RemoveTexture(ImTextureID texture);

private:
    static void CreateSystemWindow(ImGuiViewport* viewport);
    static void DestroySystemWindow(ImGuiViewport* viewport);
    void        FollowSystemWindows();

    struct Stray { // a window that is not where ImGui believes it to be
        ImGuiID viewport = 0;
        ImVec2  at{}, size{};
        int     frames = 0;
    };

    struct PendingRemoval {
        ImTextureID   texture;
        std::uint32_t framesLeft;
    };

    Window&                     m_Window;
    Renderer&                   m_Renderer;
    VkFormat                    m_Format = VK_FORMAT_UNDEFINED; // the backend keeps a pointer to it for other windows
    std::string                 m_IniFile; // ImGui keeps the pointer
    std::vector<PendingRemoval> m_PendingRemovals; // kept here: must not outlive the backend
    bool                        m_FrameOpen = false;
    std::vector<Stray>          m_Strays;
    std::optional<ImVec2>       m_SimulatedMouse;
    void (*m_CreateWindow)(ImGuiViewport*)  = nullptr; // the backend's
    void (*m_DestroyWindow)(ImGuiViewport*) = nullptr;
};

} // namespace Engine
