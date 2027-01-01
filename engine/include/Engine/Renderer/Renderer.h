#pragma once
#include "Engine/Events/EventBus.h"
#include "Engine/Renderer/GeometryPool.h"
#include "Engine/Renderer/GpuProfiler.h"
#include "Engine/Renderer/ShaderReload.h"
#include "Engine/Renderer/Vulkan/Bindless.h"
#include "Engine/Renderer/Vulkan/Swapchain.h"
#include "Engine/Renderer/Vulkan/Upload.h"
#include "Engine/Renderer/Vulkan/VulkanContext.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <functional>
#include <type_traits>
#include <memory>
#include <optional>
#include <vector>

namespace Engine {

class Window;

inline constexpr std::uint32_t kFramesInFlight      = 2;
inline constexpr VkFormat      kDepthFormat         = VK_FORMAT_D32_SFLOAT; // reverse-Z: clear to 0 (scene targets)
inline constexpr VkDeviceSize  kTransientBufferSize = 8ull << 20;          // per frame in flight, initially (grows)
inline constexpr VkDeviceSize  kMaxTransientBytes   = 512ull << 20;        // per frame: more is a bug (throws)
inline constexpr std::uint32_t kTextureTableMidFrameRoom = 1024;           // entries a frame's table copy keeps free

// Textures used when a material slot is empty (1x1) or its texture failed to load (Error: checker).
// Their texture table entries are fixed: table index == enum value.
enum class DefaultTexture : std::uint32_t { White, Black, FlatNormal, Error, Count };

struct TransientAllocation {
    void*           cpu = nullptr;
    VkDeviceAddress gpu = 0;
};

// Size of a frame slot's transient buffer. Usage is counted as if the whole frame lived in one buffer
// (exact alignment padding, buffers start 256-byte aligned); a frame that spilled grows the buffer to
// fit, and a grown buffer shrinks again after kShrinkAfterFrames frames of the slot that used at most
// a quarter of it.
struct TransientSizing {
    static constexpr std::uint32_t kShrinkAfterFrames = 64;

    // Usage after an allocation of `size` bytes (alignment: power of two, at most 256).
    [[nodiscard]] static constexpr VkDeviceSize Reserve(VkDeviceSize used, VkDeviceSize size, VkDeviceSize alignment)
    {
        return ((used + alignment - 1) & ~(alignment - 1)) + size;
    }

    // At the slot's BeginFrame, with the usage of its last frame: the capacity it should have now.
    [[nodiscard]] constexpr VkDeviceSize Next(VkDeviceSize capacity, VkDeviceSize used)
    {
        if (used > capacity) { // spilled
            lowFrames = 0;
            lowPeak   = 0;
            return std::bit_ceil(used);
        }
        if (capacity <= kTransientBufferSize || used > capacity / 4) {
            lowFrames = 0;
            lowPeak   = 0;
            return capacity;
        }
        lowPeak = std::max(lowPeak, used);
        if (++lowFrames < kShrinkAfterFrames)
            return capacity;
        const VkDeviceSize shrunk = std::max(kTransientBufferSize, std::bit_ceil(std::max<VkDeviceSize>(lowPeak, 1)) * 2);
        lowFrames = 0;
        lowPeak   = 0;
        return std::min(shrunk, capacity);
    }

    std::uint32_t lowFrames = 0; // consecutive frames at most a quarter full
    VkDeviceSize  lowPeak   = 0; // largest usage among them
};

struct RendererDesc {
    bool             vsync = true;
    GeometryPoolDesc geometry{}; // capacities of the global vertex / index / material pools
    UploadQueueDesc  upload{};   // staging ring size, per-frame upload budget
};

// Everything a pass needs to record into the current frame.
// The swapchain image is in COLOR_ATTACHMENT_OPTIMAL when handed out and must be left so.
struct FrameContext {
    VkCommandBuffer cmd        = VK_NULL_HANDLE;
    VkImage         image      = VK_NULL_HANDLE;
    VkImageView     view       = VK_NULL_HANDLE;
    VkFormat        format     = VK_FORMAT_UNDEFINED;
    VkExtent2D      extent{};
    std::uint32_t   frameIndex = 0; // [0, kFramesInFlight) - index per-frame resources with this
    std::uint32_t   imageIndex = 0; // swapchain image index
};

// A finished picture on the CPU.
struct CapturedFrame {
    std::uint32_t             width = 0, height = 0;
    std::vector<std::uint8_t> rgba; // sRGB, 8 bits per channel, rows from the top, alpha 255
};
[[nodiscard]] CapturedFrame ScaledDown(const CapturedFrame& frame, std::uint32_t width); // unchanged when not wider
[[nodiscard]] std::string   EncodePng(const CapturedFrame& frame);                       // empty: failed

class Renderer {
public:
    Renderer(VulkanContext& ctx, Window& window, EventBus& events, const RendererDesc& desc);
    ~Renderer();

