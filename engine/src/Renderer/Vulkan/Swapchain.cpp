#include "Engine/Renderer/Vulkan/Swapchain.h"
#include "Renderer/Vulkan/VkbUtil.h"

#include <stdexcept>
#include <utility>

namespace Engine {

Swapchain::Swapchain(const VulkanContext& ctx, VkExtent2D extent, const SwapchainDesc& desc, VkSwapchainKHR oldSwapchain)
    : m_Ctx(ctx), m_Desc(desc)
{
    Create(extent, oldSwapchain);
}

Swapchain::~Swapchain()
{
    DestroyViews();
    if (m_Swapchain.swapchain)
        vkb::destroy_swapchain(m_Swapchain);
}

void Swapchain::Recreate(VkExtent2D extent, const SwapchainDesc& desc)
{
    const vkb::Swapchain old = m_Swapchain;
    DestroyViews();
    m_Desc = desc;
    Create(extent, old.swapchain); // passing oldSwapchain lets the driver reuse resources
    vkb::destroy_swapchain(old);
}

void Swapchain::Rebuild(VkExtent2D extent, const SwapchainDesc& desc)
{
    // A retired swapchain may not be passed as oldSwapchain, and the window has room for one only.
    DestroyViews();
    if (m_Swapchain.swapchain)
        vkb::destroy_swapchain(m_Swapchain);
    m_Swapchain.swapchain = VK_NULL_HANDLE;
    m_Desc                = desc;
    Create(extent, VK_NULL_HANDLE);
}

void Swapchain::Create(VkExtent2D extent, VkSwapchainKHR oldSwapchain)
{
    // For Renderer::CaptureFrame; drivers need not offer it, and the game runs without.
    VkSurfaceCapabilitiesKHR capabilities{};
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_Ctx.PhysicalDevice(), m_Ctx.Surface(), &capabilities));
    m_CanCopyFrom = (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;

    vkb::SwapchainBuilder builder{m_Ctx.VkbDevice()};
    builder.set_desired_format({VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR})
           .add_fallback_format({VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR})
           .set_desired_extent(extent.width, extent.height)
           .set_desired_min_image_count(vkb::SwapchainBuilder::TRIPLE_BUFFERING)
           .set_image_usage_flags(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                  (m_CanCopyFrom ? VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_SRC_BIT} : 0u))
           .set_old_swapchain(oldSwapchain);

    if (m_Desc.vsync) {
        builder.set_desired_present_mode(VK_PRESENT_MODE_FIFO_KHR);
    } else {
        builder.set_desired_present_mode(VK_PRESENT_MODE_MAILBOX_KHR)
               .add_fallback_present_mode(VK_PRESENT_MODE_IMMEDIATE_KHR);
    }

    // Members change only once everything exists: a failure leaves no half-made swapchain behind.
    vkb::Swapchain           fresh = Expect(builder.build(), "Swapchain creation failed");
    std::vector<VkImage>     images;
    std::vector<VkImageView> views;
    try {
        if (m_Desc.failForTesting)
            throw std::runtime_error("Swapchain creation failed (injected)");
        images = Expect(fresh.get_images(), "Swapchain images");
        views  = Expect(fresh.get_image_views(), "Swapchain image views");
    } catch (...) {
        vkb::destroy_swapchain(fresh);
        throw;
    }
    m_Swapchain = std::move(fresh);
    m_Images    = std::move(images);
    m_Views     = std::move(views);

    ENGINE_INFO("Swapchain {}x{}, {} images", m_Swapchain.extent.width, m_Swapchain.extent.height,
                m_Images.size());
}

void Swapchain::DestroyViews()
{
    if (!m_Views.empty())
        m_Swapchain.destroy_image_views(m_Views);
    m_Views.clear();
    m_Images.clear();
}

} // namespace Engine
