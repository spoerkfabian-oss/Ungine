#pragma once
// The rings that turn the selection. Made for touchpads: the nearest ring within a wide band is taken, also
// one seen from its edge, and a drag turns it wherever the pointer goes.
#include <array>
#include <cstdint>

#include <glm/glm.hpp>

struct ImDrawList;

namespace Engine {

class RotateGizmo {
public:
    enum class Ring : std::int8_t { None = -1, X, Y, Z, Screen }; // Screen: around the view direction

    struct Pointer {
        glm::vec2 position{0.0f}; // window pixels
        bool      usable  = true; // over the viewport and nothing else
        bool      pressed = false;
        bool      down    = false;
    };

    static constexpr float kReach = 18.0f; // pixels beside a ring that still take it (times the interface scale)

    /// Call once per frame, before RingAt and Update, with a counter of the frames: when the rings were not shown in
    /// the frame before, they are forgotten and a drag ends.
    void Begin(int frame);
    /// One frame. `rect`: x, y, width, height of the viewport. Turns `matrix` about its position while dragging
    /// (`local`: about its own axes) and returns whether it did.
    bool Update(const glm::mat4& view, const glm::mat4& projection, const glm::vec4& rect, float scale, bool local,
                const Pointer& pointer, glm::mat4& matrix);
    void Draw(ImDrawList& list) const;

    /// The ring that a press at this position takes, by what the last Update showed.
    [[nodiscard]] Ring RingAt(glm::vec2 position) const;
    [[nodiscard]] bool Active() const { return m_Active != Ring::None; }
    [[nodiscard]] Ring ActiveRing() const { return m_Active; }

private:
    static constexpr int kRings = 4, kPoints = 65; // closed: the last point is the first

    struct Shape {
        std::array<glm::vec2, kPoints> points{};
        std::array<bool, kPoints>      front{}; // the half facing the viewer: drawn strongly, can be taken
        bool                           shown = false;
    };

    std::array<Shape, kRings> m_Shapes{};
    glm::vec2 m_Center{0.0f};
    float     m_Scale   = 1.0f;
    int       m_Frame   = 0;     // of the last Begin
    bool      m_Updated = false; // since then
    Ring      m_Hovered = Ring::None, m_Active = Ring::None;
    // The drag:
    glm::mat4 m_Start{1.0f};     // matrix when it began
    glm::vec3 m_Axis{0.0f};      // world
    glm::vec2 m_Grab{0.0f};      // pointer when it began
    bool      m_Circular = true; // follows the pointer around the center; else (seen from the edge) along the ring
    float     m_LastAngle = 0.0f; // of the pointer on the ring's plane
    float     m_Angle     = 0.0f; // turned since the start
};

} // namespace Engine
