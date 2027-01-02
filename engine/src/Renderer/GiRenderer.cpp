#include "GiRenderer.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Assets/Model.h"
#include "Engine/Core/Log.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/Vulkan/Bindless.h"
#include "Engine/Renderer/Vulkan/VkUtils.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SpatialIndex.h"
#include "Engine/Terrain/TerrainData.h"
#include "GpuScene.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <exception>
#include <format>
#include <limits>

namespace Engine {

namespace {

constexpr std::uint32_t kRays           = ENGINE_GI_RAYS;
constexpr std::uint64_t kKeepMeshes     = 120;     // frames a ray tree stays without use
constexpr std::uint32_t kPrepareBudget  = 400'000; // triangles handed to the worker per frame
constexpr std::uint32_t kCardImage      = 256;     // texels per side, 4 x 2 per material
constexpr std::uint32_t kMaxCards       = (kCardImage / 4) * (kCardImage / 2);
constexpr std::uint64_t kCardRefresh    = 30; // frames: parameters and time go on
constexpr VkFormat      kCardFormat     = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr std::uint32_t kBakeSettle     = 32; // passes until light has bounced often enough; then an average starts
constexpr std::uint32_t kBakePasses     = 128;
constexpr std::uint32_t kTerrainQuads   = 128; // per side
constexpr float         kBakeRays       = 2000.0f; // meters

struct Probe { // mirrors GiProbe in gi_common.glsl
    glm::vec4                         l0{0.0f}, lx{0.0f}, ly{0.0f}, lz{0.0f};
    std::array<std::uint32_t, kRays>  distances{};
};
static_assert(sizeof(Probe) == 320 && ENGINE_GI_DISTANCE_MAP * ENGINE_GI_DISTANCE_MAP == ENGINE_GI_RAYS);

struct GpuVolume { // mirrors GiVolume
    glm::vec4       origin{0.0f};
    glm::ivec4      anchor{0};
    glm::ivec4      dims{1};
    glm::vec4       params{0.0f};
    VkDeviceAddress probes = 0;
    std::uint64_t   pad    = 0;
};
static_assert(sizeof(GpuVolume) == 80);

struct GpuGiInstance { // mirrors GiInstance in gi_trace.glsl
    glm::vec4       toObject[3];
    VkDeviceAddress nodes = 0, triangles = 0, layers = 0;
    std::uint32_t   material = 0, card = ~0u, flags = 0;
    std::uint32_t   pad[3]{};
};
static_assert(sizeof(GpuGiInstance) == 96);

struct GpuGiScene { // mirrors GiScene
    VkDeviceAddress instances = 0, tree = 0, accelerationStructure = 0, lights = 0;
    std::uint32_t   lightCount = 0, instanceCount = 0, cards = 0, cardsPerRow = 0;
};
static_assert(sizeof(GpuGiScene) == 48);

struct TracePush {
    VkDeviceAddress frame, volume, scene, rays, slots;
    std::uint32_t   probeCount, seed;
    float           maxDistance;
};
struct BlendPush {
    VkDeviceAddress volume, rays, slots;
    std::uint32_t   probeCount, seed;
    float           minBlend, maxUpdates;
};
struct CardPush {
    VkDeviceAddress frame, cards;
    std::uint32_t   offset, size;
};

std::uint32_t CellKey(const glm::ivec3& cell)
{
    const glm::uvec3 c = glm::uvec3(cell) & 1023u;
    return 0x80000000u | c.x | (c.y << 10) | (c.z << 20);
}

glm::ivec3 Wrap(const glm::ivec3& v, const glm::ivec3& d) { return ((v % d) + d) % d; }

// The cell a slot of the wrapped grid stands for (GiCellOf).
glm::ivec3 CellOf(std::uint32_t slot, const glm::ivec3& anchor, const glm::ivec3& d)
{
    const auto       s = static_cast<int>(slot);
    const glm::ivec3 m{s % d.x, (s / d.x) % d.y, s / (d.x * d.y)};
    return anchor + (m - Wrap(anchor, d) + d) % d;
}

void Barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
             VkAccessFlags2 dstAccess)
{
    VkMemoryBarrier2 barrier{};
    barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask  = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask  = dstStage;
    barrier.dstAccessMask = dstAccess;
    VkDependencyInfo info{};
    info.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    info.memoryBarrierCount = 1;
    info.pMemoryBarriers    = &barrier;
    vkCmdPipelineBarrier2(cmd, &info);
}

constexpr VkAccessFlags2 kShaderRead  = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
constexpr VkAccessFlags2 kShaderWrite = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;

[[nodiscard]] bool Overlap(const Aabb& a, const Aabb& b)
{
    return glm::all(glm::lessThanEqual(a.min, b.max)) && glm::all(glm::greaterThanEqual(a.max, b.min));
}

// Ground as a grid of at most kTerrainQuads per side; corner weights of the layers in 4 bits each.
std::vector<GiTriangle> TerrainTriangles(const TerrainData& data)
{
    std::vector<GiTriangle> out;
    if (data.resolution < 2 || data.heights.size() < std::size_t{data.resolution} * data.resolution)
        return out;
    const std::uint32_t quads = std::min(kTerrainQuads, data.resolution - 1);
    const std::size_t   layers = std::min<std::size_t>(data.layers.size(), 8);
    const auto sample = [&](std::uint32_t i, std::uint32_t samples) {
        return static_cast<std::uint32_t>(std::uint64_t{i} * (samples - 1) / quads);
    };
    const auto corner = [&](std::uint32_t x, std::uint32_t z) {
        const std::uint32_t sx = sample(x, data.resolution), sz = sample(z, data.resolution);
        return glm::vec3(static_cast<float>(sx) * data.CellSize(), data.HeightAtSample(sx, sz), static_cast<float>(sz) * data.CellSize());
    };
    const auto weights = [&](std::uint32_t x, std::uint32_t z) {
        std::uint32_t packed = 0;
        if (data.splatResolution == 0 || data.splat.size() < std::size_t{data.splatResolution} * data.splatResolution * 8)
            return packed;
        const std::size_t texel = std::size_t{sample(z, data.splatResolution)} * data.splatResolution + sample(x, data.splatResolution);
        for (std::size_t i = 0; i < layers; ++i)
            packed |= static_cast<std::uint32_t>((data.splat[texel * 8 + i] + 8) / 17) << (4 * i);
        return packed;
    };
    out.reserve(std::size_t{quads} * quads * 2);
    for (std::uint32_t z = 0; z < quads; ++z)
        for (std::uint32_t x = 0; x < quads; ++x) {
            if (data.HoleAtSample(sample(x, data.resolution), sample(z, data.resolution)))
                continue;
            const GiTriangle t{corner(x, z), weights(x, z), corner(x, z + 1), weights(x, z + 1), corner(x + 1, z), weights(x + 1, z)};
            out.push_back(t);
            out.push_back({t.c, t.ic, t.b, t.ib, corner(x + 1, z + 1), weights(x + 1, z + 1)});
        }
    return out;
}

} // namespace

// --- AccelerationStructure ------------------------------------------------------------------------

