// Moving around: the editor camera's navigation and the Player Controller figure (CPU part; the
// editor and its Play mode are covered by the GPU tests).
#include "Test.h"

#include "Engine/Assets/AssetHandle.h"
#include "Engine/Core/Input.h"
#include "Engine/Core/InputMap.h"
#include "Engine/Core/ThreadPool.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Game/PlayerControl.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/Vulkan/Bindless.h"
#include "Engine/Renderer/Vulkan/Upload.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Script/ScriptNodes.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Sprites/Sprite.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace Engine;

namespace {

bool Close(const glm::vec3& a, const glm::vec3& b, float tolerance = 1e-3f) { return glm::length(a - b) < tolerance; }

struct PlayerFixture {
    EventBus      events;
    ThreadPool    jobs{2};
    PhysicsWorld  physics{jobs, events};
    Scene         scene;
    PlayerControl control;
    Entity        player = NullEntity;

    PlayerFixture()
    {
        Box({0.0f, -0.5f, 0.0f}, {50.0f, 0.5f, 50.0f});
    }
    Entity Box(const glm::vec3& position, const glm::vec3& halfExtents)
    {
        const Entity e = scene.CreateEntity("Box");
        scene.EditTransform(e).position = position;
        scene.GetRegistry().Emplace<RigidBody>(e, RigidBody{.type = BodyType::Static});
        Collider c;
        c.halfExtents = halfExtents;
        scene.GetRegistry().Emplace<Collider>(e, c);
        return e;
    }
    Entity Player(const PlayerController& settings = {}, const CharacterController& character = {})
    {
        player = scene.CreateEntity("Player");
        scene.GetRegistry().Emplace<CharacterController>(player, character);
        scene.GetRegistry().Emplace<PlayerController>(player, settings);
        physics.Sync(scene);
        return player;
    }
    void Run(const PlayerInput& input, float seconds)
    {
        for (int i = 0; i < static_cast<int>(std::round(seconds * 60.0f)); ++i) {
            (void)control.Update(scene, physics, input, 1.0f / 60.0f);
            physics.Step(scene, 1.0f / 60.0f);
            physics.Interpolate(scene, 1.0f);
            control.UpdateView(scene, physics);
        }
    }
    glm::vec3 Position(Entity e) { return scene.GetRegistry().Get<WorldTransform>(e).matrix[3]; }
    glm::vec3 ViewDirection() { return -glm::vec3(scene.GetRegistry().Get<WorldTransform>(control.Camera()).matrix[2]); }
};

} // namespace