    Renderer(const Renderer&)            = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Returns nullopt when the frame must be skipped (swapchain out of date).
    [[nodiscard]] std::optional<FrameContext> BeginFrame();
    void EndFrame(const FrameContext& frame);

    // Copies the frame being recorded (call between BeginFrame and EndFrame) and hands it over once
    // the GPU is done with it: in a later BeginFrame or, at the latest, in the destructor.
    void CaptureFrame(std::function<void(CapturedFrame)> done) { m_Capture = std::move(done); }
    // The same for an image drawn in this frame: RGBA8 / BGRA8, created with TRANSFER_SRC usage,
    // written as a color attachment and in COLOR_ATTACHMENT_OPTIMAL (before and after).
    void CaptureImage(VkCommandBuffer cmd, VkImage image, VkFormat format, VkExtent2D extent, std::function<void(CapturedFrame)> done);

    // Threading: bindless registry, upload queue, geometry pool (see their docs) and DefaultTextureIndex may be
    // used from worker threads. Everything else, DeferRelease/DeferCall included: main thread.
    [[nodiscard]] const VulkanContext& GetContext() const { return m_Ctx; }
    [[nodiscard]] const Swapchain&   GetSwapchain() const { return *m_Swapchain; }
    // Tests: the next `count` swapchain (re)creations fail; recreates it before the next frame.
    void InjectSwapchainFailuresForTesting(std::uint32_t count)
    {
        m_InjectSwapchainFailures = count;
        m_ResizePending           = true;
    }
    // Present mode (FIFO when on): takes effect with the next frame (the swapchain is recreated).
    void               SetVSync(bool vsync);
    [[nodiscard]] bool VSync() const { return m_VSync; }
    // Replaced swapchains still waiting for their presents (swapchain maintenance), diagnostics.
    [[nodiscard]] std::size_t        RetiredSwapchains() const { return m_RetiredSwapchains.size(); }
    [[nodiscard]] BindlessRegistry&  GetBindless()        { return *m_Bindless; }
    [[nodiscard]] UploadQueue&       GetUploader()        { return *m_Upload; }
    [[nodiscard]] GpuProfiler&       Profiler()           { return *m_Profiler; } // "Frame" scope included
    [[nodiscard]] GeometryPool&      Geometry()           { return *m_Geometry; } // thread-safe (see its docs)

    // Deferred destruction: the resource (Buffer, Image, Pipeline, ...) is destroyed once the
    // GPU has finished every frame that might still reference it. Pass with std::move.
    // Resources from the UploadQueue additionally need IsReady(ticket) before release.
    template <std::movable T>
    void DeferRelease(T resource)
    {
        GarbageSlot().garbage.push_back(std::make_shared<T>(std::move(resource)));
    }
    // Inside a frame, main thread: `submit` runs once in EndFrame, after the frame's commands went to the graphics queue.
    // What it submits there may use all resources of the frame (the editor's further windows): they are kept until that is
    // done, too.
    void SubmitWithFrame(std::function<void()> submit)
    {
        assert(m_FrameActive);
        m_SubmitWithFrame = std::move(submit);
    }
    // Per-frame linear allocator (host-visible, BDA). Valid only between BeginFrame/EndFrame;
    // memory is recycled when this frame slot comes around again.
    [[nodiscard]] TransientAllocation AllocateTransient(VkDeviceSize size, VkDeviceSize alignment = 256);

