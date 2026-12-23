#include "GpuCulling.h"
#include "Engine/Renderer/GeometryPool.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstring>

namespace Engine {

namespace {
constexpr std::uint32_t kGroupSize     = ENGINE_CULL_GROUP_SIZE; // engine_shared.h: gpu_cull.comp's local size
constexpr std::uint32_t kStatCount     = ENGINE_CULL_STAT_COUNT;
constexpr std::uint32_t kCommandStride = sizeof(VkDrawIndexedIndirectCommand);
static_assert(kCommandStride == 20);

constexpr std::uint32_t kClusterCounts      = 2 * ENGINE_CLUSTER_CAMERA_BUCKETS; // per view, CLUSTER_COUNTS in cull_common.glsl
constexpr std::uint32_t kClusterArgsStride  = 4 * sizeof(std::uint32_t);
constexpr std::uint32_t kMaxClusterItems    = 65535;    // per pass: the guaranteed dispatch size
constexpr std::uint32_t kMaxClusterCommands = 1u << 15; // per view (640 KB)
static_assert(ENGINE_CLUSTER_CAMERA_BUCKETS == kCameraBuckets && ENGINE_CLUSTER_SHADOW_BUCKETS == kShadowBuckets);

struct CullPush { // mirrors CullPush in cull_common.glsl
    VkDeviceAddress data;
    std::uint32_t   phase;
    std::uint32_t   firstView;
};
static_assert(sizeof(CullPush) == 16);
static_assert(sizeof(GpuCullStats) == kStatCount * sizeof(std::uint32_t), "one counter per STAT_* (engine_shared.h)");
static_assert(offsetof(GpuCullStats, tested) == ENGINE_CULL_STAT_TESTED * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, frustum) == ENGINE_CULL_STAT_FRUSTUM * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, occluded) == ENGINE_CULL_STAT_OCCLUDED * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, early) == ENGINE_CULL_STAT_EARLY * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, late) == ENGINE_CULL_STAT_LATE * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, shadow) == ENGINE_CULL_STAT_SHADOW * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, commands) == ENGINE_CULL_STAT_COMMANDS * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, triangles) == ENGINE_CULL_STAT_TRIANGLES * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, lodDraws) == ENGINE_CULL_STAT_LOD * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, shadowOccluded) == ENGINE_CULL_STAT_SHADOW_OCCLUDED * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, cascadeHidden) == ENGINE_CULL_STAT_CASCADE_HIDDEN * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, clusters) == ENGINE_CULL_STAT_CLUSTERS * sizeof(std::uint32_t) &&
                  offsetof(GpuCullStats, clustersDrawn) == ENGINE_CULL_STAT_CLUSTERS_DRAWN * sizeof(std::uint32_t),
              "GpuCullStats fields in STAT_* order (engine_shared.h)");

struct HiZPush { // mirrors HiZPush in hiz.comp
    VkDeviceAddress src;
    VkDeviceAddress dst;
    glm::uvec2      srcSize;
    glm::uvec2      dstSize;
    std::uint32_t   depthSlot;
    std::uint32_t   fromDepth;
};
static_assert(sizeof(HiZPush) <= kPushConstantSize);

void Barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
             VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess)
{
    VkMemoryBarrier2 barrier{};
    barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask  = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask  = dstStage;
    barrier.dstAccessMask = dstAccess;
    VkDependencyInfo dep{};
    dep.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers    = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);
}

constexpr VkPipelineStageFlags2 kCompute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr VkAccessFlags2        kRW      = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
// Consumers of the culling output: indirect commands / counts and the visible lists (vertex shaders).
constexpr VkPipelineStageFlags2 kDrawStages = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
constexpr VkAccessFlags2        kDrawReads  = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;

