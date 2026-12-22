#include "Renderer/ParticleRenderer.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Engine/Renderer/Vulkan/Bindless.h"
#include "Engine/Renderer/Vulkan/VkUtils.h"
#include "Engine/Scene/Frustum.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <exception>
#include <numeric>

namespace Engine {

namespace {

struct ParticlePush { // mirrors ParticlePush in particle.glsl
    VkDeviceAddress frame;
    VkDeviceAddress data;
    std::uint32_t   first;
    std::uint32_t   texture;
    std::uint32_t   columns;
    std::uint32_t   rows;
    std::uint32_t   facing;
    std::uint32_t   flags;
    float           stretch;
    float           softness;
    glm::vec4       axis;
    std::uint32_t   depthTexture;
    std::uint32_t   material;
    std::uint32_t   count;
    float           pad0;
    VkDeviceAddress order;
    VkDeviceAddress params;
};
static_assert(sizeof(ParticlePush) == 96);

struct SimulatePush { // mirrors ParticleSimulatePush in particle_simulate.comp
    VkDeviceAddress params;
    VkDeviceAddress state;
    VkDeviceAddress spawns;
    VkDeviceAddress result;
    std::uint32_t   mode;
    std::uint32_t   count;
};
static_assert(sizeof(SimulatePush) == 40);

struct SortPush { // mirrors ParticleSortPush in particle_sort.comp
    VkDeviceAddress particles;
    VkDeviceAddress entries;
    glm::vec3       camera;
    std::uint32_t   mode;
    std::uint32_t   count;
    std::uint32_t   size;
};
static_assert(sizeof(SortPush) == 40);
static_assert(kGpuParticleCurveSamples == ENGINE_PGPU_CURVE_SAMPLES);

// The buffers of a GPU emitter, kept alive by its feed.
struct GpuParticleStorage {
    explicit GpuParticleStorage(Renderer& r) : renderer(r) {}
    ~GpuParticleStorage()
    {
        for (Buffer* b : {&state, &output})
            if (*b)
                renderer.DeferRelease(std::move(*b));
    }
    GpuParticleStorage(const GpuParticleStorage&)            = delete;
    GpuParticleStorage& operator=(const GpuParticleStorage&) = delete;

    Renderer&     renderer;
    Buffer        state;  // GpuParticleState per slot
    Buffer        output; // GpuParticle per slot
    std::uint32_t capacity = 0;
};

GpuParticleStorage* Storage(const ParticleBatch& b)
{
    return static_cast<GpuParticleStorage*>(b.gpu->storage.get());
}

MaterialShader VertexShaderOf(ParticleRenderType type)
{
    return type == ParticleRenderType::Mesh     ? MaterialShader::ParticleMesh
           : type == ParticleRenderType::Ribbon ? MaterialShader::ParticleRibbon
                                                : MaterialShader::ParticleSprite;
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
    VkDependencyInfo dep{};
    dep.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers    = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);
}

constexpr VkPipelineStageFlags2 kCompute  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr VkPipelineStageFlags2 kVertex   = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
constexpr VkPipelineStageFlags2 kTransfer = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
constexpr VkAccessFlags2        kRead     = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
constexpr VkAccessFlags2        kWrite    = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;

constexpr std::size_t Align16(std::size_t bytes) { return (bytes + 15) & ~std::size_t{15}; }

// Flags and facing modes: engine_shared.h (PARTICLE_* / FACING_* in particle.glsl).
constexpr std::uint32_t kSoft     = ENGINE_PARTICLE_SOFT;
constexpr std::uint32_t kTextured = ENGINE_PARTICLE_TEXTURED;
constexpr std::uint32_t kAdditive = ENGINE_PARTICLE_ADDITIVE;
constexpr std::uint32_t kShade    = ENGINE_PARTICLE_SHADE;
constexpr std::uint32_t kAlign    = ENGINE_PARTICLE_ALIGN;
constexpr std::uint32_t kRepeat   = ENGINE_PARTICLE_REPEAT;
constexpr std::uint32_t kSorted   = ENGINE_PARTICLE_SORTED;
constexpr std::uint32_t kMesh     = ENGINE_PARTICLE_MESH;
static_assert(static_cast<std::uint32_t>(ParticleFacing::Camera) == ENGINE_PARTICLE_FACING_CAMERA &&
                  static_cast<std::uint32_t>(ParticleFacing::Velocity) == ENGINE_PARTICLE_FACING_VELOCITY &&
                  static_cast<std::uint32_t>(ParticleFacing::Axis) == ENGINE_PARTICLE_FACING_AXIS &&
                  static_cast<std::uint32_t>(ParticleFacing::Count) == ENGINE_PARTICLE_FACING_RIBBON,
              "ParticleFacing is passed to the shaders as it is; ribbons use the next value");

} // namespace

