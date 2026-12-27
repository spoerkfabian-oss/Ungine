#include "Engine/Scene/Camera.h"
#include "Engine/Core/Input.h"
#include "Engine/Core/Window.h"
#include "Engine/Scene/Components.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace Engine {

glm::mat4 PerspectiveReverseZ(float fovY, float aspect, float zNear)
{
    const float f = 1.0f / std::tan(fovY * 0.5f);
    glm::mat4   m{0.0f};
    m[0][0] = f / aspect;
    m[1][1] = f;
    m[2][3] = -1.0f;  // w_clip = -z_view (right-handed, looking down -Z)
    m[3][2] = zNear;  // z_clip = near  ->  depth = near / -z_view
    return m;
}

glm::mat4 OrthoReverseZ(float left, float right, float bottom, float top, float zNear, float zFar)
{
    glm::mat4 m{1.0f};
    m[0][0] = 2.0f / (right - left);
    m[1][1] = 2.0f / (top - bottom);
    m[2][2] = 1.0f / (zFar - zNear); // z_view = -near -> 1, -far -> 0
    m[3][0] = -(right + left) / (right - left);
    m[3][1] = -(top + bottom) / (top - bottom);
    m[3][2] = zFar / (zFar - zNear);
    return m;
}

namespace {
CameraData MakeCamera(const glm::mat4& view, const glm::vec3& position, float fovY, float viewHeight, float nearPlane, float aspect)
{
    CameraData camera{.view = view, .position = position, .nearPlane = nearPlane};
    if (viewHeight > 0.0f) {
        const float half  = std::max(viewHeight, 0.001f) * 0.5f;
        camera.farPlane   = std::max(kParallelFar, nearPlane * 2.0f);
        camera.projection = OrthoReverseZ(-half * aspect, half * aspect, -half, half, nearPlane, camera.farPlane);
    } else {
        camera.projection = PerspectiveReverseZ(fovY, aspect, nearPlane);
    }
    return camera;
}
} // namespace

ViewRay RayThrough(const CameraData& camera, const glm::vec2& ndc)
{
    const glm::mat4 world = glm::inverse(camera.view);
    const glm::vec2 at    = ndc / glm::vec2(camera.projection[0][0], camera.projection[1][1]);
    if (camera.Parallel())
        return {glm::vec3(world * glm::vec4(at, 0.0f, 1.0f)), glm::normalize(-glm::vec3(world[2]))};
    return {camera.position, glm::normalize(glm::mat3(world) * glm::vec3(at, -1.0f))};
}

glm::vec3 FlyCamera::Forward() const
{
    return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), -std::cos(pitch) * std::cos(yaw)};
}

void FlyCamera::LookAt(const glm::vec3& target)
{
    const glm::vec3 dir = glm::normalize(target - position);
    pitch = std::asin(std::clamp(dir.y, -1.0f, 1.0f));
    yaw   = std::atan2(dir.x, -dir.z);
}

namespace {
constexpr float kMaxPitch     = glm::radians(89.0f);
constexpr float kKeyTurnSpeed = glm::radians(90.0f); // per second
constexpr float kFast         = 4.0f;
constexpr float kDollyStep    = 0.35f; // seconds of movement per wheel notch
constexpr float kMinSpeed = 0.05f, kMaxSpeed = 500.0f;
constexpr float kMinViewHeight = 0.05f, kMaxViewHeight = 5000.0f;
} // namespace

void FlyCamera::SetCaptured(Input& input, const Window& window, bool captured)
{
    if (captured == m_Captured)
        return;
    window.SetCursorCaptured(captured);
    input.SuppressNextMouseDelta(); // GLFW warps the cursor on mode change
    m_Captured = captured;
}

void FlyCamera::ClampPitch() { pitch = std::clamp(pitch, -kMaxPitch, kMaxPitch); }