// Contents are rebuilt every frame: a larger buffer replaces the old one without copying.
void Ensure(Renderer& renderer, Buffer& buffer, VkDeviceSize bytes, VkBufferUsageFlags usage, const char* name)
{
    bytes = std::max<VkDeviceSize>(bytes, 16);
    if (buffer && buffer.Size() >= bytes)
        return;
    const VkDeviceSize size = std::max(bytes, buffer ? buffer.Size() + buffer.Size() / 2 : VkDeviceSize{0});
    if (buffer)
        renderer.DeferRelease(std::move(buffer));
    buffer = Buffer(renderer.GetContext(), {.size      = size,
                                            .usage     = usage | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                            .debugName = name});
}
} // namespace

GpuCulling::GpuCulling(Renderer& renderer) : m_Renderer(renderer)
{
    const VkDevice         device = renderer.GetContext().Device();
    const VkPipelineLayout layout = renderer.GetBindless().PipelineLayout();
    m_Cull     = CreateComputePipeline(device, layout, ShaderPath("gpu_cull.comp.spv"), "GpuCull");
    m_HiZBuild = CreateComputePipeline(device, layout, ShaderPath("hiz.comp.spv"), "HiZBuild");
    m_ClusterCull = CreateComputePipeline(device, layout, ShaderPath("cluster_cull.comp.spv"), "ClusterCull");
    for (Buffer& b : m_Readback)
        b = Buffer(renderer.GetContext(), {.size      = kStatCount * sizeof(std::uint32_t),
                                           .usage     = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                           .memory    = MemoryUsage::Readback,
                                           .debugName = "CullStatsReadback"});
    m_StatsBuffer = Buffer(renderer.GetContext(), {.size      = kStatCount * sizeof(std::uint32_t),
                                                   .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                                VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                                   .debugName = "CullStats"});
}

void GpuCulling::RebuildPipelines()
{
    const VkDevice         device = m_Renderer.GetContext().Device();
    const VkPipelineLayout layout = m_Renderer.GetBindless().PipelineLayout();
    Pipeline cull = CreateComputePipeline(device, layout, ShaderPath("gpu_cull.comp.spv"), "GpuCull");
    Pipeline hiz  = CreateComputePipeline(device, layout, ShaderPath("hiz.comp.spv"), "HiZBuild");
    Pipeline clusters = CreateComputePipeline(device, layout, ShaderPath("cluster_cull.comp.spv"), "ClusterCull");
    m_Renderer.DeferRelease(std::move(m_Cull));
    m_Renderer.DeferRelease(std::move(m_HiZBuild));
    m_Renderer.DeferRelease(std::move(m_ClusterCull));
    m_Cull        = std::move(cull);
    m_HiZBuild    = std::move(hiz);
    m_ClusterCull = std::move(clusters);
}

GpuCulling::~GpuCulling()
{
    m_Renderer.DeferRelease(std::move(m_Cull));
    m_Renderer.DeferRelease(std::move(m_HiZBuild));
    m_Renderer.DeferRelease(std::move(m_ClusterCull));
    for (Buffer* b : {&m_Visible, &m_Counters, &m_Commands, &m_DrawCounts, &m_StatsBuffer, &m_HiZ[0].buffer, &m_HiZ[1].buffer,
                      &m_CascadeHiZ, &m_CascadeVisibility, &m_ClusterItems, &m_ClusterCommands, &m_ClusterCounts, &m_ClusterArgs})
        if (*b)
            m_Renderer.DeferRelease(std::move(*b));
    m_Renderer.DeferRelease(std::move(m_Readback));
}

void GpuCulling::ReadStats(std::uint32_t frameIndex)
{
    if (!std::exchange(m_ReadbackValid[frameIndex], false))
        return;
    Buffer& readback = m_Readback[frameIndex];
    readback.Invalidate(0, VK_WHOLE_SIZE);
    std::memcpy(&m_Stats, readback.Mapped(), sizeof(m_Stats)); // one counter per field, checked above
}

void GpuCulling::Dispatch(VkCommandBuffer cmd, std::uint32_t phase, std::uint32_t firstView, std::uint32_t viewCount,
                          std::uint32_t threads)
{
    const CullPush push{.data = m_CullData, .phase = phase, .firstView = firstView};
    // kMaxDrawRecords / kGroupSize = 65536 groups and the batch count is not capped: over x and y
    // (x stays within the guaranteed 65535), the view in z.
    const DispatchSize grid = DispatchGrid((std::uint64_t{threads} + kGroupSize - 1) / kGroupSize);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_Cull.Handle());
    vkCmdPushConstants(cmd, m_Renderer.GetBindless().PipelineLayout(), VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, grid.x, grid.y, viewCount);
}