ParticleRenderer::ParticleRenderer(Renderer& renderer, const AssetManager& assets, VkFormat colorFormat,
                                   VkFormat velocityFormat, VkFormat depthFormat)
    : m_Renderer(renderer), m_Assets(assets), m_ColorFormat(colorFormat), m_VelocityFormat(velocityFormat),
      m_DepthFormat(depthFormat)
{
    CreatePipelines();
}

ParticleRenderer::~ParticleRenderer()
{
    for (auto* set : {&m_Sprite, &m_Ribbon, &m_Mesh})
        for (Pipeline& p : *set)
            if (p)
                m_Renderer.DeferRelease(std::move(p));
    ReleaseUnusedMaterialPipelines(true);
    for (auto* set : {&m_Particles, &m_Ribbons, &m_SimulateData, &m_Params})
        for (Buffer& b : *set)
            if (b)
                m_Renderer.DeferRelease(std::move(b));
    for (Pipeline* p : {&m_Simulate, &m_Sort})
        if (*p)
            m_Renderer.DeferRelease(std::move(*p));
    if (m_Order)
        m_Renderer.DeferRelease(std::move(m_Order));
}

void ParticleRenderer::CreatePipelines()
{
    const VkDevice         device = m_Renderer.GetContext().Device();
    const VkPipelineLayout layout = m_Renderer.GetBindless().PipelineLayout();
    std::array<Pipeline, 2> sprite, ribbon, mesh;
    for (int i = 0; i < 2; ++i) {
        const BlendMode blend = i == 0 ? BlendMode::Alpha : BlendMode::Additive;
        // Depth tested against the scene (reverse-Z), never written: particles overlap freely.
        sprite[i] = GraphicsPipelineBuilder{}
                        .SetShaders(ShaderPath("particle.vert.spv"), ShaderPath("particle.frag.spv"))
                        .AddColorAttachment(m_ColorFormat)
                        .AddColorAttachment(m_VelocityFormat)
                        .SetDepthFormat(m_DepthFormat)
                        .SetDepth(true, false, VK_COMPARE_OP_GREATER_OR_EQUAL)
                        .SetBlend(blend)
                        .SetAttachmentBlend(1, BlendMode::Coverage)
                        .SetDebugName(i == 0 ? "ParticleSprite" : "ParticleSpriteAdd")
                        .Build(device, layout);
        ribbon[i] = GraphicsPipelineBuilder{}
                        .SetShaders(ShaderPath("particle_ribbon.vert.spv"), ShaderPath("particle.frag.spv"))
                        .AddColorAttachment(m_ColorFormat)
                        .AddColorAttachment(m_VelocityFormat)
                        .SetDepthFormat(m_DepthFormat)
                        .SetDepth(true, false, VK_COMPARE_OP_GREATER_OR_EQUAL)
                        .SetBlend(blend)
                        .SetAttachmentBlend(1, BlendMode::Coverage)
                        .SetDebugName(i == 0 ? "ParticleRibbon" : "ParticleRibbonAdd")
                        .Build(device, layout);
        mesh[i] = GraphicsPipelineBuilder{}
                      .SetShaders(ShaderPath("particle_mesh.vert.spv"), ShaderPath("particle_mesh.frag.spv"))
                      .AddColorAttachment(m_ColorFormat)
                      .AddColorAttachment(m_VelocityFormat)
                      .SetDepthFormat(m_DepthFormat)
                      .SetDepth(true, false, VK_COMPARE_OP_GREATER_OR_EQUAL)
                      .SetCulling(VK_CULL_MODE_BACK_BIT)
                      .SetBlend(blend)
                      .SetAttachmentBlend(1, BlendMode::Coverage)
                      .SetDebugName(i == 0 ? "ParticleMesh" : "ParticleMeshAdd")
                      .Build(device, layout);
    }
    Pipeline   simulate = CreateComputePipeline(device, layout, ShaderPath("particle_simulate.comp.spv"), "ParticleSimulate");
    Pipeline   sort     = CreateComputePipeline(device, layout, ShaderPath("particle_sort.comp.spv"), "ParticleSort");
    for (auto [current, fresh] : {std::pair{&m_Simulate, &simulate}, std::pair{&m_Sort, &sort}}) {
        if (*current)
            m_Renderer.DeferRelease(std::move(*current));
        *current = std::move(*fresh);
    }
    const auto replace = [&](std::array<Pipeline, 2>& current, std::array<Pipeline, 2>& fresh) {
        for (int i = 0; i < 2; ++i) {
            if (current[i])
                m_Renderer.DeferRelease(std::move(current[i]));
            current[i] = std::move(fresh[i]);
        }
    };
    replace(m_Sprite, sprite);
    replace(m_Ribbon, ribbon);
    replace(m_Mesh, mesh);
}