TEST_CASE(Camera_NavigateMovesPansAndOrbits)
{
    constexpr float kFrame = 1.0f / 60.0f;
    FlyCamera       camera;
    camera.position  = {0.0f, 1.0f, 5.0f};
    camera.moveSpeed = 3.0f;

    // Keys: relative to the view, up is the world's; diagonals are not faster; Shift is.
    CameraNavigation nav;
    nav.move = {1.0f, 0.0f, 1.0f};
    for (int i = 0; i < 60; ++i)
        camera.Navigate(nav, kFrame);
    CHECK(Close(camera.position, {3.0f / std::sqrt(2.0f), 1.0f, 5.0f - 3.0f / std::sqrt(2.0f)}, 1e-2f));
    const glm::vec3 before = camera.position;
    camera.Navigate({.move = {0.0f, 1.0f, 0.0f}, .fast = true}, kFrame);
    CHECK(Close(camera.position, before + glm::vec3(0.0f, 12.0f * kFrame, 0.0f)));

    // A long frame does not throw the camera away.
    camera.position = glm::vec3(0.0f);
    camera.Navigate({.move = {0.0f, 0.0f, 1.0f}}, 5.0f);
    CHECK(glm::length(camera.position) < 0.5f);

    // Arrow keys turn; the pitch stops short of straight up.
    camera.yaw = camera.pitch = 0.0f;
    camera.Navigate({.turn = {1.0f, 0.0f}}, 0.1f);
    CHECK(camera.yaw > 0.1f && camera.pitch == 0.0f);
    for (int i = 0; i < 100; ++i)
        camera.Navigate({.turn = {0.0f, 1.0f}}, 0.1f);
    CHECK(camera.pitch > glm::radians(88.0f) && camera.pitch < glm::radians(90.0f));

    // Wheel: along the view; while looking around it sets the speed instead.
    camera = {};
    camera.position = glm::vec3(0.0f);
    camera.Navigate({.wheel = 1.0f}, kFrame);
    CHECK(camera.position.z < -0.5f && camera.moveSpeed == 3.0f);
    const glm::vec3 dollied = camera.position;
    camera.Navigate({.drag = CameraNavigation::Drag::Look, .wheel = 1.0f}, kFrame);
    CHECK(camera.position == dollied && camera.moveSpeed > 3.0f);

    // Pan: the point at the pivot's distance follows the cursor (90 degrees, 10 m away: 20 m high).
    camera          = {};
    camera.position = glm::vec3(0.0f);
    camera.fovY     = glm::half_pi<float>();
    camera.Navigate({.drag           = CameraNavigation::Drag::Pan,
                     .mouse          = {100.0f, 50.0f},
                     .pivot          = {0.0f, 0.0f, -10.0f},
                     .viewportHeight = 1000.0f},
                    kFrame);
    CHECK(Close(camera.position, {-2.0f, 1.0f, 0.0f}));

    // Orbit: the distance to the pivot and its place on screen stay.
    camera          = {};
    camera.position = {1.0f, 2.0f, 5.0f};
    const glm::vec3 pivot(0.5f, 0.5f, -3.0f);
    const float     distance = glm::length(camera.position - pivot);
    const auto      onScreen = [&] {
        const CameraData d = camera.GetData(1.5f);
        const glm::vec4  p = d.projection * d.view * glm::vec4(pivot, 1.0f);
        return glm::vec3(p) / p.w;
    };
    const glm::vec3 screen = onScreen();
    const float     yaw    = camera.yaw;
    for (int i = 0; i < 30; ++i)
        camera.Navigate({.drag = CameraNavigation::Drag::Orbit, .mouse = {12.0f, 3.0f}, .pivot = pivot}, kFrame);
    CHECK(std::abs(camera.yaw - yaw) > 1.0f);
    CHECK(std::abs(glm::length(camera.position - pivot) - distance) < 1e-2f);
    CHECK(Close(onScreen(), screen, 1e-2f));
}

TEST_CASE(Player_WalksLooksJumpsAndCrouches)
{
    PlayerFixture f;
    f.Player();
    const Entity sceneCamera = f.scene.CreateEntity("Scene Camera");
    f.scene.GetRegistry().Emplace<CameraComponent>(sceneCamera);
    f.Run({}, 0.3f);
    CHECK(f.control.Figure() == f.player);

    // The figure's eyes are the scene's camera now (rendering, sound, Blueprints).
    const Entity camera = f.scene.FindPrimaryCamera();
    CHECK(camera == f.control.Camera() && camera != sceneCamera);
    CHECK(Close(f.Position(camera), {0.0f, 1.65f, 0.0f}, 0.03f));
    CHECK(Close(f.ViewDirection(), {0.0f, 0.0f, -1.0f}));

    // Forward is where it looks; sprinting is faster; a diagonal is not.
    f.Run({.move = {0.0f, 1.0f}}, 1.0f);
    const float walked = -f.Position(f.player).z;
    CHECK(walked > 2.5f && walked < 3.1f);
    f.Run({.look = {glm::half_pi<float>() / 30.0f, 0.0f}}, 0.5f); // 90 degrees to the right
    CHECK(Close(f.ViewDirection(), {1.0f, 0.0f, 0.0f}, 0.01f));
    f.Run({.move = {1.0f, 1.0f}, .sprint = true}, 1.0f); // to +X and +Z
    const glm::vec3 moved = f.Position(f.player) + glm::vec3(0.0f, 0.0f, walked);
    CHECK(std::abs(moved.x - moved.z) < 0.1f && glm::length(moved) > 5.0f && glm::length(moved) < 6.2f);
    f.Run({}, 0.2f);
    const glm::vec3 rest = f.Position(f.player);
    f.Run({}, 0.5f);
    CHECK(Close(f.Position(f.player), rest, 0.01f)); // no input: stands still

    f.Run({.jump = true}, 0.1f);
    f.Run({}, 0.15f);
    CHECK(f.Position(f.player).y > 0.4f);
    f.Run({}, 1.5f);
    CHECK(std::abs(f.Position(f.player).y) < 0.03f);

    f.Run({.crouch = true}, 0.4f);
    CHECK(f.physics.GetCharacterState(f.player)->crouching);
    CHECK(f.Position(camera).y < 1.0f);
    f.Run({}, 0.4f);
    CHECK(std::abs(f.Position(camera).y - 1.65f) < 0.03f);

    // Nonsense from outside changes nothing.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    f.scene.GetRegistry().Get<PlayerController>(f.player) = {.walkSpeed = nan, .eyeHeight = nan, .cameraDistance = nan};
    f.Run({.move = {nan, nan}, .look = {nan, nan}}, 0.2f);
    CHECK(std::isfinite(f.Position(f.player).x) && std::isfinite(f.Position(camera).y));

    // A script's camera (a cutscene) takes the view and can give it back.
    f.scene.GetRegistry().Get<CameraComponent>(camera).primary      = false;
    f.scene.GetRegistry().Get<CameraComponent>(sceneCamera).primary = true;
    f.Run({}, 0.1f);
    CHECK(f.scene.FindPrimaryCamera() == sceneCamera);

    // Destroyed: nobody is controlled, and a new one is picked up.
    f.scene.DestroyEntity(f.player);
    CHECK(!f.control.Update(f.scene, f.physics, {}, 0.016f) && f.control.Figure() == NullEntity);
    f.Player();
    CHECK(f.control.Update(f.scene, f.physics, {}, 0.016f) && f.control.Figure() == f.player);
}

