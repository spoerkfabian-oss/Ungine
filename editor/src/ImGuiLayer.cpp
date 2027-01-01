#include "Editor/ImGuiLayer.h"
#include "Editor/UiTheme.h"
#include "Engine/Core/Window.h"
#include "Engine/Core/Profiling.h"

#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace Engine {

namespace {
void CheckVk(VkResult result)
{
    if (result != VK_SUCCESS)
        ENGINE_ERROR("ImGui Vulkan backend: VkResult {}", static_cast<int>(result));
}

// Display scaling of the monitor the window is on. UNGINE_UI_SCALE (e.g. 1.5) overrides it.
float UiScale(GLFWwindow* window)
{
    static const float forced = [] {
        const char* value = std::getenv("UNGINE_UI_SCALE");
        return value ? std::strtof(value, nullptr) : 0.0f;
    }();
    const float scale = forced > 0.0f ? forced : ImGui_ImplGlfw_GetContentScaleForWindow(window);
    return std::isfinite(scale) ? std::clamp(scale, 1.0f, 4.0f) : 1.0f;
}
} // namespace

ImGuiLayer::ImGuiLayer(Window& window, Renderer& renderer, std::string iniFile)
    : m_Window(window), m_Renderer(renderer), m_IniFile(std::move(iniFile))
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable; // no keyboard nav: arrows and letters stay engine hotkeys
    if (!m_IniFile.empty()) // windows may leave the main window. Not without a layout file, which keeps their places (tests)
        io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    io.UserData    = this;
    io.IniFilename = m_IniFile.empty() ? nullptr : m_IniFile.c_str(); // layout
    io.ConfigWindowsMoveFromTitleBarOnly = true; // dragging in the viewport must not move the window

    Ui::ApplyTheme();

    // Chains the Window's own GLFW callbacks (engine input keeps working).
    if (!ImGui_ImplGlfw_InitForVulkan(window.Native(), true))
        throw std::runtime_error("ImGui GLFW backend init failed");

    const VulkanContext& ctx       = renderer.GetContext();
    const Swapchain&     swapchain = renderer.GetSwapchain();
    m_Format                       = swapchain.Format();

    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion         = VK_API_VERSION_1_3;
    info.Instance           = ctx.Instance();
    info.PhysicalDevice     = ctx.PhysicalDevice();
    info.Device             = ctx.Device();
    info.QueueFamily        = ctx.GraphicsQueue().family;
    info.Queue              = ctx.GraphicsQueue().handle;
    info.PipelineCache      = ctx.PipelineCache();
    info.DescriptorPoolSize = 64; // backend-owned pool: font atlas + viewport textures
    info.MinImageCount      = 2;
    // Vertex/index buffers are cycled per RenderDrawData call: must exceed the frames in flight.
    info.ImageCount          = std::max(swapchain.ImageCount(), kFramesInFlight + 1);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.MSAASamples                                         = VK_SAMPLE_COUNT_1_BIT;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount    = 1;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &m_Format;
    info.PipelineInfoForViewports = info.PipelineInfoMain; // the same format: the same colors
    info.CheckVkResultFn = CheckVk;
    if (!ImGui_ImplVulkan_Init(&info)) {
        ImGui_ImplGlfw_Shutdown();
        throw std::runtime_error("ImGui Vulkan backend init failed");
    }
    ImGuiPlatformIO& platform     = ImGui::GetPlatformIO();
    m_CreateWindow                = std::exchange(platform.Platform_CreateWindow, &CreateSystemWindow);
    m_DestroyWindow               = std::exchange(platform.Platform_DestroyWindow, &DestroySystemWindow);
    Ui::SetScale(UiScale(window.Native()));
}

ImGuiLayer::~ImGuiLayer()
{
    m_Renderer.GetContext().WaitIdle();
    for (const PendingRemoval& p : m_PendingRemovals)
        ImGui_ImplVulkan_RemoveTexture(reinterpret_cast<VkDescriptorSet>(p.texture));
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
}

void ImGuiLayer::CreateSystemWindow(ImGuiViewport* viewport)
{
    ImGuiLayer& self = *static_cast<ImGuiLayer*>(ImGui::GetIO().UserData);
    self.m_CreateWindow(viewport);
    // The engine's input (camera, keys) works there, too. Menus and tooltips need no icon.
    self.m_Window.AttachWindow(static_cast<GLFWwindow*>(viewport->PlatformHandle), (viewport->Flags & ImGuiViewportFlags_NoTaskBarIcon) == 0);
}

void ImGuiLayer::DestroySystemWindow(ImGuiViewport* viewport)
{
    ImGuiLayer& self = *static_cast<ImGuiLayer*>(ImGui::GetIO().UserData);
    self.m_Window.DetachWindow(static_cast<GLFWwindow*>(viewport->PlatformHandle));
    self.m_DestroyWindow(viewport);
}

bool ImGuiLayer::CanWindowsLeave()
{
    constexpr ImGuiBackendFlags kBoth = ImGuiBackendFlags_PlatformHasViewports | ImGuiBackendFlags_RendererHasViewports;
    return (ImGui::GetIO().BackendFlags & kBoth) == kBoth;
}

