// 2D and 2.5D: cameras without perspective, sprites, their animation, and what the files keep (CPU part;
// the drawing and the editor are covered by the GPU tests).
#include "Test.h"

#include "Engine/Assets/AssetPaths.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Core/ThreadPool.h"
#include "Engine/ECS/Registry.h"
#include "Engine/Game/PlayerControl.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptSystem.h"
#include "Engine/Sprites/Sprite.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <filesystem>
#include <limits>

using namespace Engine;

namespace {
bool Near(float a, float b, float tolerance = 1e-3f) { return std::abs(a - b) < tolerance; }
bool Near(const glm::vec3& a, const glm::vec3& b, float tolerance = 1e-3f) { return glm::length(a - b) < tolerance; }

CameraData SideCamera(const glm::vec3& position, float viewHeight = 10.0f, float aspect = 2.0f)
{
    return CameraFromWorld(glm::translate(glm::mat4(1.0f), position), CameraComponent{.parallel = true, .viewHeight = viewHeight}, aspect);
}
} // namespace

TEST_CASE(Camera_WithoutPerspective)
{
    const CameraData camera = SideCamera({1.0f, 2.0f, 30.0f});
    CHECK(camera.Parallel());
    // The same size at every distance; depth falls linearly from 1 (near) to 0 (far).
    const auto project = [&](const glm::vec3& p) {
        const glm::vec4 clip = camera.projection * camera.view * glm::vec4(p, 1.0f);
        return glm::vec3(clip) / clip.w;
    };
    CHECK(Near(project({11.0f, 7.0f, 0.0f}).x, 1.0f) && Near(project({11.0f, 7.0f, 0.0f}).y, 1.0f));
    CHECK(Near(project({11.0f, 7.0f, -200.0f}).x, 1.0f));
    const float nearDepth = project({0.0f, 0.0f, 29.0f}).z, middle = project({0.0f, 0.0f, 0.0f}).z, away = project({0.0f, 0.0f, -500.0f}).z;
    CHECK(nearDepth > middle && middle > away && nearDepth <= 1.0f && away > 0.0f);

    // Rays start side by side and go the same way; they come back to where the point was.
    const ViewRay left = RayThrough(camera, {-1.0f, 0.0f}), right = RayThrough(camera, {1.0f, 0.5f});
    CHECK(Near(left.direction, {0.0f, 0.0f, -1.0f}) && Near(right.direction, left.direction));
    CHECK(Near(left.origin.x, -9.0f, 1e-2f) && Near(right.origin.x, 11.0f, 1e-2f) && Near(right.origin.y, 4.5f, 1e-2f));

    // With perspective nothing changed: all rays start in the camera.
    const CameraData perspective = CameraFromWorld(glm::translate(glm::mat4(1.0f), {1.0f, 2.0f, 30.0f}), CameraComponent{}, 2.0f);
    CHECK(!perspective.Parallel());
    const ViewRay ray = RayThrough(perspective, {0.0f, 0.0f});
    CHECK(Near(ray.origin, {1.0f, 2.0f, 30.0f}) && Near(ray.direction, {0.0f, 0.0f, -1.0f}));
}

TEST_CASE(Camera_ParallelNavigation)
{
    FlyCamera camera;
    camera.position   = {0.0f, 0.0f, 100.0f};
    camera.yaw        = 0.0f;
    camera.pitch      = 0.0f;
    camera.viewHeight = 10.0f;
    CHECK(camera.GetData(1.0f).Parallel());
    // The wheel zooms, it does not walk.
    camera.Navigate({.wheel = 1.0f}, 0.016f);
    CHECK(camera.viewHeight < 10.0f && Near(camera.position, {0.0f, 0.0f, 100.0f}));
    // Dragging the whole height of the image moves by what is visible.
    camera.viewHeight = 10.0f;
    camera.Navigate({.drag = CameraNavigation::Drag::Pan, .mouse = {0.0f, 500.0f}, .viewportHeight = 500.0f}, 0.016f);
    CHECK(Near(camera.position, {0.0f, 10.0f, 100.0f}, 1e-2f));
    // W goes up in the image (along the view nothing would happen).
    camera.position = {0.0f, 0.0f, 100.0f};
    camera.Navigate({.move = {0.0f, 0.0f, 1.0f}}, 0.1f);
    CHECK(camera.position.y > 0.1f && Near(camera.position.z, 100.0f));
}