TEST_CASE(Player_ThirdPersonCameraStaysInFrontOfWalls)
{
    PlayerFixture f;
    f.Box({0.0f, 2.0f, 2.5f}, {5.0f, 2.0f, 0.5f}); // its front is 2 m behind the figure
    f.Player({.cameraDistance = 4.0f}, {.rotation = CharacterRotation::Movement});
    f.Run({}, 0.2f);
    const float blocked = f.Position(f.control.Camera()).z;
    CHECK(blocked > 1.5f && blocked < 1.95f);
    f.Run({.move = {0.0f, 1.0f}}, 2.0f); // away from the wall: the full distance
    CHECK(std::abs(f.Position(f.control.Camera()).z - f.Position(f.player).z - 4.0f) < 0.05f);

    // One more figure (streamed in): the lowest UUID is played, but not in place of the current one.
    const Entity second = f.scene.CreateEntity("Second", NullEntity, 1000);
    f.scene.GetRegistry().Emplace<CharacterController>(second);
    f.scene.GetRegistry().Emplace<PlayerController>(second);
    CHECK(PlayerControl::Find(f.scene) == second);
    f.Run({}, 0.1f);
    CHECK(f.control.Figure() == f.player);
}

TEST_CASE(Player_BeginLetsTheSceneChooseAnotherCamera)
{
    // Begin comes before the scripts' BeginPlay: a camera chosen there (an intro) is not taken away.
    PlayerFixture f;
    f.Player();
    Registry&    r     = f.scene.GetRegistry();
    const Entity intro = f.scene.CreateEntity("Intro Camera");
    r.Emplace<CameraComponent>(intro);
    f.control.Begin(f.scene, f.physics);
    CHECK(f.control.Figure() == f.player && f.scene.FindPrimaryCamera() == f.control.Camera());
    r.Get<CameraComponent>(f.control.Camera()).primary = false; // as Set Active Camera does it
    r.Get<CameraComponent>(intro).primary              = true;
    f.Run({.move = {0.0f, 1.0f}}, 0.2f);
    CHECK(f.scene.FindPrimaryCamera() == intro);

    // Leave: the scene's own camera shows again and nothing stays behind.
    const std::size_t entities = r.AliveCount();
    f.control.Leave(f.scene, f.physics);
    CHECK(r.AliveCount() == entities - 1 && f.scene.FindPrimaryCamera() == intro && f.control.Camera() == NullEntity);
    f.control.Begin(f.scene, f.physics);
    CHECK(!r.Get<CameraComponent>(intro).primary);
    f.control.Leave(f.scene, f.physics);
    CHECK(r.Get<CameraComponent>(intro).primary && r.AliveCount() == entities - 1);
}

