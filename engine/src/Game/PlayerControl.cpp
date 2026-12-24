#include "Engine/Game/PlayerControl.h"

#include "Engine/AI/AiWorld.h"
#include "Engine/Core/Input.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

namespace Engine {

namespace {
constexpr float kMaxPitch    = glm::radians(89.0f);
constexpr float kKeyLook     = glm::radians(110.0f); // per second (arrow keys)
constexpr float kStickLook   = glm::radians(160.0f);
constexpr float kDeadZone    = 0.18f;
constexpr float kCrouchTime  = 0.12f; // seconds the eyes take down / up
constexpr float kAttackTime  = 0.5f;  // seconds between two hits
constexpr float kPainTime    = 0.5f;  // seconds the screen stays red after a hit
constexpr float kCameraRadius = 0.2f; // of the third-person camera, against walls

float Stick(float value)
{
    const float size = std::abs(value);
    return size <= kDeadZone ? 0.0f : std::copysign(std::min((size - kDeadZone) / (1.0f - kDeadZone), 1.0f), value);
}

float Limit(float value, float low, float high, float fallback)
{
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}
} // namespace

Entity PlayerControl::Find(Scene& scene, Entity current)
{
    Registry& registry = scene.GetRegistry();
    if (registry.Valid(current) && registry.Has<PlayerController>(current) && registry.Has<CharacterController>(current))
        return current;
    Entity        found = NullEntity;
    std::uint64_t uuid  = 0;
    registry.ViewOf<PlayerController, CharacterController>().Each([&](Entity e, const PlayerController&, const CharacterController&) {
        if (const std::uint64_t own = registry.Get<Uuid>(e).value; found == NullEntity || own < uuid) {
            found = e;
            uuid  = own;
        }
    });
    return found;
}

PlayerInput PlayerControl::Read(const Input& input, float degreesPerPixel, const Devices& devices, float dt)
{
    PlayerInput out;
    if (devices.keyboard) {
        const auto axis = [&](int positive, int negative) {
            return (input.IsKeyDown(positive) ? 1.0f : 0.0f) - (input.IsKeyDown(negative) ? 1.0f : 0.0f);
        };
        out.move   = {axis(Key::D, Key::A), axis(Key::W, Key::S)};
        if (!devices.menu) {
            out.look = glm::vec2(axis(Key::Right, Key::Left), axis(Key::Up, Key::Down)) * kKeyLook * dt;
            out.jump = input.IsKeyDown(Key::Space) || input.WasKeyPressed(Key::Space);
        }
        out.sprint = input.IsKeyDown(Key::LeftShift) || input.IsKeyDown(Key::RightShift);
        out.crouch = input.IsKeyDown(Key::C);
    }
    if (devices.mouse) {
        const glm::vec2 d = input.MouseDelta() * glm::radians(Limit(degreesPerPixel, 0.0f, 10.0f, 0.12f));
        out.look += glm::vec2(d.x, -d.y);
        out.attack = input.IsMouseDown(MouseButton::Left) || input.WasMousePressed(MouseButton::Left);
    }
    out.move += glm::vec2(Stick(input.GamepadAxisValue(GamepadAxis::LeftX)), -Stick(input.GamepadAxisValue(GamepadAxis::LeftY)));
    out.look += glm::vec2(Stick(input.GamepadAxisValue(GamepadAxis::RightX)), -Stick(input.GamepadAxisValue(GamepadAxis::RightY))) *
                kStickLook * dt;
    out.jump |= !devices.menu && input.IsGamepadButtonDown(GamepadButton::South);
    out.sprint |= input.IsGamepadButtonDown(GamepadButton::LeftBumper);
    out.crouch |= input.IsGamepadButtonDown(GamepadButton::East);
    out.attack |= !devices.menu && input.IsGamepadButtonDown(GamepadButton::RightBumper);
    return out;
}

bool PlayerControl::Update(Scene& scene, PhysicsWorld& physics, const PlayerInput& input, float dt, AiWorld* ai)
{
    const Entity figure = Find(scene, m_Figure);
    if (figure != m_Figure) {
        Halt(physics); // the previous one stops walking
        const Entity camera = m_Camera, replaced = m_Replaced;
        if (scene.GetRegistry().Valid(m_Screen))
            scene.DestroyEntity(m_Screen);
        *this      = {};
        m_Figure   = figure;
        m_Camera   = camera;
        m_Replaced = replaced;
        if (figure != NullEntity) {
            scene.UpdateTransforms();
            const glm::vec3 forward = -glm::vec3(scene.GetRegistry().Get<WorldTransform>(figure).matrix[2]);
            if (glm::length(glm::vec2(forward.x, forward.z)) > 1e-6f)
                m_Yaw = std::atan2(forward.x, -forward.z);
        }
    }
    if (figure == NullEntity)
        return false;
    const PlayerController player = scene.GetRegistry().Get<PlayerController>(figure);
    if (Registry& registry = scene.GetRegistry(); m_Camera == NullEntity || !registry.Valid(m_Camera)) {
        m_Replaced = scene.FindPrimaryCamera();
        registry.ViewOf<CameraComponent>().Each([](Entity, CameraComponent& other) { other.primary = false; });
        // The lowest UUID: primary cameras of levels streamed in later do not take the view.
        m_Camera = scene.CreateEntity("Player Camera", NullEntity, scene.FindByUuid(1) == NullEntity ? 1 : 0);
        registry.Emplace<CameraComponent>(m_Camera, CameraComponent{.fovY      = Limit(player.fovY, 0.1f, 2.8f, 1.2217305f),
                                                                    .nearPlane = 0.05f,
                                                                    .primary   = true});
    }

    if (std::isfinite(input.look.x) && std::isfinite(input.look.y)) {
        m_Yaw   = std::remainder(m_Yaw + input.look.x, glm::two_pi<float>());
        m_Pitch = std::clamp(m_Pitch + input.look.y, -kMaxPitch, kMaxPitch);
    }
    const float step = std::max(dt, 0.0f) / kCrouchTime;
    m_Crouch         = std::clamp(m_Crouch + (input.crouch ? step : -step), 0.0f, 1.0f);

    const bool alive = AiWorld::Alive(scene, figure);
    glm::vec2  move  = alive ? input.move : glm::vec2(0.0f);
    if (const float length = glm::length(move); length > 1.0f)
        move /= length;
    const glm::vec3 forward(std::sin(m_Yaw), 0.0f, -std::cos(m_Yaw));
    const glm::vec3 right(std::cos(m_Yaw), 0.0f, std::sin(m_Yaw));
    const float     speed = Limit(input.sprint ? player.sprintSpeed : player.walkSpeed, 0.0f, 100.0f, 3.0f);
    physics.SetCharacterInput(figure, (right * move.x + forward * move.y) * speed, alive && input.jump);
    physics.SetCharacterCrouch(figure, input.crouch);
    physics.SetCharacterYaw(figure, -m_Yaw); // about +Y; for CharacterRotation::Script
    m_NextAttack = std::max(m_NextAttack - std::max(dt, 0.0f), 0.0f);
    if (ai && input.attack && player.attackDamage > 0.0f && m_NextAttack <= 0.0f && alive) {
        m_NextAttack = kAttackTime;
        (void)ai->Strike(scene, figure, forward, player.attackRange, player.attackDamage);
    }
    ShowHealth(scene, dt);
    UpdateView(scene, physics);
    return true;
}

void PlayerControl::ShowHealth(Scene& scene, float dt)
{
    Registry&               registry = scene.GetRegistry();
    const PlayerController* player   = registry.TryGet<PlayerController>(m_Figure);
    const Health*           found    = registry.TryGet<Health>(m_Figure);
    if (!player || !found || !player->showHealth) {
        if (registry.Valid(m_Screen))
            scene.DestroyEntity(m_Screen);
        m_Screen = NullEntity;
        return;
    }
    const Health health = *found;
    if (!registry.Valid(m_Screen) || !registry.Valid(m_HealthBar) || !registry.Valid(m_Pain)) {
        if (registry.Valid(m_Screen))
            scene.DestroyEntity(m_Screen);
        m_Screen = scene.CreateEntity("Player Screen");
        registry.Emplace<UiCanvas>(m_Screen, UiCanvas{.sortOrder = -100}); // below the game's own
        const auto widget = [&](const char* name, UiWidget w) {
            const Entity e = scene.CreateEntity(name, m_Screen);
            w.interactable = false;
            registry.Emplace<UiWidget>(e, std::move(w));
            return e;
        };
        m_Pain       = widget("Pain", UiWidget{.type = UiWidgetType::Panel, .anchorMax = {1.0f, 1.0f}, .offsetMax = {0.0f, 0.0f}});
        m_HealthBar  = widget("Health", UiWidget{.type      = UiWidgetType::ProgressBar,
                                                 .anchorMin = {0.0f, 1.0f},
                                                 .anchorMax = {0.0f, 1.0f},
                                                 .offsetMin = {32.0f, -56.0f},
                                                 .offsetMax = {332.0f, -32.0f}});
        m_LastHealth = health.current;
        m_PainLeft   = 0.0f;
    }
    const bool dead = !(health.current > 0.0f);
    if (health.current < m_LastHealth)
        m_PainLeft = 1.0f;
    m_LastHealth = health.current;

    const float fraction = health.max > 0.0f && health.current > 0.0f ? std::min(health.current / health.max, 1.0f) : 0.0f;
    UiWidget&   bar      = registry.Get<UiWidget>(m_HealthBar);
    bar.value            = fraction;
    bar.color            = glm::mix(glm::vec4(0.85f, 0.12f, 0.1f, 1.0f), glm::vec4(0.25f, 0.75f, 0.3f, 1.0f), fraction);
    bar.background       = {0.05f, 0.05f, 0.06f, 0.7f};
    UiWidget& pain       = registry.Get<UiWidget>(m_Pain);
    pain.background      = {0.5f, 0.0f, 0.0f, dead ? 0.45f : 0.35f * m_PainLeft};
    pain.visible         = pain.background.a > 0.0f;
    m_PainLeft           = std::max(m_PainLeft - std::max(dt, 0.0f) / kPainTime, 0.0f);
}

void PlayerControl::Halt(PhysicsWorld& physics)
{
    if (m_Figure != NullEntity)
        physics.SetCharacterInput(m_Figure, glm::vec3(0.0f), false);
}

void PlayerControl::Leave(Scene& scene, PhysicsWorld& physics)
{
    Halt(physics);
    Registry& registry = scene.GetRegistry();
    if (registry.Valid(m_Screen))
        scene.DestroyEntity(m_Screen);
    if (registry.Valid(m_Camera)) {
        const bool shown = scene.FindPrimaryCamera() == m_Camera;
        scene.DestroyEntity(m_Camera);
        if (shown && registry.Valid(m_Replaced))
            if (auto* camera = registry.TryGet<CameraComponent>(m_Replaced))
                camera->primary = true;
    }
    Reset();
}

void PlayerControl::SetView(float yaw, float pitch)
{
    m_Yaw   = Limit(yaw, -glm::two_pi<float>(), glm::two_pi<float>(), 0.0f);
    m_Pitch = Limit(pitch, -kMaxPitch, kMaxPitch, 0.0f);
}

void PlayerControl::UpdateView(Scene& scene, const PhysicsWorld& physics) const
{
    Registry& registry = scene.GetRegistry();
    if (m_Figure == NullEntity || !registry.Valid(m_Figure) || m_Camera == NullEntity || !registry.Valid(m_Camera))
        return;
    const PlayerController*    player    = registry.TryGet<PlayerController>(m_Figure);
    const CharacterController* character = registry.TryGet<CharacterController>(m_Figure);
    if (!player || !character)
        return;
    scene.UpdateTransforms(); // the interpolated pose
    const glm::vec3 feet     = registry.Get<WorldTransform>(m_Figure).matrix[3];
    const float     standing = Limit(player->eyeHeight, 0.0f, 20.0f, 1.65f);
    const float     crouched = std::min(standing, std::max(character->crouchHeight - 0.15f, 0.1f));
    const glm::quat rotation = glm::angleAxis(-m_Yaw, glm::vec3(0.0f, 1.0f, 0.0f)) *
                               glm::angleAxis(m_Pitch, glm::vec3(1.0f, 0.0f, 0.0f));

    glm::vec3 position = feet + glm::vec3(0.0f, glm::mix(standing, crouched, m_Crouch), 0.0f);
    if (float distance = Limit(player->cameraDistance, 0.0f, 100.0f, 0.0f); distance > 0.0f) {
        const glm::vec3 back = rotation * glm::vec3(0.0f, 0.0f, 1.0f);
        if (const auto wall = physics.SphereCast(position, kCameraRadius, back, distance, m_Figure))
            distance = wall->distance; // walls push the camera in
        position += back * distance;
    }
    Transform& t = scene.EditTransform(m_Camera);
    t.position   = position;
    t.rotation   = rotation;
    scene.UpdateTransforms();
}

} // namespace Engine
