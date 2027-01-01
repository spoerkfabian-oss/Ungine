#pragma once
#include "Engine/Renderer/Vulkan/VkCommon.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct GLFWwindow;

namespace Engine {

class EventBus;

struct WindowDesc {
    std::string   title      = "Engine";
    std::uint32_t width      = 1600;
    std::uint32_t height     = 900;
    bool          resizable  = true;
    bool          fullscreen = false; // on the primary monitor at its current video mode
    bool          maximized  = false;
    bool          scaleToDisplay = false; // width / height at 100 %, multiplied by the display scaling
    // Linux: window class; the desktop shows the icon of the menu entry with this StartupWMClass
    // (ungine-editor.desktop). Empty: the title.
    std::string   appId{};
};

// What the system does while the left mouse button is held: move the window or change its size at an edge.
enum class WindowDrag : std::uint8_t { Move, Top, Bottom, Left, Right, TopLeft, TopRight, BottomLeft, BottomRight };

// Platform layer of the program's window. Owns GLFW lifetime (one Window per process).
// All GLFW callbacks are translated into events on the EventBus.
class Window {
public:
    Window(const WindowDesc& desc, EventBus& events);
    ~Window();

    Window(const Window&)            = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&&)                 = delete; // GLFW user pointer refers to `this`
    Window& operator=(Window&&)      = delete;

    void PollEvents() const;
    void WaitEvents() const;
    void WaitEvents(double timeoutSeconds) const; // wakes up after the timeout at the latest
    void RequestClose() const;
    void CancelClose() const; // from a WindowCloseEvent handler: keep running (e.g. unsaved changes)
    void SetTitle(const std::string& title) const;
    void SetCursorCaptured(bool captured) const; // hidden + raw motion (FPS-style look)
    [[nodiscard]] bool CursorCaptured() const { return m_CapturedBy != nullptr; }

    // A further window of this program that somebody else owns (the editor's, made by ImGui). Call it once its owner has
    // set its callbacks: they keep working, and its input is published as this window's, in this window's coordinates.
    // It is minimized and comes back together with this one.
    void AttachWindow(GLFWwindow* window, bool icon);
    void DetachWindow(GLFWwindow* window); // before it is destroyed; unknown ones are ignored

    void SetFullscreen(bool fullscreen);          // primary monitor <-> the last windowed placement
    void SetSize(int width, int height);          // windowed size (in fullscreen: used when leaving it)
    [[nodiscard]] bool IsFullscreen() const;

    // The program draws title bar and edges itself (editor: WindowBar) instead of the system. Possible on
    // Windows and under X11 with a window manager that moves windows on request.
    [[nodiscard]] bool CanDrawOwnFrame() const;
    void               SetOwnFrame(bool own); // stays off where it is not possible
    [[nodiscard]] bool HasOwnFrame() const { return m_OwnFrame; }
    void               BeginDrag(WindowDrag what) const; // with the left button down; a release is published at once
    void               Minimize() const;
    void               SetMaximized(bool maximized) const;
    [[nodiscard]] bool IsMaximized() const;
    void               Close() const; // as the system's close button: WindowCloseEvent, CancelClose keeps it open

    // RGBA8 icons of different sizes (the system picks one). The engine icon is set by default.
    struct Icon {
        std::uint32_t             size = 0; // square
        std::vector<std::uint8_t> rgba;
    };
    void SetIcons(const std::vector<Icon>& icons) const;
    // The Ungine logo, drawn procedurally (the files in resources/ are made from the same design).
    [[nodiscard]] static Icon EngineIcon(std::uint32_t size);

    [[nodiscard]] bool       ShouldClose() const;
    [[nodiscard]] bool       IsMinimized() const;
    [[nodiscard]] VkExtent2D FramebufferExtent() const;
    [[nodiscard]] glm::vec2  WindowSize() const; // screen coordinates (mouse positions), may differ on HiDPI

    [[nodiscard]] VkSurfaceKHR CreateSurface(VkInstance instance) const;
    [[nodiscard]] GLFWwindow*  Native() const { return m_Handle; }

private:
    void InstallCallbacks();
    bool StartDrag(WindowDrag what) const;
    static EventBus& BusOf(GLFWwindow* handle);

    struct Attached;
    static Attached& AttachedOf(GLFWwindow* handle);
    void             InstallAttachedCallbacks(Attached& window);

    GLFWwindow* m_Handle = nullptr;
    EventBus*   m_Events = nullptr;
    int         m_WindowedX = 100, m_WindowedY = 100, m_WindowedW = 1600, m_WindowedH = 900;
    mutable bool m_GamepadConnected = false;
    bool         m_OwnFrame = false;
    mutable std::optional<bool> m_CanDrawOwnFrame{};
    std::vector<std::unique_ptr<Attached>> m_Attached;
    GLFWwindow*                            m_InputWindow = nullptr; // the one the user last clicked or switched to
    mutable GLFWwindow*                    m_CapturedBy  = nullptr;
};

} // namespace Engine