TEST_CASE(Player_ReadsKeyboardMouseAndGamepad)
{
    EventBus events;
    Input    input(events);
    events.Publish(KeyEvent{Key::W, 0, InputAction::Press, 0});
    events.Publish(KeyEvent{Key::LeftShift, 0, InputAction::Press, 0});
    events.Publish(KeyEvent{Key::Space, 0, InputAction::Press, 0});
    events.Publish(MouseMoveEvent{10.0, 10.0});
    events.Publish(MouseMoveEvent{110.0, 60.0});
    PlayerInput read = PlayerControl::Read(input, 0.1f, {}, 0.016f);
    CHECK(read.move == glm::vec2(0.0f, 1.0f) && read.sprint && read.jump && !read.crouch);
    CHECK(std::abs(read.look.x - glm::radians(10.0f)) < 1e-4f && std::abs(read.look.y + glm::radians(5.0f)) < 1e-4f);
    // A game menu shows: Space presses its button, the figure does not jump.
    events.Publish(KeyEvent{Key::Up, 0, InputAction::Press, 0});
    read = PlayerControl::Read(input, 0.1f, {.mouse = false, .menu = true}, 0.016f);
    CHECK(read.move == glm::vec2(0.0f, 1.0f) && !read.jump && read.look == glm::vec2(0.0f));
    // Without the mouse / the keyboard (a text field has it).
    read = PlayerControl::Read(input, 0.1f, {.mouse = false, .keyboard = false}, 0.016f);
    CHECK(read.move == glm::vec2(0.0f) && read.look == glm::vec2(0.0f) && !read.jump && !read.sprint);

    GamepadStateEvent pad{.connected = true};
    pad.axes[GamepadAxis::LeftX] = 0.1f; // inside the dead zone
    pad.axes[GamepadAxis::LeftY] = -1.0f;
    pad.axes[GamepadAxis::RightX] = 1.0f;
    pad.buttons[GamepadButton::South] = 1;
    events.Publish(pad);
    read = PlayerControl::Read(input, 0.1f, {.mouse = false, .keyboard = false}, 0.5f);
    CHECK(read.move == glm::vec2(0.0f, 1.0f) && read.look.x > 1.0f && read.look.y == 0.0f && read.jump);
    CHECK(!PlayerControl::Read(input, 0.1f, {.mouse = false, .keyboard = false, .menu = true}, 0.5f).jump);

    // The attack: mouse button, key and gamepad; not while a menu is clicked.
    CHECK(!read.attack);
    events.Publish(MouseButtonEvent{MouseButton::Left, InputAction::Press, 0});
    CHECK(PlayerControl::Read(input, 0.1f, {}, 0.016f).attack && !PlayerControl::Read(input, 0.1f, {.buttons = false}, 0.016f).attack &&
          !PlayerControl::Read(input, 0.1f, {.menu = true}, 0.016f).attack);
    events.Publish(MouseButtonEvent{MouseButton::Left, InputAction::Release, 0});
    input.NewFrame();
    CHECK(!PlayerControl::Read(input, 0.1f, {}, 0.016f).attack);
    pad.buttons[GamepadButton::RightBumper] = 1;
    events.Publish(pad);
    CHECK(PlayerControl::Read(input, 0.1f, {}, 0.016f).attack);
}

