#include "Renderer/SpriteBatch.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/Platform.h"
#include "Engine/Renderer/Vulkan/Bindless.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Frustum.h"
#include "Engine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace Engine {

namespace {
constexpr std::uint32_t kLit    = ENGINE_SPRITE_LIT;
constexpr std::uint32_t kSmooth = ENGINE_SPRITE_SMOOTH;

struct SpritePush { // mirrors SpritePush in sprite.glsl
    VkDeviceAddress frame;
    VkDeviceAddress sprites;
};

bool Finite(const glm::vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
} // namespace

SpriteBatch::SpriteBatch(Renderer& renderer, AssetManager& assets, VkFormat colorFormat, VkFormat velocityFormat, VkFormat depthFormat)
    : m_Renderer(renderer), m_Assets(assets), m_ColorFormat(colorFormat), m_VelocityFormat(velocityFormat), m_DepthFormat(depthFormat),
      m_Textures([&assets](TextureHandle handle) { assets.Release(handle); }, 300)
{
    CreatePipelines();
}

SpriteBatch::~SpriteBatch()
{
    for (Buffer& buffer : m_Instances)
        if (buffer)
            m_Renderer.DeferRelease(std::move(buffer));
}

void SpriteBatch::CreatePipelines()
{
    Pipeline fresh = GraphicsPipelineBuilder{}
                         .SetShaders(ShaderPath("sprite.vert.spv"), ShaderPath("sprite.frag.spv"))
                         .AddColorAttachment(m_ColorFormat)
                         .AddColorAttachment(m_VelocityFormat)
                         .SetDepthFormat(m_DepthFormat)
                         .SetDepth(true, false, VK_COMPARE_OP_GREATER_OR_EQUAL)
                         .SetBlend(BlendMode::Alpha)
                         .SetAttachmentBlend(1, BlendMode::Coverage)
                         .SetDebugName("Sprite")
                         .Build(m_Renderer.GetContext().Device(), m_Renderer.GetBindless().PipelineLayout());
    if (m_Pipeline)
        m_Renderer.DeferRelease(std::move(m_Pipeline));
    m_Pipeline = std::move(fresh);
}

void SpriteBatch::Prepare(const Scene& scene, const CameraData& camera, const Frustum& frustum, bool parallax, std::uint32_t frameIndex)
{
    ++m_Frame;
    m_Quads.clear();
    struct Item {
        SpriteQuad  quad;
        SpriteDepth depth;
        GpuSprite   gpu;
    };
    std::vector<Item> items;
    const Registry&   registry = scene.GetRegistry();
    registry.ViewOf<Sprite, WorldTransform>().Each([&](Entity entity, const Sprite& sprite, const WorldTransform& world) {
        if (sprite.image.empty() || !(sprite.color.a > 0.0f))
            return;
        const TextureHandle handle =
            m_Textures.Acquire(sprite.image, [&] { return m_Assets.LoadTexture(PathFromUtf8(sprite.image), TextureKind::Color); });
        glm::vec2 pixels(64.0f); // a file that cannot be read: the placeholder, about as big as a picture
        if (const Texture* texture = m_Assets.Get(handle))
            pixels = glm::vec2(static_cast<float>(texture->width), static_cast<float>(texture->height));
        else if (m_Assets.State(handle) != AssetState::Failed)
            return; // loading
        SpriteQuad quad = PlaceSprite(sprite, world.matrix, pixels, camera, parallax);
        quad.entity     = entity;
        Aabb box{glm::vec3(1e30f), glm::vec3(-1e30f)};
        for (const glm::vec3& c : quad.Corners()) {
            if (!Finite(c))
                return;
            box.min = glm::min(box.min, c);
            box.max = glm::max(box.max, c);
        }
        Last&           last   = m_Last[entity];
        const glm::vec3 motion = last.frame + 1 == m_Frame ? quad.corner - last.corner : glm::vec3(0.0f);
        last                   = {quad.corner, m_Frame};
        if (!frustum.Intersects(box))
            return;
        const int       columns = std::clamp(sprite.columns, 1, kMaxSpriteCells), rows = std::clamp(sprite.rows, 1, kMaxSpriteCells);
        const int       frame   = std::clamp(sprite.frame, 0, columns * rows - 1);
        const glm::vec2 cell(1.0f / static_cast<float>(columns), 1.0f / static_cast<float>(rows));
        const glm::vec2 repeat = glm::clamp(sprite.repeat, glm::vec2(0.01f), glm::vec2(10000.0f));
        GpuSprite       gpu{.corner  = quad.corner,
                            .texture = m_Assets.TableEntry(handle),
                            .right   = quad.right,
                            .flags   = (sprite.lit ? kLit : 0u) | (sprite.smooth ? kSmooth : 0u),
                            .up      = quad.up,
                            .cell    = {static_cast<float>(frame % columns) * cell.x, static_cast<float>(frame / columns) * cell.y, cell.x, cell.y},
                            .color   = glm::clamp(sprite.color, glm::vec4(0.0f), glm::vec4(1000.0f, 1000.0f, 1000.0f, 1.0f)),
                            .motion  = glm::vec4(motion, repeat.x),
                            .info    = {repeat.y, 0.0f, pixels}};
        items.push_back({quad, SpriteDepthOf(quad, camera), gpu});
    });
    m_Textures.Tick();
    if (m_Frame % 256 == 0)
        std::erase_if(m_Last, [&](const auto& entry) { return entry.second.frame != m_Frame; });
    if (items.empty())
        return;

    std::vector<std::uint32_t> order(items.size());
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [&](std::uint32_t a, std::uint32_t b) { return DrawnBefore(items[a].depth, items[b].depth); });

    Buffer&           buffer = m_Instances[frameIndex];
    const std::size_t bytes  = items.size() * sizeof(GpuSprite);
    if (!buffer || buffer.Size() < bytes) {
        if (buffer)
            m_Renderer.DeferRelease(std::move(buffer));
        buffer = Buffer(m_Renderer.GetContext(), {.size      = std::max<std::size_t>(bytes + bytes / 2, 16 * 1024),
                                                  .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                  .memory    = MemoryUsage::Upload,
                                                  .debugName = "Sprites"});
    }
    auto* out = static_cast<GpuSprite*>(buffer.Mapped());
    m_Quads.reserve(items.size());
    for (const std::uint32_t i : order) {
        std::memcpy(out++, &items[i].gpu, sizeof(GpuSprite));
        m_Quads.push_back(items[i].quad);
    }
}

void SpriteBatch::Draw(VkCommandBuffer cmd, VkDeviceAddress frameAddress, std::uint32_t frameIndex) const
{
    if (m_Quads.empty())
        return;
    const SpritePush push{frameAddress, m_Instances[frameIndex].Address()};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Pipeline.Handle());
    vkCmdPushConstants(cmd, m_Renderer.GetBindless().PipelineLayout(), VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 6, static_cast<std::uint32_t>(m_Quads.size()), 0, 0);
}

} // namespace Engine