AccelerationStructure::AccelerationStructure(const VulkanContext& ctx, VkAccelerationStructureTypeKHR type, VkDeviceSize size, const char* name)
    : m_Buffer(ctx, {.size = size, .usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, .debugName = name}), m_Device(ctx.Device())
{
    VkAccelerationStructureCreateInfoKHR info{};
    info.sType  = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    info.buffer = m_Buffer.Handle();
    info.size   = size;
    info.type   = type;
    VK_CHECK(vkCreateAccelerationStructureKHR(m_Device, &info, nullptr, &m_Handle));
    VkAccelerationStructureDeviceAddressInfoKHR address{};
    address.sType                 = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    address.accelerationStructure = m_Handle;
    m_Address                     = vkGetAccelerationStructureDeviceAddressKHR(m_Device, &address);
}

void AccelerationStructure::Release() noexcept
{
    if (m_Handle)
        vkDestroyAccelerationStructureKHR(m_Device, m_Handle, nullptr);
    m_Handle = VK_NULL_HANDLE;
}

// --- Setup ----------------------------------------------------------------------------------------

GiRenderer::GiRenderer(Renderer& renderer) : m_Renderer(renderer), m_CardPipelines(renderer) {}

GiRenderer::~GiRenderer()
{
    m_Finished->stop = true;
    m_Workers.reset();
    CancelBake();
    for (auto& [key, mesh] : m_Meshes)
        if (mesh->state == Mesh::State::Uploading && !m_Renderer.GetUploader().IsSettled(mesh->ticket)) {
            m_Renderer.GetUploader().Flush(); // the transfer queue still writes into it
            break;
        }
    ReleaseScene();
    ReleaseGrid(m_Live);
    ReleaseGrid(m_BakedGrid);
    for (Pipeline* p : {&m_Trace, &m_TraceRt, &m_Blend})
        if (*p)
            m_Renderer.DeferRelease(std::move(*p));
    if (m_Rays)
        m_Renderer.DeferRelease(std::move(m_Rays));
    if (m_CardImage) {
        m_Renderer.DeferCall([renderer = &m_Renderer, slot = m_CardSlot] { renderer->GetBindless().RemoveSampledImage(slot); });
        m_Renderer.DeferRelease(std::move(m_CardImage));
    }
}

bool GiRenderer::EnsurePipelines()
{
    if (m_Blend)
        return true;
    if (m_PipelinesFailed)
        return false;
    try {
        const VkDevice         device = m_Renderer.GetContext().Device();
        const VkPipelineLayout layout = m_Renderer.GetBindless().PipelineLayout();
        m_Trace = CreateComputePipeline(device, layout, ShaderPath("gi_trace.comp.spv"), "BouncedLightRays");
        if (m_Renderer.GetContext().SupportsRayQuery())
            m_TraceRt = CreateComputePipeline(device, layout, ShaderPath("gi_trace_rt.comp.spv"), "BouncedLightRaysHardware");
        m_Blend = CreateComputePipeline(device, layout, ShaderPath("gi_blend.comp.spv"), "BouncedLightProbes");
    } catch (const std::exception& e) {
        ENGINE_ERROR("Bounced light is off: {}", e.what());
        m_PipelinesFailed = true;
    }
    return !m_PipelinesFailed;
}

void GiRenderer::RebuildPipelines()
{
    for (Pipeline* p : {&m_Trace, &m_TraceRt, &m_Blend})
        if (*p)
            m_Renderer.DeferRelease(std::move(*p));
    m_Trace = {}, m_TraceRt = {}, m_Blend = {};
    m_PipelinesFailed = false; // made again on the next use
}

void GiRenderer::CreateGrid(Grid& grid, const char* name)
{
    grid.probes = Buffer(m_Renderer.GetContext(), {.size  = VkDeviceSize{grid.Count()} * sizeof(Probe),
                                                   .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                                   .debugName = name});
    grid.clear  = true;
}

void GiRenderer::ReleaseGrid(Grid& grid)
{
    if (grid.probes)
        m_Renderer.DeferRelease(std::move(grid.probes));
    grid = {};
}

VkDeviceAddress GiRenderer::PushVolume(const Grid* grid, float intensity)
{
    const TransientAllocation a = m_Renderer.AllocateTransient(sizeof(GpuVolume) + (grid ? 0 : sizeof(Probe)), 16);
    GpuVolume                 v;
    if (grid) {
        v = {.origin = glm::vec4(grid->origin, grid->spacing),
             .anchor = glm::ivec4(grid->anchor, 0),
             .dims   = glm::ivec4(grid->dims, 0),
             .params = glm::vec4(grid->Longest(), intensity, 0.0f, 0.0f),
             .probes = grid->probes.Address()};
    } else { // never null: shaders may read it ahead of the test
        v.probes = a.gpu + sizeof(GpuVolume);
        std::memset(static_cast<std::byte*>(a.cpu) + sizeof(GpuVolume), 0, sizeof(Probe));
    }
    std::memcpy(a.cpu, &v, sizeof v);
    return a.gpu;
}

// --- Live probes ----------------------------------------------------------------------------------

void GiRenderer::PlaceLiveGrid(const GiSettings& settings, const glm::vec3& camera)
{
    const float      spacing = settings.spacing;
    const auto       across  = static_cast<int>(std::ceil(2.0f * settings.distance / spacing)) + 1;
    const glm::ivec3 dims{std::clamp(across, 4, 64), std::clamp(across / 2 + 1, 4, 32), std::clamp(across, 4, 64)};
    if (!m_Live.probes || m_Live.dims != dims || m_Live.spacing != spacing) {
        ReleaseGrid(m_Live);
        m_Live.origin  = glm::vec3(0.37f * spacing); // not on the planes of walls, which like whole numbers
        m_Live.spacing = spacing;
        m_Live.dims    = dims;
        m_Live.anchor  = glm::ivec3(std::numeric_limits<int>::min());
        CreateGrid(m_Live, "BouncedLightProbes");
        m_Cells.assign(m_Live.Count(), 0u);
        m_Cursor = 0;
    }
    const glm::vec3 p = glm::all(glm::lessThan(glm::abs(camera), glm::vec3(1.0e7f))) ? camera : glm::vec3(0.0f);
    const glm::ivec3 anchor = glm::ivec3(glm::floor((p - m_Live.origin) / spacing)) - (dims - 1) / 2;
    if (anchor == m_Live.anchor)
        return;
    m_Live.anchor = anchor;
    m_Fresh.clear();
    std::vector<std::pair<int, std::uint32_t>> fresh;
    const glm::ivec3                           middle = anchor + (dims - 1) / 2;
    for (std::uint32_t slot = 0; slot < m_Cells.size(); ++slot) {
        const glm::ivec3 cell = CellOf(slot, anchor, dims);
        if (m_Cells[slot] == CellKey(cell))
            continue;
        const glm::ivec3 d = cell - middle;
        fresh.emplace_back(-(d.x * d.x + d.y * d.y + d.z * d.z), slot);
    }
    std::ranges::sort(fresh);
    for (const auto& [distance, slot] : fresh)
        m_Fresh.push_back(slot);
}

// Brightness jumped (a lamp went on, another time of day): old light counts little for one round.
void GiRenderer::WatchLights(const Input& input)
{
    const glm::vec3 direction = glm::normalize(input.sky.sunDirection);
    const glm::vec3 sun       = input.sky.sunColor * input.sky.sunIntensity;
    const float     sky       = input.skyStrength * input.sky.skyIntensity;
    float           lamps     = 0.0f;
    for (const GpuLight& l : input.lights)
        lamps += std::max({l.color.r, l.color.g, l.color.b});
    const auto differs = [](float a, float b) { return std::abs(a - b) > 0.25f * std::max({std::abs(a), std::abs(b), 1e-4f}); };
    if (!(glm::dot(direction, m_LastSunDirection) > 0.999f) || differs(glm::length(sun), glm::length(m_LastSun)) || differs(sky, m_LastSky) ||
        differs(lamps, m_LastLamps)) {
        m_LastSunDirection = direction;
        m_LastSun          = sun;
        m_LastSky          = sky;
        m_LastLamps        = lamps;
        m_Quick            = m_Live.Count() / std::max(input.settings.probesPerFrame, 1u) + 2;
    } else if (m_Quick > 0) {
        --m_Quick;
    }
}

