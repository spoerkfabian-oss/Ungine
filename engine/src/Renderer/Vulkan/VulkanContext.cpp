#include "Engine/Renderer/Vulkan/VulkanContext.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Core/Window.h"
#include "Engine/Renderer/Vulkan/Pipeline.h"
#include "Renderer/Vulkan/VkbUtil.h"

#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace Engine {

namespace {

std::atomic<std::uint32_t> g_ValidationErrors{0}; // callback may run on any thread

VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                             VkDebugUtilsMessageTypeFlagsEXT,
                                             const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
{
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        g_ValidationErrors.fetch_add(1, std::memory_order_relaxed);
        ENGINE_ERROR("[Vulkan] {}", data->pMessage);
    }
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        ENGINE_WARN("[Vulkan] {}", data->pMessage);
    else
        ENGINE_TRACE("[Vulkan] {}", data->pMessage);
    return VK_FALSE;
}

} // namespace

VulkanContext::VulkanContext(const Window& window, const VulkanContextDesc& desc)
{
    PROFILE_ZONE("Start Vulkan");
    try {
        VK_CHECK(volkInitialize());
        CreateInstance(desc);
        m_Surface = window.CreateSurface(m_Instance.instance);
        SelectPhysicalDevice();
        CreateDevice();
        CreateAllocator();
        m_PipelineCachePath = desc.pipelineCache;
        CreatePipelineCache();
    } catch (...) {
        Shutdown(); // destructor won't run if the constructor throws
        throw;
    }

    ENGINE_INFO("Vulkan device: {} (API {}.{}.{})", DeviceName(),
                VK_API_VERSION_MAJOR(Properties().apiVersion),
                VK_API_VERSION_MINOR(Properties().apiVersion),
                VK_API_VERSION_PATCH(Properties().apiVersion));
}

VulkanContext::~VulkanContext() { Shutdown(); }

