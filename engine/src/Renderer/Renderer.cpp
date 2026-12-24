#include "Engine/Renderer/Renderer.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Window.h"
#include "Engine/Events/Events.h"
#include "Engine/Renderer/Vulkan/VkUtils.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <thread>
#include <utility>

namespace Engine {

namespace {
constexpr auto kPresentWaitTime    = std::chrono::seconds(10); // shutdown: for the last presents
constexpr auto kSwapchainRetryTime = std::chrono::seconds(10); // then a missing swapchain is fatal ...
constexpr std::uint32_t kSwapchainAttempts = 200; // ... after this many tries: time minimized or asleep has none
} // namespace

Renderer::Renderer(VulkanContext& ctx, Window& window, EventBus& events, const RendererDesc& desc)
    : m_Ctx(ctx), m_Window(window), m_PresentFences(ctx.SupportsSwapchainMaintenance())
{
    // Started minimized: a swapchain needs a non-empty surface, so wait until the window shows.
    while (window.IsMinimized())
        window.WaitEvents();
    m_Swapchain = std::make_unique<Swapchain>(ctx, window.FramebufferExtent(), SwapchainDesc{.vsync = desc.vsync});
    m_VSync     = desc.vsync;
    m_Bindless  = std::make_unique<BindlessRegistry>(ctx);
    m_Upload    = std::make_unique<UploadQueue>(ctx, desc.upload);
    m_Profiler  = std::make_unique<GpuProfiler>(ctx, kFramesInFlight);
    m_Geometry  = std::make_unique<GeometryPool>(ctx, *m_Upload, desc.geometry);
    CreateDefaultTextures();

    const VkDevice dev = ctx.Device();
    for (FrameData& f : m_Frames) {
        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; // reset whole pool per frame
        poolInfo.queueFamilyIndex = ctx.GraphicsQueue().family;
        VK_CHECK(vkCreateCommandPool(dev, &poolInfo, nullptr, &f.pool));

        VkCommandBufferAllocateInfo alloc{};
        alloc.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        alloc.commandPool        = f.pool;
        alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        VK_CHECK(vkAllocateCommandBuffers(dev, &alloc, &f.cmd));

        f.inFlight       = MakeFence(dev, true); // signaled: first wait passes immediately
        f.imageAvailable = MakeSemaphore(dev);
        f.transient      = Buffer(ctx, {.size      = kTransientBufferSize,
                                        .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                        .memory    = MemoryUsage::Upload,
                                        .debugName = "FrameTransient"});
    }
    if (!m_PresentFences)
        GrowRenderFinishedSemaphores();

    m_ResizeSub = events.Subscribe<FramebufferResizeEvent>(
        [this](const FramebufferResizeEvent&) { m_ResizePending = true; });
}

Renderer::~Renderer()
{
    m_Ctx.WaitIdle();
    for (FrameData& f : m_Frames)
        CollectGarbage(f); // may reference the bindless registry / geometry pool -> run first
    RetirePresents(true);
    m_Geometry.reset();
    m_Profiler.reset();
    m_Upload.reset();
    m_Bindless.reset();

    const VkDevice dev = m_Ctx.Device();
    for (FrameData& f : m_Frames) {
        vkDestroyFence(dev, f.inFlight, nullptr);
        vkDestroySemaphore(dev, f.imageAvailable, nullptr);
        vkDestroyCommandPool(dev, f.pool, nullptr); // frees its command buffer
    }
    for (VkSemaphore s : m_RenderFinished)
        vkDestroySemaphore(dev, s, nullptr);
    for (VkSemaphore s : m_FreeRenderSemaphores)
        vkDestroySemaphore(dev, s, nullptr);
    for (VkFence f : m_FreePresentFences)
        vkDestroyFence(dev, f, nullptr);
    m_RetiredSwapchains.clear();
    m_Swapchain.reset();
}

std::optional<FrameContext> Renderer::BeginFrame()
{
    assert(!m_FrameActive && "BeginFrame called twice without EndFrame");
    if (m_ShaderHotReload)
        (void)m_ShaderReload->Poll();
    if (m_ShaderReload && m_ShaderReload->Generation() != m_ReloadGeneration) { // polled or recompiled directly
        m_ReloadGeneration = m_ShaderReload->Generation();
        ++m_ShaderGeneration;
    }
    const VkDevice dev = m_Ctx.Device();
    FrameData&     f   = m_Frames[m_FrameIndex];

    // 1) CPU waits until the GPU finished the frame that last used this slot.
    VK_CHECK(vkWaitForFences(dev, 1, &f.inFlight, VK_TRUE, UINT64_MAX));
    CollectGarbage(f); // everything this slot's last submission could touch is now free
    ++m_FrameCounter;
    RetirePresents(false);
    f.transientOffset = 0;
    f.transientSpill.clear(); // this slot's GPU work is done
    // Grown when the last frame of this slot spilled, shrunk after a while of low use.
    if (const VkDeviceSize capacity = f.transientSizing.Next(f.transient.Size(), f.transientUsed);
        capacity != f.transient.Size()) {
        ENGINE_INFO("Frame transient buffer {} to {} MB", capacity > f.transient.Size() ? "grown" : "shrunk",
                    capacity >> 20);
        DeferRelease(std::exchange(f.transient, Buffer(m_Ctx, {.size      = capacity,
                                                               .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                               .memory    = MemoryUsage::Upload,
                                                               .debugName = "FrameTransient"})));
    }
    f.spillOffset   = 0;
    f.transientUsed = 0;
    m_Profiler->BeginFrame(m_FrameIndex); // this slot's timestamps are complete now
    UpdateTextureTable(f);

    // Hand everything workers recorded since the last frame to the transfer queue.
    m_Upload->Submit();

    if (m_ResizePending)
        RecreateSwapchain();
    if (m_SwapchainLost) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10)); // no image to wait for: do not spin
        return std::nullopt;
    }

    // 2) Acquire. On OUT_OF_DATE the semaphore is NOT signaled and the fence is still
    //    signaled (not reset yet), so skipping the frame cannot deadlock.
    std::uint32_t imageIndex = 0;
    const VkResult acquire =
        vkAcquireNextImageKHR(dev, m_Swapchain->Handle(), UINT64_MAX, f.imageAvailable, VK_NULL_HANDLE, &imageIndex);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
        m_ResizePending = true;
        return std::nullopt;
    }
    if (acquire == VK_SUBOPTIMAL_KHR)
        m_ResizePending = true; // semaphore IS signaled: finish this frame, recreate next one
    else
        VK_CHECK(acquire);

    // 3) Only reset the fence once we are certain to submit work that signals it.
    VK_CHECK(vkResetFences(dev, 1, &f.inFlight));
    VK_CHECK(vkResetCommandPool(dev, f.pool, 0));

    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(f.cmd, &begin));
    f.frameScope = m_Profiler->Begin(f.cmd, "Frame");

    // Finished uploads: queue-family acquire + mip generation, before any pass can use them.
    f.uploadWait = m_Upload->RecordAcquires(f.cmd);

    const VkImage image = m_Swapchain->Image(imageIndex);
    // srcStage = COLOR_ATTACHMENT_OUTPUT chains with the acquire-semaphore wait stage. READ too: a
    // pass may load the (undefined) contents, e.g. an overlay drawn alone over a loading screen.
    CmdImageBarrier(f.cmd, {.image     = image,
                            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                            .srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                            .srcAccess = VK_ACCESS_2_NONE,
                            .dstStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                            .dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT});

    m_FrameActive = true;
    return FrameContext{.cmd        = f.cmd,
                        .image      = image,
                        .view       = m_Swapchain->View(imageIndex),
                        .format     = m_Swapchain->Format(),
                        .extent     = m_Swapchain->Extent(),
                        .frameIndex = m_FrameIndex,
                        .imageIndex = imageIndex};
}