void GiRenderer::ChooseProbes(std::uint32_t budget)
{
    m_Chosen.clear();
    const std::uint32_t count = m_Live.Count();
    budget                    = std::min(budget, count);
    // Places nobody has seen yet first, but the others never stand still.
    const auto fresh = std::min<std::size_t>(m_Fresh.size(), m_Fresh.size() < count / 2 ? budget * 3 / 4 : budget);
    for (std::uint32_t i = 0; i < count && m_Chosen.size() < budget - fresh; ++i) {
        const auto slot = static_cast<std::uint32_t>(m_Cursor++ % count);
        if (m_Cells[slot] == CellKey(CellOf(slot, m_Live.anchor, m_Live.dims)))
            m_Chosen.push_back(slot);
    }
    for (std::size_t i = 0; i < fresh; ++i) {
        const std::uint32_t slot = m_Fresh.back();
        m_Fresh.pop_back();
        m_Cells[slot] = CellKey(CellOf(slot, m_Live.anchor, m_Live.dims));
        m_Chosen.push_back(slot);
    }
}

// --- The scene for the rays -----------------------------------------------------------------------

void GiRenderer::TakeBuiltMeshes()
{
    std::vector<Built> built;
    {
        const std::scoped_lock lock(m_Finished->mutex);
        built.swap(m_Finished->meshes);
    }
    const bool rays = m_Renderer.GetContext().SupportsRayQuery();
    for (Built& b : built) {
        const auto it = std::ranges::find_if(m_Meshes, [&](const auto& item) { return item.second->id == b.id; });
        if (it == m_Meshes.end())
            continue;
        Mesh& mesh = *it->second;
        m_SceneDirty = true;
        if (b.nodes.empty()) {
            mesh.state = Mesh::State::Empty;
            continue;
        }
        mesh.nodes     = static_cast<std::uint32_t>(b.nodes.size());
        mesh.triangles = static_cast<std::uint32_t>(b.triangles.size());
        mesh.bounds    = {b.nodes[0].lo, b.nodes[0].hi};
        const VkDeviceSize nodeBytes = b.nodes.size() * sizeof(GiNode), triangleBytes = b.triangles.size() * sizeof(GiTriangle);
        mesh.data = Buffer(m_Renderer.GetContext(),
                           {.size       = nodeBytes + triangleBytes,
                            .usage      = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                          (rays ? VkBufferUsageFlags{VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR} : 0u),
                            .debugName  = "BouncedLightMesh",
                            .concurrent = true});
        mesh.state = Mesh::State::Uploading;
        m_Renderer.GetUploader().WriteBuffer(mesh.data.Handle(), 0, std::as_bytes(std::span(b.nodes)), mesh.ticket);
        m_Renderer.GetUploader().WriteBuffer(mesh.data.Handle(), nodeBytes, std::as_bytes(std::span(b.triangles)), mesh.ticket);
    }
    for (auto& [key, mesh] : m_Meshes)
        if (mesh->state == Mesh::State::Uploading && m_Renderer.GetUploader().IsReady(mesh->ticket)) {
            mesh->state  = Mesh::State::Ready;
            m_SceneDirty = true;
        }
}

GiRenderer::Mesh& GiRenderer::Request(const MeshKey& key, const std::function<std::vector<GiTriangle>()>& triangles)
{
    std::unique_ptr<Mesh>& slot = m_Meshes[key];
    if (!slot) {
        slot     = std::make_unique<Mesh>();
        slot->id = m_NextMesh++;
        if (!m_Workers)
            m_Workers = std::make_unique<ThreadPool>(1);
        m_Workers->Enqueue([done = m_Finished, built = std::make_shared<Built>(Built{slot->id, {}, triangles()})] {
            if (done->stop)
                return;
            built->nodes = BuildGiMesh(built->triangles);
            const std::scoped_lock lock(done->mutex);
            done->meshes.push_back(std::move(*built));
        });
    }
    slot->lastUsed = m_Frame;
    return *slot;
}

