#pragma once
#include "GpuScene.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/Vulkan/Buffer.h"
#include "Engine/Renderer/Vulkan/Pipeline.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Engine {

// Mirrors CullView in cull_common.glsl.
struct GpuCullView {
    glm::mat4                viewProj{1.0f};
    std::array<glm::vec4, 6> planes{}; // dot(xyz, p) + w >= 0 inside
    glm::vec4                sphere{0.0f};
    std::uint32_t            listBase    = 0;
    std::uint32_t            counterBase = 0;
    std::uint32_t            commandBase = 0;
    std::uint32_t            flags       = 0;
};
static_assert(sizeof(GpuCullView) == 192);

inline constexpr std::uint32_t kCullViewShadow      = ENGINE_CULL_VIEW_SHADOW; // engine_shared.h
inline constexpr std::uint32_t kCullViewCameraEarly = ENGINE_CULL_VIEW_CAMERA_EARLY;
inline constexpr std::uint32_t kCullViewCameraLate  = ENGINE_CULL_VIEW_CAMERA_LATE;
inline constexpr std::uint32_t kCullViewOcclusion   = ENGINE_CULL_VIEW_OCCLUSION;
inline constexpr std::uint32_t kCullViewSphere      = ENGINE_CULL_VIEW_SPHERE;
// Sun cascade culled after the Hi-Z: sphere = (light direction, extrusion length). Must follow the
// camera late view directly (views 2, 3, ...).
inline constexpr std::uint32_t kCullViewShadowOcclusion = ENGINE_CULL_VIEW_SHADOW_OCCLUSION;
// Sun cascade culled in two phases from the light: one early view (casters visible last time) and one
// late view (the rest against the Hi-Z of the early pass) per cascade; flags | CascadeFlag(index).
inline constexpr std::uint32_t kCullViewCascadeEarly = ENGINE_CULL_VIEW_CASCADE_EARLY;
inline constexpr std::uint32_t kCullViewCascadeLate  = ENGINE_CULL_VIEW_CASCADE_LATE;
// Set by CullEarly: draws of large meshes are culled per cluster in this view.
inline constexpr std::uint32_t kCullViewClusters     = ENGINE_CULL_VIEW_CLUSTERS;
[[nodiscard]] constexpr std::uint32_t CascadeFlag(std::uint32_t cascade) { return cascade << ENGINE_CULL_VIEW_CASCADE_SHIFT; }

// View slots of a frame: camera early + late first, then the shadow views.
inline constexpr std::uint32_t kCameraEarlyView = 0;
inline constexpr std::uint32_t kCameraLateView  = 1;

// Counters of one frame, read back kFramesInFlight frames later (field order: ENGINE_CULL_STAT_*,
// engine_shared.h).
struct GpuCullStats {
    std::uint32_t tested    = 0; // camera: draw records (instance x submesh) tested
    std::uint32_t frustum   = 0; // camera: outside the frustum
    std::uint32_t occluded  = 0; // camera: behind the Hi-Z
    std::uint32_t early     = 0; // camera: drawn by the early pass (visible last frame)
    std::uint32_t late      = 0; // camera: newly visible, drawn by the late pass
    std::uint32_t shadow    = 0; // shadow views: draws emitted
    std::uint32_t commands  = 0; // indirect commands, all views
    std::uint32_t triangles = 0; // camera
    std::uint32_t lodDraws  = 0; // camera: draws with a LOD > 0
    std::uint32_t shadowOccluded = 0; // cascades: casters skipped, their shadow is behind the camera Hi-Z
    std::uint32_t cascadeHidden  = 0; // cascades: casters skipped, behind other casters seen from the light
    std::uint32_t clusters       = 0; // camera: clusters tested
    std::uint32_t clustersDrawn  = 0; // camera: clusters drawn
};

// Per-frame culling parameters.
struct GpuLodParams {
    glm::vec4     camera{0.0f}; // LOD: xyz camera position, w: pixels per unit of error at distance 1 / threshold (0: off)
    std::uint32_t forced = 0;   // forced LOD + 1 (debug), 0: by distance
    // kCullViewShadowOcclusion: world box of the camera frustum up to the shadow distance (only
    // receivers there sample the cascades).
    glm::vec3 shadowRegionMin{0.0f};
    glm::vec3 shadowRegionMax{0.0f};
    bool      clusters = true; // cluster culling of the camera and the sun cascades
};

