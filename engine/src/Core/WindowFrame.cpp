// Windows that draw their title bar themselves: the parts of it that only the system can do
// (removing its own, moving, changing the size). Plain X11 and Win32; elsewhere the system's stays.
#include "Engine/Core/Window.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Events/Events.h"

#include <array>

#ifdef _WIN32
#include <windows.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#elif defined(ENGINE_X11)
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <dlfcn.h>
#define GLFW_EXPOSE_NATIVE_X11
#endif
#include <GLFW/glfw3.h>
#if defined(_WIN32) || defined(ENGINE_X11)
#include <GLFW/glfw3native.h>
#endif

namespace Engine {

#ifdef _WIN32
namespace {
constexpr const wchar_t* kProcedure = L"UngineWindowProcedure"; // of GLFW
constexpr const wchar_t* kOwnFrame  = L"UngineOwnFrame";

// The window keeps the style of an ordinary one (shadow, snapping, animations), but all of it is content.
LRESULT CALLBACK FrameProcedure(HWND window, UINT message, WPARAM wide, LPARAM data)
{
    const auto next = reinterpret_cast<WNDPROC>(GetPropW(window, kProcedure));
    if (message == WM_NCDESTROY) {
        RemovePropW(window, kOwnFrame);
        RemovePropW(window, kProcedure);
    }
    const bool own = GetPropW(window, kOwnFrame) && (GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION) == WS_CAPTION; // (not in full screen)
    if (own && message == WM_NCCALCSIZE && wide) {
        if (IsZoomed(window)) { // it then reaches over the screen's edges by its frame
            const UINT dpi = GetDpiForWindow(window);
            const int  pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            RECT&      r   = reinterpret_cast<NCCALCSIZE_PARAMS*>(data)->rgrc[0];
            InflateRect(&r, -(GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + pad), -(GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + pad));
        }
        return 0;
    }
    if (own && message == WM_NCACTIVATE) // -1: without drawing the old title bar
        return DefWindowProcW(window, message, wide, -1);
    return next ? CallWindowProcW(next, window, message, wide, data) : DefWindowProcW(window, message, wide, data);
}

void Show(HWND window, bool own)
{
    if (own && !GetPropW(window, kProcedure)) {
        SetPropW(window, kProcedure, reinterpret_cast<HANDLE>(GetWindowLongPtrW(window, GWLP_WNDPROC)));
        SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&FrameProcedure));
    }
    if (own)
        SetPropW(window, kOwnFrame, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(1)));
    else
        RemovePropW(window, kOwnFrame);
    SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
}
} // namespace

bool Window::CanDrawOwnFrame() const { return true; }

bool Window::StartDrag(WindowDrag what) const
{
    constexpr std::array<WPARAM, 9> kPlaces{HTCAPTION, HTTOP, HTBOTTOM, HTLEFT, HTRIGHT, HTTOPLEFT, HTTOPRIGHT, HTBOTTOMLEFT, HTBOTTOMRIGHT};
    POINT                           mouse{};
    if (!GetCursorPos(&mouse))
        return false;
    ReleaseCapture();
    return PostMessageW(glfwGetWin32Window(m_Handle), WM_NCLBUTTONDOWN, kPlaces[static_cast<std::size_t>(what)], MAKELPARAM(mouse.x, mouse.y)) != 0;
}

#elif defined(ENGINE_X11)
namespace {
// GLFW has loaded the library; the engine does not link it.
struct X11 {
    void* library = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    template <class F>
    F* Get(const char* name) const { return library ? reinterpret_cast<F*>(dlsym(library, name)) : nullptr; }

    decltype(&XInternAtom)        internAtom     = Get<decltype(XInternAtom)>("XInternAtom");
    decltype(&XGetWindowProperty) windowProperty = Get<decltype(XGetWindowProperty)>("XGetWindowProperty");
    decltype(&XDefaultRootWindow) rootWindow     = Get<decltype(XDefaultRootWindow)>("XDefaultRootWindow");
    decltype(&XQueryPointer)      queryPointer   = Get<decltype(XQueryPointer)>("XQueryPointer");
    decltype(&XUngrabPointer)     ungrabPointer  = Get<decltype(XUngrabPointer)>("XUngrabPointer");
    decltype(&XSendEvent)         sendEvent      = Get<decltype(XSendEvent)>("XSendEvent");
    decltype(&XFlush)             flush          = Get<decltype(XFlush)>("XFlush");
    decltype(&XFree)              free           = Get<decltype(XFree)>("XFree");