void GiRenderer::GatherScene(const Input& input)
{
    m_SceneDirty = false;
    m_Instances.clear();
    m_TerrainLayers.clear();
    m_Stats.pending           = 0;
    m_Stats.triangles         = 0;
    std::vector<Card> cards;
    std::uint32_t     budget   = kPrepareBudget;
    const Registry&   registry = input.scene.GetRegistry();
    m_SceneBounds              = {glm::vec3(std::numeric_limits<float>::max()), glm::vec3(std::numeric_limits<float>::lowest())};
    const auto add = [&](Instance instance) {
        switch (instance.mesh->state) {
        case Mesh::State::Ready: m_Stats.triangles += instance.mesh->triangles; m_Instances.push_back(instance); break;
        case Mesh::State::Building:
        case Mesh::State::Uploading: ++m_Stats.pending; break;
        case Mesh::State::Empty: break;
        }
    };
    const auto grow = [&](const Aabb& box) {
        m_SceneBounds.min = glm::min(m_SceneBounds.min, box.min);
        m_SceneBounds.max = glm::max(m_SceneBounds.max, box.max);
    };

    input.spatial.QueryMeshes(m_Region, [&](const SpatialIndex::MeshProxy& proxy) {
        const GpuInstance* data = input.gpuScene.FindInstance(proxy.entity);
        if (!data || (data->flags & kInstanceSkinned) != 0)
            return;
        if (m_OnlyStatic)
            if (const RigidBody* body = registry.TryGet<RigidBody>(proxy.entity); body && body->type != BodyType::Static)
                return;
        const MeshRenderer* renderer = registry.TryGet<MeshRenderer>(proxy.entity);
        const ResolvedMesh  resolved = renderer ? input.assets.ResolveMesh(renderer->model, renderer->meshIndex) : ResolvedMesh{};
        if (!resolved.model || resolved.meshIndex >= resolved.model->meshes.size())
            return;
        const Model&            model     = *resolved.model;
        const std::vector<Submesh>& submeshes = model.meshes[resolved.meshIndex].submeshes;
        const float             scale     = std::abs(glm::determinant(glm::mat3(data->model)));
        if (!(scale > 1e-18f) || !std::isfinite(scale))
            return; // flat or broken: no way back into object space
        bool used = false;
        for (std::uint32_t s = 0; s < data->drawCount && s < submeshes.size(); ++s) {
            const std::uint32_t draw = data->firstDraw + s;
            const GpuSubmesh&   gpu  = input.gpuScene.DrawSubmesh(draw);
            const GpuBatch&     batch = input.gpuScene.Batch(input.gpuScene.Draw(draw).batch);
            if (batch.cameraBucket == kCameraBucketBlend || gpu.morph.y > 0)
                continue;
            std::uint32_t flags = (gpu.flags & kMaterialDoubleSided) != 0 ? ENGINE_GI_DOUBLE_SIDED : 0u;
            std::shared_ptr<const MaterialShaders> shaders;
            if (batch.material != 0) {
                const GpuScene::MaterialSlotInfo& slot = input.gpuScene.MaterialSlots()[batch.material - 1];
                if (slot.settings.blendMode != MaterialBlendMode::Opaque && slot.settings.blendMode != MaterialBlendMode::Masked)
                    continue;
                flags   = slot.settings.twoSided ? ENGINE_GI_DOUBLE_SIDED : 0u;
                shaders = slot.shaders;
            }
            const Submesh& submesh = submeshes[s];
            // Rays in software take the coarsest level that still has the shape.
            std::uint32_t lod = 0;
            if (!m_FullDetail) {
                const glm::vec3 size = submesh.boundsMax - submesh.boundsMin;
                while (lod + 1 < submesh.lodCount && submesh.lods[lod + 1].error <= 0.01f * std::max({size.x, size.y, size.z}))
                    ++lod;
            }
            const SubmeshLod& level = submesh.lods[lod];
            used                    = true;
            const MeshKey key{.model    = renderer->model,
                              .revision = input.assets.Revision(renderer->model),
                              .mesh     = resolved.meshIndex,
                              .submesh  = s,
                              .lod      = lod};
            if (!m_Meshes.contains(key)) {
                if (budget == 0) { // the rest in the next frames
                    ++m_Stats.pending;
                    m_SceneDirty = true;
                    continue;
                }
                budget -= std::min(budget, level.indexCount / 3);
            }
            Mesh& mesh = Request(key, [&] {
                std::vector<GiTriangle> out;
                if (std::size_t{level.firstIndex} + level.indexCount > model.collisionIndices.size())
                    return out;
                out.reserve(level.indexCount / 3);
                for (std::uint32_t i = 0; i + 2 < level.indexCount; i += 3) {
                    std::array<std::int64_t, 3> v{};
                    bool                        good = true;
                    for (std::uint32_t k = 0; k < 3; ++k) {
                        v[k] = std::int64_t{model.collisionIndices[level.firstIndex + i + k]};
                        const std::int64_t at = v[k] + submesh.vertexOffset;
                        good = good && at >= 0 && at < static_cast<std::int64_t>(model.collisionPositions.size());
                    }
                    if (!good)
                        continue;
                    const auto position = [&](std::uint32_t k) { return model.collisionPositions[static_cast<std::size_t>(v[k] + submesh.vertexOffset)]; };
                    const auto pool     = [&](std::uint32_t k) { return static_cast<std::uint32_t>(v[k] + gpu.vertexOffset); };
                    out.push_back({position(0), pool(0), position(1), pool(1), position(2), pool(2)});
                }
                return out;
            });
            Instance instance{.world = data->model, .mesh = &mesh, .material = gpu.material, .flags = flags};
            if (shaders && mesh.state == Mesh::State::Ready && cards.size() < kMaxCards) {
                instance.card = static_cast<std::uint32_t>(cards.size());
                cards.push_back({draw, std::move(shaders)});
            }
            add(instance);
        }
        if (used)
            grow(proxy.bounds);
    });

    input.terrain.VisitPlaced([&](const TerrainRenderer::Placed& t) {
        const Aabb box{t.origin, t.origin + glm::vec3(t.data->size, t.data->heightScale, t.data->size)};
        if (!Overlap(box, m_Region))
            return;
        grow(box);
        // While somebody shapes the ground the last finished state stays until the next one is ready.
        Mesh* ready   = nullptr;
        bool  busy    = false;
        bool  current = false;
        for (auto& [key, mesh] : m_Meshes) {
            if (key.terrain != t.path)
                continue;
            busy |= mesh->state == Mesh::State::Building || mesh->state == Mesh::State::Uploading;
            if (mesh->state == Mesh::State::Ready && !current) {
                ready   = mesh.get();
                current = key.revision == t.revision;
            }
        }
        if (!current && !busy) {
            Mesh& mesh = Request({.model = {}, .terrain = t.path, .revision = t.revision}, [&] { return TerrainTriangles(*t.data); });
            busy       = mesh.state == Mesh::State::Building;
        }
        if (!ready) {
            m_Stats.pending += busy ? 1 : 0;
            return;
        }
        if (!current)
            m_TerrainKey = 0; // look again next frame
        ready->lastUsed = m_Frame;
        add({.world  = glm::translate(glm::mat4(1.0f), t.origin),
             .mesh   = ready,
             .flags  = ENGINE_GI_TERRAIN | ENGINE_GI_DOUBLE_SIDED,
             .layers = static_cast<std::uint32_t>(m_TerrainLayers.size())});
        m_TerrainLayers.push_back(t.layers);
    });
    if (cards != m_Cards) {
        m_Cards   = std::move(cards);
        m_CardsAt = 0;
    }
    m_Stats.instances = static_cast<std::uint32_t>(m_Instances.size());
}

