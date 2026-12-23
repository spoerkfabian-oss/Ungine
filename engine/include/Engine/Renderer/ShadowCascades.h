#pragma once
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Frustum.h"

#include "engine_shared.h" // shader constants (engine/shaders/include)

#include <glm/glm.hpp>

#include <array>
#include <cstdint>

namespace Engine {

inline constexpr std::uint32_t kMaxCascades = ENGINE_MAX_CASCADES; // frame.glsl

struct ShadowSettings {
    bool          enabled       = true;
    std::uint32_t cascadeCount  = 4;     // 1..kMaxCascades
    std::uint32_t resolution    = 2048;  // per cascade (square, see ShadowMapResolution); changing it recreates the map
    float         maxDistance   = 60.0f; // view distance covered by the last cascade (world units)
    float         splitLambda   = 0.8f;  // 0 = uniform, 1 = logarithmic split distribution
    float         depthBias     = 1.0f;  // rasterizer constant bias, in depth units
    float         slopeBias     = 2.0f;  // rasterizer slope-scaled bias
    float         normalBias    = 1.5f;  // receiver offset along its normal, in shadow texels
    float         filterRadius  = 1.5f;  // PCF radius, in shadow texels
    float         cascadeBlend  = 0.1f;  // fraction of each cascade cross-faded into the next
    bool          debugCascades = false; // tint surfaces by cascade
    float         sunAngle      = 0.0f;  // degrees, angular diameter of the sun (real: 0.53); > 0 = PCSS
    float         maxSoftness   = 12.0f; // PCSS: largest filter radius, in shadow texels
    // Keep the far cascades across frames (CascadeCache): they cover a margin around their slice and
    // are drawn again when the camera leaves it, or every few frames while something in them changes.
    bool          cacheFar      = true;

    bool operator==(const ShadowSettings&) const = default;
};

// The cascade size actually used: 16..4096 (4096 is the smallest maxImageDimension2D Vulkan
// guarantees). Scene files are not trusted to stay in that range.
[[nodiscard]] inline std::uint32_t ShadowMapResolution(const ShadowSettings& s)
{
    return s.resolution < 16u ? 16u : s.resolution > 4096u ? 4096u : s.resolution;
}

struct Cascade {
    glm::mat4 viewProj{1.0f};     // world -> light clip space (reverse-Z orthographic)
    float     splitFar       = 0; // view-space distance where the cascade ends
    float     texelWorldSize = 0; // world units per shadow texel
    float     depthRange     = 0; // world units covered by the depth range (PCSS blocker distances)
    glm::vec3 sliceCenter{0.0f};  // world bounding sphere of the camera frustum slice
    float     sliceRadius    = 0;
};

// Cached cascades: the far half of them (never the first), drawn this much larger than their slice.
inline constexpr float kCachedCascadeMargin = 1.125f;
[[nodiscard]] constexpr bool IsCachedCascade(const ShadowSettings& s, std::uint32_t cascade, std::uint32_t count)
{
    return s.cacheFar && cascade > 0 && cascade >= count / 2;
}

// Practical split scheme (GPU Gems 3, ch. 10): per split i, lambda * logarithmic + (1 - lambda) * uniform.
// Returns the far distance of each cascade; entries past `count` are unused.
[[nodiscard]] std::array<float, kMaxCascades> ComputeCascadeSplits(float nearPlane, float farPlane,
                                                                  std::uint32_t count, float lambda);

// Reverse-Z orthographic projection for Vulkan: view-space depth -near -> 1, -far -> 0.
[[nodiscard]] glm::mat4 OrthoReverseZ(float left, float right, float bottom, float top, float zNear, float zFar);

// Stable cascades: each covers the bounding sphere of its view-frustum slice (size independent of
// camera rotation) and is snapped to whole shadow texels in light space (no shimmering on camera
// movement). `lightDirection` is the direction the light travels.
[[nodiscard]] std::array<Cascade, kMaxCascades> ComputeCascades(const CameraData& camera,
                                                                const glm::vec3& lightDirection,
                                                                const ShadowSettings& settings);

// Whether the shadows in a cascade can change with the content of a world box: it overlaps the map or
// lies between it and the light. Boxes that are not finite affect everything.
[[nodiscard]] bool CascadeAffected(const Cascade& cascade, const Aabb& box);

// Which cascades to draw this frame (see ShadowSettings::cacheFar). Per frame: MarkChanged for
// everything that moved, then Update. The near cascades are drawn every frame.
class CascadeCache {
public:
    static constexpr std::uint32_t kRefreshFrames = 32; // redrawn at least this often (streamed textures, LODs)

    void Invalidate() { m_Entries = {}; } // the maps' contents are gone
    void MarkChanged(const Aabb& box);    // a caster changed there (old and new bounds)
    void MarkAllChanged();
    // Returns the cascades to draw (bit c); the others are replaced by what their map holds.
    [[nodiscard]] std::uint32_t Update(std::array<Cascade, kMaxCascades>& cascades, std::uint32_t count,
                                       const glm::vec3& lightDirection, const ShadowSettings& settings);

    // Frames between two redraws of a cascade with changing content: 2, then 4.
    [[nodiscard]] static constexpr std::uint32_t Interval(std::uint32_t cascade, std::uint32_t count)
    {
        const std::uint32_t first = count / 2 > 0 ? count / 2 : 1u;
        return cascade > first ? 4u : 2u;
    }

private:
    struct Entry {
        Cascade       cascade;
        glm::vec3     lightDirection{0.0f};
        std::uint32_t age     = 0; // frames since it was drawn
        bool          valid   = false;
        bool          changed = false;
    };
    std::array<Entry, kMaxCascades> m_Entries{};
    ShadowSettings                  m_Settings;
    std::uint32_t                   m_Count = 0;
};

} // namespace Engine