void VulkanContext::CreateInstance(const VulkanContextDesc& desc)
{
    vkb::InstanceBuilder builder{vkGetInstanceProcAddr};
    builder.set_app_name(desc.appName.c_str())
           .set_engine_name("Engine")
           .require_api_version(1, 3, 0);

    // Optional: surface maintenance (prerequisite of swapchain maintenance, see CreateDevice).
    if (auto info = vkb::SystemInfo::get_system_info(vkGetInstanceProcAddr);
        info && info->is_extension_available(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME) &&
        info->is_extension_available(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) {
        builder.enable_extension(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)
               .enable_extension(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        m_SurfaceMaintenance = true;
    }

    if (desc.enableValidation) {
        builder.request_validation_layers(true)
               .set_debug_callback(DebugCallback)
               .set_debug_messenger_severity(VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                             VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT);
    }

    m_Instance = Expect(builder.build(), "Instance creation failed");
    volkLoadInstanceOnly(m_Instance.instance);
}

void VulkanContext::SelectPhysicalDevice()
{
    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f13.dynamicRendering = VK_TRUE; // no VkRenderPass/VkFramebuffer objects
    f13.synchronization2 = VK_TRUE; // vkCmdPipelineBarrier2, vkQueueSubmit2
    // Newer glslang (Vulkan SDK 1.4.3xx) compiles `discard` for Vulkan 1.3 to
    // OpDemoteToHelperInvocation; the feature is mandatory in 1.3 but must still be enabled.
    f13.shaderDemoteToHelperInvocation = VK_TRUE;

    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType                                        = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.bufferDeviceAddress                          = VK_TRUE;
    f12.descriptorIndexing                           = VK_TRUE; // bindless textures
    f12.runtimeDescriptorArray                       = VK_TRUE;
    f12.descriptorBindingPartiallyBound              = VK_TRUE;
    f12.descriptorBindingVariableDescriptorCount     = VK_TRUE;
    f12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    f12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
    f12.descriptorBindingUpdateUnusedWhilePending    = VK_TRUE; // rewrite free slots while frames are in flight
    f12.shaderSampledImageArrayNonUniformIndexing    = VK_TRUE;
    f12.shaderStorageImageArrayNonUniformIndexing    = VK_TRUE;
    f12.timelineSemaphore                            = VK_TRUE; // async transfer sync
    f12.hostQueryReset                               = VK_TRUE; // GPU timers for ImGui stats
    f12.drawIndirectCount                            = VK_TRUE; // GPU-driven draws (count from the culling pass)

    VkPhysicalDeviceFeatures f10{};
    f10.samplerAnisotropy         = VK_TRUE;
    f10.depthClamp                = VK_TRUE; // CSM: avoid near-plane clipping of casters
    f10.fillModeNonSolid          = VK_TRUE; // wireframe debug view
    f10.multiDrawIndirect         = VK_TRUE; // GPU-driven rendering
    f10.drawIndirectFirstInstance = VK_TRUE; // firstInstance = offset into the visible instance list
    f10.independentBlend          = VK_TRUE; // main pass: HDR blended, motion vectors by coverage

    vkb::PhysicalDeviceSelector selector{m_Instance};
    m_PhysicalDevice = Expect(selector.set_minimum_version(1, 3)
                                  .set_surface(m_Surface)
                                  .set_required_features(f10)
                                  .set_required_features_12(f12)
                                  .set_required_features_13(f13)
                                  .prefer_gpu_device_type(vkb::PreferredDeviceType::discrete)
                                  .select(),
                              "No suitable GPU found");
}

void VulkanContext::CreateDevice()
{
    VkPhysicalDeviceFeatures optional{};
    optional.textureCompressionBC = VK_TRUE; // cooked textures; RGBA8 fallback without it
    m_TextureCompressionBC        = m_PhysicalDevice.enable_features_if_present(optional);
    if (!m_TextureCompressionBC)
        ENGINE_WARN("GPU without BC texture compression: textures stay uncompressed (RGBA8)");

    if (m_SurfaceMaintenance && m_PhysicalDevice.enable_extension_if_present(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)) {
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{};
        maintenance.sType                 = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
        maintenance.swapchainMaintenance1 = VK_TRUE;
        m_SwapchainMaintenance            = m_PhysicalDevice.enable_extension_features_if_present(maintenance);
    }
    if (!m_SwapchainMaintenance)
        ENGINE_INFO("No VK_EXT_swapchain_maintenance1: swapchain recreation waits for the device");

    {
        const std::vector<const char*> names{VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                                             VK_KHR_RAY_QUERY_EXTENSION_NAME};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{};
        structures.sType                 = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        structures.accelerationStructure = VK_TRUE;
        VkPhysicalDeviceRayQueryFeaturesKHR query{};
        query.sType    = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        query.rayQuery = VK_TRUE;
        m_RayQuery = m_PhysicalDevice.enable_extensions_if_present(names) &&
                     m_PhysicalDevice.enable_extension_features_if_present(structures) &&
                     m_PhysicalDevice.enable_extension_features_if_present(query);
    }

    m_Device = Expect(vkb::DeviceBuilder{m_PhysicalDevice}.build(), "Device creation failed");
    volkLoadDevice(m_Device.device); // direct device dispatch, skips loader trampoline

    m_Graphics = {Expect(m_Device.get_queue(vkb::QueueType::graphics), "Graphics queue"),
                  Expect(m_Device.get_queue_index(vkb::QueueType::graphics), "Graphics queue index")};
    m_Present  = {Expect(m_Device.get_queue(vkb::QueueType::present), "Present queue"),
                  Expect(m_Device.get_queue_index(vkb::QueueType::present), "Present queue index")};

    if (auto q = m_Device.get_dedicated_queue(vkb::QueueType::transfer)) {
        m_Transfer = {q.value(), m_Device.get_dedicated_queue_index(vkb::QueueType::transfer).value()};
    } else {
        m_Transfer = m_Graphics;
        ENGINE_WARN("No dedicated transfer queue; async uploads share the graphics queue");
    }
}

void VulkanContext::CreateAllocator()
{
    VmaVulkanFunctions fns{};
    fns.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    fns.vkGetDeviceProcAddr   = vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo info{};
    info.flags            = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    info.vulkanApiVersion = VK_API_VERSION_1_3;
    info.instance         = m_Instance.instance;
    info.physicalDevice   = m_PhysicalDevice.physical_device;
    info.device           = m_Device.device;
    info.pVulkanFunctions = &fns;

    VK_CHECK(vmaCreateAllocator(&info, &m_Allocator));
}

std::uint32_t VulkanContext::ValidationErrorCount()
{
    return g_ValidationErrors.load(std::memory_order_relaxed);
}

std::uint64_t VulkanContext::MemoryInUse() const
{
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(m_Allocator, budgets.data());
    std::uint64_t bytes = 0;
    for (const VmaBudget& b : budgets)
        bytes += b.statistics.blockBytes;
    return bytes;
}

void VulkanContext::WaitIdle() const
{
    if (m_Device.device)
        VK_CHECK(vkDeviceWaitIdle(m_Device.device));
}

void VulkanContext::CreatePipelineCache()
{
    // Only data written by this exact device / driver is used (the header says who wrote it).
    std::vector<char> data;
    if (!m_PipelineCachePath.empty()) {
        std::ifstream file(m_PipelineCachePath, std::ios::binary);
        data.assign(std::istreambuf_iterator<char>(file), {});
        const VkPhysicalDeviceProperties& props = Properties();
        VkPipelineCacheHeaderVersionOne   header{};
        if (data.size() < sizeof(header)) {
            data.clear();
        } else {
            std::memcpy(&header, data.data(), sizeof(header));
            if (header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || header.vendorID != props.vendorID ||
                header.deviceID != props.deviceID ||
                std::memcmp(header.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE) != 0)
                data.clear();
        }
    }
    VkPipelineCacheCreateInfo info{};
    info.sType           = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    info.initialDataSize = data.size();
    info.pInitialData    = data.empty() ? nullptr : data.data();
    VK_CHECK(vkCreatePipelineCache(m_Device.device, &info, nullptr, &m_PipelineCache));
    RegisterPipelineCache(m_Device.device, m_PipelineCache);
    if (!data.empty())
        ENGINE_INFO("Pipeline cache: {} KB from '{}'", data.size() >> 10, PathToUtf8(m_PipelineCachePath));
}

void VulkanContext::SavePipelineCache() const
{
    if (m_PipelineCachePath.empty() || !m_PipelineCache)
        return;
    std::size_t size = 0;
    if (vkGetPipelineCacheData(m_Device.device, m_PipelineCache, &size, nullptr) != VK_SUCCESS || size == 0)
        return;
    std::vector<char> data(size);
    if (vkGetPipelineCacheData(m_Device.device, m_PipelineCache, &size, data.data()) != VK_SUCCESS)
        return;
    std::error_code ec;
    std::filesystem::create_directories(m_PipelineCachePath.parent_path(), ec);
    (void)WriteFileAtomic(m_PipelineCachePath, std::string_view(data.data(), size)); // best effort
}

void VulkanContext::Shutdown() noexcept
{
    if (m_PipelineCache) {
        try {
            SavePipelineCache();
        } catch (...) { // best effort
        }
        RegisterPipelineCache(m_Device.device, VK_NULL_HANDLE);
        vkDestroyPipelineCache(m_Device.device, m_PipelineCache, nullptr);
        m_PipelineCache = VK_NULL_HANDLE;
    }
    if (m_Allocator) {
        vmaDestroyAllocator(m_Allocator);
        m_Allocator = VK_NULL_HANDLE;
    }
    if (m_Device.device) {
        vkb::destroy_device(m_Device);
        m_Device = {};
    }
    if (m_Surface) {
        vkDestroySurfaceKHR(m_Instance.instance, m_Surface, nullptr);
        m_Surface = VK_NULL_HANDLE;
    }
    if (m_Instance.instance) {
        vkb::destroy_instance(m_Instance); // also destroys the debug messenger
        m_Instance = {};
    }
}

} // namespace Engine
