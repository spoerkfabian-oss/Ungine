#pragma once
#include <glm/glm.hpp>

#include <cstdint>

namespace Engine {

class Input;
class Window;

struct CameraData {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    glm::vec3 position{0.0f};
    float     nearPlane = 0.05f;
};

// Reverse-Z, infinite far plane, Vulkan [0,1] depth. Near maps to 1, infinity to 0.
// Y is not flipped here: the engine uses a negative-height viewport instead.
[[nodiscard]] glm::mat4 PerspectiveReverseZ(float fovY, float aspect, float zNear);

// Camera looking down the local -Z of a world matrix (scale ignored), e.g. a CameraComponent entity.
[[nodiscard]] CameraData CameraFromWorld(const glm::mat4& world, float fovY, float nearPlane, float aspect);

// One frame of editor navigation (FlyCamera::Navigate). The caller maps the devices; values are
// deltas of this frame except move / turn (held keys, -1..1 each).
struct CameraNavigation {
    enum class Drag : std::uint8_t { None, Look, Pan, Orbit };
    Drag      drag = Drag::None;
    glm::vec2 mouse{0.0f};         // pixels moved while dragging (x right, y down)
    float     wheel = 0.0f;        // notches: dolly along the view (while looking: the move speed)
    glm::vec3 move{0.0f};          // x right, y up (world), z forward
    glm::vec2 turn{0.0f};          // keyboard look: x right, y up
    bool      fast = false;        // moves four times as fast
    glm::vec3 pivot{0.0f};         // orbit center; its distance scales the pan
    float     viewportHeight = 0;  // pixels, for the pan (0: 1080)
};

// Free-fly camera. Update: hold RMB to look, WASD/QE to move, Shift = fast, scroll = speed.
// Navigate: the editor's controls (keyboard without a button, pan, orbit, dolly).
class FlyCamera {
public:
    glm::vec3 position{0.0f, 1.0f, 3.0f};
    float     yaw         = 0.0f; // radians, 0 = looking down -Z
    float     pitch       = 0.0f;
    float     fovY        = glm::radians(60.0f);
    float     nearPlane   = 0.05f;
    float     moveSpeed   = 3.0f;  // m/s
    float     sensitivity = 0.0025f;

    void Update(Input& input, const Window& window, float dt);
    void Navigate(const CameraNavigation& nav, float dt);
    // Hides the cursor and reports raw motion (a look / pan / orbit drag), or shows it again.
    void SetCaptured(Input& input, const Window& window, bool captured);
    void LookAt(const glm::vec3& target);

    [[nodiscard]] glm::vec3  Forward() const;
    [[nodiscard]] CameraData GetData(float aspect) const;
    [[nodiscard]] bool       IsCaptured() const { return m_Captured; } // mouse drag active (cursor hidden)

private:
    bool m_Captured = false;
};

} // namespace Engine