void GpuCulling::PrepareClusters(const GpuScene& scene, bool enabled, std::uint32_t listEnd)
{
    // Views of local lights come last and draw whole meshes: small, cached maps gain little.
    const auto          local = [](const GpuCullView& v) { return (v.flags & kCullViewSphere) != 0; };
    const std::uint32_t views = static_cast<std::uint32_t>(std::ranges::find_if(m_Views, local) - m_Views.begin());
    const GpuScene::ClusterLoad& load = scene.Clusters();
    m_ClusterViews = enabled && load.items > 0 ? views : 0;
    for (std::uint32_t v = 0; v < m_ClusterViews; ++v)
        m_Views[v].flags |= kCullViewClusters;

    // Commands per bucket: enough for every other cluster of all draws, up to a limit (then draws that
    // no longer fit are drawn whole).
    const auto layout = [](std::span<const std::uint64_t> wanted, std::uint32_t* first, std::uint32_t* capacity) {
        std::uint64_t total = 0;
        for (const std::uint64_t w : wanted)
            total += w;
        std::uint32_t offset = 0;
        for (std::size_t b = 0; b < wanted.size(); ++b) {
            first[b]    = offset;
            capacity[b] = static_cast<std::uint32_t>(total <= kMaxClusterCommands ? wanted[b] : wanted[b] * kMaxClusterCommands / total);
            offset += capacity[b];
        }
        return offset;
    };
    std::array<std::uint32_t, ENGINE_CLUSTER_CAMERA_BUCKETS> cameraFirst{}, cameraCapacity{};
    std::array<std::uint32_t, ENGINE_CLUSTER_SHADOW_BUCKETS> shadowFirst{}, shadowCapacity{};
    const std::uint32_t perView = std::max(layout(load.cameraCommands, cameraFirst.data(), cameraCapacity.data()),
                                           layout(load.shadowCommands, shadowFirst.data(), shadowCapacity.data()));
    const auto items = static_cast<std::uint32_t>(
        m_ClusterViews == 0 ? 0 : std::min<std::uint64_t>(load.items * m_ClusterViews, kMaxClusterItems));

    constexpr VkBufferUsageFlags kIndirect = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    Ensure(m_Renderer, m_Visible, (VkDeviceSize{listEnd} + VkDeviceSize{items} * ENGINE_CLUSTER_PASSES) * 4, 0, "CullVisible");
    Ensure(m_Renderer, m_ClusterItems, VkDeviceSize{items} * ENGINE_CLUSTER_PASSES * 16, 0, "ClusterItems");
    Ensure(m_Renderer, m_ClusterCommands, VkDeviceSize{m_ClusterViews} * perView * kCommandStride, kIndirect, "ClusterCommands");
    Ensure(m_Renderer, m_ClusterCounts, VkDeviceSize{m_ViewCount} * kClusterCounts * 4, kIndirect, "ClusterCounts");
    Ensure(m_Renderer, m_ClusterArgs, VkDeviceSize{ENGINE_CLUSTER_PASSES} * kClusterArgsStride, kIndirect, "ClusterArgs");

    // The culling camera's position: where clip x, y and w are 0 (none for a parallel projection).
    const glm::dvec4 eye = glm::inverse(glm::dmat4(m_Views[kCameraEarlyView].viewProj)) * glm::dvec4(0.0, 0.0, 1.0, 0.0);
    const bool       perspective = std::abs(eye.w) > 1e-9;

    const HiZ& last = m_HiZ[m_HiZIndex];
    m_Data.clusters              = m_Renderer.Geometry().Address(GeometryKind::Clusters);
    m_Data.clusterItems          = m_ClusterItems.Address();
    m_Data.clusterCommands       = m_ClusterCommands.Address();
    m_Data.clusterCounts         = m_ClusterCounts.Address();
    m_Data.clusterArgs           = m_ClusterArgs.Address();
    m_Data.hizEarly              = HiZOrDummy(last);
    m_Data.clusterInfo           = glm::uvec4(items, listEnd, perView, 0u);
    m_Data.clusterCameraFirst    = glm::uvec4(cameraFirst[0], cameraFirst[1], cameraFirst[2], cameraFirst[3]);
    m_Data.clusterCameraCapacity = glm::uvec4(cameraCapacity[0], cameraCapacity[1], cameraCapacity[2], cameraCapacity[3]);
    m_Data.clusterShadow         = glm::uvec4(shadowFirst[0], shadowFirst[1], shadowCapacity[0], shadowCapacity[1]);
    m_Data.hizEarlyInfo          = glm::uvec4(last.size, last.levels, 0u);
    m_Data.hizEarlySize          = glm::uvec4(last.extent.width, last.extent.height, 0u, 0u);
    m_Data.hizEarlyViewProj      = last.viewProj;
    m_Data.clusterCamera         = perspective ? glm::vec4(glm::dvec3(eye) / eye.w, 1.0f) : glm::vec4(0.0f);
}