// GPU-driven culling of a GpuScene: per-view visible lists, instance batching and indirect
// commands (vkCmdDrawIndexedIndirectCount per bucket), two-phase Hi-Z occlusion for the camera.
// All buffers are shared by the frames in flight (ordered by barriers). Main thread only.
class GpuCulling {
public:
    explicit GpuCulling(Renderer& renderer);
    ~GpuCulling();

    GpuCulling(const GpuCulling&)            = delete;
    GpuCulling& operator=(const GpuCulling&) = delete;

    void RebuildPipelines(); // shader hot reload

    // Frame start (after this slot's fence): counters of the frame that last used the slot.
    void ReadStats(std::uint32_t frameIndex);
    [[nodiscard]] const GpuCullStats& Stats() const { return m_Stats; }

    // views[0] = camera early, views[1] = camera late (only culled by CullLate), then shadow views.
    // Culls every view but the late one and builds their commands. The scene must be uploaded.
    void CullEarly(VkCommandBuffer cmd, const GpuScene& scene, std::span<const GpuCullView> views,
                   VkExtent2D depthExtent, const GpuLodParams& lod);
    // Hi-Z pyramid of the depth target (bindless slot, DEPTH_READ_ONLY_OPTIMAL). Kept (not
    // rebuilt) while `keep` is set: frozen culling.
    void BuildHiZ(VkCommandBuffer cmd, std::uint32_t depthSlot, VkExtent2D extent, bool keep);
    void CullLate(VkCommandBuffer cmd);
    // Two-phase cascades: Hi-Z pyramids of the early passes (bindless slot per cascade in `mask`,
    // SHADER_READ_ONLY_OPTIMAL), then the late cascade views (consecutive in CullEarly's views).
    void CullCascadesLate(VkCommandBuffer cmd, std::span<const std::uint32_t> depthSlots, std::uint32_t mask,
                          std::uint32_t resolution);
    void CopyStats(VkCommandBuffer cmd, std::uint32_t frameIndex);

    // One indirect multi-draw per non-empty bucket of the view (camera or shadow buckets of the
    // GpuScene layout); setBucket(bucket) binds state before each and returns false to skip it.
    template <class F>
    void Draw(VkCommandBuffer cmd, std::uint32_t view, bool shadow, F&& setBucket);

    [[nodiscard]] VkDeviceAddress VisibleAddress() const { return m_Visible.Address(); }
    [[nodiscard]] bool            Active() const { return m_ViewCount > 0; } // culled this frame
    [[nodiscard]] std::uint32_t   IndirectCalls() const { return m_IndirectCalls; }
    // Hi-Z (debug view, frame uniforms): level 0 size, level count (0: none yet).
    [[nodiscard]] VkDeviceAddress HiZAddress() const { return m_HiZ[m_HiZIndex].buffer ? m_HiZ[m_HiZIndex].buffer.Address() : 0; }
    [[nodiscard]] glm::uvec2      HiZSize() const { return m_HiZ[m_HiZIndex].size; }
    [[nodiscard]] std::uint32_t   HiZLevels() const { return m_HiZ[m_HiZIndex].levels; }

private:
    struct CullData { // mirrors CullData in gpu_cull.comp
        VkDeviceAddress views = 0, draws = 0, instances = 0, submeshes = 0, batches = 0, counters = 0, visible = 0,
                        visibility = 0, drawCounts = 0, commands = 0, hiz = 0, stats = 0;
        std::uint32_t drawCount = 0, batchCount = 0, batchCapacity = 0, bucketStride = 0;
        glm::uvec4    hizInfo{0};
        glm::uvec4    depthSize{0};
        glm::vec4     lodCamera{0.0f};
        glm::uvec4    lodInfo{0};
        glm::vec4     shadowRegionMin{0.0f};
        glm::vec4     shadowRegionMax{0.0f};
        VkDeviceAddress bucketOffsets = 0;
        std::uint32_t   shadowBucketBase = 0, pad = 0;
        VkDeviceAddress cascadeHiz = 0, cascadeVisibility = 0;
        glm::uvec4      cascadeHizInfo{0};
        glm::uvec4      cascadeSize{0};
        VkDeviceAddress clusters = 0, clusterItems = 0, clusterCommands = 0, clusterCounts = 0, clusterArgs = 0, hizEarly = 0;
        glm::uvec4      clusterInfo{0};
        glm::uvec4      clusterCameraFirst{0};
        glm::uvec4      clusterCameraCapacity{0};
        glm::uvec4      clusterShadow{0};
        glm::uvec4      hizEarlyInfo{0};
        glm::uvec4      hizEarlySize{0};
        glm::mat4       hizEarlyViewProj{1.0f};
        glm::vec4       clusterCamera{0.0f};
    };
    static_assert(sizeof(CullData) == 496);

