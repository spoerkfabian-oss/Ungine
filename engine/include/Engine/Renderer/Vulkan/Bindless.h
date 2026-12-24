#pragma once
#include "Engine/Renderer/Vulkan/VulkanContext.h"
#include "engine_shared.h" // constants shared with the shaders (engine/shaders/include)

#include <array>
#include <cstdint>
#include <mutex>
#include <vector>

namespace Engine {

// Pre-registered samplers, fixed indices (engine_shared.h, SAMPLER_* in bindless.glsl).
// ShadowCompare: linear depth comparison (GREATER_OR_EQUAL for reverse-Z), border = depth 0 (lit).
enum class DefaultSampler : std::uint32_t {
    LinearRepeat  = ENGINE_SAMPLER_LINEAR_REPEAT,
    LinearClamp   = ENGINE_SAMPLER_LINEAR_CLAMP,
    NearestClamp  = ENGINE_SAMPLER_NEAREST_CLAMP,
    ShadowCompare = ENGINE_SAMPLER_SHADOW,
    Count
};
static_assert(static_cast<std::uint32_t>(DefaultSampler::Count) == ENGINE_SAMPLER_COUNT,
              "DefaultSampler vs engine_shared.h: the samplers are registered in enum order");

inline constexpr std::uint32_t kPushConstantSize = 128; // guaranteed minimum on every device

// Sizes of the descriptor arrays. The images of one descriptor type share a device limit; the cube,
// array and volume arrays get a small part of it and textures / storage images the rest, so every
// kind keeps some room however low a (non-conforming) limit is. Vulkan 1.3 devices report at least
// 500000 and get the full sizes.
struct BindlessCapacities {
    std::uint32_t sampledImages = 0, cubeTextures = 0, volumeTextures = 0;
    std::uint32_t storageImages = 0, storageArrays = 0, storageVolumes = 0;
    std::uint32_t samplers = 0;
};
[[nodiscard]] BindlessCapacities FitBindlessCapacities(std::uint32_t sampledLimit, std::uint32_t storageLimit,
                                                       std::uint32_t samplerLimit);

// One global descriptor set (set 0) shared by every pipeline:
//   binding 0: texture2D[]    binding 1: sampler[]   binding 2: image2D[] (storage, rgba16f)
//   binding 3: textureCube[]  binding 4: image2DArray[] (storage, rgba16f; cube faces from compute)
//   binding 5: texture3D[]    binding 6: image3D[] (storage, rgba16f; froxel volumes)
// Buffers are accessed through buffer device addresses in push constants, not descriptors.
class BindlessRegistry {
public:
    explicit BindlessRegistry(const VulkanContext& ctx);
    ~BindlessRegistry();

    BindlessRegistry(const BindlessRegistry&)            = delete;
    BindlessRegistry& operator=(const BindlessRegistry&) = delete;

    // Add/Remove are thread-safe (asset workers register textures directly).
    [[nodiscard]] std::uint32_t AddSampledImage(VkImageView view,
                                                VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    [[nodiscard]] std::uint32_t AddStorageImage(VkImageView view);
    [[nodiscard]] std::uint32_t AddSampler(VkSampler sampler);
    [[nodiscard]] std::uint32_t AddCubeTexture(VkImageView cubeView);       // SHADER_READ_ONLY layout
    [[nodiscard]] std::uint32_t AddStorageImageArray(VkImageView arrayView); // GENERAL layout
    [[nodiscard]] std::uint32_t AddVolumeTexture(VkImageView view3d,
                                                 VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    [[nodiscard]] std::uint32_t AddStorageVolume(VkImageView view3d); // GENERAL layout

    // Frees the slot for reuse. The GPU may still read it: call through Renderer::DeferCall.
    void RemoveSampledImage(std::uint32_t index) { std::scoped_lock lock{m_Mutex}; m_SampledImages.Release(index); }
    void RemoveStorageImage(std::uint32_t index) { std::scoped_lock lock{m_Mutex}; m_StorageImages.Release(index); }
    void RemoveSampler(std::uint32_t index)      { std::scoped_lock lock{m_Mutex}; m_Samplers.Release(index); }
    void RemoveCubeTexture(std::uint32_t index)  { std::scoped_lock lock{m_Mutex}; m_CubeTextures.Release(index); }
    void RemoveStorageImageArray(std::uint32_t index)
    {
        std::scoped_lock lock{m_Mutex};
        m_StorageArrays.Release(index);
    }

    void RemoveVolumeTexture(std::uint32_t index) { std::scoped_lock lock{m_Mutex}; m_VolumeTextures.Release(index); }
    void RemoveStorageVolume(std::uint32_t index) { std::scoped_lock lock{m_Mutex}; m_StorageVolumes.Release(index); }

    void Bind(VkCommandBuffer cmd, VkPipelineBindPoint bindPoint) const;

    [[nodiscard]] VkDescriptorSetLayout SetLayout()      const { return m_SetLayout; }
    [[nodiscard]] VkPipelineLayout      PipelineLayout() const { return m_PipelineLayout; }

private:
    struct SlotAllocator {
        std::uint32_t              capacity = 0;
        std::uint32_t              next     = 0;
        std::vector<std::uint32_t> freeList;
        std::uint32_t Allocate();
        void          Release(std::uint32_t index);
    };

    void WriteImage(std::uint32_t binding, VkDescriptorType type, std::uint32_t index,
                    const VkDescriptorImageInfo& info) const;

    VkDevice              m_Device         = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_SetLayout      = VK_NULL_HANDLE;
    VkDescriptorPool      m_Pool           = VK_NULL_HANDLE;
    VkDescriptorSet       m_Set            = VK_NULL_HANDLE;
    VkPipelineLayout      m_PipelineLayout = VK_NULL_HANDLE;

    // Guards the slot allocators and descriptor writes (the set is externally synchronized).
    // Binding the set while another thread writes unused slots is allowed (UPDATE_AFTER_BIND).
    std::mutex    m_Mutex;
    SlotAllocator m_SampledImages, m_Samplers, m_StorageImages, m_CubeTextures, m_StorageArrays, m_VolumeTextures,
                  m_StorageVolumes;
    std::array<VkSampler, static_cast<std::size_t>(DefaultSampler::Count)> m_DefaultSamplers{};
};

} // namespace Engine
