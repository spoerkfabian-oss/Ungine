// Pictures of finished frames: copied from the GPU, scaled, as PNG.
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/Vulkan/Buffer.h"
#include "Engine/Renderer/Vulkan/VkUtils.h"

#include <algorithm>
#include <memory>
#include <utility>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4505) // unused functions of the header
#endif
#define STB_IMAGE_WRITE_STATIC // programs may have their own copy
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace Engine {

void Renderer::CaptureImage(VkCommandBuffer cmd, VkImage image, VkFormat format, VkExtent2D extent, std::function<void(CapturedFrame)> done)
{
    const VkDeviceSize bytes = VkDeviceSize{extent.width} * extent.height * 4;
    const auto buffer = std::make_shared<Buffer>(m_Ctx, BufferDesc{.size      = bytes,
                                                                   .usage     = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                                                   .memory    = MemoryUsage::Readback,
                                                                   .debugName = "FrameCapture"});
    CmdImageBarrier(cmd, {.image     = image,
                          .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          .srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          .srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                          .dstStage  = VK_PIPELINE_STAGE_2_COPY_BIT,
                          .dstAccess = VK_ACCESS_2_TRANSFER_READ_BIT});
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent      = {extent.width, extent.height, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer->Handle(), 1, &region);

    VkMemoryBarrier2 toHost{};
    toHost.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    toHost.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
    toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    toHost.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
    toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers    = &toHost;
    vkCmdPipelineBarrier2(cmd, &dependency);
    CmdImageBarrier(cmd, {.image     = image,
                          .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          .srcStage  = VK_PIPELINE_STAGE_2_COPY_BIT,
                          .srcAccess = VK_ACCESS_2_NONE,
                          .dstStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          .dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT});

    const bool bgra = format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_B8G8R8A8_UNORM;
    DeferCall([buffer, extent, bytes, bgra, done = std::move(done)] {
        buffer->Invalidate(0, VK_WHOLE_SIZE);
        const auto*   from = static_cast<const std::uint8_t*>(buffer->Mapped());
        CapturedFrame captured{.width = extent.width, .height = extent.height, .rgba = {from, from + bytes}};
        for (std::size_t i = 0; i < captured.rgba.size(); i += 4) {
            if (bgra)
                std::swap(captured.rgba[i], captured.rgba[i + 2]);
            captured.rgba[i + 3] = 255;
        }
        done(std::move(captured));
    });
}

CapturedFrame ScaledDown(const CapturedFrame& frame, std::uint32_t width)
{
    if (width == 0 || width >= frame.width)
        return frame;
    const std::uint32_t height = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::uint64_t{frame.height} * width / frame.width));
    CapturedFrame       out{.width = width, .height = height, .rgba = std::vector<std::uint8_t>(std::size_t{width} * height * 4)};
    // The mean of the pixels each new one covers.
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t top    = static_cast<std::uint32_t>(std::uint64_t{y} * frame.height / height);
        const std::uint32_t bottom = std::max(top + 1, static_cast<std::uint32_t>(std::uint64_t{y + 1} * frame.height / height));
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t left  = static_cast<std::uint32_t>(std::uint64_t{x} * frame.width / width);
            const std::uint32_t right = std::max(left + 1, static_cast<std::uint32_t>(std::uint64_t{x + 1} * frame.width / width));
            const std::uint32_t count = (bottom - top) * (right - left);
            for (std::uint32_t channel = 0; channel < 4; ++channel) {
                std::uint32_t sum = count / 2;
                for (std::uint32_t v = top; v < bottom; ++v)
                    for (std::uint32_t u = left; u < right; ++u)
                        sum += frame.rgba[(std::size_t{v} * frame.width + u) * 4 + channel];
                out.rgba[(std::size_t{y} * width + x) * 4 + channel] = static_cast<std::uint8_t>(sum / count);
            }
        }
    }
    return out;
}

std::string EncodePng(const CapturedFrame& frame)
{
    std::string png;
    const auto  append = [](void* context, void* data, int size) {
        static_cast<std::string*>(context)->append(static_cast<const char*>(data), static_cast<std::size_t>(size));
    };
    if (frame.width == 0 || frame.rgba.size() != std::size_t{frame.width} * frame.height * 4 ||
        !stbi_write_png_to_func(append, &png, static_cast<int>(frame.width), static_cast<int>(frame.height), 4, frame.rgba.data(),
                                static_cast<int>(frame.width) * 4))
        return {};
    return png;
}

} // namespace Engine