    template <class T>
        requires std::is_trivially_copyable_v<T>
    [[nodiscard]] VkDeviceAddress PushTransient(const T& value, VkDeviceSize alignment = 256)
    {
        const TransientAllocation a = AllocateTransient(sizeof(T), alignment);
        std::memcpy(a.cpu, &value, sizeof(T));
        return a.gpu;
    }

    [[nodiscard]] std::uint32_t DefaultTextureIndex(DefaultTexture t) const
    {
        return m_DefaultTextureSlots[static_cast<std::size_t>(t)];
    }

    // Same timing, arbitrary cleanup (e.g. freeing a bindless slot).
    void DeferCall(std::function<void()> fn) { GarbageSlot().deferred.push_back(std::move(fn)); }

    // Texture table: materials store table indices, the table maps them to bindless slots, so a
    // texture can be swapped (reload, streaming, placeholder) without touching any material.
    // Main thread. Entries [0, DefaultTexture::Count) are the default textures.
    [[nodiscard]] std::uint32_t AllocateTextureEntry(std::uint32_t bindlessSlot);
    void SetTextureEntry(std::uint32_t entry, std::uint32_t bindlessSlot); // visible from the next frame on
    void FreeTextureEntry(std::uint32_t entry); // deferred: in-flight frames may still read it
    [[nodiscard]] std::uint32_t TextureEntry(std::uint32_t entry) const { return m_TextureTable[entry]; }
    [[nodiscard]] std::uint32_t TextureEntryCount() const { return static_cast<std::uint32_t>(m_TextureTable.size()); }
    // uint[] of this frame (BeginFrame .. EndFrame): FrameUniforms::textureTable.
    [[nodiscard]] VkDeviceAddress TextureTableAddress() const;
    // This frame's copy of an entry (tests): entries allocated during the frame are in it too (the
    // copy keeps room for kTextureTableMidFrameRoom of them and grows when they are more).
    [[nodiscard]] std::optional<std::uint32_t> FrameTextureEntry(std::uint32_t entry) const;
    [[nodiscard]] VkDeviceSize TransientCapacity() const { return m_Frames[m_FrameIndex].transient.Size(); } // this slot's

    // Shader hot reload (development): BeginFrame polls the GLSL sources and recompiles changed
    // shaders; owners of pipelines rebuild them when ShaderGeneration() changes. Main thread.
    void SetShaderHotReload(bool enabled);
    [[nodiscard]] bool ShaderHotReloadEnabled() const { return m_ShaderHotReload; }
    [[nodiscard]] ShaderHotReload*       ShaderReloader() { return m_ShaderReload.get(); } // null until enabled
    [[nodiscard]] const ShaderHotReload* ShaderReloader() const { return m_ShaderReload.get(); }
    [[nodiscard]] std::uint64_t ShaderGeneration() const { return m_ShaderGeneration; }
    void NotifyShadersChanged() { ++m_ShaderGeneration; } // SPIR-V replaced by other means: rebuild pipelines

private:
    struct FrameData {
        VkCommandPool   pool           = VK_NULL_HANDLE;
        VkCommandBuffer cmd            = VK_NULL_HANDLE;
        VkFence         inFlight       = VK_NULL_HANDLE;
        VkSemaphore     imageAvailable = VK_NULL_HANDLE;
        // shared_ptr<void> keeps the real deleter: destroying it runs ~Buffer/~Image/...
        std::vector<std::shared_ptr<void>>   garbage;
        std::vector<std::function<void()>>   deferred;
        Buffer                               transient;
        VkDeviceSize                         transientOffset = 0;
        // A frame that outgrows `transient` continues in extra buffers; the next BeginFrame of the
        // slot (its GPU work done) replaces `transient` with one large enough for all of it, and a
        // grown buffer shrinks again after a while of low use (TransientSizing).
        std::vector<Buffer>                  transientSpill;
        VkDeviceSize                         spillOffset = 0; // in transientSpill.back()
        VkDeviceSize                         transientUsed = 0; // whole frame as one buffer (TransientSizing::Reserve)
        TransientSizing                      transientSizing;
        std::uint64_t                        uploadWait      = 0; // upload timeline value to wait on
        std::uint32_t                        frameScope      = ~0u;
        Buffer                               textureTable;         // copy of m_TextureTable
        std::uint64_t                        textureTableVersion = 0;
    };