void GpuCulling::EmitCommands(VkCommandBuffer cmd, std::uint32_t firstView, std::uint32_t viewCount, std::uint32_t pass)
{
    Barrier(cmd, kCompute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, kCompute | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
            kRW | VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
    Dispatch(cmd, 2, firstView, viewCount, m_BatchCapacity);
    if (m_ClusterViews == 0)
        return;
    // Side by side with the batch commands: other buffers, the counters are atomic.
    const CullPush push{.data = m_CullData, .phase = 0, .firstView = pass};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_ClusterCull.Handle());
    vkCmdPushConstants(cmd, m_Renderer.GetBindless().PipelineLayout(), VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
    vkCmdDispatchIndirect(cmd, m_ClusterArgs.Handle(), VkDeviceSize{pass} * kClusterArgsStride);
}

void GpuCulling::CullEarly(VkCommandBuffer cmd, const GpuScene& scene, std::span<const GpuCullView> views,
                           VkExtent2D depthExtent, const GpuLodParams& lod)
{
    m_IndirectCalls = 0;
    m_ViewCount     = 0;
    m_BatchCapacity = scene.BatchCount();
    m_DrawCapacity  = scene.DrawCapacity();
    if (views.empty() || m_BatchCapacity == 0 || m_DrawCapacity == 0 || scene.LiveDraws() == 0)
        return;
    m_ViewCount = static_cast<std::uint32_t>(views.size());

    // Per view: a visible list (one slice per batch), batch counters, 4 command buckets.
    const std::uint32_t listSize = scene.VisibleCapacity();
    m_Views.assign(views.begin(), views.end());
    m_LateViews = 1;
    while (kCameraLateView + m_LateViews < m_ViewCount && (m_Views[kCameraLateView + m_LateViews].flags & kCullViewShadowOcclusion) != 0 &&
           (m_Views[kCameraLateView + m_LateViews].flags & kCullViewCascadeLate) == 0)
        ++m_LateViews;
    const auto cascadeLate = [](const GpuCullView& v) { return (v.flags & kCullViewCascadeLate) != 0; };
    m_CascadeLateFirst     = static_cast<std::uint32_t>(std::ranges::find_if(m_Views, cascadeLate) - m_Views.begin());
    m_CascadeLateCount     = static_cast<std::uint32_t>(std::ranges::count_if(m_Views, cascadeLate));
    // Every batch sits in one camera and at most one shadow bucket: a view needs batchCapacity
    // commands; bucket b of a view starts at the scene's bucket offset.
    const std::uint32_t cameraBuckets = scene.CameraBucketCount();
    const std::uint32_t shadowBuckets = scene.ShadowBucketCount();
    m_BucketStride = std::max(cameraBuckets, shadowBuckets);
    m_CameraBucketOffset.resize(cameraBuckets);
    m_CameraBucketCapacity.resize(cameraBuckets);
    m_ShadowBucketOffset.resize(shadowBuckets);
    m_ShadowBucketCapacity.resize(shadowBuckets);
    for (std::uint32_t b = 0; b < cameraBuckets; ++b) {
        m_CameraBucketOffset[b]   = scene.BucketOffset(false, b);
        m_CameraBucketCapacity[b] = scene.BucketCapacity(false, b);
    }
    for (std::uint32_t b = 0; b < shadowBuckets; ++b) {
        m_ShadowBucketOffset[b]   = scene.BucketOffset(true, b);
        m_ShadowBucketCapacity[b] = scene.BucketCapacity(true, b);
    }
    for (std::uint32_t v = 0; v < m_ViewCount; ++v) {
        m_Views[v].listBase    = v * listSize;
        m_Views[v].counterBase = v * m_BatchCapacity;
        m_Views[v].commandBase = v * m_BatchCapacity;
    }
    constexpr VkBufferUsageFlags kIndirect = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    Ensure(m_Renderer, m_Counters, VkDeviceSize{m_ViewCount} * m_BatchCapacity * 4, 0, "CullCounters");
    Ensure(m_Renderer, m_Commands, VkDeviceSize{m_ViewCount} * m_BatchCapacity * kCommandStride, kIndirect, "CullCommands");
    Ensure(m_Renderer, m_DrawCounts, VkDeviceSize{m_ViewCount} * m_BucketStride * 4, kIndirect, "CullDrawCounts");

    // One word per draw record, kept across frames (any content is valid: a stale bit only moves a
    // caster between the early and the late pass).
    const VkBuffer oldVisibility = m_CascadeVisibility ? m_CascadeVisibility.Handle() : VK_NULL_HANDLE;
    Ensure(m_Renderer, m_CascadeVisibility, VkDeviceSize{m_DrawCapacity} * 4, 0, "CullCascadeVisibility");
    const bool clearVisibility = m_CascadeVisibility.Handle() != oldVisibility;

    m_Data = {};
    PrepareClusters(scene, lod.clusters, m_ViewCount * listSize); // also the visible lists and the view flags
    const CullData        clusters    = m_Data;
    const VkDeviceAddress viewAddress = [&] {
        const TransientAllocation a = m_Renderer.AllocateTransient(m_Views.size() * sizeof(GpuCullView), 16);
        std::memcpy(a.cpu, m_Views.data(), m_Views.size() * sizeof(GpuCullView));
        return a.gpu;
    }();
    m_Data = {.views         = viewAddress,
                        .draws         = scene.DrawAddress(),
                        .instances     = scene.InstanceAddress(),
                        .submeshes     = m_Renderer.Geometry().Address(GeometryKind::Submeshes),
                        .batches       = scene.BatchAddress(),
                        .counters      = m_Counters.Address(),
                        .visible       = m_Visible.Address(),
                        .visibility    = scene.VisibilityAddress(),
                        .drawCounts    = m_DrawCounts.Address(),
                        .commands      = m_Commands.Address(),
                        .hiz           = HiZOrDummy(m_HiZ[m_HiZIndex]), // unused without levels
                        .stats         = m_StatsBuffer.Address(),
                        .drawCount     = m_DrawCapacity,
                        .batchCount    = m_BatchCapacity,
                        .batchCapacity = m_BatchCapacity,
                        .bucketStride  = m_BucketStride,
                        .hizInfo       = glm::uvec4(HiZSize(), HiZLevels(), 0u),
                        .depthSize     = glm::uvec4(depthExtent.width, depthExtent.height, 0u, 0u),
                        .lodCamera     = lod.camera,
                        .lodInfo       = glm::uvec4(lod.forced, 0u, 0u, 0u),
                        .shadowRegionMin = glm::vec4(lod.shadowRegionMin, 0.0f),
                        .shadowRegionMax = glm::vec4(lod.shadowRegionMax, 0.0f),
                        .bucketOffsets   = scene.BucketAddress(),
                        .shadowBucketBase = scene.ShadowBucketBase(),
                        .pad             = 0,
                        .cascadeHiz        = m_StatsBuffer.Address(), // set by CullCascadesLate
                        .cascadeVisibility = m_CascadeVisibility.Address(),
                        .clusters              = clusters.clusters,
                        .clusterItems          = clusters.clusterItems,
                        .clusterCommands       = clusters.clusterCommands,
                        .clusterCounts         = clusters.clusterCounts,
                        .clusterArgs           = clusters.clusterArgs,
                        .hizEarly              = clusters.hizEarly,
                        .clusterInfo           = clusters.clusterInfo,
                        .clusterCameraFirst    = clusters.clusterCameraFirst,
                        .clusterCameraCapacity = clusters.clusterCameraCapacity,
                        .clusterShadow         = clusters.clusterShadow,
                        .hizEarlyInfo          = clusters.hizEarlyInfo,
                        .hizEarlySize          = clusters.hizEarlySize,
                        .hizEarlyViewProj      = clusters.hizEarlyViewProj,
                        .clusterCamera         = clusters.clusterCamera};
    m_CullData = m_Renderer.PushTransient(m_Data, 16);

    // Earlier frames: indirect reads, vertex shader reads of the lists, culling (WAR / WAW), stats copy
    // (also of destroyed buffers whose memory a new buffer reuses: WAW with their copy writes).
    Barrier(cmd, kDrawStages | kCompute | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | kCompute, VK_ACCESS_2_TRANSFER_WRITE_BIT | kRW);
    vkCmdFillBuffer(cmd, m_Counters.Handle(), 0, VkDeviceSize{m_ViewCount} * m_BatchCapacity * 4, 0);
    vkCmdFillBuffer(cmd, m_DrawCounts.Handle(), 0, VkDeviceSize{m_ViewCount} * m_BucketStride * 4, 0);
    vkCmdFillBuffer(cmd, m_StatsBuffer.Handle(), 0, VK_WHOLE_SIZE, 0);
    vkCmdFillBuffer(cmd, m_ClusterCounts.Handle(), 0, VkDeviceSize{m_ViewCount} * kClusterCounts * 4, 0);
    constexpr std::array<std::uint32_t, 12> kNoItems{0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0}; // x: items of the pass, w: reserved
    static_assert(sizeof(kNoItems) == ENGINE_CLUSTER_PASSES * kClusterArgsStride);
    vkCmdUpdateBuffer(cmd, m_ClusterArgs.Handle(), 0, sizeof(kNoItems), kNoItems.data());
    if (clearVisibility)
        vkCmdFillBuffer(cmd, m_CascadeVisibility.Handle(), 0, VK_WHOLE_SIZE, 0);
    Barrier(cmd, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, kCompute, kRW);

    m_Renderer.GetBindless().Bind(cmd, VK_PIPELINE_BIND_POINT_COMPUTE);
    Dispatch(cmd, 0, 0, m_ViewCount, m_DrawCapacity); // every view but the late one (skipped in the shader)
    EmitCommands(cmd, 0, m_ViewCount, 0);
    Barrier(cmd, kCompute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, kDrawStages | kCompute, kDrawReads | kRW);
}

namespace {
// Level sizes from `first` (rounded up) down to 1 x 1.
std::vector<glm::uvec2> PyramidSizes(glm::uvec2 first)
{
    std::vector<glm::uvec2> sizes{first};
    while (sizes.back().x > 1 || sizes.back().y > 1)
        sizes.push_back(glm::max((sizes.back() + 1u) / 2u, glm::uvec2(1)));
    return sizes;
}

VkDeviceSize PyramidTexels(std::span<const glm::uvec2> sizes)
{
    VkDeviceSize total = 0;
    for (const glm::uvec2& s : sizes)
        total += VkDeviceSize{s.x} * s.y;
    return total;
}
} // namespace

void GpuCulling::BuildPyramid(VkCommandBuffer cmd, VkDeviceAddress dst, std::span<const glm::uvec2> sizes,
                              std::uint32_t depthSlot, glm::uvec2 depthSize, std::uint32_t footprint)
{
    VkDeviceSize offset = 0;
    for (std::size_t level = 0; level < sizes.size(); ++level) {
        const VkDeviceSize previous = level > 0 ? offset - VkDeviceSize{sizes[level - 1].x} * sizes[level - 1].y : 0;
        const HiZPush push{.src       = dst + previous * sizeof(float),
                           .dst       = dst + offset * sizeof(float),
                           .srcSize   = level == 0 ? depthSize : sizes[level - 1],
                           .dstSize   = sizes[level],
                           .depthSlot = depthSlot,
                           .fromDepth = level == 0 ? footprint : 0u};
        vkCmdPushConstants(cmd, m_Renderer.GetBindless().PipelineLayout(), VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (sizes[level].x + 7) / 8, (sizes[level].y + 7) / 8, 1);
        Barrier(cmd, kCompute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, kCompute | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        offset += VkDeviceSize{sizes[level].x} * sizes[level].y;
    }
}

void GpuCulling::BuildHiZ(VkCommandBuffer cmd, std::uint32_t depthSlot, VkExtent2D extent, bool keep)
{
    const HiZ& last = m_HiZ[m_HiZIndex];
    if (keep && last.levels > 0 && last.extent.width == extent.width && last.extent.height == extent.height)
        return;
    m_HiZIndex ^= 1u; // the late pass still reads the last one (clusters)
    HiZ& hiz = m_HiZ[m_HiZIndex];

    // Level 0 = half resolution.
    const std::vector<glm::uvec2> sizes = PyramidSizes({(extent.width + 1) / 2, (extent.height + 1) / 2});
    Ensure(m_Renderer, hiz.buffer, PyramidTexels(sizes) * sizeof(float), 0, "HiZ");
    hiz.size   = sizes.front();
    hiz.levels = static_cast<std::uint32_t>(sizes.size());
    hiz.extent = extent;
    if (m_ViewCount > 0) // else nothing was culled; any camera is valid, the test only becomes useless
        hiz.viewProj = m_Views[kCameraEarlyView].viewProj;

    // Earlier frames' late culling (compute) and the Hi-Z debug view (fragment) read it (WAR).
    Barrier(cmd, kCompute | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_NONE, kCompute,
            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    m_Renderer.GetBindless().Bind(cmd, VK_PIPELINE_BIND_POINT_COMPUTE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_HiZBuild.Handle());
    BuildPyramid(cmd, hiz.buffer.Address(), sizes, depthSlot, {extent.width, extent.height}, 1);
}

void GpuCulling::CullCascadesLate(VkCommandBuffer cmd, std::span<const std::uint32_t> depthSlots, std::uint32_t mask,
                                  std::uint32_t resolution)
{
    if (m_ViewCount == 0 || m_CascadeLateCount == 0)
        return;
    // Level 0 = quarter resolution: a full pyramid of four 4096 cascades would take 90 MB.
    const std::vector<glm::uvec2> sizes  = PyramidSizes(glm::uvec2((resolution + 3) / 4));
    const VkDeviceSize            stride = PyramidTexels(sizes);
    Ensure(m_Renderer, m_CascadeHiZ, stride * depthSlots.size() * sizeof(float), 0, "CascadeHiZ");

    // Earlier culling (this frame's stats and visibility, last frame's Hi-Z reads).
    Barrier(cmd, kCompute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, kCompute, kRW);
    m_Renderer.GetBindless().Bind(cmd, VK_PIPELINE_BIND_POINT_COMPUTE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_HiZBuild.Handle());
    for (std::uint32_t c = 0; c < depthSlots.size(); ++c)
        if ((mask & (1u << c)) != 0)
            BuildPyramid(cmd, m_CascadeHiZ.Address() + stride * c * sizeof(float), sizes, depthSlots[c],
                         glm::uvec2(resolution), 2);

    m_Data.hiz            = HiZOrDummy(m_HiZ[m_HiZIndex]);
    m_Data.hizInfo        = glm::uvec4(HiZSize(), HiZLevels(), 0u);
    m_Data.cascadeHiz     = m_CascadeHiZ.Address();
    m_Data.cascadeHizInfo = glm::uvec4(sizes.front(), static_cast<std::uint32_t>(sizes.size()), static_cast<std::uint32_t>(stride));
    m_Data.cascadeSize    = glm::uvec4(resolution, resolution, 0u, 0u);
    m_CullData            = m_Renderer.PushTransient(m_Data, 16);
    Dispatch(cmd, 3, m_CascadeLateFirst, m_CascadeLateCount, m_DrawCapacity);
    EmitCommands(cmd, m_CascadeLateFirst, m_CascadeLateCount, 2);
    Barrier(cmd, kCompute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, kDrawStages, kDrawReads);
}

void GpuCulling::CullLate(VkCommandBuffer cmd)
{
    if (m_ViewCount <= kCameraLateView)
        return;
    // The Hi-Z may have been (re)created since CullEarly: fresh CullData with its address and size.
    m_Data.hiz     = HiZOrDummy(m_HiZ[m_HiZIndex]);
    m_Data.hizInfo = glm::uvec4(HiZSize(), HiZLevels(), 0u);
    m_CullData     = m_Renderer.PushTransient(m_Data, 16);
    m_Renderer.GetBindless().Bind(cmd, VK_PIPELINE_BIND_POINT_COMPUTE);
    Dispatch(cmd, 1, kCameraLateView, m_LateViews, m_DrawCapacity);
    EmitCommands(cmd, kCameraLateView, m_LateViews, 1);
    Barrier(cmd, kCompute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, kDrawStages, kDrawReads);
}

void GpuCulling::CopyStats(VkCommandBuffer cmd, std::uint32_t frameIndex)
{
    if (m_ViewCount == 0)
        return;
    // + WAW with the copy into this readback buffer kFramesInFlight frames ago (its host read was
    // fenced, but sync validation only follows device-side dependencies).
    Barrier(cmd, kCompute | VK_PIPELINE_STAGE_2_COPY_BIT,
            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
            VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const VkBufferCopy region{0, 0, kStatCount * sizeof(std::uint32_t)};
    vkCmdCopyBuffer(cmd, m_StatsBuffer.Handle(), m_Readback[frameIndex].Handle(), 1, &region);
    Barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
            VK_ACCESS_2_HOST_READ_BIT);
    m_ReadbackValid[frameIndex] = true;
}

void GpuCulling::RecordDraw(VkCommandBuffer cmd, std::uint32_t view, bool shadow, std::uint32_t bucket)
{
    const GpuCullView&  v        = m_Views[view];
    const std::uint32_t offset   = shadow ? m_ShadowBucketOffset[bucket] : m_CameraBucketOffset[bucket];
    const std::uint32_t capacity = shadow ? m_ShadowBucketCapacity[bucket] : m_CameraBucketCapacity[bucket];
    vkCmdDrawIndexedIndirectCount(cmd, m_Commands.Handle(), VkDeviceSize{v.commandBase + offset} * kCommandStride,
                                  m_DrawCounts.Handle(), (VkDeviceSize{view} * m_BucketStride + bucket) * 4, capacity,
                                  kCommandStride);
    ++m_IndirectCalls;

    // Clusters of the same bucket.
    if (view >= m_ClusterViews || bucket >= (shadow ? kShadowBuckets : kCameraBuckets))
        return;
    const auto          b            = static_cast<glm::length_t>(bucket);
    const std::uint32_t clusterFirst = shadow ? m_Data.clusterShadow[b] : m_Data.clusterCameraFirst[b];
    const std::uint32_t clusterMax   = shadow ? m_Data.clusterShadow[b + 2] : m_Data.clusterCameraCapacity[b];
    if (clusterMax == 0)
        return;
    vkCmdDrawIndexedIndirectCount(cmd, m_ClusterCommands.Handle(),
                                  (VkDeviceSize{view} * m_Data.clusterInfo.z + clusterFirst) * kCommandStride,
                                  m_ClusterCounts.Handle(), (VkDeviceSize{view} * kClusterCounts + bucket) * 4, clusterMax,
                                  kCommandStride);
    ++m_IndirectCalls;
}

} // namespace Engine
