#pragma once
// Bounced light on the GPU (Gi.h): the scene for the probes' rays, the probes, baking. Engine-private.
#include "Engine/Assets/AssetHandle.h"
#include "Engine/Core/ThreadPool.h"
#include "Engine/Renderer/Gi.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Renderer/Vulkan/Buffer.h"
#include "Engine/Renderer/Vulkan/Image.h"
#include "Engine/Renderer/Vulkan/Pipeline.h"
#include "Engine/Renderer/Vulkan/Upload.h"
#include "GiBvh.h"
#include "MaterialPipelineCache.h"
#include "TerrainRenderer.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Engine {

class AssetManager;
class GpuScene;
class Renderer;
class Scene;
class SpatialIndex;

// A VkAccelerationStructureKHR with its memory.
class AccelerationStructure {
public:
    AccelerationStructure() = default;
    AccelerationStructure(const VulkanContext& ctx, VkAccelerationStructureTypeKHR type, VkDeviceSize size, const char* name);
    ~AccelerationStructure() { Release(); }
    AccelerationStructure(AccelerationStructure&& o) noexcept
        : m_Buffer(std::move(o.m_Buffer)), m_Device(o.m_Device), m_Handle(std::exchange(o.m_Handle, VK_NULL_HANDLE)), m_Address(o.m_Address)
    {
    }
    AccelerationStructure& operator=(AccelerationStructure&& o) noexcept
    {
        if (this != &o) {
            Release();
            m_Buffer  = std::move(o.m_Buffer);
            m_Device  = o.m_Device;
            m_Handle  = std::exchange(o.m_Handle, VK_NULL_HANDLE);
            m_Address = o.m_Address;
        }
        return *this;
    }
    [[nodiscard]] VkAccelerationStructureKHR Handle() const { return m_Handle; }
    [[nodiscard]] VkDeviceAddress            Address() const { return m_Address; }
    [[nodiscard]] VkDeviceSize               Size() const { return m_Buffer.Size(); }
    explicit operator bool() const { return m_Handle != VK_NULL_HANDLE; }

private:
    void Release() noexcept;
    Buffer                     m_Buffer;
    VkDevice                   m_Device  = VK_NULL_HANDLE;
    VkAccelerationStructureKHR m_Handle  = VK_NULL_HANDLE;
    VkDeviceAddress            m_Address = 0;
};

class GiRenderer {
public:
    explicit GiRenderer(Renderer& renderer);
    ~GiRenderer();

    GiRenderer(const GiRenderer&)            = delete;
    GiRenderer& operator=(const GiRenderer&) = delete;

    void RebuildPipelines(); // shader hot reload

    struct Input {
        VkCommandBuffer           cmd = VK_NULL_HANDLE;
        const Scene&              scene;
        const SpatialIndex&       spatial;
        const GpuScene&           gpuScene;
        const AssetManager&       assets;
        const TerrainRenderer&    terrain;
        GiSettings                settings;
        glm::vec3                 camera{0.0f};
        SkySettings               sky;
        float                     skyStrength = 1.0f;
        std::span<const GpuLight> lights; // the most important ones, in any place
    };
    // Before the frame's uniforms are built: where the probes are, which ones get rays. Returns whether
    // surfaces may read probes; Volume() is this frame's GiVolume either way.
    bool                          Prepare(const Input& input);
    [[nodiscard]] VkDeviceAddress Volume() const { return m_VolumeAddress; }
    // The rays, outside of rendering. materialFrame(view): uniforms for shading.glsl's view 1 or 3.
    void Update(VkCommandBuffer cmd, VkDeviceAddress frame, const std::function<VkDeviceAddress(std::uint32_t)>& materialFrame);

    void SetBaked(std::shared_ptr<const BakedGi> baked);
    [[nodiscard]] bool HasBaked() const { return m_Baked != nullptr; }