const Pipeline* ParticleRenderer::PrepareMaterial(const MaterialAsset& material, const ParticleBatch& batch)
{
    const MaterialShaders& shaders  = *material.shaders;
    const MaterialShader   vertex   = VertexShaderOf(batch.render.type);
    MaterialPipeline&      entry    = m_MaterialPipelines[{shaders.key, vertex}];
    entry.lastUsed                  = m_Frame;
    if (!entry.pipeline && !entry.failed) {
        try {
            const bool cull = batch.render.type == ParticleRenderType::Mesh && !material.settings.twoSided;
            entry.pipeline  = GraphicsPipelineBuilder{}
                                 .SetShaderCode(shaders.Get(vertex), shaders.Get(MaterialShader::ParticlePixel))
                                 .AddColorAttachment(m_ColorFormat)
                                 .AddColorAttachment(m_VelocityFormat)
                                 .SetDepthFormat(m_DepthFormat)
                                 .SetDepth(true, false, VK_COMPARE_OP_GREATER_OR_EQUAL)
                                 .SetCulling(cull ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE)
                                 .SetBlend(material.settings.blendMode == MaterialBlendMode::Additive ? BlendMode::Additive : BlendMode::Alpha)
                                 .SetAttachmentBlend(1, BlendMode::Coverage)
                                 .SetDebugName("ParticleMaterial")
                                 .Build(m_Renderer.GetContext().Device(), m_Renderer.GetBindless().PipelineLayout());
        } catch (const std::exception& e) {
            ENGINE_ERROR("Particle material pipeline: {}", e.what());
            entry.failed = true;
        }
    }
    return entry.failed ? nullptr : &entry.pipeline;
}

void ParticleRenderer::ReleaseUnusedMaterialPipelines(bool all)
{
    std::erase_if(m_MaterialPipelines, [&](auto& item) {
        if (!all && m_Frame - item.second.lastUsed < 240)
            return false;
        if (item.second.pipeline)
            m_Renderer.DeferRelease(std::move(item.second.pipeline));
        return true;
    });
}

void ParticleRenderer::Ensure(Buffer& buffer, std::size_t bytes, const char* name)
{
    if (buffer && buffer.Size() >= bytes)
        return;
    if (buffer)
        m_Renderer.DeferRelease(std::move(buffer));
    const std::size_t size = std::max<std::size_t>(bytes + bytes / 2, 64 * 1024);
    buffer = Buffer(m_Renderer.GetContext(), {.size      = size,
                                              .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                              .memory    = MemoryUsage::Upload,
                                              .debugName = name});
}