    explicit operator bool() const
    {
        return internAtom && windowProperty && rootWindow && queryPointer && ungrabPointer && sendEvent && flush && free;
    }
};
const X11& Library()
{
    static const X11 library; // stays loaded, like GLFW's
    return library;
}
} // namespace

// The window manager has to move and resize the window: one that says it can (all usual desktops).
bool Window::CanDrawOwnFrame() const
{
    const X11& x = Library();
    if (glfwGetPlatform() != GLFW_PLATFORM_X11 || !x)
        return false;
    Display* const display = glfwGetX11Display();
    const Atom     wanted = x.internAtom(display, "_NET_WM_MOVERESIZE", False), supported = x.internAtom(display, "_NET_SUPPORTED", False);
    Atom           type = 0;
    int            format = 0;
    unsigned long  count = 0, left = 0;
    unsigned char* data = nullptr;
    bool           found = false;
    if (x.windowProperty(display, x.rootWindow(display), supported, 0, 4096, False, XA_ATOM, &type, &format, &count, &left, &data) == Success && data) {
        if (type == XA_ATOM && format == 32) // given as longs
            for (unsigned long i = 0; i < count && !found; ++i)
                found = reinterpret_cast<const Atom*>(data)[i] == wanted;
        x.free(data);
    }
    return found;
}

bool Window::StartDrag(WindowDrag what) const
{
    constexpr std::array<long, 9> kDirections{8, 1, 5, 7, 3, 0, 2, 6, 4}; // _NET_WM_MOVERESIZE
    const X11&                    x = Library();
    if (!HasOwnFrame() || !CanDrawOwnFrame())
        return false;
    Display* const display = glfwGetX11Display();
    const ::Window root    = x.rootWindow(display);
    ::Window       parent = 0, child = 0;
    int            rootX = 0, rootY = 0, localX = 0, localY = 0;
    unsigned int   buttons = 0;
    if (!x.queryPointer(display, root, &parent, &child, &rootX, &rootY, &localX, &localY, &buttons) || !(buttons & Button1Mask))
        return false; // let go already: the window would stick to the mouse
    x.ungrabPointer(display, CurrentTime);
    XEvent event{};
    event.xclient.type         = ClientMessage;
    event.xclient.window       = glfwGetX11Window(m_Handle);
    event.xclient.message_type = x.internAtom(display, "_NET_WM_MOVERESIZE", False);
    event.xclient.format       = 32;
    event.xclient.data.l[0]    = rootX;
    event.xclient.data.l[1]    = rootY;
    event.xclient.data.l[2]    = kDirections[static_cast<std::size_t>(what)];
    event.xclient.data.l[3]    = Button1;
    event.xclient.data.l[4]    = 1; // from an ordinary program
    const bool sent = x.sendEvent(display, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &event) != 0;
    x.flush(display);
    return sent;
}

#else
bool Window::CanDrawOwnFrame() const { return false; }
bool Window::StartDrag(WindowDrag) const { return false; }
#endif

void Window::SetOwnFrame(bool own)
{
    own = own && CanDrawOwnFrame();
    if (own == m_OwnFrame)
        return;
    m_OwnFrame = own;
#ifdef _WIN32
    Show(glfwGetWin32Window(m_Handle), own);
#else
    glfwSetWindowAttrib(m_Handle, GLFW_DECORATED, own ? GLFW_FALSE : GLFW_TRUE);
#endif
}

void Window::BeginDrag(WindowDrag what) const
{
    if (!m_OwnFrame || !StartDrag(what))
        return;
    // The system keeps the release of the button for itself: everybody who listens to GLFW gets one.
    const GLFWmousebuttonfun listener = glfwSetMouseButtonCallback(m_Handle, nullptr);
    glfwSetMouseButtonCallback(m_Handle, listener);
    if (listener)
        listener(m_Handle, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
}

void Window::Minimize() const { glfwIconifyWindow(m_Handle); }

bool Window::IsMaximized() const { return glfwGetWindowAttrib(m_Handle, GLFW_MAXIMIZED) == GLFW_TRUE; }

void Window::SetMaximized(bool maximized) const
{
    if (maximized)
        glfwMaximizeWindow(m_Handle);
    else
        glfwRestoreWindow(m_Handle);
}

void Window::Close() const
{
    RequestClose();
    m_Events->Publish(WindowCloseEvent{}); // who listens may call CancelClose
}

} // namespace Engine
