#pragma once
// What the systems share about the TileMap component: where its cells are and which of them block.
#include "Engine/Scene/Components.h"
#include "Engine/Sprites/Sprite.h"

#include <optional>
#include <vector>

namespace Engine {

struct Aabb;

// Boxes in the entity's local space: solid tiles, and the ground under all of them (TileMap::ground).
struct TileBox {
    glm::vec3 center{0.0f}, halfExtents{0.5f};
};
[[nodiscard]] std::vector<TileBox> TileCollision(const TileMap& map);
[[nodiscard]] bool                 TileSolid(const TileMap& map, std::uint16_t tile);
// Files, scripts and the editor write these: what every system may rely on.
void SanitizeTileMap(TileMap& map);

[[nodiscard]] float      TileSize(const TileMap& map); // m, finite and positive
[[nodiscard]] glm::ivec2 TileCellAt(const TileMap& map, const glm::vec3& local);
[[nodiscard]] glm::vec3  TileCenter(const TileMap& map, glm::ivec2 cell); // local

// Where a view ray meets the plane of the map.
struct TileHit {
    glm::ivec2 cell{0};
    float      distance = 0.0f;
    glm::vec3  position{0.0f}; // world
};
[[nodiscard]] std::optional<TileHit> RaycastTileMap(const TileMap& map, const glm::mat4& world, const ViewRay& ray);

// World bounds of the painted cells (without how high isometric pictures stand).
[[nodiscard]] std::optional<Aabb> TileMapBounds(const TileMap& map, const glm::mat4& world);

} // namespace Engine