TEST_CASE(Sprite_PlacementAndPicking)
{
    const CameraData camera = SideCamera({4.0f, 0.0f, 30.0f});
    Sprite           sprite{.image = "a.png", .columns = 4, .rows = 2, .pixelsPerMeter = 50.0f, .pivot = {0.5f, 0.0f}};
    const glm::vec2  pixels(400.0f, 200.0f); // cells of 100 x 100: 2 m
    CHECK(SpriteSize(sprite, pixels) == glm::vec2(2.0f, 2.0f));
    const glm::mat4 world = glm::translate(glm::mat4(1.0f), {3.0f, 1.0f, 0.0f});
    SpriteQuad      quad  = PlaceSprite(sprite, world, pixels, camera, true);
    CHECK(Near(quad.corner, {2.0f, 1.0f, 0.0f}) && Near(quad.right, {2.0f, 0.0f, 0.0f}) && Near(quad.up, {0.0f, 2.0f, 0.0f}));

    // Mirrored: the same place, the picture the other way round.
    sprite.flipX = true;
    quad         = PlaceSprite(sprite, world, pixels, camera, true);
    CHECK(Near(quad.corner, {4.0f, 1.0f, 0.0f}) && Near(quad.right, {-2.0f, 0.0f, 0.0f}));
    sprite.flipX = false;

    // Repeated and scaled.
    sprite.repeat = {3.0f, 1.0f};
    quad          = PlaceSprite(sprite, glm::scale(world, glm::vec3(0.5f)), pixels, camera, true);
    CHECK(Near(quad.right, {3.0f, 0.0f, 0.0f}) && Near(quad.up, {0.0f, 1.0f, 0.0f}) && Near(quad.corner, {1.5f, 1.0f, 0.0f}));
    sprite.repeat = glm::vec2(1.0f);

    // A background goes along with the camera - only while playing.
    sprite.parallax = {1.0f, 0.5f};
    CHECK(Near(PlaceSprite(sprite, world, pixels, camera, true).pivot, {7.0f, 1.0f, 0.0f}));
    CHECK(Near(PlaceSprite(sprite, world, pixels, camera, false).pivot, {3.0f, 1.0f, 0.0f}));
    sprite.parallax = glm::vec2(0.0f);

    // Turned to a viewer who looks down: upright ones stay standing, the others lean with the image.
    const glm::mat4  above = glm::translate(glm::mat4(1.0f), {0.0f, 10.0f, 10.0f}) *
                            glm::rotate(glm::mat4(1.0f), glm::radians(-45.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    const CameraData down  = CameraFromWorld(above, CameraComponent{.parallel = true}, 1.0f);
    sprite.facing          = SpriteFacing::Upright;
    CHECK(Near(PlaceSprite(sprite, world, pixels, down, true).up, {0.0f, 2.0f, 0.0f}));
    sprite.facing = SpriteFacing::Camera;
    CHECK(Near(PlaceSprite(sprite, world, pixels, down, true).up, glm::vec3(0.0f, std::sqrt(2.0f), -std::sqrt(2.0f))));
    sprite.facing = SpriteFacing::Fixed;

    // Rays: hit with the place on the picture, past it, away from it, parallel to it.
    quad     = PlaceSprite(sprite, world, pixels, camera, true);
    auto hit = RaycastSprite(quad, {{2.5f, 2.5f, 30.0f}, {0.0f, 0.0f, -1.0f}});
    CHECK(hit && Near(hit->distance, 30.0f) && Near(hit->at.x, 0.25f) && Near(hit->at.y, 0.75f));
    CHECK(!RaycastSprite(quad, {{1.5f, 2.5f, 30.0f}, {0.0f, 0.0f, -1.0f}}));
    CHECK(!RaycastSprite(quad, {{2.5f, 2.5f, 30.0f}, {0.0f, 0.0f, 1.0f}}));
    CHECK(!RaycastSprite(quad, {{2.5f, 2.5f, 30.0f}, {1.0f, 0.0f, 0.0f}}));
}

TEST_CASE(Sprite_DrawOrder)
{
    const CameraData camera = SideCamera({0.0f, 0.0f, 30.0f});
    const auto       depth  = [&](glm::vec3 pivot, int order) { return SpriteDepthOf({.pivot = pivot, .order = order}, camera); };
    // The order counts first, then the distance, then the place on the screen (lower: in front).
    CHECK(DrawnBefore(depth({0, 0, 5}, 0), depth({0, 0, -5}, 1)) && !DrawnBefore(depth({0, 0, -5}, 1), depth({0, 0, 5}, 0)));
    CHECK(DrawnBefore(depth({0, 0, -5}, 0), depth({0, 0, 5}, 0)));
    CHECK(DrawnBefore(depth({0, 3, 0}, 0), depth({0, 1, 0}, 0)) && !DrawnBefore(depth({0, 1, 0}, 0), depth({0, 3, 0}, 0)));
    CHECK(DrawnBefore(depth({0, 3, 0.0001f}, 0), depth({0, 1, 0}, 0))); // one plane, but for rounding
    CHECK(!DrawnBefore(depth({0, 1, 0}, 0), depth({5, 1, 0}, 0)) && !DrawnBefore(depth({5, 1, 0}, 0), depth({0, 1, 0}, 0)));
}

TEST_CASE(Sprite_Animation)
{
    Scene          scene;
    Registry&      r = scene.GetRegistry();
    const Entity   e = scene.CreateEntity("Figure");
    r.Emplace<Sprite>(e, Sprite{.image = "a.png", .columns = 4, .rows = 4});
    r.Emplace<SpriteAnimator>(e, SpriteAnimator{.clips = {{"Idle", 0, 2, 4.0f, true}, {"Open", 4, 3, 10.0f, false}, {"Still", 9, 1, 0.0f, true}}});
    const auto frame = [&] { return r.Get<Sprite>(e).frame; };
    UpdateSprites(scene, nullptr, 0.0f);
    CHECK(frame() == 0);
    UpdateSprites(scene, nullptr, 0.3f);
    CHECK(frame() == 1);
    UpdateSprites(scene, nullptr, 0.3f); // around again
    CHECK(frame() == 0 && !r.Get<SpriteAnimator>(e).finished);

    // Once: stays at the last picture, also after a long hitch; again only when asked to.
    CHECK(PlaySpriteClip(r.Get<SpriteAnimator>(e), "Open") && !PlaySpriteClip(r.Get<SpriteAnimator>(e), "Missing"));
    UpdateSprites(scene, nullptr, 0.15f);
    CHECK(frame() == 5);
    UpdateSprites(scene, nullptr, 1000.0f);
    CHECK(frame() == 6 && r.Get<SpriteAnimator>(e).finished);
    CHECK(PlaySpriteClip(r.Get<SpriteAnimator>(e), "Open"));
    UpdateSprites(scene, nullptr, 0.0f);
    CHECK(frame() == 6);
    CHECK(PlaySpriteClip(r.Get<SpriteAnimator>(e), "Open", true));
    UpdateSprites(scene, nullptr, 0.0f);
    CHECK(frame() == 4 && !r.Get<SpriteAnimator>(e).finished);

    // Nonsense stays harmless.
    CHECK(PlaySpriteClip(r.Get<SpriteAnimator>(e), "Still"));
    UpdateSprites(scene, nullptr, std::numeric_limits<float>::quiet_NaN());
    CHECK(frame() == 9);
    r.Get<SpriteAnimator>(e).clips = {{"Still", -5, -3, std::numeric_limits<float>::infinity(), true}};
    r.Get<SpriteAnimator>(e).speed = -1.0f;
    UpdateSprites(scene, nullptr, 1.0f);
    CHECK(frame() == 0);
}

TEST_CASE(Sprite_FilesKeepIt)
{
    Scene          scene;
    Registry&      r = scene.GetRegistry();
    const Entity   e = scene.CreateEntity("Figure");
    const Sprite   sprite{.image = "a.png", .columns = 4, .rows = 3, .frame = 7, .pixelsPerMeter = 16.0f, .pivot = {0.5f, 0.0f},
                          .color = {1.0f, 0.5f, 0.25f, 0.75f}, .flipX = true, .flipY = true, .order = -3, .lit = true, .smooth = false,
                          .facing = SpriteFacing::Upright, .repeat = {2.0f, 3.0f}, .parallax = {0.5f, 0.25f}};
    const SpriteAnimator animator{.clips = {{"Idle", 0, 2, 4.0f, true}, {"Jump", 5, 3, 10.0f, false}}, .clip = "Jump", .speed = 2.0f, .automatic = true};
    r.Emplace<Sprite>(e, sprite);
    r.Emplace<SpriteAnimator>(e, animator);
    r.Emplace<CameraComponent>(e, CameraComponent{.parallel = true, .viewHeight = 7.0f});
    r.Emplace<RigidBody>(e, RigidBody{.keepInPlane = true});
    r.Emplace<CharacterController>(e, CharacterController{.keepInPlane = true});
    r.Emplace<PlayerController>(e, PlayerController{.view = PlayerView::Isometric, .viewHeight = 8.0f, .parallel = false, .followTime = 0.5f});

    const Entity roots[] = {e};
    const auto   copies  = RestoreEntities(scene, SnapshotEntities(scene, roots), RestoreMode::Duplicate);
    CHECK(copies.size() == 1);
    if (copies.empty())
        return;
    const Entity copy = copies.front();
    CHECK(r.Get<Sprite>(copy) == sprite && r.Get<SpriteAnimator>(copy) == animator);
    CHECK(r.Get<CameraComponent>(copy).parallel && r.Get<CameraComponent>(copy).viewHeight == 7.0f);
    CHECK(r.Get<RigidBody>(copy).keepInPlane && r.Get<CharacterController>(copy).keepInPlane);
    const PlayerController& player = r.Get<PlayerController>(copy);
    CHECK(player.view == PlayerView::Isometric && player.viewHeight == 8.0f && !player.parallel && player.followTime == 0.5f);
}

// The 2.5D template as it is played: walking collects a coin, the gap leads back to the start.
TEST_CASE(Template_Side25D)
{
    Scene        scene;
    Registry&    r = scene.GetRegistry();
    EventBus      events;
    ThreadPool    jobs{2};
    PhysicsWorld  physics(jobs, events);
    ScriptSystem  scripts(events, nullptr, &physics);
    PlayerControl control;
    const std::filesystem::path file = std::filesystem::path(ENGINE_TEST_SOURCE_DIR) / "templates" / "Side25D" / "Content" / "Scenes" / "Main.scene.json";
    (void)LoadSceneFile(file, scene, nullptr);
    Entity player = NullEntity;
    r.ViewOf<PlayerController>().Each([&](Entity e, PlayerController&) { player = e; });
    CHECK(player != NullEntity);
    if (player == NullEntity)
        return;
    const auto coins = [&] {
        int count = 0;
        r.ViewOf<SpriteAnimator>().Each([&](Entity, SpriteAnimator&) { ++count; });
        return count;
    };
    const auto x   = [&] { return scene.GetTransform(player).position.x; };
    const auto run = [&](const PlayerInput& input, auto&& until) {
        for (int i = 0; i < 1200; ++i) {
            (void)control.Update(scene, physics, input, 1.0f / 60.0f);
            physics.Step(scene, 1.0f / 60.0f);
            events.Flush();
            physics.Interpolate(scene, 1.0f);
            control.UpdateView(scene, physics);
            scripts.Update(scene, 1.0f / 60.0f);
            if (until())
                return true;
        }
        return false;
    };
    physics.Sync(scene);
    scripts.Begin(scene);
    CHECK(coins() == 6);
    const PlayerInput right{.move = {1.0f, 0.0f}};
    CHECK(run(right, [&] { return x() > 2.0f; })); // below the first platform it goes on along the ground
    scene.EditTransform(player).position = {3.0f, 1.1f, 0.0f}; // onto it
    CHECK(run(right, [&] { return coins() == 5; }));
    const bool fell = run(right, [&] { return scene.GetTransform(player).position.y < -3.0f; });
    CHECK(fell && run({}, [&] { return std::abs(x() + 1.0f) < 0.2f && scene.GetTransform(player).position.y > -0.2f; }));
    for (const ScriptMessage& message : scripts.Messages())
        CHECK(message.text.find("No audio system") != std::string::npos); // (none in this test)
    scripts.End(scene);
}
