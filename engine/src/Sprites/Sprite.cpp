#include "Engine/Sprites/Sprite.h"

#include "Engine/ECS/Registry.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace Engine {

namespace {
constexpr float kWalking = 0.15f; // m/s: slower stands still

float Finite(float value, float fallback) { return std::isfinite(value) ? value : fallback; }

glm::vec3 Axis(const glm::vec4& column, const glm::vec3& fallback)
{
    const glm::vec3 v(column);
    const float     length = glm::length(v);
    return length > 1e-8f ? v / length : fallback;
}
} // namespace

glm::vec2 SpriteSize(const Sprite& sprite, const glm::vec2& imagePixels)
{
    const glm::vec2 cells(static_cast<float>(std::clamp(sprite.columns, 1, kMaxSpriteCells)),
                          static_cast<float>(std::clamp(sprite.rows, 1, kMaxSpriteCells)));
    return imagePixels / cells / std::max(Finite(sprite.pixelsPerMeter, 100.0f), 0.01f);
}

SpriteQuad PlaceSprite(const Sprite& sprite, const glm::mat4& world, const glm::vec2& imagePixels, const CameraData& camera,
                       bool parallax)
{
    const glm::vec2 size = SpriteSize(sprite, imagePixels) * glm::clamp(sprite.repeat, glm::vec2(0.01f), glm::vec2(10000.0f));
    glm::vec3       right(world[0]), up(world[1]), pivot(world[3]);
    const glm::vec3 cameraRight(camera.view[0][0], camera.view[1][0], camera.view[2][0]);
    const glm::vec3 cameraUp(camera.view[0][1], camera.view[1][1], camera.view[2][1]);
    if (sprite.facing != SpriteFacing::Fixed) { // turned to the viewer; keeps its scale
        const float width = glm::length(right), height = glm::length(up);
        right             = cameraRight * width;
        up                = cameraUp * height;
        if (sprite.facing == SpriteFacing::Upright) { // stays standing
            const glm::vec3 flat(cameraRight.x, 0.0f, cameraRight.z);
            right = Axis(glm::vec4(flat, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f)) * width;
            up    = glm::vec3(0.0f, height, 0.0f);
        }
    }
    if (parallax && sprite.parallax != glm::vec2(0.0f)) // follows a part of the camera's way across its image
        pivot += cameraRight * (glm::dot(camera.position, cameraRight) * sprite.parallax.x) +
                 cameraUp * (glm::dot(camera.position, cameraUp) * sprite.parallax.y);
    SpriteQuad quad{.pivot = pivot, .order = sprite.order};
    quad.right  = right * size.x;
    quad.up     = up * size.y;
    quad.corner = pivot - quad.right * sprite.pivot.x - quad.up * sprite.pivot.y;
    if (sprite.flipX) {
        quad.corner += quad.right;
        quad.right = -quad.right;
    }
    if (sprite.flipY) {
        quad.corner += quad.up;
        quad.up = -quad.up;
    }
    return quad;
}

std::optional<SpriteHit> RaycastSprite(const SpriteQuad& quad, const ViewRay& ray)
{
    const glm::vec3 normal = glm::cross(quad.right, quad.up);
    const float     facing = glm::dot(normal, ray.direction);
    if (std::abs(facing) < 1e-12f)
        return std::nullopt;
    const float distance = glm::dot(normal, quad.corner - ray.origin) / facing;
    if (!(distance >= 0.0f))
        return std::nullopt;
    const glm::vec3 local = ray.origin + ray.direction * distance - quad.corner;
    const glm::vec2 at(glm::dot(local, quad.right) / glm::dot(quad.right, quad.right),
                       glm::dot(local, quad.up) / glm::dot(quad.up, quad.up));
    if (!(at.x >= 0.0f && at.y >= 0.0f && at.x <= 1.0f && at.y <= 1.0f))
        return std::nullopt;
    return SpriteHit{at, distance};
}

SpriteDepth SpriteDepthOf(const SpriteQuad& quad, const CameraData& camera)
{
    const glm::vec3 view = glm::vec3(camera.view * glm::vec4(quad.pivot, 1.0f));
    // Rounded to a millimeter: sprites on one plane compare equal, however the camera is turned.
    return {quad.order, std::round(-view.z * 1000.0f), view.y};
}

bool DrawnBefore(const SpriteDepth& a, const SpriteDepth& b)
{
    if (a.order != b.order)
        return a.order < b.order;
    if (a.depth != b.depth)
        return a.depth > b.depth;
    return a.height > b.height; // lower on the screen: in front
}

const SpriteClip* FindSpriteClip(const SpriteAnimator& animator, std::string_view name)
{
    const auto it = std::ranges::find(animator.clips, name, &SpriteClip::name);
    return it == animator.clips.end() ? nullptr : &*it;
}