    FrameData& GarbageSlot();
    static void CollectGarbage(FrameData& frame);

    void RecreateSwapchain();
    void RetirePresents(bool wait); // swapchain maintenance: recycle finished presents, destroy retired swapchains
    void CreateDefaultTextures();
    void GrowRenderFinishedSemaphores();
    void UpdateTextureTable(FrameData& frame);
    void GrowFrameTextureTable(FrameData& frame); // entries allocated mid-frame past the copy's room

    VulkanContext&             m_Ctx;
    Window&                    m_Window;
    std::unique_ptr<Swapchain>        m_Swapchain;
    bool                              m_VSync = true; // wanted present mode (the swapchain follows)
    std::unique_ptr<BindlessRegistry> m_Bindless;
    std::unique_ptr<UploadQueue>      m_Upload;
    std::unique_ptr<GpuProfiler>      m_Profiler;
    std::unique_ptr<GeometryPool>     m_Geometry;

    static constexpr std::size_t kDefaultTextureCount = static_cast<std::size_t>(DefaultTexture::Count);
    std::array<Image, kDefaultTextureCount>         m_DefaultTextures;
    std::array<std::uint32_t, kDefaultTextureCount> m_DefaultTextureSlots{};

    std::vector<std::uint32_t> m_TextureTable; // entry -> bindless slot
    std::vector<std::uint32_t> m_FreeTextureEntries;
    std::uint64_t              m_TextureTableVersion = 1;

    std::unique_ptr<ShaderHotReload> m_ShaderReload;
    bool                             m_ShaderHotReload  = false;
    std::uint64_t                    m_ShaderGeneration = 0;
    std::uint64_t                    m_ReloadGeneration = 0; // m_ShaderReload->Generation() already counted

    std::array<FrameData, kFramesInFlight> m_Frames{};
    // Without swapchain maintenance: per swapchain IMAGE, not per frame (presentation may still
    // hold the semaphore when the same frame slot comes around again); never destroyed mid-run.
    std::vector<VkSemaphore> m_RenderFinished;

    // With VK_EXT_swapchain_maintenance1: every present gets a fence, so its semaphore (and a
    // replaced swapchain) can be recycled exactly when presentation is done - resizes need no
    // device wait.
    struct PendingPresent {
        VkFence       fence     = VK_NULL_HANDLE;
        VkSemaphore   semaphore = VK_NULL_HANDLE;
        std::uint64_t swapchain = 0; // m_SwapchainId it was presented to
    };
    struct RetiredSwapchain {
        std::unique_ptr<Swapchain> swapchain;
        std::uint64_t              id        = 0;
        std::uint64_t              retiredAt = 0; // m_FrameCounter
    };
    std::vector<PendingPresent>   m_PendingPresents;
    std::vector<VkFence>          m_FreePresentFences;
    std::vector<VkSemaphore>      m_FreeRenderSemaphores;
    std::vector<RetiredSwapchain> m_RetiredSwapchains;
    std::uint64_t                 m_SwapchainId  = 0;
    std::uint64_t                 m_FrameCounter = 0;
    bool                          m_PresentFences = false;

    std::function<void()>              m_SubmitWithFrame;
    std::function<void(CapturedFrame)> m_Capture; // of the frame being recorded

    std::uint32_t m_FrameIndex    = 0;
    bool          m_ResizePending = false;
    bool          m_SwapchainLost = false; // the last (re)creation failed: no frames until one succeeds
    std::uint32_t m_SwapchainAttempts = 0;  // since then
    std::uint32_t m_InjectSwapchainFailures = 0;
    std::chrono::steady_clock::time_point m_SwapchainLostAt{};
    bool          m_FrameActive   = false;

    Subscription m_ResizeSub; // last member: unsubscribes before anything else is torn down
};

} // namespace Engine