void ParticleRenderer::Simulate(VkCommandBuffer cmd, const ParticleRenderData& data, std::uint32_t frameIndex)
{
    struct Job {
        GpuParticleFeed*      feed    = nullptr;
        GpuParticleStorage*   storage = nullptr;
        GpuParticleFeed::Work work;
        std::size_t           params = 0, spawns = 0; // offsets in the data buffer
    };
    std::vector<Job> jobs;
    std::size_t      bytes = 0;
    for (const ParticleBatch& b : data.batches) {
        if (!b.gpu)
            continue;
        Job job{.feed = b.gpu.get(), .storage = nullptr, .work = {}};
        if (!job.feed->Take(job.work))
            continue;
        if (!job.feed->storage) {
            if (job.work.range == 0)
                continue;
            job.feed->storage = std::make_shared<GpuParticleStorage>(m_Renderer);
        }
        job.storage = Storage(b);
        job.params  = bytes;
        bytes += Align16(sizeof(GpuParticleParams) + job.feed->ops.size() * sizeof(GpuParticleOp));
        job.spawns = bytes;
        bytes += job.work.spawns.size() * sizeof(GpuParticleState);
        jobs.push_back(std::move(job));
    }
    if (jobs.empty())
        return;

    Buffer& upload = m_SimulateData[frameIndex];
    Ensure(upload, bytes, "ParticleSimulateData");
    auto* mapped = static_cast<std::byte*>(upload.Mapped());
    // The buffers are shared by the frames in flight: wait for the last frame's draws and simulation.
    Barrier(cmd, kCompute | kVertex, kWrite, kCompute | kTransfer,
            kRead | kWrite | VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    bool grown = false;
    for (Job& job : jobs) {
        job.feed->params.elapsed = job.work.elapsed;
        std::memcpy(mapped + job.params, &job.feed->params, sizeof(GpuParticleParams));
        if (!job.feed->ops.empty())
            std::memcpy(mapped + job.params + sizeof(GpuParticleParams), job.feed->ops.data(), job.feed->ops.size() * sizeof(GpuParticleOp));
        if (!job.work.spawns.empty())
            std::memcpy(mapped + job.spawns, job.work.spawns.data(), job.work.spawns.size() * sizeof(GpuParticleState));

        GpuParticleStorage& s = *job.storage;
        if (job.work.range <= s.capacity)
            continue;
        const std::uint32_t capacity = std::max(std::bit_ceil(job.work.range), 256u);
        Buffer state(m_Renderer.GetContext(), {.size      = capacity * sizeof(GpuParticleState),
                                               .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                                            VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                               .debugName = "GpuParticleState"});
        const VkDeviceSize kept = s.capacity * sizeof(GpuParticleState);
        if (kept > 0) {
            const VkBufferCopy copy{.srcOffset = 0, .dstOffset = 0, .size = kept};
            vkCmdCopyBuffer(cmd, s.state.Handle(), state.Handle(), 1, &copy);
        }
        vkCmdFillBuffer(cmd, state.Handle(), kept, VK_WHOLE_SIZE, 0); // lifetime 0: dead
        if (s.state)
            m_Renderer.DeferRelease(std::move(s.state));
        if (s.output)
            m_Renderer.DeferRelease(std::move(s.output));
        s.state    = std::move(state);
        s.output   = Buffer(m_Renderer.GetContext(), {.size      = capacity * sizeof(GpuParticle),
                                                      .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                      .debugName = "GpuParticles"});
        s.capacity = capacity;
        grown      = true;
    }
    upload.Flush(0, bytes);
    if (grown)
        Barrier(cmd, kTransfer, VK_ACCESS_2_TRANSFER_WRITE_BIT, kCompute, kRead | kWrite);

    const VkPipelineLayout layout = m_Renderer.GetBindless().PipelineLayout();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_Simulate.Handle());
    const auto dispatch = [&](const Job& job, std::uint32_t mode, std::uint32_t count) {
        if (count == 0)
            return;
        const SimulatePush push{.params = upload.Address() + job.params,
                                .state  = job.storage->state.Address(),
                                .spawns = upload.Address() + job.spawns,
                                .result = job.storage->output.Address(),
                                .mode   = mode,
                                .count  = count};
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (count + ENGINE_PGPU_GROUP_SIZE - 1) / ENGINE_PGPU_GROUP_SIZE, 1, 1);
    };
    for (const Job& job : jobs)
        dispatch(job, ENGINE_PGPU_MODE_SPAWN, static_cast<std::uint32_t>(job.work.spawns.size()));
    Barrier(cmd, kCompute, kWrite, kCompute, kRead | kWrite);
    for (const Job& job : jobs)
        dispatch(job, ENGINE_PGPU_MODE_UPDATE, job.work.range);
    Barrier(cmd, kCompute, kWrite, kCompute | kVertex, kRead);
}