void GiRenderer::BuildBottomLevels(VkCommandBuffer cmd)
{
    const VkDevice                                       device = m_Renderer.GetContext().Device();
    VkPhysicalDeviceAccelerationStructurePropertiesKHR limits{};
    limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &limits;
    vkGetPhysicalDeviceProperties2(m_Renderer.GetContext().PhysicalDevice(), &properties);
    m_ScratchAlignment = std::max<VkDeviceSize>(limits.minAccelerationStructureScratchOffsetAlignment, 1);

    bool any = false;
    for (const Instance& instance : m_Instances) {
        Mesh& mesh = *instance.mesh;
        if (mesh.acceleration)
            continue;
        VkAccelerationStructureGeometryKHR geometry{};
        geometry.sType                                 = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType                          = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags                                 = VK_GEOMETRY_OPAQUE_BIT_KHR;
        geometry.geometry.triangles.sType              = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        geometry.geometry.triangles.vertexFormat       = VK_FORMAT_R32G32B32_SFLOAT;
        geometry.geometry.triangles.vertexData.deviceAddress = mesh.data.Address() + VkDeviceSize{mesh.nodes} * sizeof(GiNode);
        geometry.geometry.triangles.vertexStride       = 16; // GiTriangle: three corners of 16 bytes
        geometry.geometry.triangles.maxVertex          = mesh.triangles * 3 - 1;
        geometry.geometry.triangles.indexType          = VK_INDEX_TYPE_NONE_KHR;
        VkAccelerationStructureBuildGeometryInfoKHR build{};
        build.sType         = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        build.type          = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build.flags         = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build.mode          = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build.geometryCount = 1;
        build.pGeometries   = &geometry;
        VkAccelerationStructureBuildSizesInfoKHR sizes{};
        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        vkGetAccelerationStructureBuildSizesKHR(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &mesh.triangles, &sizes);
        mesh.acceleration = AccelerationStructure(m_Renderer.GetContext(), build.type, sizes.accelerationStructureSize, "BouncedLightMeshRays");
        Buffer scratch(m_Renderer.GetContext(), {.size      = sizes.buildScratchSize + m_ScratchAlignment,
                                                 .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                 .debugName = "BouncedLightScratch"});
        build.dstAccelerationStructure  = mesh.acceleration.Handle();
        build.scratchData.deviceAddress = (scratch.Address() + m_ScratchAlignment - 1) / m_ScratchAlignment * m_ScratchAlignment;
        const VkAccelerationStructureBuildRangeInfoKHR  range{mesh.triangles, 0, 0, 0};
        const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
        vkCmdBuildAccelerationStructuresKHR(cmd, 1, &build, &ranges);
        m_Renderer.DeferRelease(std::move(scratch));
        any = true;
    }
    if (any)
        Barrier(cmd, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
}

void GiRenderer::BuildTopLevel(VkCommandBuffer cmd, VkDeviceAddress records)
{
    VkAccelerationStructureGeometryKHR geometry{};
    geometry.sType                                 = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geometry.geometryType                          = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geometry.geometry.instances.sType              = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    geometry.geometry.instances.data.deviceAddress = records;
    VkAccelerationStructureBuildGeometryInfoKHR build{};
    build.sType         = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    build.type          = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    build.flags         = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    build.mode          = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount = 1;
    build.pGeometries   = &geometry;
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(m_Renderer.GetContext().Device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build,
                                            &m_InstanceCount, &sizes);
    if (!m_Top || m_Top.Size() < sizes.accelerationStructureSize) {
        if (m_Top)
            m_Renderer.DeferRelease(std::move(m_Top));
        m_Top = AccelerationStructure(m_Renderer.GetContext(), build.type, sizes.accelerationStructureSize + sizes.accelerationStructureSize / 2,
                                      "BouncedLightSceneRays");
    }
    if (const VkDeviceSize need = sizes.buildScratchSize + m_ScratchAlignment; !m_TopScratch || m_TopScratch.Size() < need) {
        if (m_TopScratch)
            m_Renderer.DeferRelease(std::move(m_TopScratch));
        m_TopScratch = Buffer(m_Renderer.GetContext(), {.size      = need + need / 2,
                                                        .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                        .debugName = "BouncedLightScratch"});
    }
    build.dstAccelerationStructure  = m_Top.Handle();
    build.scratchData.deviceAddress = (m_TopScratch.Address() + m_ScratchAlignment - 1) / m_ScratchAlignment * m_ScratchAlignment;
    // The last frame's rays and build use the same memory.
    Barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
            VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
            VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    const VkAccelerationStructureBuildRangeInfoKHR  range{m_InstanceCount, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &build, &ranges);
    Barrier(cmd, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
}

void GiRenderer::UploadScene(VkCommandBuffer cmd)
{
    m_InstanceCount = static_cast<std::uint32_t>(m_Instances.size());
    if (m_Instances.empty())
        return;
    std::vector<Aabb> boxes;
    boxes.reserve(m_Instances.size());
    std::vector<GiNode> tree;
    if (RayTracing()) {
        BuildBottomLevels(cmd);
        tree.emplace_back(); // (not read)
    } else {
        for (const Instance& i : m_Instances)
            boxes.push_back(TransformAabb(i.mesh->bounds, i.world));
        GiTree built = BuildGiTree(boxes, 1);
        std::vector<Instance> sorted;
        sorted.reserve(m_Instances.size());
        for (const std::uint32_t i : built.order)
            sorted.push_back(m_Instances[i]);
        m_Instances = std::move(sorted);
        tree        = std::move(built.nodes);
    }
    using Layers = std::array<GpuTerrainLayer, 8>;
    const VkDeviceSize instanceBytes = m_Instances.size() * sizeof(GpuGiInstance);
    const VkDeviceSize treeBytes     = tree.size() * sizeof(GiNode);
    const VkDeviceSize layerBytes    = std::max<std::size_t>(m_TerrainLayers.size(), 1) * sizeof(Layers);
    const VkDeviceSize recordBytes   = RayTracing() ? m_Instances.size() * sizeof(VkAccelerationStructureInstanceKHR) : 0;
    const VkDeviceSize bytes         = instanceBytes + treeBytes + layerBytes + recordBytes; // all multiples of 16
    const VulkanContext& ctx         = m_Renderer.GetContext();
    if (!m_SceneBuffer || m_SceneBuffer.Size() < bytes) {
        if (m_SceneBuffer)
            m_Renderer.DeferRelease(std::move(m_SceneBuffer));
        m_SceneBuffer = Buffer(ctx, {.size  = bytes + bytes / 2,
                                     .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                              (ctx.SupportsRayQuery() ? VkBufferUsageFlags{VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR} : 0u),
                                     .debugName = "BouncedLightScene"});
    }
    m_StagingIndex  = (m_StagingIndex + 1) % static_cast<std::uint32_t>(m_SceneStaging.size());
    Buffer& staging = m_SceneStaging[m_StagingIndex];
    if (!staging || staging.Size() < bytes) {
        if (staging)
            m_Renderer.DeferRelease(std::move(staging));
        staging = Buffer(ctx, {.size = bytes + bytes / 2, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT, .memory = MemoryUsage::Upload,
                               .debugName = "BouncedLightSceneStaging"});
    }
    m_TreeOffset                     = instanceBytes;
    const VkDeviceSize layerOffset   = m_TreeOffset + treeBytes;
    const VkDeviceSize recordOffset  = layerOffset + layerBytes;
    std::vector<GpuGiInstance>                      instances(m_Instances.size());
    std::vector<VkAccelerationStructureInstanceKHR> records(RayTracing() ? m_Instances.size() : 0);
    for (std::size_t i = 0; i < m_Instances.size(); ++i) {
        const Instance& in       = m_Instances[i];
        const glm::mat4 toObject = glm::transpose(glm::inverse(in.world)); // columns are rows now
        instances[i] = {.toObject  = {toObject[0], toObject[1], toObject[2]},
                        .nodes     = in.mesh->data.Address(),
                        .triangles = in.mesh->data.Address() + VkDeviceSize{in.mesh->nodes} * sizeof(GiNode),
                        .layers    = m_SceneBuffer.Address() + layerOffset + (in.layers == ~0u ? 0 : VkDeviceSize{in.layers} * sizeof(Layers)),
                        .material  = in.material,
                        .card      = in.card,
                        .flags     = in.flags};
        if (RayTracing()) {
            VkAccelerationStructureInstanceKHR& r    = records[i];
            const glm::mat4                     rows = glm::transpose(in.world);
            std::memcpy(&r.transform, &rows, sizeof r.transform);
            r.instanceCustomIndex            = static_cast<std::uint32_t>(i) & 0xFFFFFFu;
            r.mask                           = 0xFF;
            r.accelerationStructureReference = in.mesh->acceleration.Address();
        }
    }
    staging.Write(instances.data(), instanceBytes);
    staging.Write(tree.data(), treeBytes, m_TreeOffset);
    if (!m_TerrainLayers.empty())
        staging.Write(m_TerrainLayers.data(), layerBytes, layerOffset);
    else {
        const Layers none{};
        staging.Write(&none, sizeof none, layerOffset);
    }
    if (recordBytes > 0)
        staging.Write(records.data(), recordBytes, recordOffset);

    Barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
            VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const VkBufferCopy copy{0, 0, bytes};
    vkCmdCopyBuffer(cmd, staging.Handle(), m_SceneBuffer.Handle(), 1, &copy);
    Barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | (RayTracing() ? VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR : 0),
            kShaderRead); // (reading build input counts as a shader read)
    if (RayTracing())
        BuildTopLevel(cmd, m_SceneBuffer.Address() + recordOffset);
}

void GiRenderer::ReleaseUnusedMeshes()
{
    std::erase_if(m_Meshes, [&](auto& item) {
        Mesh& mesh = *item.second;
        if (m_Frame - mesh.lastUsed < kKeepMeshes || mesh.state == Mesh::State::Building)
            return false;
        if (mesh.data) {
            if (!m_Renderer.GetUploader().IsSettled(mesh.ticket))
                return false;
            m_Renderer.DeferRelease(std::move(mesh.data));
        }
        if (mesh.acceleration)
            m_Renderer.DeferRelease(std::move(mesh.acceleration));
        return true;
    });
}

void GiRenderer::ReleaseScene()
{
    for (auto& [key, mesh] : m_Meshes)
        mesh->lastUsed = 0;
    m_Frame = std::max(m_Frame, kKeepMeshes);
    ReleaseUnusedMeshes();
    m_Instances.clear();
    m_Cards.clear();
    m_InstanceCount = 0;
    for (Buffer* b : {&m_SceneBuffer, &m_TopScratch})
        if (*b)
            m_Renderer.DeferRelease(std::move(*b));
    for (Buffer& b : m_SceneStaging)
        if (b)
            m_Renderer.DeferRelease(std::move(b));
    if (m_Top)
        m_Renderer.DeferRelease(std::move(m_Top));
    m_SceneDirty = true;
    m_SceneReady = false;
}

// --- Frame ----------------------------------------------------------------------------------------

bool GiRenderer::Prepare(const Input& input)
{
    ++m_Frame;
    m_CardPipelines.Tick();
    const GiSettings settings = Sanitized(input.settings);
    const bool       hardware = m_Renderer.GetContext().SupportsRayQuery();
    GiMethod         method   = settings.method;
    if (method == GiMethod::RayTracing && !hardware)
        method = GiMethod::Live;
    if ((method != GiMethod::Off || m_Bake) && !EnsurePipelines()) {
        method = GiMethod::Off;
        CancelBake();
    }
    m_Stats.method  = method == GiMethod::Baked && !m_Baked && !m_Bake ? GiMethod::Off : method;
    m_Stats.updated = 0;
    const GiMethod tracing = m_Bake ? (hardware ? GiMethod::RayTracing : GiMethod::Live)
                             : method == GiMethod::Live || method == GiMethod::RayTracing ? method : GiMethod::Off;
    m_Chosen.clear();
    if (method != GiMethod::Live && method != GiMethod::RayTracing && m_Live.probes)
        ReleaseGrid(m_Live);
    if (tracing == GiMethod::Off) {
        if (!m_Meshes.empty() || m_SceneBuffer)
            ReleaseScene();
        m_Stats.instances = m_Stats.triangles = m_Stats.pending = 0;
        m_Method          = tracing;
        const bool baked  = method == GiMethod::Baked && m_BakedGrid.probes;
        m_Stats.probes    = baked ? m_BakedGrid.Count() : 0;
        m_VolumeAddress   = PushVolume(baked ? &m_BakedGrid : nullptr, settings.intensity);
        return baked;
    }

    if (tracing != m_Method || m_FullDetail != (tracing == GiMethod::RayTracing || m_Bake != nullptr) || m_OnlyStatic != (m_Bake != nullptr)) {
        m_Method     = tracing;
        m_FullDetail = tracing == GiMethod::RayTracing || m_Bake;
        m_OnlyStatic = m_Bake != nullptr;
        m_SceneDirty = true;
        m_SceneReady = false;
    }
    Aabb region{glm::vec3(-1.0e7f), glm::vec3(1.0e7f)};
    if (!m_Bake) {
        PlaceLiveGrid(settings, input.camera);
        WatchLights(input);
        m_TraceDistance     = std::clamp(2.0f * settings.distance, 50.0f, 500.0f);
        const glm::vec3 lo  = m_Live.origin + glm::vec3(m_Live.anchor) * m_Live.spacing;
        // In steps: a walking camera does not gather the scene again with every probe it passes.
        const float     step = std::max(4.0f * m_Live.spacing, 8.0f);
        region.min = glm::floor((lo - m_TraceDistance) / step) * step;
        region.max = glm::ceil((lo + glm::vec3(m_Live.dims) * m_Live.spacing + m_TraceDistance) / step) * step;
    } else {
        m_TraceDistance = kBakeRays;
    }

    // Did anything change that rays can meet? Animated figures throw no bounced light.
    TakeBuiltMeshes();
    std::uint64_t terrain = 0xcbf29ce484222325ull;
    input.terrain.VisitPlaced([&](const TerrainRenderer::Placed& t) {
        for (const std::uint64_t v : {std::hash<std::string>{}(t.path), t.revision, std::uint64_t{std::bit_cast<std::uint32_t>(t.origin.x)},
                                      std::uint64_t{std::bit_cast<std::uint32_t>(t.origin.y)}, std::uint64_t{std::bit_cast<std::uint32_t>(t.origin.z)}})
            terrain = (terrain ^ v) * 0x100000001b3ull;
        for (const GpuTerrainLayer& l : t.layers)
            for (const std::uint32_t v : {l.textures.x, std::bit_cast<std::uint32_t>(l.tint.r), std::bit_cast<std::uint32_t>(l.tint.g),
                                          std::bit_cast<std::uint32_t>(l.tint.b)})
                terrain = (terrain ^ v) * 0x100000001b3ull;
    });
    m_SceneDirty |= region.min != m_Region.min || region.max != m_Region.max || input.spatial.LastSync().rebuilt ||
                    m_DrawVersion != input.gpuScene.DrawVersion() || terrain != m_TerrainKey;
    for (const Entity entity : input.spatial.MeshUpdates()) {
        if (m_SceneDirty)
            break;
        const GpuInstance* instance = input.gpuScene.FindInstance(entity);
        m_SceneDirty = !instance || (instance->flags & kInstanceSkinned) == 0;
    }
    if (m_SceneDirty) {
        m_Region      = region;
        m_DrawVersion = input.gpuScene.DrawVersion();
        m_TerrainKey  = terrain;
        GatherScene(input);
        UploadScene(input.cmd);
    } else {
        for (const Instance& i : m_Instances)
            i.mesh->lastUsed = m_Frame;
    }
    ReleaseUnusedMeshes();
    m_SceneReady |= m_Stats.pending == 0;

    m_Lights.assign(input.lights.begin(), input.lights.end());
    if (m_Bake) {
        m_BakeBudget = hardware ? 2048u : 1024u;
        if (!m_Bake->started && m_SceneReady) {
            if (m_Instances.empty()) {
                // The first frames after loading a scene may have nothing yet.
                if (++m_Bake->idle > 60) {
                    m_BakeError = "nothing in the scene that stands still";
                    CancelBake();
                }
            } else {
                const GiGrid grid    = GiBakeGrid(m_SceneBounds.min, m_SceneBounds.max, m_Bake->spacing);
                m_Bake->grid.origin  = grid.origin;
                m_Bake->grid.spacing = grid.spacing;
                m_Bake->grid.dims    = glm::ivec3(grid.dims);
                if (m_Bake->grid.Count() == 0) {
                    m_BakeError = "the scene is too large";
                    CancelBake();
                } else {
                    CreateGrid(m_Bake->grid, "BouncedLightBake");
                    m_Bake->started = true;
                }
            }
        }
    } else if (m_SceneReady) {
        ChooseProbes(settings.probesPerFrame * (RayTracing() ? 4u : 1u));
    }
    const bool  baking = m_Bake && m_Bake->started;
    const Grid* shown  = baking ? &m_Bake->grid : m_Live.probes ? &m_Live : m_BakedGrid.probes ? &m_BakedGrid : nullptr;
    m_Stats.probes     = shown ? shown->Count() : 0;
    m_VolumeAddress    = PushVolume(shown, settings.intensity);
    m_Intensity        = settings.intensity;
    return method != GiMethod::Off && shown;
}

void GiRenderer::DrawCards(VkCommandBuffer cmd, const std::function<VkDeviceAddress(std::uint32_t)>& materialFrame)
{
    if (!m_CardImage) {
        m_CardImage = Image(m_Renderer.GetContext(), {.extent    = {kCardImage, kCardImage, 1},
                                                      .format    = kCardFormat,
                                                      .usage     = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                                      .debugName = "BouncedLightMaterials"});
        m_CardSlot  = m_Renderer.GetBindless().AddSampledImage(m_CardImage.View());
        m_CardsAt   = 0;
    }
    if (m_CardsAt != 0 && (m_Cards.empty() || m_Frame - m_CardsAt < kCardRefresh))
        return;
    CmdImageBarrier(cmd, {.image     = m_CardImage.Handle(),
                          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, // all of it is drawn again
                          .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          .srcStage  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                          .srcAccess = VK_ACCESS_2_NONE,
                          .dstStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          .dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT});
    VkRenderingAttachmentInfo color{};
    color.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView   = m_CardImage.View();
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{};
    rendering.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea           = {{0, 0}, {kCardImage, kCardImage}};
    rendering.layerCount           = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments    = &color;
    vkCmdBeginRendering(cmd, &rendering);
    if (!m_Cards.empty()) {
        const VkViewport viewport{0.0f, 0.0f, static_cast<float>(kCardImage), static_cast<float>(kCardImage), 0.0f, 1.0f};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &rendering.renderArea);
        std::vector<std::uint32_t> order(m_Cards.size());
        for (std::uint32_t i = 0; i < order.size(); ++i)
            order[i] = i;
        std::ranges::stable_sort(order, {}, [&](std::uint32_t i) { return m_Cards[i].shaders->key; });
        const TransientAllocation list = m_Renderer.AllocateTransient(order.size() * sizeof(glm::uvec2), 16);
        for (std::size_t i = 0; i < order.size(); ++i)
            static_cast<glm::uvec2*>(list.cpu)[i] = {m_Cards[order[i]].draw, order[i]};
        const VkPipelineLayout               layout = m_Renderer.GetBindless().PipelineLayout();
        const std::array<VkDeviceAddress, 2> frames{materialFrame(1), materialFrame(3)};
        for (std::uint32_t first = 0; first < order.size();) {
            const MaterialShaders& shaders = *m_Cards[order[first]].shaders;
            std::uint32_t          end     = first;
            while (end < order.size() && m_Cards[order[end]].shaders->key == shaders.key)
                ++end;
            const Pipeline* pipeline = m_CardPipelines.Get(shaders, MaterialShader::Lit, [&](GraphicsPipelineBuilder& b) {
                b.SetShaders(ShaderPath("gi_card.vert.spv")).SetFragmentCode(shaders.Get(MaterialShader::Lit)).AddColorAttachment(kCardFormat).SetDebugName("BouncedLightMaterial");
            });
            if (pipeline) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->Handle());
                for (std::uint32_t i = 0; i < 2; ++i) {
                    const CardPush push{frames[i], list.gpu, i, kCardImage};
                    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_ALL, 0, sizeof push, &push);
                    vkCmdDraw(cmd, 6, end - first, 0, first);
                }
            }
            first = end;
        }
    }
    vkCmdEndRendering(cmd);
    CmdImageBarrier(cmd, {.image     = m_CardImage.Handle(),
                          .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          .srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          .srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                          .dstStage  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                          .dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT});
    m_CardsAt = m_Frame;
}