void FlyCamera::Navigate(const CameraNavigation& nav, float dt)
{
    dt = std::clamp(dt, 0.0f, 0.1f); // a hitch (loading, shader builds) must not throw the camera away
    const glm::vec3 up{0.0f, 1.0f, 0.0f};
    const auto      turnBy = [&](glm::vec2 angle) { // x right, y up
        yaw   = std::remainder(yaw + angle.x, glm::two_pi<float>());
        pitch = std::clamp(pitch + angle.y, -kMaxPitch, kMaxPitch);
    };
    const glm::vec2 mouse = glm::vec2(nav.mouse.x, -nav.mouse.y);

    switch (nav.drag) {
    case CameraNavigation::Drag::None: break;
    case CameraNavigation::Drag::Look: turnBy(mouse * sensitivity); break;
    case CameraNavigation::Drag::Pan: { // the point at the pivot's distance follows the cursor
        const glm::vec3 forward = Forward();
        const glm::vec3 right   = glm::normalize(glm::cross(forward, up));
        const float     depth   = std::max(glm::dot(nav.pivot - position, forward), nearPlane);
        const float     height  = nav.viewportHeight > 0.0f ? nav.viewportHeight : 1080.0f;
        const float     scale   = (viewHeight > 0.0f ? viewHeight : 2.0f * std::tan(fovY * 0.5f) * depth) / height;
        position -= (right * mouse.x + glm::cross(right, forward) * mouse.y) * scale;
        break;
    }
    case CameraNavigation::Drag::Orbit: { // camera and view turn together: the pivot stays where it is on screen
        const auto basis = [&] {
            const glm::vec3 forward = Forward();
            const glm::vec3 right   = glm::normalize(glm::cross(forward, up));
            return glm::mat3(right, glm::cross(right, forward), forward);
        };
        const glm::vec3 local = glm::transpose(basis()) * (position - nav.pivot);
        turnBy(mouse * sensitivity * 2.0f);
        position = nav.pivot + basis() * local;
        break;
    }
    }
    turnBy(nav.turn * kKeyTurnSpeed * dt);

    const glm::vec3 forward = Forward();
    if (nav.wheel != 0.0f) {
        if (nav.drag == CameraNavigation::Drag::Look)
            moveSpeed = std::clamp(moveSpeed * std::pow(1.2f, nav.wheel), kMinSpeed, kMaxSpeed);
        else if (viewHeight > 0.0f) // nothing gets bigger by coming closer
            viewHeight = std::clamp(viewHeight * std::pow(0.85f, nav.wheel), kMinViewHeight, kMaxViewHeight);
        else
            position += forward * (nav.wheel * moveSpeed * kDollyStep);
    }
    const glm::vec3 right = glm::normalize(glm::cross(forward, up));
    // Without perspective moving along the view shows nothing new: W and S go up and down in the image.
    const glm::vec3 move = viewHeight > 0.0f ? right * nav.move.x + glm::cross(right, forward) * (nav.move.y + nav.move.z)
                                             : right * nav.move.x + up * nav.move.y + forward * nav.move.z;
    if (glm::dot(move, move) > 1e-6f)
        position += glm::normalize(move) * (viewHeight > 0.0f ? viewHeight : moveSpeed) * (nav.fast ? kFast : 1.0f) * dt; // (flat: one image per second)
}

void FlyCamera::Update(Input& input, const Window& window, float dt)
{
    SetCaptured(input, window, input.IsMouseDown(MouseButton::Right));
    if (m_Captured) {
        const glm::vec2 d = input.MouseDelta();
        yaw += d.x * sensitivity;
        pitch = std::clamp(pitch - d.y * sensitivity, -kMaxPitch, kMaxPitch);
    }

    if (input.ScrollDelta() != 0.0f)
        moveSpeed = std::clamp(moveSpeed * std::pow(1.2f, input.ScrollDelta()), kMinSpeed, kMaxSpeed);

    const glm::vec3 up{0.0f, 1.0f, 0.0f};
    const glm::vec3 forward = Forward();
    const glm::vec3 right   = glm::normalize(glm::cross(forward, up));

    glm::vec3 move{0.0f};
    if (input.IsKeyDown(Key::W)) move += forward;
    if (input.IsKeyDown(Key::S)) move -= forward;
    if (input.IsKeyDown(Key::D)) move += right;
    if (input.IsKeyDown(Key::A)) move -= right;
    if (input.IsKeyDown(Key::E)) move += up;
    if (input.IsKeyDown(Key::Q)) move -= up;

    if (glm::dot(move, move) > 0.0f) {
        const float boost = input.IsKeyDown(Key::LeftShift) ? kFast : 1.0f;
        position += glm::normalize(move) * moveSpeed * boost * dt;
    }
}

namespace {
glm::mat4 ViewOfWorld(const glm::mat4& world)
{
    const glm::vec3 position(world[3]);
    const glm::vec3 forward = -glm::vec3(world[2]);
    const glm::vec3 up      = glm::vec3(world[1]);
    const float     f       = glm::length(forward);
    const glm::vec3 dir     = f > 1e-8f ? forward / f : glm::vec3(0.0f, 0.0f, -1.0f);
    const glm::vec3 upDir   = glm::length(up) > 1e-8f ? glm::normalize(up) : glm::vec3(0.0f, 1.0f, 0.0f);
    return glm::lookAt(position, position + dir, upDir);
}
} // namespace

CameraData CameraFromWorld(const glm::mat4& world, float fovY, float nearPlane, float aspect)
{
    return MakeCamera(ViewOfWorld(world), glm::vec3(world[3]), fovY, 0.0f, nearPlane, aspect);
}

CameraData CameraFromWorld(const glm::mat4& world, const CameraComponent& lens, float aspect)
{
    return MakeCamera(ViewOfWorld(world), glm::vec3(world[3]), lens.fovY, lens.parallel ? std::max(lens.viewHeight, 0.001f) : 0.0f,
                      lens.nearPlane, aspect);
}

CameraData FlyCamera::GetData(float aspect) const
{
    return MakeCamera(glm::lookAt(position, position + Forward(), glm::vec3{0.0f, 1.0f, 0.0f}), position, fovY, viewHeight,
                      nearPlane, aspect);
}

} // namespace Engine
