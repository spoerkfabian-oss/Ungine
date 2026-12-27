#include "Renderer/SpriteBatch.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/Platform.h"
#include "Engine/Renderer/Vulkan/Bindless.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Frustum.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Sprites/TileMap.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace Engine {

namespace {
constexpr std::uint32_t kLit    = ENGINE_SPRITE_LIT;
constexpr std::uint32_t kSmooth = ENGINE_SPRITE_SMOOTH;
constexpr std::uint32_t kTiles  = ENGINE_SPRITE_TILES;
constexpr std::size_t   kMaxIsometricTiles = 100'000; // in view: each is a picture of its own
static_assert(kTileChunkSize == ENGINE_TILE_CHUNK_SIZE);

struct SpritePush { // mirrors SpritePush in sprite.glsl
    VkDeviceAddress frame;
    VkDeviceAddress sprites;
    VkDeviceAddress tiles;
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
    std::vector<Item>          items;
    std::vector<std::uint16_t> tiles; // of the chunks
    const Registry&            registry = scene.GetRegistry();
    const auto pixelsOf = [&](TextureHandle handle, glm::vec2& pixels) {
        pixels = glm::vec2(64.0f); // a file that cannot be read: the placeholder, about as big as a picture
        if (const Texture* texture = m_Assets.Get(handle))
            pixels = glm::vec2(static_cast<float>(texture->width), static_cast<float>(texture->height));
        else
            return m_Assets.State(handle) == AssetState::Failed;
        return true;
    };
    const auto moved = [&](std::unordered_map<Entity, Last>& from, Entity entity, const glm::vec3& corner) {
        Last&           last   = from[entity];
        const glm::vec3 motion = last.frame + 1 == m_Frame ? corner - last.corner : glm::vec3(0.0f);
        last                   = {corner, m_Frame};
        return motion;
    };
    registry.ViewOf<Sprite, WorldTransform>().Each([&](Entity entity, const Sprite& sprite, const WorldTransform& world) {
        if (sprite.image.empty() || !(sprite.color.a > 0.0f))
            return;
        const TextureHandle handle =
            m_Textures.Acquire(sprite.image, [&] { return m_Assets.LoadTexture(PathFromUtf8(sprite.image), TextureKind::Color); });
        glm::vec2 pixels;
        if (!pixelsOf(handle, pixels))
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
        const glm::vec3 motion = moved(m_Last, entity, quad.corner);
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
    registry.ViewOf<TileMap, WorldTransform>().Each([&](Entity entity, const TileMap& map, const WorldTransform& world) {
        if (map.image.empty() || map.tiles.Empty() || !(map.color.a > 0.0f))
            return;
        const TextureHandle handle =
            m_Textures.Acquire(map.image, [&] { return m_Assets.LoadTexture(PathFromUtf8(map.image), TextureKind::Color); });
        glm::vec2 pixels;
        if (!pixelsOf(handle, pixels))
            return; // loading
        const float     size = TileSize(map);
        const glm::vec3 origin(world.matrix[3]), right = glm::vec3(world.matrix[0]) * size, up = glm::vec3(world.matrix[1]) * size;
        if (!Finite(origin) || !Finite(right) || !Finite(up))
            return;
        const glm::vec3 motion  = moved(m_LastMaps, entity, origin);
        const int       columns = std::clamp(map.columns, 1, kMaxSpriteCells), rows = std::clamp(map.rows, 1, kMaxSpriteCells);
        const glm::vec2 picture(1.0f / static_cast<float>(columns), 1.0f / static_cast<float>(rows));
        const GpuSprite common{.texture = m_Assets.TableEntry(handle),
                               .flags   = (map.lit ? kLit : 0u) | (map.smooth ? kSmooth : 0u),
                               .cell    = {0.0f, 0.0f, picture},
                               .color   = glm::clamp(map.color, glm::vec4(0.0f), glm::vec4(1000.0f, 1000.0f, 1000.0f, 1.0f)),
                               .motion  = glm::vec4(motion, 1.0f),
                               .info    = {1.0f, 0.0f, pixels}};
        const bool      isometric = map.drawing == TileDrawing::Isometric;
        // Isometric pictures: as wide as the diamond of a cell, which is at their lower end.
        const float     width  = std::sqrt(2.0f) * glm::length(right);
        const float     height = width * (pixels.y * picture.y) / std::max(pixels.x * picture.x, 1.0f);
        const glm::vec3 cameraRight(camera.view[0][0], camera.view[1][0], camera.view[2][0]);
        const glm::vec3 cameraUp(camera.view[0][1], camera.view[1][1], camera.view[2][1]);
        for (const TileChunk& chunk : map.tiles.Chunks()) {
            constexpr auto  kSide = static_cast<float>(kTileChunkSize);
            const glm::vec2 at    = glm::vec2(chunk.at) * kSide;
            SpriteQuad      quad{.entity = entity, .corner = origin + right * at.x + up * at.y, .right = right * kSide, .up = up * kSide,
                                 .pivot = origin, .order = map.order};
            Aabb box{glm::vec3(1e30f), glm::vec3(-1e30f)};
            for (const glm::vec3& c : quad.Corners()) {
                box.min = glm::min(box.min, c);
                box.max = glm::max(box.max, c);
            }
            if (isometric) {
                box.min -= glm::vec3(width + height);
                box.max += glm::vec3(width + height);
            }
            if (!frustum.Intersects(box))
                continue;
            GpuSprite gpu = common;
            if (!isometric) {
                gpu.corner = origin;
                gpu.right  = quad.right;
                gpu.up     = quad.up;
                gpu.flags |= kTiles;
                gpu.cell.x = static_cast<float>(chunk.at.x);
                gpu.cell.y = static_cast<float>(chunk.at.y);
                gpu.motion.w = kSide;
                gpu.info.x   = kSide;
                gpu.info.y   = static_cast<float>(tiles.size() / 2);
                tiles.insert(tiles.end(), chunk.tiles.begin(), chunk.tiles.end());
                SpriteDepth depth = SpriteDepthOf(quad, camera);
                depth.height      = std::numeric_limits<float>::max(); // behind the sprites at the same distance
                items.push_back({quad, depth, gpu});
                continue;
            }
            for (int i = 0; i < kTileChunkSize * kTileChunkSize; ++i) {
                const int tile = chunk.tiles[static_cast<std::size_t>(i)] - 1;
                if (tile < 0 || tile >= columns * rows || items.size() >= kMaxIsometricTiles)
                    continue;
                const glm::vec2 cell = at + glm::vec2(static_cast<float>(i % kTileChunkSize), static_cast<float>(i / kTileChunkSize)) + 0.5f;
                quad.pivot  = origin + right * cell.x + up * cell.y;
                quad.right  = cameraRight * width;
                quad.up     = cameraUp * height;
                quad.corner = quad.pivot - quad.right * 0.5f - cameraUp * (0.25f * width);
                gpu.corner  = quad.corner;
                gpu.right   = quad.right;
                gpu.up      = quad.up;
                gpu.cell.x  = static_cast<float>(tile % columns) * picture.x;
                gpu.cell.y  = static_cast<float>(tile / columns) * picture.y;
                items.push_back({quad, SpriteDepthOf(quad, camera), gpu});
            }
        }
    });
    m_Textures.Tick();
    if (m_Frame % 256 == 0)
        for (auto* last : {&m_Last, &m_LastMaps})
            std::erase_if(*last, [&](const auto& entry) { return entry.second.frame != m_Frame; });
    if (items.empty())
        return;

    std::vector<std::uint32_t> order(items.size());
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [&](std::uint32_t a, std::uint32_t b) { return DrawnBefore(items[a].depth, items[b].depth); });

    Buffer&           buffer = m_Instances[frameIndex];
    m_TileOffset             = items.size() * sizeof(GpuSprite);
    const std::size_t bytes  = m_TileOffset + tiles.size() * sizeof(std::uint16_t);
    if (!buffer || buffer.Size() < bytes) {
        if (buffer)
            m_Renderer.DeferRelease(std::move(buffer));
        buffer = Buffer(m_Renderer.GetContext(), {.size      = std::max<std::size_t>(bytes + bytes / 2, 16 * 1024),
                                                  .usage     = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                  .memory    = MemoryUsage::Upload,
                                                  .debugName = "Sprites"});
    }
    auto* out = static_cast<GpuSprite*>(buffer.Mapped());
    if (!tiles.empty())
        std::memcpy(static_cast<std::byte*>(buffer.Mapped()) + m_TileOffset, tiles.data(), tiles.size() * sizeof(std::uint16_t));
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
    const SpritePush push{frameAddress, m_Instances[frameIndex].Address(), m_Instances[frameIndex].Address() + m_TileOffset};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Pipeline.Handle());
    vkCmdPushConstants(cmd, m_Renderer.GetBindless().PipelineLayout(), VK_SHADER_STAGE_ALL, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 6, static_cast<std::uint32_t>(m_Quads.size()), 0, 0);
}

} // namespace Engine