void GiRenderer::Trace(VkCommandBuffer cmd, VkDeviceAddress frame, Grid& grid, std::span<const std::uint32_t> slots, float minBlend, float maxUpdates)
{
    if (slots.empty())
        return;
    const auto         count = static_cast<std::uint32_t>(slots.size());
    const VkDeviceSize bytes = VkDeviceSize{count} * kRays * sizeof(glm::vec4);
    if (!m_Rays || m_Rays.Size() < bytes) {
        if (m_Rays)
            m_Renderer.DeferRelease(std::move(m_Rays));
        m_Rays = Buffer(m_Renderer.GetContext(), {.size = bytes, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, .debugName = "BouncedLightRays"});
    }
    const TransientAllocation list = m_Renderer.AllocateTransient(slots.size_bytes(), 16);
    std::memcpy(list.cpu, slots.data(), slots.size_bytes());
    const TransientAllocation lights = m_Renderer.AllocateTransient(std::max<std::size_t>(m_Lights.size(), 1) * sizeof(GpuLight), 16);
    if (!m_Lights.empty())
        std::memcpy(lights.cpu, m_Lights.data(), m_Lights.size() * sizeof(GpuLight));
    const VkDeviceAddress sceneBuffer = m_SceneBuffer ? m_SceneBuffer.Address() : 0;
    const GpuGiScene      scene{.instances             = sceneBuffer,
                                .tree                  = sceneBuffer + m_TreeOffset,
                                .accelerationStructure = m_Top ? m_Top.Address() : 0,
                                .lights                = lights.gpu,
                                .lightCount            = static_cast<std::uint32_t>(m_Lights.size()),
                                .instanceCount         = m_InstanceCount,
                                .cards                 = m_CardSlot,
                                .cardsPerRow           = kCardImage / 4};
    const VkDeviceAddress  volume = PushVolume(&grid, m_Intensity > 0.0f ? m_Intensity : 1.0f);
    const DispatchSize     groups = DispatchGrid(count);
    const VkPipelineLayout layout = m_Renderer.GetBindless().PipelineLayout();
    m_Renderer.GetBindless().Bind(cmd, VK_PIPELINE_BIND_POINT_COMPUTE);
    Barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, kShaderWrite,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kShaderRead | kShaderWrite);
    const TracePush trace{frame, volume, m_Renderer.PushTransient(scene, 16), m_Rays.Address(), list.gpu, count, m_Seed, m_TraceDistance};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, RayTracing() ? m_TraceRt.Handle() : m_Trace.Handle());
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_ALL, 0, sizeof trace, &trace);
    vkCmdDispatch(cmd, groups.x, groups.y, 1);
    Barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kShaderWrite, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kShaderRead | kShaderWrite);
    const BlendPush blend{volume, m_Rays.Address(), list.gpu, count, m_Seed, minBlend, maxUpdates};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_Blend.Handle());
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_ALL, 0, sizeof blend, &blend);
    vkCmdDispatch(cmd, groups.x, groups.y, 1);
    Barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kShaderWrite,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
            kShaderRead | VK_ACCESS_2_TRANSFER_READ_BIT);
    ++m_Seed;
    m_Stats.updated = count;
}