void ParticleRenderer::SortGpu(VkCommandBuffer cmd, const glm::vec3& camera)
{
    struct Job {
        BatchDraw*    draw   = nullptr;
        std::size_t   offset = 0;
    };
    std::vector<Job> jobs;
    std::size_t      entries = 0;
    std::uint32_t    largest = 0;
    for (BatchDraw& draw : m_Draws) {
        const ParticleBatch& b = m_Data->batches[draw.batch];
        if (!b.gpu || draw.count < 2 || !draw.sorted)
            continue;
        jobs.push_back({&draw, entries});
        entries += (draw.count + 1u) & ~1u;
        largest = std::max(largest, draw.count);
    }
    if (jobs.empty())
        return;
    const std::size_t bytes = entries * 2 * sizeof(std::uint32_t);
    if (!m_Order || m_Order.Size() < bytes) {
        if (m_Order)
            m_Renderer.DeferRelease(std::move(m_Order));
        m_Order = Buffer(m_Renderer.GetContext(), {.size      = std::max<std::size_t>(bytes + bytes / 2, 4096),
                                                   .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                   .debugName = "ParticleOrder"});
    }
    Barrier(cmd, kCompute | kVertex, kWrite, kCompute, kRead | kWrite); // the last frame still draws with it

    const VkPipelineLayout layout = m_Renderer.GetBindless().PipelineLayout();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_Sort.Handle());
    constexpr std::uint32_t kBlock = 2 * ENGINE_PGPU_SORT_GROUP;
    // One step for every emitter that still needs it (`size` larger than twice its count: nothing to merge).
    const auto step = [&](std::uint32_t mode, std::uint32_t size, std::uint32_t merged) {
        for (const Job& job : jobs) {
            const std::uint32_t count = job.draw->count;
            if (merged / 2 >= count)
                continue;
            job.draw->order = m_Order.Address() + job.offset * 2 * sizeof(std::uint32_t);
            const SortPush push{.particles = Storage(m_Data->batches[job.draw->batch])->output.Address(),
                                .entries   = job.draw->order,
                                .camera    = camera,
                                .mode      = mode,
                                .count     = count,
                                .size      = size};
            // Pair steps: one invocation per pair, whole blocks.
            const std::uint32_t threads = mode == ENGINE_PGPU_SORT_KEYS ? count
                                        : size == 0 ? (count + kBlock - 1) / kBlock * ENGINE_PGPU_SORT_GROUP
                                                    : (count + size - 1) / size * (size / 2);
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
            vkCmdDispatch(cmd, (threads + ENGINE_PGPU_SORT_GROUP - 1) / ENGINE_PGPU_SORT_GROUP, 1, 1);
        }
        Barrier(cmd, kCompute, kWrite, kCompute, kRead | kWrite);
    };
    step(ENGINE_PGPU_SORT_KEYS, 0, 0);
    step(ENGINE_PGPU_SORT_LOCAL, 0, 0);
    for (std::uint32_t merged = kBlock * 2; merged / 2 < largest; merged *= 2) {
        step(ENGINE_PGPU_SORT_FLIP, merged, merged);
        for (std::uint32_t size = merged / 2; size > kBlock; size /= 2)
            step(ENGINE_PGPU_SORT_DISPERSE, size, merged);
        step(ENGINE_PGPU_SORT_FINISH, 0, merged);
    }
    Barrier(cmd, kCompute, kWrite, kVertex, kRead);
}