    void                                 StartBake(float spacing);
    void                                 CancelBake();
    [[nodiscard]] bool                   Baking() const { return m_Bake != nullptr; }
    [[nodiscard]] float                  BakeProgress() const;
    [[nodiscard]] std::optional<BakedGi> TakeBake() { return std::exchange(m_BakeResult, std::nullopt); }
    [[nodiscard]] const std::string&     BakeError() const { return m_BakeError; }

    [[nodiscard]] const GiStats& LastStats() const { return m_Stats; }

private:
    struct Grid {
        Buffer        probes;
        glm::vec3     origin{0.0f};
        float         spacing = 1.0f;
        glm::ivec3    anchor{0};
        glm::ivec3    dims{0};
        bool          clear = false; // the buffer holds nothing yet
        [[nodiscard]] std::uint32_t Count() const { return static_cast<std::uint32_t>(dims.x * dims.y * dims.z); }
        float         longest = 0.0f; // 0: from the spacing
        [[nodiscard]] float         Longest() const { return longest > 0.0f ? longest : spacing * 3.0f; }
    };
    struct MeshKey {
        ModelHandle   model;     // or
        std::string   terrain{}; // the file
        std::uint64_t revision = 0;
        std::uint32_t mesh = 0, submesh = 0, lod = 0;
        [[nodiscard]] bool operator<(const MeshKey& o) const
        {
            return std::tie(model.index, model.generation, terrain, revision, mesh, submesh, lod) <
                   std::tie(o.model.index, o.model.generation, o.terrain, o.revision, o.mesh, o.submesh, o.lod);
        }
    };
    struct Mesh {
        enum class State : std::uint8_t { Building, Uploading, Ready, Empty };
        State                      state = State::Building;
        std::uint64_t              id    = 0;
        Buffer                     data; // nodes, then triangles
        UploadTicket               ticket{};
        std::uint32_t              nodes = 0, triangles = 0;
        Aabb                       bounds;
        AccelerationStructure      acceleration;
        std::uint64_t              lastUsed = 0;
    };
    struct Built {
        std::uint64_t           id = 0;
        std::vector<GiNode>     nodes;
        std::vector<GiTriangle> triangles;
    };
    struct Finished { // shared with the jobs: they may outlive a mesh nobody wants any more
        std::mutex         mutex;
        std::atomic<bool>  stop{false};
        std::vector<Built> meshes;
    };
    struct Instance { // one submesh in the world
        glm::mat4     world{1.0f};
        Mesh*         mesh     = nullptr;
        std::uint32_t material = 0;
        std::uint32_t card     = ~0u; // custom material: place in m_Cards
        std::uint32_t flags    = 0;
        std::uint32_t layers   = ~0u; // terrain: index into m_TerrainLayers
    };
    struct Bake {
        float         spacing = 1.0f;
        Grid          grid;
        bool          started = false;
        std::uint32_t pass = 0, next = 0;
        Buffer        readback;
        std::uint32_t wait = 0; // frames until the copy has arrived
        std::uint32_t idle = 0; // frames without anything to do yet
    };

    [[nodiscard]] bool RayTracing() const { return m_Method == GiMethod::RayTracing; }
    void WatchLights(const Input& input);
    void PlaceLiveGrid(const GiSettings& settings, const glm::vec3& camera);
    void ReleaseGrid(Grid& grid);
    void CreateGrid(Grid& grid, const char* name);
    void TakeBuiltMeshes();
    [[nodiscard]] Mesh& Request(const MeshKey& key, const std::function<std::vector<GiTriangle>()>& triangles);
    void GatherScene(const Input& input);
    void UploadScene(VkCommandBuffer cmd);
    void BuildBottomLevels(VkCommandBuffer cmd);
    void BuildTopLevel(VkCommandBuffer cmd, VkDeviceAddress records);
    void ReleaseUnusedMeshes();
    [[nodiscard]] bool EnsurePipelines();
    void ReleaseScene();
    void ChooseProbes(std::uint32_t budget);
    void DrawCards(VkCommandBuffer cmd, const std::function<VkDeviceAddress(std::uint32_t)>& materialFrame);
    void Trace(VkCommandBuffer cmd, VkDeviceAddress frame, Grid& grid, std::span<const std::uint32_t> slots, float minBlend,
               float maxUpdates);
    void UpdateBake(VkCommandBuffer cmd, VkDeviceAddress frame);
    void FinishBake();
    [[nodiscard]] VkDeviceAddress PushVolume(const Grid* grid, float intensity);