TEST_CASE(Player_OwnKeysAndGamepadButtons)
{
    EventBus   events;
    Input      input(events);
    const auto key = [&](int code, InputAction action) { events.Publish(KeyEvent{code, 0, action, 0}); };
    InputMap   map;
    map.actions = {{"Figure Forward", {"I"}}, {"Figure Jump", {"MouseRight", "GamepadRT"}}, {"Figure Run", {}}};
    const auto read = [&](PlayerControl::Devices devices = {}) { return PlayerControl::Read(input, 0.1f, devices, 0.016f, &map); };
    for (const int code : {Key::W, Key::Space, Key::LeftShift, Key::D})
        key(code, InputAction::Press);
    CHECK(read().move == glm::vec2(1.0f, 0.0f) && !read().jump && !read().sprint); // D: not listed, the usual key
    key(73, InputAction::Press); // I
    events.Publish(MouseButtonEvent{MouseButton::Right, InputAction::Press, 0});
    CHECK(read().move == glm::vec2(1.0f, 1.0f) && read().jump && read({.mouse = false}).jump && !read({.buttons = false}).jump && !read({.menu = true}).jump);
    events.Publish(MouseButtonEvent{MouseButton::Right, InputAction::Release, 0});
    input.NewFrame();

    // Triggers and sticks are buttons, too: with two limits, and gone with the device.
    GamepadStateEvent pad{.connected = true};
    pad.axes[GamepadAxis::LeftTrigger] = pad.axes[GamepadAxis::RightTrigger] = -1.0f;
    const auto send = [&](float trigger, float stick) {
        input.NewFrame();
        pad.axes[GamepadAxis::RightTrigger] = trigger;
        pad.axes[GamepadAxis::LeftY]        = stick;
        events.Publish(pad);
    };
    const auto is = [&](const char* name, KeyQuery query) { return QueryKey(input, name, query); };
    send(-1.0f, 0.0f);
    for (const std::string& name : BindableKeyNames())
        CHECK(!IsGamepadKey(name) || (!is(name.c_str(), KeyQuery::Down) && KeyStrength(input, name) == 0.0f));
    send(1.0f, -1.0f);
    CHECK(is("GamepadRT", KeyQuery::Pressed) && is("GamepadLeftStickUp", KeyQuery::Down) && !is("GamepadLeftStickDown", KeyQuery::Down) && !is("GamepadLT", KeyQuery::Down));
    CHECK(read({.mouse = false, .keyboard = false}).jump);
    send(0.0f, -0.6f); // half: still held
    CHECK(is("GamepadRT", KeyQuery::Down) && !is("GamepadRT", KeyQuery::Pressed) && KeyStrength(input, "GamepadRT") == 0.5f);
    CHECK(KeyStrength(input, "GamepadLeftStickUp") > 0.4f && KeyStrength(input, "GamepadLeftStickUp") < 0.6f);
    send(-1.0f, 0.0f);
    CHECK(is("GamepadRT", KeyQuery::Released) && !is("GamepadRT", KeyQuery::Down));
    send(1.0f, 0.0f);
    pad.connected = false;
    send(1.0f, 0.0f);
    CHECK(is("GamepadRT", KeyQuery::Released) && KeyStrength(input, "GamepadRT") == 0.0f);

    CHECK(KeyLabel("GamepadLeftStickUp") == "Pad Left Stick Up" && KeyLabel("GamepadLB") == "Pad LB" && KeyLabel("LeftShift") == "Left Shift" && KeyLabel("F11") == "F11");
    std::vector<std::string> names(BindableKeyNames().begin(), BindableKeyNames().end());
    std::ranges::sort(names);
    CHECK(std::ranges::adjacent_find(names) == names.end());
    CHECK(WithFigureActions(map).actions.size() == FigureActions().size() && WithFigureActions(map).FindAction("Figure Run")->keys.empty());
}

TEST_CASE(Player_HealthOnTheScreenGoesWithTheFigure)
{
    PlayerFixture f;
    Registry&     r = f.scene.GetRegistry();
    r.Emplace<Health>(f.Player());
    const auto screens = [&] {
        int n = 0;
        r.ViewOf<UiCanvas>().Each([&](Entity, const UiCanvas&) { ++n; });
        return n;
    };
    f.Run({}, 0.1f);
    CHECK(screens() == 1);
    f.scene.DestroyEntity(f.player); // dead and removed (removeAfter), no other figure
    f.Run({}, 0.1f);
    CHECK(screens() == 0 && f.control.Figure() == NullEntity);
}

TEST_CASE(Player_ControllerInSceneFiles)
{
    Scene                  scene;
    const Entity           e = scene.CreateEntity("Player");
    const PlayerController settings{.walkSpeed = 2.0f, .sprintSpeed = 8.0f, .eyeHeight = 1.4f, .cameraDistance = 3.0f,
                                    .mouseSensitivity = 0.2f, .fovY = 1.0f, .attackDamage = 30.0f, .attackReach = 3.0f, .showHealth = false};
    scene.GetRegistry().Emplace<PlayerController>(e, settings);
    const std::string snapshot = SnapshotEntities(scene, std::span(&e, 1));
    auto              copies   = RestoreEntities(scene, snapshot, RestoreMode::Duplicate);
    CHECK(copies.size() == 1 && scene.GetRegistry().Get<PlayerController>(copies.at(0)) == settings);

    // Values of a damaged file are brought back into range.
    std::string       damaged = snapshot;
    const std::string field   = "\"walkSpeed\":";
    const auto        at      = damaged.find(field);
    CHECK(at != std::string::npos);
    damaged.insert(at + field.size(), "-1e30,\"unused\":");
    copies = RestoreEntities(scene, damaged, RestoreMode::Duplicate);
    CHECK(copies.size() == 1 && scene.GetRegistry().Get<PlayerController>(copies.at(0)).walkSpeed == 0.0f);
}