bool ImGuiLayer::WindowsLeave() { return (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0; }

void ImGuiLayer::SetWindowsLeave(bool leave)
{
    ImGuiConfigFlags& flags = ImGui::GetIO().ConfigFlags;
    flags                   = leave ? flags | ImGuiConfigFlags_ViewportsEnable : flags & ~ImGuiConfigFlags_ViewportsEnable;
}

// The window manager may put a window elsewhere than asked (so that it fits the screen) or give it another size. The backend
// does not tell ImGui then, which would look for the mouse in the wrong place.
void ImGuiLayer::FollowSystemWindows()
{
    constexpr int    kSettled = 4; // frames: a move that was asked for takes a moment
    ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    std::erase_if(m_Strays, [&](const Stray& s) { return std::ranges::none_of(platform.Viewports, [&](const ImGuiViewport* v) { return v->ID == s.viewport; }); });
    for (int i = 1; i < platform.Viewports.Size; ++i) {
        ImGuiViewport* viewport = platform.Viewports[i];
        if (!viewport->PlatformHandle || (viewport->Flags & ImGuiViewportFlags_IsMinimized))
            continue;
        const ImVec2 at = platform.Platform_GetWindowPos(viewport), size = platform.Platform_GetWindowSize(viewport);
        const bool   moved = std::abs(at.x - viewport->Pos.x) >= 1.0f || std::abs(at.y - viewport->Pos.y) >= 1.0f;
        const bool   sized = std::abs(size.x - viewport->Size.x) >= 1.0f || std::abs(size.y - viewport->Size.y) >= 1.0f;
        auto         stray = std::ranges::find(m_Strays, viewport->ID, &Stray::viewport);
        if (stray == m_Strays.end())
            stray = m_Strays.insert(m_Strays.end(), Stray{.viewport = viewport->ID});
        const bool still = at.x == stray->at.x && at.y == stray->at.y && size.x == stray->size.x && size.y == stray->size.y;
        stray->frames    = (moved || sized) && still && !ImGui::IsMouseDown(ImGuiMouseButton_Left) ? stray->frames + 1 : 0;
        stray->at        = at;
        stray->size      = size;
        if (stray->frames >= kSettled) {
            viewport->PlatformRequestMove |= moved;
            viewport->PlatformRequestResize |= sized;
            stray->frames = 0;
        }
    }
}

void ImGuiLayer::NewFrame()
{
    if (m_FrameOpen) { // the previous frame was never rendered (e.g. swapchain out of date)
        ImGui::EndFrame();
        ImGui::UpdatePlatformWindows();
    }
    // The backend would show a cursor again that another window than the main one has captured.
    ImGuiConfigFlags& flags = ImGui::GetIO().ConfigFlags;
    flags = m_Window.CursorCaptured() ? flags | ImGuiConfigFlags_NoMouseCursorChange : flags & ~ImGuiConfigFlags_NoMouseCursorChange;

    Ui::SetScale(UiScale(m_Window.Native())); // the window may have moved to another monitor
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    if (m_SimulatedMouse) // the real pointer may rest on another window, it only follows while this program has the focus
        if (const ImGuiViewport* under = ImGui::FindHoveredViewportFromPlatformWindowStack(*m_SimulatedMouse))
            ImGui::GetIO().AddMouseViewportEvent(under->ID);
    FollowSystemWindows();
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();
    m_FrameOpen = true;
}

void ImGuiLayer::Render(VkCommandBuffer cmd, VkImageView target, VkExtent2D extent)
{
    PROFILE_ZONE_COLOR("UI pass", 160, 100, 220); // the editor's ImGui
    ImGui::Render();
    ImGui::UpdatePlatformWindows(); // windows that left the main window: made, moved, closed
    m_FrameOpen = false;
    if (ImGui::GetPlatformIO().Viewports.Size > 1) // drawn once this frame is submitted: they show its pictures
        m_Renderer.SubmitWithFrame([] {
            PROFILE_ZONE("Other windows");
            ImGui::RenderPlatformWindowsDefault();
        });

    // Counted in recorded frames (each one waited on its slot's fence): once kFramesInFlight + 1
    // have passed, no submitted command buffer references the texture any more.
    std::erase_if(m_PendingRemovals, [](PendingRemoval& p) {
        if (p.framesLeft-- > 0)
            return false;
        ImGui_ImplVulkan_RemoveTexture(reinterpret_cast<VkDescriptorSet>(p.texture));
        return true;
    });

    VkRenderingAttachmentInfo color{};
    color.sType            = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView        = target;
    color.imageLayout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp           = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0.008f, 0.008f, 0.008f, 1.0f}};

    VkRenderingInfo info{};
    info.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea           = {{0, 0}, extent};
    info.layerCount           = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments    = &color;

    vkCmdBeginRendering(cmd, &info);
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
    vkCmdEndRendering(cmd);
}

ImTextureID ImGuiLayer::AddTexture(VkImageView view, VkImageLayout layout)
{
    return reinterpret_cast<ImTextureID>(ImGui_ImplVulkan_AddTexture(view, layout));
}

void ImGuiLayer::RemoveTexture(ImTextureID texture)
{
    m_PendingRemovals.push_back({texture, kFramesInFlight + 1});
}

} // namespace Engine