void Renderer::RecordCapture(const FrameContext& frame)
{
    if (!m_Swapchain->CanCopyFrom()) {
        m_Capture = nullptr;
        ENGINE_WARN("This graphics driver cannot copy frames of the window: no capture");
        return;
    }
    const VkExtent2D   extent = frame.extent;
    const VkDeviceSize bytes  = VkDeviceSize{extent.width} * extent.height * 4; // both swapchain formats
    auto buffer = std::make_shared<Buffer>(m_Ctx, BufferDesc{.size      = bytes,
                                                             .usage     = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                                             .memory    = MemoryUsage::Readback,
                                                             .debugName = "FrameCapture"});
    CmdImageBarrier(frame.cmd, {.image     = frame.image,
                                .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                .srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                .srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                .dstStage  = VK_PIPELINE_STAGE_2_COPY_BIT,
                                .dstAccess = VK_ACCESS_2_TRANSFER_READ_BIT});
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent      = {extent.width, extent.height, 1};
    vkCmdCopyImageToBuffer(frame.cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer->Handle(), 1, &region);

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
    vkCmdPipelineBarrier2(frame.cmd, &dependency);
    CmdImageBarrier(frame.cmd, {.image     = frame.image,
                                .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                .srcStage  = VK_PIPELINE_STAGE_2_COPY_BIT,
                                .srcAccess = VK_ACCESS_2_NONE,
                                .dstStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                .dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT});

    const bool bgra = frame.format == VK_FORMAT_B8G8R8A8_SRGB || frame.format == VK_FORMAT_B8G8R8A8_UNORM;
    DeferCall([buffer, extent, bytes, bgra, done = std::exchange(m_Capture, nullptr)] {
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

void Renderer::EndFrame(const FrameContext& frame)
{
    assert(m_FrameActive && "EndFrame without BeginFrame");
    FrameData& f = m_Frames[frame.frameIndex];
    if (m_Capture)
        RecordCapture(frame);

    CmdImageBarrier(f.cmd, {.image     = frame.image,
                            .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                            .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                            .srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                            .srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                            // Must be inside the signal's stage mask: chains the layout transition
                            // to the render-finished semaphore (NONE would leave it unordered).
                            .dstStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                            .dstAccess = VK_ACCESS_2_NONE});
    m_Profiler->End(f.cmd, f.frameScope);
    VK_CHECK(vkEndCommandBuffer(f.cmd));

    if (f.transientOffset > 0) // no-op on HOST_COHERENT memory
        f.transient.Flush(0, f.transientOffset);
    for (std::size_t i = 0; i < f.transientSpill.size(); ++i)
        f.transientSpill[i].Flush(0, i + 1 == f.transientSpill.size() ? f.spillOffset : f.transientSpill[i].Size());

    VkSemaphore renderFinished = VK_NULL_HANDLE;
    VkFence     presentFence   = VK_NULL_HANDLE;
    if (m_PresentFences) { // recycled once this present is done (see RetirePresents)
        if (m_FreeRenderSemaphores.empty()) {
            renderFinished = MakeSemaphore(m_Ctx.Device());
        } else {
            renderFinished = m_FreeRenderSemaphores.back();
            m_FreeRenderSemaphores.pop_back();
        }
        if (m_FreePresentFences.empty()) {
            presentFence = MakeFence(m_Ctx.Device(), false);
        } else {
            presentFence = m_FreePresentFences.back();
            m_FreePresentFences.pop_back();
        }
    } else {
        renderFinished = m_RenderFinished[frame.imageIndex];
    }

    std::array<VkSemaphoreSubmitInfo, 2> waits{};
    waits[0].sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    waits[0].semaphore = f.imageAvailable;
    waits[0].stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    // Upload timeline: already reached (host-checked), orders the acquire barriers after the
    // transfer queue's release. ALL_COMMANDS chains with their ALL_TRANSFER source stage.
    waits[1].sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    waits[1].semaphore = m_Upload->Timeline();
    waits[1].value     = f.uploadWait;
    waits[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    const std::uint32_t waitCount = f.uploadWait > 0 ? 2u : 1u;

    VkSemaphoreSubmitInfo signal{};
    signal.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signal.semaphore = renderFinished;
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkCommandBufferSubmitInfo cmdInfo{};
    cmdInfo.sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cmdInfo.commandBuffer = f.cmd;

    VkSubmitInfo2 submit{};
    submit.sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount   = waitCount;
    submit.pWaitSemaphoreInfos      = waits.data();
    submit.commandBufferInfoCount   = 1;
    submit.pCommandBufferInfos      = &cmdInfo;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos    = &signal;
    VK_CHECK(vkQueueSubmit2(m_Ctx.GraphicsQueue().handle, 1, &submit, f.inFlight));

    const VkSwapchainKHR swapchain = m_Swapchain->Handle();
    VkPresentInfoKHR present{};
    present.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores    = &renderFinished;
    present.swapchainCount     = 1;
    present.pSwapchains        = &swapchain;
    present.pImageIndices      = &frame.imageIndex;
    VkSwapchainPresentFenceInfoEXT fenceInfo{};
    if (m_PresentFences) {
        fenceInfo.sType          = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
        fenceInfo.swapchainCount = 1;
        fenceInfo.pFences        = &presentFence;
        present.pNext            = &fenceInfo;
    }

    const VkResult result = vkQueuePresentKHR(m_Ctx.PresentQueue().handle, &present);
    if (m_PresentFences) // signaled even for OUT_OF_DATE / SUBOPTIMAL (the semaphore wait still runs)
        m_PendingPresents.push_back({.fence = presentFence, .semaphore = renderFinished, .swapchain = m_SwapchainId});
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
        m_ResizePending = true;
    else
        VK_CHECK(result);

    m_FrameIndex  = (m_FrameIndex + 1) % kFramesInFlight;
    m_FrameActive = false;
}

TransientAllocation Renderer::AllocateTransient(VkDeviceSize size, VkDeviceSize alignment)
{
    assert(m_FrameActive && "Transient memory is only valid inside a frame");
    assert(alignment > 0 && alignment <= 256 && (alignment & (alignment - 1)) == 0);
    FrameData&   f       = m_Frames[m_FrameIndex];
    const auto   aligned = [alignment](VkDeviceSize v) { return (v + alignment - 1) & ~(alignment - 1); };
    if (size > kMaxTransientBytes || TransientSizing::Reserve(f.transientUsed, size, alignment) > kMaxTransientBytes)
        throw std::runtime_error("Transient frame memory exceeds kMaxTransientBytes");
    f.transientUsed = TransientSizing::Reserve(f.transientUsed, size, alignment); // one buffer for the whole frame
    if (f.transientSpill.empty()) {
        const VkDeviceSize offset = aligned(f.transientOffset);
        if (offset + size <= f.transient.Size()) {
            f.transientOffset = offset + size;
            return {static_cast<std::byte*>(f.transient.Mapped()) + offset, f.transient.Address() + offset};
        }
    }
    // Overflow (a large scene, many views): continue in extra buffers instead of failing the frame
    // in the middle of recording. Buffers are 256-byte aligned, so `aligned` holds for offset 0.
    VkDeviceSize offset = f.transientSpill.empty() ? 0 : aligned(f.spillOffset);
    if (f.transientSpill.empty() || offset + size > f.transientSpill.back().Size()) {
        f.transientSpill.push_back(Buffer(m_Ctx, {.size      = std::max(std::bit_ceil(size), kTransientBufferSize),
                                                  .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                  .memory    = MemoryUsage::Upload,
                                                  .debugName = "FrameTransientSpill"}));
        offset = 0;
    }
    Buffer& spill = f.transientSpill.back();
    f.spillOffset = offset + size;
    return {static_cast<std::byte*>(spill.Mapped()) + offset, spill.Address() + offset};
}

void Renderer::CreateDefaultTextures()
{
    // RGBA8 little-endian (0xAABBGGRR). Flat normal = (0.5, 0.5, 1.0). Error: magenta/black checker.
    constexpr std::uint32_t kErrorSize = 8;
    std::array<std::uint32_t, kErrorSize * kErrorSize> checker{};
    for (std::uint32_t y = 0; y < kErrorSize; ++y)
        for (std::uint32_t x = 0; x < kErrorSize; ++x)
            checker[y * kErrorSize + x] = ((x / 2 + y / 2) & 1) != 0 ? 0xFF000000u : 0xFFFF00FFu;
    constexpr std::array<std::uint32_t, 3>                  texels{0xFFFFFFFFu, 0xFF000000u, 0xFFFF8080u};
    constexpr std::array<const char*, kDefaultTextureCount> names{"DefaultWhite", "DefaultBlack", "DefaultNormal",
                                                                  "DefaultError"};
    UploadTicket ticket = 0;
    for (std::size_t i = 0; i < kDefaultTextureCount; ++i) {
        const bool error = i == static_cast<std::size_t>(DefaultTexture::Error);
        m_DefaultTextures[i] = m_Upload->CreateTexture2D({.pixels       = error ? checker.data() : &texels[i],
                                                          .width        = error ? kErrorSize : 1,
                                                          .height       = error ? kErrorSize : 1,
                                                          .format       = VK_FORMAT_R8G8B8A8_UNORM,
                                                          .generateMips = error,
                                                          .debugName    = names[i]},
                                                         ticket);
        m_DefaultTextureSlots[i] = m_Bindless->AddSampledImage(m_DefaultTextures[i].View());
        m_TextureTable.push_back(m_DefaultTextureSlots[i]); // entry i
    }
    m_Upload->Flush(); // resident before the first frame
}

void Renderer::SetShaderHotReload(bool enabled)
{
    if (enabled && !m_ShaderReload)
        m_ShaderReload = std::make_unique<ShaderHotReload>();
    m_ShaderHotReload = enabled && m_ShaderReload->Available();
    if (enabled && !m_ShaderHotReload)
        ENGINE_WARN("Shader hot reload unavailable (no shader compiler)");
}

std::uint32_t Renderer::AllocateTextureEntry(std::uint32_t bindlessSlot)
{
    std::uint32_t entry = 0;
    if (!m_FreeTextureEntries.empty()) {
        entry = m_FreeTextureEntries.back();
        m_FreeTextureEntries.pop_back();
        m_TextureTable[entry] = bindlessSlot;
    } else {
        entry = static_cast<std::uint32_t>(m_TextureTable.size());
        m_TextureTable.push_back(bindlessSlot);
    }
    ++m_TextureTableVersion;
    // A texture loaded while a frame is recorded (an asset window's preview, a widget image): its
    // material or draw may use the entry this frame already, so this frame's copy gets it too
    // (the copy keeps room for that, see UpdateTextureTable).
    if (m_FrameActive) {
        FrameData& f = m_Frames[m_FrameIndex];
        if ((VkDeviceSize{entry} + 1) * sizeof(std::uint32_t) > f.textureTable.Size())
            GrowFrameTextureTable(f);
        f.textureTable.Write(&bindlessSlot, sizeof(std::uint32_t), VkDeviceSize{entry} * sizeof(std::uint32_t));
    }
    return entry;
}

void Renderer::GrowFrameTextureTable(FrameData& frame)
{
    // More entries during one frame than the copy has room for: continue in a larger copy. Passes
    // recorded so far keep the old one (they cannot use the new entries, which did not exist yet);
    // passes recorded from now on read TextureTableAddress() again (frame uniforms are built per
    // render, after the scene's texture requests) and get this one.
    const VkDeviceSize bytes = m_TextureTable.size() * sizeof(std::uint32_t);
    Buffer grown(m_Ctx, {.size      = std::max<VkDeviceSize>(bytes * 2, bytes + kTextureTableMidFrameRoom * sizeof(std::uint32_t)),
                         .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                         .memory    = MemoryUsage::Upload,
                         .debugName = "TextureTable"});
    // This frame's contents as they are (entries set since BeginFrame stay for the next frame).
    grown.Write(frame.textureTable.Mapped(), frame.textureTable.Size());
    DeferRelease(std::exchange(frame.textureTable, std::move(grown))); // the frame's earlier passes read it
}

void Renderer::SetTextureEntry(std::uint32_t entry, std::uint32_t bindlessSlot)
{
    assert(entry < m_TextureTable.size());
    if (m_TextureTable[entry] == bindlessSlot)
        return;
    m_TextureTable[entry] = bindlessSlot;
    ++m_TextureTableVersion;
}

void Renderer::FreeTextureEntry(std::uint32_t entry)
{
    assert(entry >= kDefaultTextureCount && entry < m_TextureTable.size());
    DeferCall([this, entry] {
        m_TextureTable[entry] = m_DefaultTextureSlots[static_cast<std::size_t>(DefaultTexture::Error)];
        m_FreeTextureEntries.push_back(entry);
        ++m_TextureTableVersion;
    });
}

VkDeviceAddress Renderer::TextureTableAddress() const
{
    assert(m_FrameActive && "The texture table is per frame");
    return m_Frames[m_FrameIndex].textureTable.Address();
}

std::optional<std::uint32_t> Renderer::FrameTextureEntry(std::uint32_t entry) const
{
    const Buffer& table = m_Frames[m_FrameIndex].textureTable;
    if (!m_FrameActive || (VkDeviceSize{entry} + 1) * sizeof(std::uint32_t) > table.Size())
        return std::nullopt;
    std::uint32_t slot = 0;
    std::memcpy(&slot, static_cast<const std::byte*>(table.Mapped()) + VkDeviceSize{entry} * sizeof(std::uint32_t), sizeof slot);
    return slot;
}

void Renderer::UpdateTextureTable(FrameData& frame)
{
    if (frame.textureTableVersion == m_TextureTableVersion)
        return;
    const VkDeviceSize bytes = m_TextureTable.size() * sizeof(std::uint32_t);
    constexpr VkDeviceSize kMidFrameRoom = kTextureTableMidFrameRoom * sizeof(std::uint32_t); // entries allocated during the frame
    if (!frame.textureTable || frame.textureTable.Size() < bytes + kMidFrameRoom) // this slot's GPU work is done
        frame.textureTable = Buffer(m_Ctx, {.size      = std::max<VkDeviceSize>(bytes * 2, bytes + kMidFrameRoom),
                                            .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                            .memory    = MemoryUsage::Upload,
                                            .debugName = "TextureTable"});
    frame.textureTable.Write(m_TextureTable.data(), bytes);
    frame.textureTableVersion = m_TextureTableVersion;
}

Renderer::FrameData& Renderer::GarbageSlot()
{
    // While recording: the current slot (freed when its fence is next waited on).
    // Between frames: the slot of the most recent submission, which may still be in flight.
    return m_FrameActive ? m_Frames[m_FrameIndex]
                         : m_Frames[(m_FrameIndex + kFramesInFlight - 1) % kFramesInFlight];
}

void Renderer::CollectGarbage(FrameData& frame)
{
    for (auto& fn : frame.deferred)
        fn();
    frame.deferred.clear();
    frame.garbage.clear();
}

void Renderer::SetVSync(bool vsync)
{
    if (vsync == m_VSync)
        return;
    m_VSync         = vsync;
    m_ResizePending = true; // recreated with the new present mode before the next acquire
}

void Renderer::RecreateSwapchain()
{
    const VkExtent2D extent = m_Window.FramebufferExtent();
    if (extent.width == 0 || extent.height == 0)
        return; // minimized: stay pending

    const SwapchainDesc desc{.vsync = m_VSync, .failForTesting = m_InjectSwapchainFailures > 0};
    if (m_InjectSwapchainFailures > 0)
        --m_InjectSwapchainFailures;
    try {
        if (m_SwapchainLost) { // the last attempt failed: nothing to hand over, start from scratch
            m_Ctx.WaitIdle();
            RetirePresents(true);
            m_Swapchain->Rebuild(extent, desc);
            ++m_SwapchainId;
            GrowRenderFinishedSemaphores();
        } else if (m_PresentFences) {
            // No stall: the driver retires the old swapchain; it is destroyed once its presents are
            // done and no frame in flight can still reference its images (RetirePresents).
            auto fresh = std::make_unique<Swapchain>(m_Ctx, extent, desc, m_Swapchain->Handle());
            m_RetiredSwapchains.push_back({.swapchain = std::move(m_Swapchain), .id = m_SwapchainId, .retiredAt = m_FrameCounter});
            m_Swapchain = std::move(fresh);
            ++m_SwapchainId;
        } else {
            m_Ctx.WaitIdle();
            m_Swapchain->Recreate(extent, desc);
            GrowRenderFinishedSemaphores();
        }
    } catch (const std::exception& e) {
        // Seen while a display is switched or a laptop wakes up: usually works again a moment later.
        const auto now = std::chrono::steady_clock::now();
        if (!m_SwapchainLost) {
            m_SwapchainLost     = true;
            m_SwapchainLostAt   = now;
            m_SwapchainAttempts = 1;
            ENGINE_WARN("{}; trying again", e.what());
        } else if (++m_SwapchainAttempts > kSwapchainAttempts && now - m_SwapchainLostAt > kSwapchainRetryTime) {
            throw; // it does not come back
        }
        return; // stay pending
    }
    if (std::exchange(m_SwapchainLost, false))
        ENGINE_INFO("Swapchain restored");
    m_ResizePending = false;
}

void Renderer::RetirePresents(bool wait)
{
    const VkDevice dev = m_Ctx.Device();
    // wait: all of them together get kPresentWaitTime (a compositor may hold on to a frame).
    const auto deadline = std::chrono::steady_clock::now() + kPresentWaitTime;
    std::erase_if(m_PendingPresents, [&](const PendingPresent& p) {
        VkResult status = VK_NOT_READY;
        if (wait) {
            const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - std::chrono::steady_clock::now());
            status = vkWaitForFences(dev, 1, &p.fence, VK_TRUE, static_cast<std::uint64_t>(std::max<std::int64_t>(left.count(), 0)));
        } else {
            status = vkGetFenceStatus(dev, p.fence);
        }
        if (status != VK_SUCCESS)
            return false;
        VK_CHECK(vkResetFences(dev, 1, &p.fence));
        m_FreePresentFences.push_back(p.fence);
        m_FreeRenderSemaphores.push_back(p.semaphore);
        return true;
    });
    std::erase_if(m_RetiredSwapchains, [&](const RetiredSwapchain& r) {
        const bool presenting = std::ranges::any_of(m_PendingPresents, [&](const PendingPresent& p) { return p.swapchain == r.id; });
        return wait || (!presenting && m_FrameCounter - r.retiredAt >= kFramesInFlight);
    });
    if (wait && !m_PendingPresents.empty()) {
        // The driver still uses these: they are left to the end of the device instead of being
        // destroyed under it. (The swapchains have to go before the window surface.)
        ENGINE_WARN("{} present(s) did not finish in time", m_PendingPresents.size());
        m_PendingPresents.clear();
    }
}

void Renderer::GrowRenderFinishedSemaphores()
{
    // Never destroy these mid-run: vkDeviceWaitIdle does not guarantee that
    // presentation has released them. Only grow if the image count increases.
    while (m_RenderFinished.size() < m_Swapchain->ImageCount())
        m_RenderFinished.push_back(MakeSemaphore(m_Ctx.Device()));
}

} // namespace Engine