TEST_CASE(Bindless_CapacitiesFitLowLimits)
{
    // What Vulkan guarantees: the full sizes.
    const BindlessCapacities full = FitBindlessCapacities(500000, 500000, 2048);
    CHECK(full.sampledImages == 16384 && full.cubeTextures == 256 && full.volumeTextures == 32);
    CHECK(full.storageImages == 4096 && full.storageArrays == 256 && full.storageVolumes == 32 && full.samplers == 64);
    // Below: never more than the limit, and something of every kind.
    for (const std::uint32_t limit : {16u, 100u, 256u, 288u, 300u, 1000u, 5000u, 20000u}) {
        const BindlessCapacities c = FitBindlessCapacities(limit, limit, 16);
        CHECK(c.sampledImages + c.cubeTextures + c.volumeTextures <= limit);
        CHECK(c.storageImages + c.storageArrays + c.storageVolumes <= limit);
        CHECK(c.sampledImages > 0 && c.cubeTextures > 0 && c.volumeTextures > 0 && c.sampledImages >= c.cubeTextures);
        CHECK(c.storageImages > 0 && c.storageArrays > 0 && c.storageVolumes > 0 && c.samplers == 16);
    }
}

TEST_CASE(Upload_TicketSharedByThreads)
{
    // Every thread raises the same ticket: it must cover the first and the last batch of all.
    for (int round = 0; round < 50; ++round) {
        UploadTicket             ticket = 0;
        constexpr std::uint64_t  kThreads = 4, kValues = 2000;
        std::vector<std::thread> threads;
        for (std::uint64_t t = 0; t < kThreads; ++t)
            threads.emplace_back([&ticket, t] {
                for (std::uint64_t i = 0; i < kValues; ++i)
                    UploadQueue::RaiseTicket(ticket, 100 + (t % 2 == 0 ? i : kValues - 1 - i) * kThreads + t);
            });
        for (std::thread& t : threads)
            t.join();
        CHECK(UploadQueue::FirstValue(ticket) == 100);
        CHECK(UploadQueue::LastValue(ticket) == 100 + kThreads * kValues - 1);
    }
}

TEST_CASE(AssetHandle_UsedUpSlotIsRetired)
{
    CHECK(NextHandleGeneration(1) == 2);
    // The counter must not start over: handles of the first generation would be valid again.
    CHECK(NextHandleGeneration(std::numeric_limits<std::uint32_t>::max()) == 0);
}