bool PlaySpriteClip(SpriteAnimator& animator, std::string_view name, bool restart)
{
    if (!FindSpriteClip(animator, name))
        return false;
    if (animator.clip != name || restart) {
        animator.clip     = name;
        animator.time     = 0.0f;
        animator.finished = false;
    }
    return true;
}

namespace {

// Makes an automatic animator play what the character does.
void FollowCharacter(const Scene& scene, const PhysicsWorld& physics, const glm::mat4& camera, Entity entity, SpriteAnimator& animator,
                     Sprite& sprite)
{
    const Registry& registry = scene.GetRegistry();
    Entity          figure   = entity;
    while (figure != NullEntity && !registry.Has<CharacterController>(figure))
        figure = registry.Get<Hierarchy>(figure).parent;
    const auto state = figure != NullEntity ? physics.GetCharacterState(figure) : std::nullopt;
    if (!state)
        return;
    const glm::vec3 velocity = state->velocity - state->groundVelocity;
    const glm::vec3 flat(velocity.x, 0.0f, velocity.z);
    const float     speed     = glm::length(flat);
    const bool      fromAbove = glm::vec3(camera[2]).y > 0.35f; // the camera looks down: up and down on the image are ways to walk
    const float     across    = glm::dot(flat, glm::vec3(camera[0]));
    const float     along     = glm::dot(flat, glm::vec3(camera[1]));
    if (std::abs(across) > kWalking)
        sprite.flipX = across < 0.0f;

    const auto* player = registry.TryGet<PlayerController>(figure);
    const bool  runs   = player && speed > 0.5f * (player->walkSpeed + player->sprintSpeed) && player->sprintSpeed > player->walkSpeed;
    // Which way it looks from above; standing still it keeps the last one.
    if (fromAbove && speed > kWalking)
        animator.look = std::abs(along) > std::abs(across) ? (along > 0.0f ? SpriteLook::Up : SpriteLook::Down) : SpriteLook::Side;
    else if (!fromAbove)
        animator.look = SpriteLook::Side;
    const std::string_view way = animator.look == SpriteLook::Up ? " Up" : animator.look == SpriteLook::Down ? " Down" : "";

    const auto play = [&](std::initializer_list<std::string_view> names) {
        for (const std::string_view name : names) {
            if (!way.empty() && PlaySpriteClip(animator, std::string(name).append(way)))
                return;
            if (PlaySpriteClip(animator, name))
                return;
        }
    };
    if (!state->onGround && velocity.y > 0.1f)
        play({"Jump", "Fall", "Idle"});
    else if (!state->onGround)
        play({"Fall", "Jump", "Idle"});
    else if (state->crouching)
        speed > kWalking ? play({"Crouch Walk", "Crouch", "Walk", "Idle"}) : play({"Crouch", "Idle"});
    else if (speed > kWalking)
        runs ? play({"Run", "Walk", "Idle"}) : play({"Walk", "Run", "Idle"});
    else
        play({"Idle"});
}

} // namespace

void UpdateSprites(Scene& scene, const PhysicsWorld* physics, float dt)
{
    dt = std::isfinite(dt) ? std::max(dt, 0.0f) : 0.0f;
    Registry&       registry = scene.GetRegistry();
    const Entity    viewer   = scene.FindPrimaryCamera();
    const glm::mat4 world    = viewer != NullEntity ? registry.Get<WorldTransform>(viewer).matrix : glm::mat4(1.0f);
    const glm::mat4 camera(glm::vec4(Axis(world[0], {1, 0, 0}), 0.0f), glm::vec4(Axis(world[1], {0, 1, 0}), 0.0f),
                           glm::vec4(Axis(world[2], {0, 0, 1}), 0.0f), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
    registry.ViewOf<SpriteAnimator, Sprite>().Each([&](Entity entity, SpriteAnimator& animator, Sprite& sprite) {
        if (animator.automatic && physics)
            FollowCharacter(scene, *physics, camera, entity, animator, sprite);
        const SpriteClip* clip = FindSpriteClip(animator, animator.clip);
        if (!clip)
            return;
        const int   count = std::clamp(clip->count, 1, kMaxSpriteCells * kMaxSpriteCells);
        const float fps   = std::clamp(Finite(clip->fps, 0.0f), 0.0f, 1000.0f);
        const float speed = std::clamp(Finite(animator.speed, 1.0f), 0.0f, 100.0f);
        const float length = static_cast<float>(count);
        animator.time      = std::max(Finite(animator.time, 0.0f), 0.0f) + dt * fps * speed; // in pictures
        if (clip->loop)
            animator.time = std::fmod(animator.time, length);
        else if (animator.time >= length) {
            animator.time     = length;
            animator.finished = true;
        }
        sprite.frame = std::clamp(clip->first, 0, kMaxSpriteCells * kMaxSpriteCells) + std::min(static_cast<int>(animator.time), count - 1);
    });
}

} // namespace Engine
