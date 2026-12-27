#pragma once
#include "Engine/Assets/AssetHandle.h"
#include "Engine/Assets/AssetLeaseCache.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/Vulkan/Buffer.h"
#include "Engine/Renderer/Vulkan/Pipeline.h"
#include "Engine/Sprites/Sprite.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

class AssetManager;
class Frustum;
class Scene;

struct GpuSprite { // mirrors SpriteInstance in sprite.glsl
    glm::vec3     corner{0.0f};
    std::uint32_t texture = 0; // texture table entry
    glm::vec3     right{0.0f};
    std::uint32_t flags = 0;
    glm::vec3     up{0.0f};
    float         padding = 0.0f;
    glm::vec4     cell{0.0f};   // of the image: left, top, width, height (0..1)
    glm::vec4     color{1.0f};
    glm::vec4     motion{0.0f}; // xyz: way since the last frame, w: repetitions in x
    glm::vec4     info{1.0f};   // x: repetitions in y, zw: pixels of the image
};
static_assert(sizeof(GpuSprite) == 112);

// Draws the Sprite components inside the lighting pass: flat pictures, alpha blended back to front
// (order, then depth), tested against the depth of the 3D scene but not written to it.
class SpriteBatch {
public:
    SpriteBatch(Renderer& renderer, AssetManager& assets, VkFormat colorFormat, VkFormat velocityFormat, VkFormat depthFormat);
    ~SpriteBatch();
    SpriteBatch(const SpriteBatch&)            = delete;
    SpriteBatch& operator=(const SpriteBatch&) = delete;

    void CreatePipelines(); // also on shader hot reload
    // Outside a rendering scope: gathers what the camera sees.
    void Prepare(const Scene& scene, const CameraData& camera, const Frustum& frustum, bool parallax, std::uint32_t frameIndex);
    void Draw(VkCommandBuffer cmd, VkDeviceAddress frameAddress, std::uint32_t frameIndex) const;

    // What the last Prepare draws, back to front (picking and outlines of the editor).
    [[nodiscard]] const std::vector<SpriteQuad>& Quads() const { return m_Quads; }

private:
    Renderer&                       m_Renderer;
    AssetManager&                   m_Assets;
    VkFormat                        m_ColorFormat, m_VelocityFormat, m_DepthFormat;
    Pipeline                        m_Pipeline;
    AssetLeaseCache<TextureHandle>  m_Textures; // by path
    std::array<Buffer, kFramesInFlight> m_Instances;
    std::vector<SpriteQuad>         m_Quads;
    struct Last {
        glm::vec3     corner{0.0f};
        std::uint64_t frame = 0;
    };
    std::unordered_map<Entity, Last> m_Last; // where sprites were (motion vectors)
    std::uint64_t                    m_Frame = 0;
};

} // namespace Engine
