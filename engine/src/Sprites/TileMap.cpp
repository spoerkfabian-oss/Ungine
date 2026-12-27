#include "Engine/Sprites/TileMap.h"

#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Frustum.h"

#include <algorithm>
#include <cmath>

namespace Engine {

namespace {
constexpr float kGroundThickness = 1.0f; // m below the tiles

float Finite(float value, float fallback) { return std::isfinite(value) ? value : fallback; }
} // namespace

void SanitizeTileMap(TileMap& map)
{
    const TileMap normal;
    map.columns    = std::clamp(map.columns, 1, kMaxSpriteCells);
    map.rows       = std::clamp(map.rows, 1, kMaxSpriteCells);
    map.tileSize   = std::clamp(Finite(map.tileSize, normal.tileSize), 0.01f, 1000.0f);
    map.solidDepth = std::clamp(Finite(map.solidDepth, normal.solidDepth), 0.01f, 10000.0f);
    for (int c = 0; c < 4; ++c)
        map.color[c] = std::clamp(Finite(map.color[c], 1.0f), 0.0f, c == 3 ? 1.0f : 1000.0f);
    std::ranges::sort(map.solid);
    const auto repeated = std::ranges::unique(map.solid);
    map.solid.erase(repeated.begin(), repeated.end());
    std::erase(map.solid, std::uint16_t{0});
}

float TileSize(const TileMap& map) { return std::clamp(Finite(map.tileSize, 1.0f), 0.01f, 1000.0f); }

bool TileSolid(const TileMap& map, std::uint16_t tile) { return tile != 0 && std::ranges::binary_search(map.solid, tile); }

glm::ivec2 TileCellAt(const TileMap& map, const glm::vec3& local)
{
    const glm::vec2 cell  = glm::floor(glm::vec2(local) / TileSize(map));
    const auto      limit = static_cast<float>(kMaxTileCell + 1); // one further: not a cell any more
    return glm::ivec2(glm::clamp(glm::vec2(Finite(cell.x, limit), Finite(cell.y, limit)), glm::vec2(-limit - 1.0f), glm::vec2(limit)));
}

glm::vec3 TileCenter(const TileMap& map, glm::ivec2 cell)
{
    return glm::vec3((glm::vec2(cell) + 0.5f) * TileSize(map), 0.0f);
}

std::vector<TileBox> TileCollision(const TileMap& map)
{
    const float          size  = TileSize(map);
    const float          depth = std::clamp(Finite(map.solidDepth, 4.0f), 0.01f, 10000.0f);
    std::vector<TileBox> boxes;
    const auto           add = [&](const std::vector<TileRect>& rects, float center, float half) {
        for (const TileRect& r : rects) {
            const glm::vec2 extent = glm::vec2(r.Size()) * (0.5f * size);
            boxes.push_back({glm::vec3(glm::vec2(r.min) * size + extent, center), glm::vec3(extent, half)});
        }
    };
    if (!map.solid.empty())
        add(MergeTiles(map.tiles, [&](std::uint16_t t) { return TileSolid(map, t); }), 0.0f, 0.5f * depth);
    if (map.ground)
        add(MergeTiles(map.tiles, [](std::uint16_t) { return true; }), -0.5f * kGroundThickness, 0.5f * kGroundThickness);
    return boxes;
}

std::optional<TileHit> RaycastTileMap(const TileMap& map, const glm::mat4& world, const ViewRay& ray)
{
    const glm::vec3 normal = glm::cross(glm::vec3(world[0]), glm::vec3(world[1]));
    const float     facing = glm::dot(normal, ray.direction);
    if (!(std::abs(facing) > 1e-6f * glm::length(normal)))
        return std::nullopt;
    const float distance = glm::dot(normal, glm::vec3(world[3]) - ray.origin) / facing;
    if (!(distance >= 0.0f) || !std::isfinite(distance))
        return std::nullopt;
    const glm::vec3 position = ray.origin + ray.direction * distance;
    const glm::vec3 local    = glm::vec3(glm::inverse(world) * glm::vec4(position, 1.0f));
    return TileHit{TileCellAt(map, local), distance, position};
}

std::optional<Aabb> TileMapBounds(const TileMap& map, const glm::mat4& world)
{
    const auto bounds = map.tiles.Bounds();
    if (!bounds)
        return std::nullopt;
    const float     size = TileSize(map);
    const glm::vec2 min = glm::vec2(bounds->min) * size, max = glm::vec2(bounds->max + 1) * size;
    Aabb            box{glm::vec3(1e30f), glm::vec3(-1e30f)};
    for (const glm::vec2 corner : {min, max, glm::vec2(min.x, max.y), glm::vec2(max.x, min.y)}) {
        const glm::vec3 p = glm::vec3(world * glm::vec4(corner, 0.0f, 1.0f));
        box.min           = glm::min(box.min, p);
        box.max           = glm::max(box.max, p);
    }
    return box;
}

} // namespace Engine