void GiRenderer::Update(VkCommandBuffer cmd, VkDeviceAddress frame, const std::function<VkDeviceAddress(std::uint32_t)>& materialFrame)
{
    bool cleared = false;
    for (Grid* grid : {&m_Live, m_Bake ? &m_Bake->grid : nullptr, &m_BakedGrid}) {
        if (!grid || !grid->probes || !grid->clear)
            continue;
        if (grid == &m_BakedGrid && !m_BakedUpload.empty()) {
            Buffer staging(m_Renderer.GetContext(), {.size = m_BakedUpload.size(), .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                                     .memory = MemoryUsage::Upload, .debugName = "BouncedLightBakedStaging"});
            staging.Write(m_BakedUpload.data(), m_BakedUpload.size());
            const VkBufferCopy copy{0, 0, m_BakedUpload.size()};
            vkCmdCopyBuffer(cmd, staging.Handle(), grid->probes.Handle(), 1, &copy);
            m_Renderer.DeferRelease(std::move(staging));
            m_BakedUpload = {};
        } else {
            vkCmdFillBuffer(cmd, grid->probes.Handle(), 0, VK_WHOLE_SIZE, 0);
        }
        grid->clear = false;
        cleared     = true;
    }
    if (cleared)
        Barrier(cmd, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, kShaderRead | kShaderWrite);
    if (m_Method == GiMethod::Off || !m_SceneReady)
        return;
    DrawCards(cmd, materialFrame);
    if (m_Bake)
        UpdateBake(cmd, frame);
    else
        Trace(cmd, frame, m_Live, m_Chosen, 0.1f, m_Quick > 0 ? 2.0f : 1.0e6f);
}