TEST_CASE(Player_SeenFromTheSide)
{
    PlayerFixture f;
    f.Player({.view = PlayerView::Side, .viewHeight = 8.0f, .followTime = 0.1f}, {.keepInPlane = true});
    f.Run({}, 0.5f);
    const Entity     camera = f.control.Camera();
    const Registry&  r      = f.scene.GetRegistry();
    CHECK(r.Get<CameraComponent>(camera).parallel && r.Get<CameraComponent>(camera).viewHeight == 8.0f);
    CHECK(Close(f.ViewDirection(), {0.0f, 0.0f, -1.0f}) && std::abs(f.Position(camera).x) < 1e-3f);

    // D walks to the right, the arrow keys too; the camera comes after.
    f.Run({.move = {1.0f, 0.0f}}, 0.1f);
    const float figure = f.Position(f.player).x, seen = f.Position(camera).x;
    CHECK(figure > 0.05f && seen > 0.0f && seen < figure);
    f.Run({.arrows = {1.0f, 0.0f}}, 1.0f);
    CHECK(f.Position(f.player).x > figure + 1.5f);
    f.Run({}, 1.0f);
    CHECK(std::abs(f.Position(camera).x - f.Position(f.player).x) < 0.02f);

    // W does not walk into the image but jumps; the mouse does not turn anything.
    f.Run({.move = {0.0f, 1.0f}, .look = {1.0f, 0.5f}}, 0.2f);
    CHECK(f.Position(f.player).y > 0.3f && std::abs(f.Position(f.player).z) < 1e-4f && Close(f.ViewDirection(), {0.0f, 0.0f, -1.0f}));
    f.Run({}, 1.5f);

    // Something round pushes it aside: it stays in its plane.
    const Entity pillar = f.scene.CreateEntity("Pillar");
    f.scene.EditTransform(pillar).position = f.Position(f.player) + glm::vec3(1.0f, 1.0f, 0.3f);
    f.scene.GetRegistry().Emplace<RigidBody>(pillar, RigidBody{.type = BodyType::Static});
    f.scene.GetRegistry().Emplace<Collider>(pillar, Collider{.shape = ColliderShape::Sphere, .radius = 0.6f});
    f.physics.Sync(f.scene);
    f.Run({.move = {1.0f, 0.0f}}, 1.5f);
    CHECK(std::abs(f.Position(f.player).z) < 1e-4f);

    // Put somewhere else: the camera is there at once.
    f.scene.EditTransform(f.player).position = {-40.0f, 0.0f, 0.0f};
    f.Run({}, 0.05f);
    CHECK(std::abs(f.Position(camera).x + 40.0f) < 0.5f);
    CHECK(!PlayerControl::UsesMouse(f.scene, f.player));

    // 2.5D: with perspective, as far away that the same height shows.
    f.scene.GetRegistry().Get<PlayerController>(f.player).parallel = false;
    f.Run({}, 0.1f);
    const CameraComponent& lens = r.Get<CameraComponent>(camera);
    CHECK(!lens.parallel && std::abs(2.0f * std::tan(lens.fovY * 0.5f) * f.Position(camera).z - 8.0f) < 1e-2f);
}

TEST_CASE(Player_SeenFromAboveAndIsometric)
{
    {
        PlayerFixture f;
        f.Player({.view = PlayerView::Above});
        f.Run({.move = {0.0f, 1.0f}}, 1.0f);
        CHECK(f.Position(f.player).z < -1.5f && std::abs(f.Position(f.player).x) < 1e-2f);
        CHECK(Close(f.ViewDirection(), {0.0f, -1.0f, 0.0f}));
    }
    {
        PlayerFixture f;
        f.Player({.view = PlayerView::Isometric});
        f.Run({.move = {0.0f, 1.0f}}, 1.0f); // up in the image: away from the viewer
        const glm::vec3 way = f.Position(f.player);
        CHECK(way.x > 1.0f && way.z < -1.0f && std::abs(way.x + way.z) < 0.05f);
        CHECK(std::abs(f.ViewDirection().y + 0.5f) < 1e-3f);
    }
}

TEST_CASE(Player_SpritePlaysWhatItDoes)
{
    PlayerFixture f;
    f.Player({.view = PlayerView::Side}, {.keepInPlane = true});
    Registry&    r       = f.scene.GetRegistry();
    const Entity picture = f.scene.CreateEntity("Picture", f.player);
    r.Emplace<Sprite>(picture, Sprite{.image = "a.png", .columns = 8, .rows = 1});
    r.Emplace<SpriteAnimator>(picture, SpriteAnimator{.clips = {{"Idle", 0, 1}, {"Walk", 1, 2}, {"Jump", 3, 1}}, .automatic = true});
    const auto run = [&](const PlayerInput& input, float seconds) {
        f.Run(input, seconds);
        UpdateSprites(f.scene, &f.physics, 1.0f / 60.0f);
        return r.Get<SpriteAnimator>(picture).clip;
    };
    CHECK(run({}, 0.5f) == "Idle" && !r.Get<Sprite>(picture).flipX);
    CHECK(run({.move = {-1.0f, 0.0f}}, 0.5f) == "Walk" && r.Get<Sprite>(picture).flipX);
    CHECK(run({}, 0.5f) == "Idle" && r.Get<Sprite>(picture).flipX); // goes on looking there
    CHECK(run({.move = {1.0f, 0.0f}, .sprint = true}, 0.5f) == "Walk" && !r.Get<Sprite>(picture).flipX); // (no "Run")
    CHECK(run({.jump = true}, 0.1f) == "Jump");
    // Seen from above: clips for up and down, sideways the plain one.
    f.Run({}, 1.5f);
    r.Get<PlayerController>(f.player).view = PlayerView::Above;
    r.Get<CharacterController>(f.player).keepInPlane = false;
    r.Get<SpriteAnimator>(picture).clips.push_back({"Walk Up", 5, 1});
    r.Get<SpriteAnimator>(picture).clips.push_back({"Idle Up", 6, 1});
    CHECK(run({.move = {0.0f, 1.0f}}, 0.3f) == "Walk Up" && r.Get<Sprite>(picture).frame == 5);
    CHECK(run({}, 0.5f) == "Idle Up");
    CHECK(run({.move = {0.0f, -1.0f}}, 0.3f) == "Walk"); // no "Walk Down"
    CHECK(run({.move = {1.0f, 0.0f}}, 0.3f) == "Walk");
}

