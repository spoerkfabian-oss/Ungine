#pragma once
#include "Engine/ECS/Entity.h"
#include "Engine/Scene/Components.h"

#include <glm/glm.hpp>

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

class PhysicsWorld;
class Registry;
class Scene;
struct CameraData;
struct ViewRay;

// Where a sprite is drawn (world space): lower left corner and the edges to the right and up. The
// edges point against the image when it is mirrored.
struct SpriteQuad {
    Entity    entity = NullEntity;
    glm::vec3 corner{0.0f}, right{1.0f, 0.0f, 0.0f}, up{0.0f, 1.0f, 0.0f};
    glm::vec3 pivot{0.0f}; // the entity's position
    int       order = 0;

    [[nodiscard]] std::array<glm::vec3, 4> Corners() const { return {corner, corner + right, corner + right + up, corner + up}; }
};

inline constexpr int kMaxSpriteCells = 1024; // columns, rows

// Size of one picture of the sheet (one repetition), in meters before the entity's scale.
[[nodiscard]] glm::vec2 SpriteSize(const Sprite& sprite, const glm::vec2& imagePixels);

// parallax: Sprite::parallax counts (playing); false in the editor, where things stand still.
[[nodiscard]] SpriteQuad PlaceSprite(const Sprite& sprite, const glm::mat4& world, const glm::vec2& imagePixels,
                                     const CameraData& camera, bool parallax);

// u, v (0..1 from the lower left corner) where the ray meets the quad, and how far away.
struct SpriteHit {
    glm::vec2 at{0.0f};
    float     distance = 0.0f;
};
[[nodiscard]] std::optional<SpriteHit> RaycastSprite(const SpriteQuad& quad, const ViewRay& ray);

// Draw order: `a` lies behind `b` (order, then the view depth, then the height on the screen).
struct SpriteDepth {
    int   order = 0;
    float depth = 0.0f; // view distance of the pivot
    float height = 0.0f; // along the camera's up
};
[[nodiscard]] SpriteDepth SpriteDepthOf(const SpriteQuad& quad, const CameraData& camera);
[[nodiscard]] bool        DrawnBefore(const SpriteDepth& a, const SpriteDepth& b);

// --- Animation ---

[[nodiscard]] const SpriteClip* FindSpriteClip(const SpriteAnimator& animator, std::string_view name);
// Starts a clip from its first picture (one that plays already goes on unless `restart`); false when it does not exist.
bool PlaySpriteClip(SpriteAnimator& animator, std::string_view name, bool restart = false);

// Advances every Sprite Animator and shows its picture. Automatic ones pick their clip by what the
// character (this entity or one above it) does - Idle, Walk, Run, Jump, Fall, Crouch; seen from above
// also "Walk Up", "Walk Down" - and look where it goes. Missing clips fall back to the next best.
void UpdateSprites(Scene& scene, const PhysicsWorld* physics, float dt);

} // namespace Engine