void ParticleRenderer::Prepare(VkCommandBuffer cmd, const ParticleRenderData& data, const Frustum& frustum, const glm::vec3& camera,
                               std::uint32_t frameIndex)
{
    m_Stats = {};
    m_Data  = &data;
    m_Draws.clear();
    Simulate(cmd, data, frameIndex);
    // Visible batches, far to near (alpha blending composes back to front; additive does not care).
    ++m_Frame;
    ReleaseUnusedMaterialPipelines(false);
    std::vector<const MaterialAsset*>            materials(data.batches.size(), nullptr);
    std::vector<std::pair<float, std::uint32_t>> visible;
    for (std::uint32_t i = 0; i < data.batches.size(); ++i) {
        const ParticleBatch& b = data.batches[i];
        glm::vec3 reach(0.0f);
        if (b.material) {
            const MaterialAsset* material = m_Assets.Get(b.material);
            const bool ready = material && material->shaders && material->shaders->Has(VertexShaderOf(b.render.type));
            if (!ready && m_Assets.State(b.material) != AssetState::Failed)
                continue; // still loading
            materials[i] = ready ? material : nullptr;
            reach        = glm::vec3(ready ? std::max(material->settings.maxDisplacement, 0.0f) : 0.0f);
        }
        if (b.count == 0 || !frustum.Intersects(Aabb{b.boundsMin - reach, b.boundsMax + reach}))
            continue;
        const glm::vec3 center = (b.boundsMin + b.boundsMax) * 0.5f;
        const glm::vec3 d      = center - camera;
        visible.emplace_back(glm::dot(d, d), i);
    }
    std::ranges::sort(visible, std::greater{}, &std::pair<float, std::uint32_t>::first);

    std::size_t particles = 0, points = 0;
    for (const auto& [distance, i] : visible) {
        const ParticleBatch& b = data.batches[i];
        if (!b.gpu)
            (b.render.type == ParticleRenderType::Ribbon ? points : particles) += b.count;
    }
    Buffer& particleBuffer = m_Particles[frameIndex];
    Buffer& ribbonBuffer   = m_Ribbons[frameIndex];
    if (particles > 0)
        Ensure(particleBuffer, particles * sizeof(GpuParticle), "ParticleInstances");
    if (points > 0)
        Ensure(ribbonBuffer, points * sizeof(GpuRibbonPoint), "ParticleRibbons");
    auto*         particleOut = particles > 0 ? static_cast<GpuParticle*>(particleBuffer.Mapped()) : nullptr;
    auto*         ribbonOut   = points > 0 ? static_cast<GpuRibbonPoint*>(ribbonBuffer.Mapped()) : nullptr;
    std::uint32_t particleAt = 0, ribbonAt = 0;
    std::vector<glm::vec4>                                    params;
    std::vector<std::pair<const MaterialAsset*, std::uint32_t>> blocks; // emitters share a material's block
    for (const auto& [distance, i] : visible) {
        const ParticleBatch& b = data.batches[i];
        BatchDraw            draw{.batch = i, .count = b.count};
        if (const MaterialAsset* material = materials[i]) {
            draw.material = PrepareMaterial(*material, b);
            const auto known = std::ranges::find(blocks, material, &std::pair<const MaterialAsset*, std::uint32_t>::first);
            draw.params      = known != blocks.end() ? known->second : static_cast<std::uint32_t>(params.size());
            if (known == blocks.end()) {
                blocks.emplace_back(material, draw.params);
                params.insert(params.end(), material->block.begin(), material->block.end());
            }
        }
        const bool additive = draw.material ? materials[i]->settings.blendMode == MaterialBlendMode::Additive
                                            : b.render.blend == ParticleBlend::Additive;
        draw.sorted         = b.render.sort && !additive;
        if (b.gpu) {
            if (!Storage(b) || b.count > Storage(b)->capacity)
                continue;
            m_Stats.particles += b.gpu->Alive();
            m_Stats.gpuParticles += b.gpu->Alive();
        } else if (b.render.type == ParticleRenderType::Ribbon) {
            draw.ribbon = true;
            draw.first  = ribbonAt;
            std::memcpy(ribbonOut + ribbonAt, data.ribbonPoints.data() + b.first, b.count * sizeof(GpuRibbonPoint));
            ribbonAt += b.count;
            m_Stats.ribbonPoints += b.count;
        } else {
            draw.first = particleAt;
            const GpuParticle* source = data.particles.data() + b.first;
            if (draw.sorted && b.count > 1) {
                m_CpuOrder.resize(b.count);
                std::iota(m_CpuOrder.begin(), m_CpuOrder.end(), 0u);
                std::vector<float> keys(b.count);
                for (std::uint32_t k = 0; k < b.count; ++k) {
                    const glm::vec3 d = source[k].position - camera;
                    keys[k]           = glm::dot(d, d);
                }
                std::ranges::sort(m_CpuOrder, [&](std::uint32_t x, std::uint32_t y) { return keys[x] > keys[y]; });
                for (std::uint32_t k = 0; k < b.count; ++k)
                    particleOut[particleAt + k] = source[m_CpuOrder[k]];
            } else {
                std::memcpy(particleOut + particleAt, source, b.count * sizeof(GpuParticle));
            }
            particleAt += b.count;
            m_Stats.particles += b.count;
        }
        m_Draws.push_back(draw);
    }
    if (particleAt > 0)
        particleBuffer.Flush(0, particleAt * sizeof(GpuParticle));
    if (ribbonAt > 0)
        ribbonBuffer.Flush(0, ribbonAt * sizeof(GpuRibbonPoint));
    if (!params.empty()) {
        Ensure(m_Params[frameIndex], params.size() * sizeof(glm::vec4), "ParticleMaterialParams");
        std::memcpy(m_Params[frameIndex].Mapped(), params.data(), params.size() * sizeof(glm::vec4));
        m_Params[frameIndex].Flush(0, params.size() * sizeof(glm::vec4));
    }
    SortGpu(cmd, camera);
    m_Stats.batches = static_cast<std::uint32_t>(m_Draws.size());
}

