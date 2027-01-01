#include "Editor/RotateGizmo.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

namespace Engine {

namespace {

constexpr float kFacing = 0.35f; // |axis . view direction| from which the pointer is followed around the center

glm::vec3 AxisOf(const glm::mat4& matrix, int axis, bool local)
{
    glm::vec3 unit(0.0f);
    unit[axis] = 1.0f;
    if (!local)
        return unit;
    const glm::vec3 own    = matrix[axis];
    const float     length = glm::length(own);
    return std::isfinite(length) && length > 1e-12f ? own / length : unit;
}

// Two directions in the plane of a ring; u, v and the axis are right-handed.
std::pair<glm::vec3, glm::vec3> PlaneOf(const glm::vec3& axis)
{
    const glm::vec3 other = std::abs(axis.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 u     = glm::normalize(glm::cross(other, axis));
    return {u, glm::cross(axis, u)};
}

float DistanceToSegment(glm::vec2 p, glm::vec2 a, glm::vec2 b)
{
    const glm::vec2 ab     = b - a;
    const float     length = glm::dot(ab, ab);
    const float     t      = length > 0.0f ? std::clamp(glm::dot(p - a, ab) / length, 0.0f, 1.0f) : 0.0f;
    return glm::distance(p, a + ab * t);
}

} // namespace

void RotateGizmo::Begin(int frame)
{
    if (!m_Updated || frame != m_Frame + 1)
        *this = {};
    m_Frame   = frame;
    m_Updated = false;
}

RotateGizmo::Ring RotateGizmo::RingAt(glm::vec2 position) const
{
    Ring  best    = Ring::None;
    float nearest = kReach * m_Scale;
    for (int r = 0; r < kRings; ++r) {
        const Shape& shape = m_Shapes[static_cast<std::size_t>(r)];
        for (std::size_t i = 0; shape.shown && i + 1 < kPoints; ++i) {
            if (!shape.front[i] || !shape.front[i + 1])
                continue;
            if (const float d = DistanceToSegment(position, shape.points[i], shape.points[i + 1]); d < nearest) {
                nearest = d;
                best    = static_cast<Ring>(r);
            }
        }
    }
    return best;
}

bool RotateGizmo::Update(const glm::mat4& view, const glm::mat4& projection, const glm::vec4& rect, float scale, bool local,
                         const Pointer& pointer, glm::mat4& matrix)
{
    const glm::vec3 pivot    = Active() ? glm::vec3(m_Start[3]) : glm::vec3(matrix[3]);
    const glm::mat4 viewProj = projection * view;
    const auto      project  = [&](const glm::vec3& p) -> std::optional<glm::vec2> {
        const glm::vec4 clip = viewProj * glm::vec4(p, 1.0f);
        if (!(clip.w > 1e-5f))
            return std::nullopt;
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        return glm::vec2(rect.x + (ndc.x * 0.5f + 0.5f) * rect.z, rect.y + (0.5f - ndc.y * 0.5f) * rect.w);
    };
    const std::optional<glm::vec2> center = project(pivot);
    if (!center || !std::isfinite(center->x) || !std::isfinite(center->y) || rect.z < 1.0f || rect.w < 1.0f) {
        const int frame = m_Frame;
        *this           = {}; // behind the camera
        m_Frame         = frame;
        return false;
    }
    m_Updated = true;
    m_Center  = *center;
    m_Scale   = scale;

    const bool      parallel  = projection[2][3] == 0.0f;
    const glm::mat4 world     = glm::inverse(view);
    const glm::vec3 back      = glm::normalize(glm::vec3(world[2]));
    const glm::vec3 toViewer  = parallel ? back : glm::normalize(glm::vec3(world[3]) - pivot);
    const float     depth     = (viewProj * glm::vec4(pivot, 1.0f)).w;
    const float     pixels    = std::clamp(0.16f * std::min(rect.z, rect.w), 70.0f * scale, 120.0f * scale);
    const float     radius    = pixels * depth * 2.0f / (std::abs(projection[1][1]) * rect.w); // the same size at every distance
    const auto      axisOf    = [&](int ring) { return ring < 3 ? AxisOf(matrix, ring, local) : toViewer; };

    for (int r = 0; r < kRings; ++r) {
        Shape&          shape = m_Shapes[static_cast<std::size_t>(r)];
        const glm::vec3 axis  = Active() && static_cast<int>(m_Active) == r ? m_Axis : axisOf(r);
        const auto [u, v]     = PlaneOf(axis);
        const float size      = r < 3 ? radius : 1.25f * radius;
        shape.shown           = true;
        for (std::size_t i = 0; i < kPoints; ++i) {
            const float     a      = glm::two_pi<float>() * static_cast<float>(i % (kPoints - 1)) / static_cast<float>(kPoints - 1);
            const glm::vec3 offset = u * std::cos(a) + v * std::sin(a);
            const auto      point  = project(pivot + offset * size);
            shape.points[i]        = point.value_or(*center);
            shape.front[i]         = point && glm::dot(offset, toViewer) >= -0.05f;
        }
    }

    // Where the pointer's ray meets the plane of the ring, as an angle.
    const auto angleAt = [&](glm::vec2 position) -> std::optional<float> {
        const glm::vec2 ndc((position.x - rect.x) / rect.z * 2.0f - 1.0f, 1.0f - (position.y - rect.y) / rect.w * 2.0f);
        const glm::vec2 slope(ndc.x / projection[0][0], ndc.y / projection[1][1]);
        const glm::vec3 origin    = parallel ? glm::vec3(world * glm::vec4(slope, 0.0f, 1.0f)) : glm::vec3(world[3]);
        const glm::vec3 direction = parallel ? -back : glm::mat3(world) * glm::vec3(slope, -1.0f);
        const float     t         = glm::dot(pivot - origin, m_Axis) / glm::dot(direction, m_Axis);
        if (!std::isfinite(t) || (!parallel && t <= 0.0f))
            return std::nullopt;
        const glm::vec3 hit = origin + direction * t - pivot;
        const auto [u, v]   = PlaneOf(m_Axis);
        return std::atan2(glm::dot(hit, v), glm::dot(hit, u));
    };

    m_Hovered = Active() ? m_Active : pointer.usable ? RingAt(pointer.position) : Ring::None;
    if (!Active() && pointer.pressed && m_Hovered != Ring::None) {
        m_Active    = m_Hovered;
        m_Start     = matrix;
        m_Axis      = axisOf(static_cast<int>(m_Active));
        m_Grab      = pointer.position;
        m_Angle     = 0.0f;
        m_Circular  = std::abs(glm::dot(m_Axis, toViewer)) > kFacing;
        m_LastAngle = angleAt(pointer.position).value_or(0.0f);
        return false;
    }
    if (!Active())
        return false;

    const float before = m_Angle;
    if (!(std::max(std::abs(pointer.position.x), std::abs(pointer.position.y)) < 1e6f)) {
        // The pointer left the window (ImGui: -FLT_MAX): the object stays as it is.
    } else if (m_Circular) {
        if (const std::optional<float> angle = angleAt(pointer.position)) {
            m_Angle += std::remainder(*angle - m_LastAngle, glm::two_pi<float>());
            m_LastAngle = *angle;
        }
    } else {
        // Along the ring where it is nearest to the viewer, as if a wheel were rolled.
        const glm::vec3 front = glm::normalize(toViewer - m_Axis * glm::dot(toViewer, m_Axis));
        const glm::vec3 along = glm::cross(m_Axis, front) * (0.1f * radius);
        const auto      a = project(pivot + front * radius - along), b = project(pivot + front * radius + along);
        if (const glm::vec2 perRadian = a && b ? (*b - *a) / 0.2f : glm::vec2(0.0f); glm::dot(perRadian, perRadian) > 1.0f)
            m_Angle = glm::dot(pointer.position - m_Grab, perRadian) / glm::dot(perRadian, perRadian);
    }
    if (!std::isfinite(m_Angle))
        m_Angle = before;
    matrix = glm::translate(glm::mat4(1.0f), pivot) * glm::rotate(glm::mat4(1.0f), m_Angle, m_Axis) *
             glm::translate(glm::mat4(1.0f), -pivot) * m_Start;
    if (!pointer.down)
        m_Active = Ring::None;
    return m_Angle != before;
}

void RotateGizmo::Draw(ImDrawList& list) const
{
    static constexpr ImU32 kColors[kRings] = {IM_COL32(235, 70, 70, 255), IM_COL32(110, 200, 70, 255), IM_COL32(70, 130, 245, 255),
                                              IM_COL32(215, 215, 215, 255)};
    constexpr ImU32 kTaken = IM_COL32(255, 200, 40, 255);
    const auto      point  = [](glm::vec2 p) { return ImVec2(p.x, p.y); };
    for (int r = kRings - 1; r >= 0; --r) {
        const Shape& shape = m_Shapes[static_cast<std::size_t>(r)];
        const bool   taken = static_cast<int>(m_Hovered) == r;
        if (!shape.shown || (Active() && !taken))
            continue;
        const ImU32 color = taken ? kTaken : kColors[r];
        const float width = (taken ? 5.0f : r < 3 ? 3.0f : 1.5f) * m_Scale;
        for (std::size_t i = 0; i + 1 < kPoints;) { // runs of one side
            const bool front = shape.front[i] && shape.front[i + 1];
            list.PathLineTo(point(shape.points[i]));
            while (i + 1 < kPoints && (shape.front[i] && shape.front[i + 1]) == front)
                list.PathLineTo(point(shape.points[++i]));
            if (front)
                list.PathStroke(color, width);
            else
                list.PathStroke((color & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 60), m_Scale);
        }
    }
    if (Active()) {
        const std::string text = std::format("{:.1f}\u00b0", glm::degrees(m_Angle));
        const glm::vec2   at   = m_Center + glm::vec2(14.0f, 14.0f) * m_Scale;
        list.AddText(ImVec2(at.x + 1.0f, at.y + 1.0f), IM_COL32(0, 0, 0, 220), text.c_str());
        list.AddText(point(at), IM_COL32_WHITE, text.c_str());
    }
}

} // namespace Engine
