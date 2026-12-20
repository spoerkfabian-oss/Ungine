#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>

namespace Engine {

// Validation of numbers from files, scripts and the editor (NaN / infinity must never reach the
// simulation or the GPU).

// `value` when it is finite, else `fallback`.
[[nodiscard]] inline float Finite(float value, float fallback) noexcept { return std::isfinite(value) ? value : fallback; }

// Whether every component is finite.
[[nodiscard]] inline bool IsFinite(float v) noexcept { return std::isfinite(v); }
[[nodiscard]] inline bool IsFinite(const glm::vec2& v) noexcept { return std::isfinite(v.x) && std::isfinite(v.y); }
[[nodiscard]] inline bool IsFinite(const glm::vec3& v) noexcept
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
[[nodiscard]] inline bool IsFinite(const glm::vec4& v) noexcept
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
}
[[nodiscard]] inline bool IsFinite(const glm::quat& q) noexcept
{
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

} // namespace Engine
