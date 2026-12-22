#pragma once
#include "Engine/Assets/AssetHandle.h"
#include "Engine/Material/MaterialAsset.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/Vulkan/Buffer.h"
#include "Engine/Renderer/Vulkan/Pipeline.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace Engine {

class AssetManager;
class Frustum;
struct ParticleBatch;
struct ParticleRenderData;

struct ParticleRenderStats {
    std::uint32_t batches   = 0; // drawn (after frustum culling)
    std::uint32_t particles = 0; // sprites + mesh instances
    std::uint32_t gpuParticles = 0; // of these: simulated on the GPU (alive by their lifetime)
    std::uint32_t ribbonPoints = 0;
    std::uint32_t drawCalls = 0;
};

// Draws ParticleWorld render data inside the lighting pass (HDR target, read-only depth): sprite
// quads, ribbon strips and mesh instances, unlit, alpha-blended (back to front) or additive. The
// particle data is copied into per-frame host-visible buffers (grown on demand).
//
// GPU emitters (ParticleBatch::gpu) keep their particles in device-local buffers owned by the feed:
// Prepare records their simulation (once per world update, whichever view comes first) and their
// draw order for this view.
//
// Custom materials (ParticleBatch::material) replace texture, blending and shading of a batch: their
// pipelines are built on first use, their parameter blocks go into a per-frame buffer. Batches wait
// for their material to load; a broken one falls back to the built-in look.
class ParticleRenderer {
public:
    // Color attachments: HDR (blended) + motion vectors (blended by coverage, TAA).
    ParticleRenderer(Renderer& renderer, const AssetManager& assets, VkFormat colorFormat, VkFormat velocityFormat,
                     VkFormat depthFormat);
    ~ParticleRenderer();

    ParticleRenderer(const ParticleRenderer&)            = delete;
    ParticleRenderer& operator=(const ParticleRenderer&) = delete;

    void CreatePipelines(); // also on shader hot reload
    // Outside a rendering scope: copies + sorts this frame's particles, simulates GPU emitters.
    void Prepare(VkCommandBuffer cmd, const ParticleRenderData& data, const Frustum& frustum, const glm::vec3& camera, std::uint32_t frameIndex);
    // Inside the lighting pass (bindless bound).
    void Draw(VkCommandBuffer cmd, VkDeviceAddress frameAddress, std::uint32_t depthSlot, std::uint32_t frameIndex);
    [[nodiscard]] const ParticleRenderStats& Stats() const { return m_Stats; }

private:
    struct BatchDraw {
        std::uint32_t batch   = 0; // index into the prepared batches
        std::uint32_t first   = 0; // in this frame's buffer
        std::uint32_t count   = 0;
        bool          ribbon  = false;
        VkDeviceAddress order = 0; // GPU emitters: sorted slots
        bool            sorted = false; // back to front
        const Pipeline* material = nullptr; // custom material
        std::uint32_t   params   = 0;       // its parameter block (vec4 index)
    };
    void Simulate(VkCommandBuffer cmd, const ParticleRenderData& data, std::uint32_t frameIndex);
    void SortGpu(VkCommandBuffer cmd, const glm::vec3& camera);
    struct MaterialPipeline {
        Pipeline      pipeline;
        std::uint64_t lastUsed = 0;
        bool          failed   = false;
    };
    // The pipeline of a batch's custom material; nullptr: draw the built-in look.
    const Pipeline* PrepareMaterial(const MaterialAsset& material, const ParticleBatch& batch);
    void            ReleaseUnusedMaterialPipelines(bool all);
    void Ensure(Buffer& buffer, std::size_t bytes, const char* name);

    Renderer&           m_Renderer;
    const AssetManager& m_Assets;
    VkFormat            m_ColorFormat, m_VelocityFormat, m_DepthFormat;
    std::array<Pipeline, 2> m_Sprite, m_Ribbon, m_Mesh; // [alpha, additive]
    Pipeline                m_Simulate, m_Sort;
    std::array<Buffer, kFramesInFlight> m_Particles, m_Ribbons;
    std::array<Buffer, kFramesInFlight> m_SimulateData; // parameters + new particles of the GPU emitters
    std::array<Buffer, kFramesInFlight> m_Params;       // parameter blocks of the custom materials
    std::map<std::pair<std::uint64_t, MaterialShader>, MaterialPipeline> m_MaterialPipelines; // by shader set
    std::uint64_t                       m_Frame = 0;
    Buffer                              m_Order;        // draw order of the sorted GPU emitters
    const ParticleRenderData* m_Data = nullptr;
    std::vector<BatchDraw>     m_Draws;
    std::vector<std::uint32_t> m_CpuOrder; // scratch
    ParticleRenderStats        m_Stats;
};

} // namespace Engine