    // A camera Hi-Z pyramid. Two take turns: the early pass tests clusters against the last one while
    // this frame's is not built yet, and the late pass repeats that test.
    struct HiZ {
        Buffer        buffer;
        glm::uvec2    size{0}; // level 0
        std::uint32_t levels = 0;
        VkExtent2D    extent{}; // depth target
        glm::mat4     viewProj{1.0f};
    };

    // Buffer ranges for the clusters of this frame (sets the kCullViewClusters flags).
    void PrepareClusters(const GpuScene& scene, bool enabled, std::uint32_t listEnd);
    // Commands of the draws a culling phase emitted: batches, then the cluster items of `pass`.
    void EmitCommands(VkCommandBuffer cmd, std::uint32_t firstView, std::uint32_t viewCount, std::uint32_t pass);
    [[nodiscard]] VkDeviceAddress HiZOrDummy(const HiZ& hiz) const { return hiz.buffer ? hiz.buffer.Address() : m_StatsBuffer.Address(); }

    // Records one pyramid: level 0 from the depth texture (`footprint` 1: 2 x 2, 2: 4 x 4 pixels per
    // texel), then halved down to 1 x 1.
    void BuildPyramid(VkCommandBuffer cmd, VkDeviceAddress dst, std::span<const glm::uvec2> sizes, std::uint32_t depthSlot,
                      glm::uvec2 depthSize, std::uint32_t footprint);

    void RecordDraw(VkCommandBuffer cmd, std::uint32_t view, bool shadow, std::uint32_t bucket);
    void Dispatch(VkCommandBuffer cmd, std::uint32_t phase, std::uint32_t firstView, std::uint32_t viewCount,
                  std::uint32_t threads);

    Renderer& m_Renderer;
    Pipeline  m_Cull, m_HiZBuild, m_ClusterCull;

    Buffer m_Visible, m_Counters, m_Commands, m_DrawCounts, m_StatsBuffer, m_CascadeHiZ, m_CascadeVisibility;
    Buffer m_ClusterItems, m_ClusterCommands, m_ClusterCounts, m_ClusterArgs;
    std::array<HiZ, 2> m_HiZ;
    std::uint32_t      m_HiZIndex = 0; // the newest
    std::array<Buffer, kFramesInFlight> m_Readback;
    std::array<bool, kFramesInFlight>   m_ReadbackValid{};
    GpuCullStats                        m_Stats;

    // This frame
    CullData                   m_Data;
    VkDeviceAddress            m_CullData = 0;
    std::vector<GpuCullView>   m_Views;
    std::uint32_t              m_ViewCount     = 0;
    std::uint32_t              m_LateViews     = 1; // camera late + following kCullViewShadowOcclusion views
    std::uint32_t              m_CascadeLateFirst = 0; // kCullViewCascadeLate views
    std::uint32_t              m_CascadeLateCount = 0;
    std::uint32_t              m_BatchCapacity = 0;
    std::uint32_t              m_DrawCapacity  = 0;
    std::uint32_t              m_IndirectCalls = 0;
    std::uint32_t              m_BucketStride  = 0;
    std::vector<std::uint32_t> m_CameraBucketOffset, m_CameraBucketCapacity; // this frame's layout
    std::vector<std::uint32_t> m_ShadowBucketOffset, m_ShadowBucketCapacity;
    std::uint32_t              m_ClusterViews = 0; // views [0, n) with cluster commands (0: no clusters)
};

template <class F>
void GpuCulling::Draw(VkCommandBuffer cmd, std::uint32_t view, bool shadow, F&& setBucket)
{
    if (view >= m_ViewCount || m_BatchCapacity == 0)
        return;
    const std::vector<std::uint32_t>& capacity = shadow ? m_ShadowBucketCapacity : m_CameraBucketCapacity;
    for (std::uint32_t bucket = 0; bucket < capacity.size(); ++bucket) {
        if (capacity[bucket] == 0 || (!shadow && bucket == kCameraBucketBlend))
            continue;
        if (setBucket(bucket))
            RecordDraw(cmd, view, shadow, bucket);
    }
}

} // namespace Engine