void ParticleRenderer::Draw(VkCommandBuffer cmd, VkDeviceAddress frameAddress, std::uint32_t depthSlot, std::uint32_t frameIndex)
{
    if (!m_Data || m_Draws.empty())
        return;
    const VkPipelineLayout layout       = m_Renderer.GetBindless().PipelineLayout();
    VkPipeline             bound        = VK_NULL_HANDLE;
    bool                   indexBound   = false;
    const auto             bind         = [&](const Pipeline& pipeline) {
        if (pipeline.Handle() != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Handle());
            bound = pipeline.Handle();
        }
    };
    for (const BatchDraw& draw : m_Draws) {
        const ParticleBatch&  b      = m_Data->batches[draw.batch];
        const ParticleRender& r      = b.render;
        const int             blend  = r.blend == ParticleBlend::Additive ? 1 : 0;
        ParticlePush          push{};
        push.frame        = frameAddress;
        push.first        = draw.first;
        push.count        = draw.count;
        push.columns      = std::max(r.columns, 1u);
        push.rows         = std::max(r.rows, 1u);
        push.facing       = static_cast<std::uint32_t>(r.facing);
        push.stretch      = r.stretch;
        push.softness     = r.softness;
        push.axis         = glm::vec4(glm::length(r.axis) > 1e-6f ? glm::normalize(r.axis) : glm::vec3(0, 1, 0), r.cameraFade);
        push.depthTexture = depthSlot;
        push.flags        = (r.softness > 0.0f ? kSoft : 0u) | (blend ? kAdditive : 0u);
        if (b.texture) {
            push.texture = m_Assets.TableEntry(b.texture);
            push.flags |= kTextured;
        }
        if (draw.material) {
            push.params   = m_Params[frameIndex].Address();
            push.material = draw.params;
        }
        if (draw.ribbon) {
            if (draw.count < 2)
                continue;
            push.data   = m_Ribbons[frameIndex].Address();
            push.facing = ENGINE_PARTICLE_FACING_RIBBON;
            push.flags |= r.ribbonUv == RibbonUv::Tile ? kRepeat : 0u;
            bind(draw.material ? *draw.material : m_Ribbon[blend]);
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
            vkCmdDraw(cmd, 6 * (draw.count - 1), 1, 0, 0);
            ++m_Stats.drawCalls;
            continue;
        }
        push.data  = b.gpu ? Storage(b)->output.Address() : m_Particles[frameIndex].Address();
        push.order = draw.order;
        push.flags |= draw.order != 0 ? kSorted : 0u;
        if (r.type == ParticleRenderType::Sprite) {
            bind(draw.material ? *draw.material : m_Sprite[blend]);
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
            vkCmdDraw(cmd, 6, draw.count, 0, 0);
            ++m_Stats.drawCalls;
            continue;
        }
        // Mesh particles: every submesh of the mesh, instanced over the batch.
        const ResolvedMesh resolved = m_Assets.ResolveMesh(b.mesh, r.meshIndex);
        if (!resolved.model || resolved.placeholder || resolved.meshIndex >= resolved.model->meshes.size())
            continue;
        const Model& model = *resolved.model;
        const Mesh&  mesh  = model.meshes[resolved.meshIndex];
        push.flags |= kMesh | (r.shade ? kShade : 0u) | (r.alignToVelocity ? kAlign : 0u);
        bind(draw.material ? *draw.material : m_Mesh[blend]);
        if (!indexBound) {
            vkCmdBindIndexBuffer(cmd, m_Renderer.Geometry().IndexBuffer(), 0, VK_INDEX_TYPE_UINT32);
            indexBound = true;
        }
        for (std::size_t k = 0; k < mesh.submeshes.size(); ++k) {
            const std::size_t record = mesh.firstGpuSubmesh - model.submeshes.offset + k;
            if (record >= model.gpuSubmeshes.size())
                break;
            const GpuSubmesh& s = model.gpuSubmeshes[record];
            push.material       = draw.material ? draw.params : s.material;
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
            vkCmdDrawIndexed(cmd, s.indexCount, draw.count, s.firstIndex, s.vertexOffset, 0);
            ++m_Stats.drawCalls;
        }
    }
}

} // namespace Engine