TEST_CASE(Physics_BodiesStayInThePlane)
{
    PlayerFixture f;
    const auto    ball = [&](float x, bool plane) {
        const Entity e = f.scene.CreateEntity("Ball");
        f.scene.EditTransform(e).position = {x, 1.0f, 0.0f};
        f.scene.GetRegistry().Emplace<RigidBody>(e, RigidBody{.keepInPlane = plane});
        f.scene.GetRegistry().Emplace<Collider>(e);
        return e;
    };
    const Entity kept = ball(0.0f, true), free = ball(5.0f, false);
    f.physics.Sync(f.scene);
    for (const Entity e : {kept, free})
        f.physics.AddImpulse(e, {2.0f, 0.0f, 3.0f});
    f.Run({}, 0.5f);
    CHECK(f.Position(kept).x > 0.2f && std::abs(f.Position(kept).z) < 1e-4f);
    CHECK(f.Position(free).z > 0.2f);
}

TEST_CASE(Player_ZoomAndFocusOfFixedViews)
{
    PlayerFixture f;
    f.Player({.view = PlayerView::Side, .followTime = 0.0f}, {.keepInPlane = true});
    f.Run({}, 0.5f);
    Registry&        r    = f.scene.GetRegistry();
    const Entity     eye  = f.control.Camera();
    const auto       lens = [&]() -> CameraComponent& { return r.Get<CameraComponent>(eye); };
    CHECK(lens().parallel && lens().viewHeight == 10.0f);
    lens().viewHeight = 4.0f; // what Set View Height does: it stays
    f.Run({}, 0.1f);
    CHECK(lens().viewHeight == 4.0f && lens().parallel);
    r.Get<PlayerController>(f.player).viewHeight = 6.0f;
    f.Run({}, 0.1f);
    CHECK(lens().viewHeight == 6.0f);

    // The ears are at the figure, not at the camera far away.
    const auto focus = [&] { return ViewFocus(f.scene, CameraFromWorld(r.Get<WorldTransform>(eye).matrix, lens(), 1.0f)); };
    CHECK(glm::distance(f.Position(eye), f.Position(f.player)) > 20.0f);
    CHECK(glm::distance(focus(), f.Position(f.player)) < 1.5f);
    r.Get<PlayerController>(f.player).view = PlayerView::Isometric;
    f.Run({}, 0.1f);
    CHECK(glm::distance(focus(), f.Position(f.player)) < 3.0f);
    r.Get<PlayerController>(f.player).parallel = false;
    f.Run({}, 0.1f);
    CHECK(!lens().parallel && glm::distance(focus(), f.Position(f.player)) < 3.0f);

    // followTime 0: exactly at the interpolated figure.
    r.Get<PlayerController>(f.player) = {.view = PlayerView::Side, .followTime = 0.0f};
    f.Run({.move = {1.0f, 0.0f}}, 0.3f);
    CHECK(std::abs(f.Position(eye).x - f.Position(f.player).x) < 1e-4f);

    // Without a fixed view the camera itself, also when it flies around.
    r.Get<PlayerController>(f.player).view = PlayerView::ThreeD;
    f.Run({}, 0.1f);
    CHECK(!lens().parallel && glm::distance(focus(), f.Position(eye)) < 1e-4f);
}
