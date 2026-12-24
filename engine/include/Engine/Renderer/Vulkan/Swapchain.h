#pragma once
#include "Engine/Renderer/Vulkan/VulkanContext.h"

#include <cstdint>
#include <vector>

namespace Engine {

struct SwapchainDesc {
    bool vsync          = true;  // FIFO; otherwise MAILBOX -> IMMEDIATE -> FIFO
    bool failForTesting = false; // creation throws after the driver made the swapchain
};

class Swapchain {
public:
    // `oldSwapchain`: the one it replaces (retired by the driver; destroy it once its presents are done).
    Swapchain(const VulkanContext& ctx, VkExtent2D extent, const SwapchainDesc& desc,
              VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE);
    ~Swapchain();

    Swapchain(const Swapchain&)            = delete;
    Swapchain& operator=(const Swapchain&) = delete;

    // In place. Caller guarantees the device is idle w.r.t. the old images. Throws if the driver
    // refuses; the swapchain is unusable then (the driver retires the old one even so) until a
    // Rebuild succeeds. Format() and Extent() keep their last values.
    void Recreate(VkExtent2D extent, const SwapchainDesc& desc);
    // After a failed (re)creation: destroys what is left, then starts over. Its presents must be done.
    void Rebuild(VkExtent2D extent, const SwapchainDesc& desc);
    [[nodiscard]] const SwapchainDesc& Desc() const { return m_Desc; }

    [[nodiscard]] VkSwapchainKHR Handle()        const { return m_Swapchain.swapchain; }
    [[nodiscard]] VkFormat       Format()        const { return m_Swapchain.image_format; }
    [[nodiscard]] VkExtent2D     Extent()        const { return m_Swapchain.extent; }
    [[nodiscard]] std::uint32_t  ImageCount()    const { return static_cast<std::uint32_t>(m_Images.size()); }
    [[nodiscard]] bool           CanCopyFrom()   const { return m_CanCopyFrom; } // images as transfer source
    [[nodiscard]] VkImage        Image(std::uint32_t i) const { return m_Images[i]; }
    [[nodiscard]] VkImageView    View(std::uint32_t i)  const { return m_Views[i]; }

private:
    void Create(VkExtent2D extent, VkSwapchainKHR oldSwapchain);
    void DestroyViews();

    bool m_CanCopyFrom = false;

    const VulkanContext&     m_Ctx;
    SwapchainDesc            m_Desc;
    vkb::Swapchain           m_Swapchain{};
    std::vector<VkImage>     m_Images;
    std::vector<VkImageView> m_Views;
};

} // namespace Engine