    Renderer&             m_Renderer;
    Pipeline              m_Trace, m_TraceRt, m_Blend; // made on first use
    bool                  m_PipelinesFailed = false;
    MaterialPipelineCache m_CardPipelines;
    std::uint64_t         m_Frame  = 0;
    GiMethod              m_Method = GiMethod::Off; // what runs this frame
    GiStats               m_Stats;
    VkDeviceAddress       m_VolumeAddress = 0;

    // Live probes
    Grid                       m_Live;
    std::vector<std::uint32_t> m_Cells;      // per slot: key of the cell its probe was last updated for
    std::vector<std::uint32_t> m_Fresh;      // slots with a new cell, the farthest first
    std::vector<std::uint32_t> m_Chosen;     // slots of this frame
    std::uint64_t              m_Cursor  = 0;
    std::uint32_t              m_Quick   = 0; // frames in which old light counts little (the lights changed)
    glm::vec3                  m_LastSunDirection{0.0f}, m_LastSun{0.0f};
    float                      m_LastSky = 0.0f, m_LastLamps = 0.0f;
    std::uint32_t              m_Seed    = 1;
    float                      m_TraceDistance = 100.0f;
    float                      m_Intensity     = 1.0f;
    std::uint32_t              m_BakeBudget    = 1024;
    Buffer                     m_Rays;

    // The scene for the rays
    std::map<MeshKey, std::unique_ptr<Mesh>> m_Meshes;
    std::uint64_t                            m_NextMesh = 1;
    VkDeviceSize                             m_ScratchAlignment = 256;
    std::vector<Instance>                    m_Instances;
    std::vector<std::array<GpuTerrainLayer, 8>> m_TerrainLayers;
    std::vector<GpuLight>                    m_Lights;
    Aabb                                     m_Region;        // what was gathered
    Aabb                                     m_SceneBounds;   // of m_Instances
    std::uint64_t                            m_DrawVersion = 0, m_TerrainKey = 0;
    bool                                     m_SceneDirty = true, m_SceneReady = false, m_FullDetail = false, m_OnlyStatic = false;
    // Written by the CPU, copied into memory of the graphics card. One more than frames in flight:
    // the one written next is used by no frame any more.
    std::array<Buffer, kFramesInFlight + 1>  m_SceneStaging;
    std::uint32_t                            m_StagingIndex = 0;
    Buffer                                   m_SceneBuffer; // instances, tree, terrain layers, ray tracing records
    VkDeviceSize                             m_TreeOffset = 0;
    std::uint32_t                            m_InstanceCount = 0;
    AccelerationStructure                    m_Top;
    Buffer                                   m_TopScratch;

    // Average colors of custom materials
    struct Card { // place in m_Cards = cell
        std::uint32_t                          draw = 0;
        std::shared_ptr<const MaterialShaders> shaders;
        bool                                   operator==(const Card&) const = default;
    };
    Image                                    m_CardImage;
    std::uint32_t                            m_CardSlot  = 0;
    std::vector<Card>                        m_Cards;
    std::uint64_t                            m_CardsAt = 0; // frame they were drawn in

    std::shared_ptr<const BakedGi> m_Baked;
    Grid                           m_BakedGrid;
    std::vector<std::byte>         m_BakedUpload; // waits for Update
    std::unique_ptr<Bake>          m_Bake;
    std::optional<BakedGi>         m_BakeResult;
    std::string                    m_BakeError;

    std::shared_ptr<Finished> m_Finished = std::make_shared<Finished>();
    std::unique_ptr<ThreadPool> m_Workers; // on first use; last: joined before the rest goes
};

} // namespace Engine