// --- Baking ---------------------------------------------------------------------------------------

void GiRenderer::StartBake(float spacing)
{
    CancelBake();
    m_BakeResult.reset();
    m_BakeError.clear();
    m_Bake          = std::make_unique<Bake>();
    m_Bake->spacing = spacing;
}

void GiRenderer::CancelBake()
{
    if (!m_Bake)
        return;
    ReleaseGrid(m_Bake->grid);
    if (m_Bake->readback)
        m_Renderer.DeferRelease(std::move(m_Bake->readback));
    m_Bake.reset();
}

float GiRenderer::BakeProgress() const
{
    if (!m_Bake || !m_Bake->started)
        return 0.0f;
    const auto count = static_cast<float>(std::max(m_Bake->grid.Count(), 1u));
    return std::min((static_cast<float>(m_Bake->pass) + static_cast<float>(m_Bake->next) / count) / static_cast<float>(kBakePasses), 1.0f);
}

void GiRenderer::UpdateBake(VkCommandBuffer cmd, VkDeviceAddress frame)
{
    Bake& bake = *m_Bake;
    if (!bake.started)
        return;
    if (bake.wait > 0) {
        if (--bake.wait == 0)
            FinishBake();
        return;
    }
    const std::uint32_t count = bake.grid.Count();
    const std::uint32_t end   = std::min(bake.next + m_BakeBudget, count);
    m_Chosen.clear();
    for (std::uint32_t slot = bake.next; slot < end; ++slot)
        m_Chosen.push_back(slot);
    // First let light bounce around (older, darker passes fade), then a plain average of the rest.
    Trace(cmd, frame, bake.grid, m_Chosen, 0.0f, bake.pass < kBakeSettle ? 4.0f : static_cast<float>(bake.pass - kBakeSettle + 1));
    bake.next = end;
    if (bake.next < count)
        return;
    bake.next = 0;
    if (++bake.pass < kBakePasses)
        return;
    bake.readback = Buffer(m_Renderer.GetContext(), {.size = bake.grid.probes.Size(), .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                                     .memory = MemoryUsage::Readback, .debugName = "BouncedLightReadback"});
    const VkBufferCopy copy{0, 0, bake.grid.probes.Size()};
    vkCmdCopyBuffer(cmd, bake.grid.probes.Handle(), bake.readback.Handle(), 1, &copy);
    Barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    bake.wait = kFramesInFlight + 1;
}

void GiRenderer::FinishBake()
{
    Bake& bake = *m_Bake;
    bake.readback.Invalidate(0, VK_WHOLE_SIZE);
    BakedGi out{.origin  = bake.grid.origin,
                .spacing = bake.grid.spacing,
                .dims    = glm::uvec3(bake.grid.dims),
                .longest = bake.grid.Longest(),
                .probes  = std::vector<GiBakedProbe>(bake.grid.Count())};
    const auto* probes = static_cast<const Probe*>(bake.readback.Mapped());
    for (std::size_t i = 0; i < out.probes.size(); ++i) {
        const Probe&  p = probes[i];
        GiBakedProbe& b = out.probes[i];
        for (glm::length_t c = 0; c < 3; ++c) {
            b.light[static_cast<std::size_t>(c)]     = glm::packHalf1x16(p.l0[c]);
            b.light[static_cast<std::size_t>(c) + 3] = glm::packHalf1x16(p.lx[c]);
            b.light[static_cast<std::size_t>(c) + 6] = glm::packHalf1x16(p.ly[c]);
            b.light[static_cast<std::size_t>(c) + 9] = glm::packHalf1x16(p.lz[c]);
        }
        for (std::size_t t = 0; t < kRays; ++t) {
            const glm::vec2 m   = glm::unpackUnorm2x16(p.distances[t]);
            b.distances[2 * t]     = glm::packUnorm1x8(m.x);
            b.distances[2 * t + 1] = glm::packUnorm1x8(std::sqrt(std::max(m.y - m.x * m.x, 0.0f)));
        }
        b.valid = p.ly.w <= 0.25f ? 1u : 0u;
    }
    m_BakeResult = std::move(out);
    CancelBake();
}

void GiRenderer::SetBaked(std::shared_ptr<const BakedGi> baked)
{
    if (baked == m_Baked)
        return;
    ReleaseGrid(m_BakedGrid);
    m_BakedUpload.clear();
    m_Baked = std::move(baked);
    if (!m_Baked)
        return;
    m_BakedGrid.origin  = m_Baked->origin;
    m_BakedGrid.spacing = m_Baked->spacing;
    m_BakedGrid.dims    = glm::ivec3(m_Baked->dims);
    m_BakedGrid.longest = m_Baked->longest;
    if (m_BakedGrid.Count() == 0 || m_BakedGrid.Count() != m_Baked->probes.size()) {
        m_BakedGrid = {};
        m_Baked.reset();
        return;
    }
    CreateGrid(m_BakedGrid, "BouncedLightBaked");
    m_BakedUpload.resize(m_Baked->probes.size() * sizeof(Probe));
    for (std::uint32_t i = 0; i < m_Baked->probes.size(); ++i) {
        const GiBakedProbe& b = m_Baked->probes[i];
        Probe               p;
        for (glm::length_t c = 0; c < 3; ++c) {
            p.l0[c] = glm::unpackHalf1x16(b.light[static_cast<std::size_t>(c)]);
            p.lx[c] = glm::unpackHalf1x16(b.light[static_cast<std::size_t>(c) + 3]);
            p.ly[c] = glm::unpackHalf1x16(b.light[static_cast<std::size_t>(c) + 6]);
            p.lz[c] = glm::unpackHalf1x16(b.light[static_cast<std::size_t>(c) + 9]);
        }
        p.l0.w = 1.0f;
        p.lx.w = std::bit_cast<float>(CellKey(CellOf(i, glm::ivec3(0), m_BakedGrid.dims)));
        p.ly.w = b.valid != 0 ? 0.0f : 1.0f;
        for (std::size_t t = 0; t < kRays; ++t) {
            const float mean = glm::unpackUnorm1x8(b.distances[2 * t]), deviation = glm::unpackUnorm1x8(b.distances[2 * t + 1]);
            p.distances[t] = glm::packUnorm2x16(glm::vec2(mean, std::min(mean * mean + deviation * deviation, 1.0f)));
        }
        std::memcpy(m_BakedUpload.data() + std::size_t{i} * sizeof(Probe), &p, sizeof p);
    }
}

} // namespace Engine
