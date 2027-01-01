#include "Engine/Game/PlayerControl.h"

#include "Engine/Ai/AiSystem.h"
#include "Engine/Core/Input.h"
#include "Engine/Core/InputMap.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Script/ScriptNodes.h"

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
constexpr float kParallelDistance = 30.0f; // of a camera without perspective: what is nearer is cut off
constexpr float kAttackTime   = 0.5f; // seconds between two hits
constexpr float kPainTime     = 0.5f; // seconds the image stays red after a hit
constexpr float kCameraRadius = 0.2f; // of the third-person camera, against walls

float Stick(float value)
{
    const float size = std::abs(value);
    return size <= kDeadZone ? 0.0f : std::copysign(std::min((size - kDeadZone) / (1.0f - kDeadZone), 1.0f), value);
}

bool Finite(const glm::vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Yaw and pitch of the views with a fixed direction (FlyCamera convention).
glm::vec2 DirectionOf(PlayerView view)
{
    switch (view) {
    case PlayerView::Above: return {0.0f, -glm::half_pi<float>()};
    case PlayerView::Isometric: return glm::radians(glm::vec2(45.0f, -30.0f)); // tiles twice as wide as high
    case PlayerView::Side:
    case PlayerView::ThreeD: break;
    }
    return {0.0f, 0.0f};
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

PlayerInput PlayerControl::Read(const Input& input, float degreesPerPixel, const Devices& devices, float dt, const InputMap* map)
{
    const auto held = [&](std::string_view action, bool tapped = false) {
        const InputActionBinding* binding = map ? map->FindAction(action) : nullptr;
        if (!binding)
            binding = &*std::ranges::find(FigureActions(), action, &InputActionBinding::name);
        return std::ranges::any_of(binding->keys, [&](const std::string& key) {
            if (IsMouseKey(key) ? !devices.buttons : !devices.keyboard && !IsGamepadKey(key))
                return false;
            return QueryKey(input, key, KeyQuery::Down) || (tapped && QueryKey(input, key, KeyQuery::Pressed));
        });
    };
    const auto axis = [](bool positive, bool negative) { return (positive ? 1.0f : 0.0f) - (negative ? 1.0f : 0.0f); };
    PlayerInput out;
    out.move   = {axis(held("Figure Right"), held("Figure Left")), axis(held("Figure Forward"), held("Figure Back"))};
    out.jump   = !devices.menu && held("Figure Jump", true);
    out.sprint = held("Figure Run");
    out.crouch = held("Figure Crouch");
    out.attack = !devices.menu && held("Figure Attack", true);
    if (devices.keyboard && !devices.menu) {
        out.arrows = {axis(input.IsKeyDown(Key::Right), input.IsKeyDown(Key::Left)), axis(input.IsKeyDown(Key::Up), input.IsKeyDown(Key::Down))};
        out.look   = out.arrows * kKeyLook * dt;
    }
    if (devices.mouse) {
        const glm::vec2 d = input.MouseDelta() * glm::radians(Limit(degreesPerPixel, 0.0f, 10.0f, 0.12f));
        out.look += glm::vec2(d.x, -d.y);
    }
    out.move += glm::vec2(Stick(input.GamepadAxisValue(GamepadAxis::LeftX)), -Stick(input.GamepadAxisValue(GamepadAxis::LeftY)));
    out.look += glm::vec2(Stick(input.GamepadAxisValue(GamepadAxis::RightX)), -Stick(input.GamepadAxisValue(GamepadAxis::RightY))) *
                kStickLook * dt;
    return out;
}

bool PlayerControl::Update(Scene& scene, PhysicsWorld& physics, const PlayerInput& input, float dt, AiSystem* ai)
{
    const Entity figure = Find(scene, m_Figure);
    if (figure != m_Figure) {
        Halt(physics); // the previous one stops walking
        HideHealth(scene);
        const Entity camera = m_Camera, replaced = m_Replaced;
        *this      = {};
        m_Figure   = figure;
        m_Camera   = camera;
        m_Replaced = replaced;
        if (figure != NullEntity) {
            scene.UpdateTransforms();
            const glm::vec3 forward = -glm::vec3(scene.GetRegistry().Get<WorldTransform>(figure).matrix[2]);
            if (glm::length(glm::vec2(forward.x, forward.z)) > 1e-6f) {
                m_Yaw   = std::atan2(forward.x, -forward.z);
                m_Ahead = forward;
            }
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
    const bool fixed = player.view != PlayerView::ThreeD;
    const bool side  = player.view == PlayerView::Side;
    glm::vec2  move  = input.move + (fixed ? input.arrows : glm::vec2(0.0f));
    const bool jump   = input.jump || (side && move.y > 0.5f);
    const bool crouch = input.crouch || (side && move.y < -0.5f);
    if (side)
        move.y = 0.0f;
    if (fixed)
        m_Yaw = DirectionOf(player.view).x;
    const float height = fixed ? Limit(player.viewHeight, 0.1f, 10000.0f, 10.0f) : 1.0f;
    if (const bool parallel = fixed && player.parallel; height != m_LensHeight || parallel != m_LensParallel) {
        CameraComponent& lens = scene.GetRegistry().Get<CameraComponent>(m_Camera);
        lens.parallel         = parallel;
        if (fixed)
            lens.viewHeight = height;
        m_LensHeight   = height;
        m_LensParallel = parallel;
    }
    const bool alive = AiSystem::Alive(scene.GetRegistry(), figure);
    if (!alive)
        move = glm::vec2(0.0f);
    const float step = std::max(dt, 0.0f) / kCrouchTime;
    m_Crouch         = std::clamp(m_Crouch + (crouch ? step : -step), 0.0f, 1.0f);

    if (const float length = glm::length(move); length > 1.0f)
        move /= length;
    const glm::vec3 forward(std::sin(m_Yaw), 0.0f, -std::cos(m_Yaw));
    const glm::vec3 right(std::cos(m_Yaw), 0.0f, std::sin(m_Yaw));
    const float     speed = Limit(input.sprint ? player.sprintSpeed : player.walkSpeed, 0.0f, 100.0f, 3.0f);
    const glm::vec3 walk  = right * move.x + forward * move.y;
    physics.SetCharacterInput(figure, walk * speed, alive && jump);
    physics.SetCharacterCrouch(figure, crouch);
    physics.SetCharacterYaw(figure, -m_Yaw); // about +Y; for CharacterRotation::Script
    if (!fixed)
        m_Ahead = forward;
    else if (glm::length(walk) > 0.1f)
        m_Ahead = walk;
    m_NextAttack = std::max(m_NextAttack - std::max(dt, 0.0f), 0.0f);
    if (ai && alive && input.attack && player.attackDamage > 0.0f && m_NextAttack <= 0.0f) {
        m_NextAttack = kAttackTime;
        (void)ai->Strike(scene, figure, m_Ahead, player.attackReach, player.attackDamage);
    }
    ShowHealth(scene, dt);
    if (fixed) { // the camera follows smoothly; at once at the start and after a jump to another place
        const glm::vec3 feet = scene.GetRegistry().Get<WorldTransform>(figure).matrix[3];
        const float     time = Limit(player.followTime, 0.0f, 10.0f, 0.12f);
        if (Finite(feet)) {
            const float far = 2.0f * Limit(player.viewHeight, 0.1f, 10000.0f, 10.0f);
            const bool  cut = !m_ViewSet || time <= 0.0f || glm::distance(feet, m_ViewAt) > far;
            m_ViewAt        = cut ? feet : glm::mix(m_ViewAt, feet, 1.0f - std::exp(-std::max(dt, 0.0f) / time));
            m_ViewSet       = true;
        }
    } else {
        m_ViewSet = false;
    }
    UpdateView(scene, physics);
    return true;
}

void PlayerControl::HideHealth(Scene& scene)
{
    if (scene.GetRegistry().Valid(m_Screen))
        scene.DestroyEntity(m_Screen);
    m_Screen = NullEntity;
}

void PlayerControl::ShowHealth(Scene& scene, float dt)
{
    Registry&               registry = scene.GetRegistry();
    const PlayerController* player   = registry.TryGet<PlayerController>(m_Figure);
    const Health*           found    = registry.TryGet<Health>(m_Figure);
    if (!player || !found || !player->showHealth) {
        HideHealth(scene);
        return;
    }
    const Health health = *found;
    if (!registry.Valid(m_Screen) || !registry.Valid(m_HealthBar) || !registry.Valid(m_Pain)) {
        HideHealth(scene);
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

    const float fraction = health.max > 0.0f && !dead ? std::min(health.current / health.max, 1.0f) : 0.0f;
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
    HideHealth(scene);
    Registry& registry = scene.GetRegistry();
    if (registry.Valid(m_Camera)) {
        const bool shown = scene.FindPrimaryCamera() == m_Camera;
        scene.DestroyEntity(m_Camera);
        if (shown && registry.Valid(m_Replaced))
            if (auto* camera = registry.TryGet<CameraComponent>(m_Replaced))
                camera->primary = true;
    }
    Reset();
}

bool PlayerControl::UsesMouse(const Scene& scene, Entity figure)
{
    const Registry& registry = scene.GetRegistry();
    const auto*     player   = registry.Valid(figure) ? registry.TryGet<PlayerController>(figure) : nullptr;
    return player && player->view == PlayerView::ThreeD;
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
    if (player->view != PlayerView::ThreeD) {
        const glm::vec2 direction = DirectionOf(player->view);
        const glm::quat rotation  = glm::angleAxis(-direction.x, glm::vec3(0.0f, 1.0f, 0.0f)) *
                                   glm::angleAxis(direction.y, glm::vec3(1.0f, 0.0f, 0.0f));
        const CameraComponent& lens   = registry.Get<CameraComponent>(m_Camera);
        const float            height = Limit(lens.viewHeight, 0.01f, 100000.0f, 10.0f);
        const bool             atOnce = Limit(player->followTime, 0.0f, 10.0f, 0.12f) <= 0.0f;
        const glm::vec3        now    = registry.Get<WorldTransform>(m_Figure).matrix[3]; // between two steps
        const glm::vec3        middle = atOnce && Finite(now) ? now : m_ViewAt;
        // With perspective as far away that the image shows viewHeight at the figure.
        const float distance = lens.parallel ? kParallelDistance : 0.5f * height / std::tan(0.5f * lens.fovY);
        Transform&  t        = scene.EditTransform(m_Camera);
        t.position = middle + glm::vec3(0.0f, 0.5f * Limit(character->height, 0.0f, 100.0f, 1.8f), 0.0f) +
                     rotation * glm::vec3(0.0f, 0.0f, distance);
        t.rotation = rotation;
        scene.UpdateTransforms();
        return;
    }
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

glm::vec3 ViewFocus(Scene& scene, const CameraData& camera)
{
    const Registry& registry = scene.GetRegistry();
    const Entity    figure   = PlayerControl::Find(scene);
    const bool      fixed    = figure != NullEntity && registry.Get<PlayerController>(figure).view != PlayerView::ThreeD;
    if (!fixed && !camera.Parallel())
        return camera.position;
    const glm::vec3 through = fixed ? glm::vec3(registry.Get<WorldTransform>(figure).matrix[3]) : glm::vec3(0.0f);
    const ViewRay   ray     = RayThrough(camera, glm::vec2(0.0f));
    const int       axis    = std::abs(ray.direction.y) > 0.35f ? 1 : 2; // looking down: the ground, else the XY plane
    if (std::abs(ray.direction[axis]) < 0.05f)
        return camera.position;
    const float distance = (through[axis] - ray.origin[axis]) / ray.direction[axis];
    const glm::vec3 focus = ray.origin + ray.direction * distance;
    // With perspective only for the figure's own camera (the figure is in the middle), not for one that flies around.
    if (distance <= 0.0f || distance > kParallelFar || (!camera.Parallel() && glm::distance(focus, through) > 0.5f * distance))
        return camera.position;
    return focus;
}

} // namespace Engine
