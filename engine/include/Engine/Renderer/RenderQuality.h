#pragma once
// The user's performance choices on top of the scene's renderer settings: a quality level that only
// lowers them, and a render scale that follows the GPU frame time. Neither is stored in scenes.
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace Engine {

enum class GraphicsQuality : std::uint8_t {
    Low,    // integrated GPUs: small shadow maps, no AO / reflections / volumetric fog, 75 % resolution
    Medium, // cheaper shadows, AO and reflections
    High,   // the scene's settings as they are
};
inline constexpr std::uint32_t kGraphicsQualityCount = 3;

[[nodiscard]] constexpr const char* ToString(GraphicsQuality q)
{
    switch (q) {
    case GraphicsQuality::Low: return "Low";
    case GraphicsQuality::Medium: return "Medium";
    case GraphicsQuality::High: return "High";
    }
    return "?";
}

// Single topics on top of the quality level: Auto follows it, anything else replaces it for this topic - also
// upwards, but never beyond what the scene itself asks for.
enum class DetailLevel : std::uint8_t { Auto, Off, Low, Medium, High };
enum class GraphicsTopic : std::uint8_t {
    Shadows,          // sun and lamps
    AmbientOcclusion, // dark corners
    Reflections,      // screen-space reflections
    Fog,              // volumetric fog and light shafts (Off: plain fog)
    AntiAliasing,     // TAA; Off: also the full resolution
    MeshDetail,       // how early distant models get simpler (no Off)
    BouncedLight,     // Gi.h: how fast and fine it follows; Off: only the sky's even light
};
inline constexpr std::size_t kGraphicsTopicCount = 7;

struct GraphicsDetails {
    std::array<DetailLevel, kGraphicsTopicCount> levels{}; // Auto

    [[nodiscard]] DetailLevel& operator[](GraphicsTopic t) { return levels[static_cast<std::size_t>(t)]; }
    [[nodiscard]] DetailLevel  operator[](GraphicsTopic t) const { return levels[static_cast<std::size_t>(t)]; }
    bool operator==(const GraphicsDetails&) const = default;
};
// Levels that make a difference for a topic; Set / parsing go to the nearest one (`Sanitized`).
[[nodiscard]] bool        HasLevel(GraphicsTopic topic, DetailLevel level);
[[nodiscard]] DetailLevel Sanitized(GraphicsTopic topic, DetailLevel level);
[[nodiscard]] DetailLevel LevelOf(GraphicsTopic topic, GraphicsQuality quality); // what Auto means; never Auto
// Names in files and Blueprints ("shadows", "auto", ...).
[[nodiscard]] const char*                  ToString(GraphicsTopic topic);
[[nodiscard]] const char*                  ToString(DetailLevel level);
[[nodiscard]] std::optional<GraphicsTopic> GraphicsTopicFromString(std::string_view text);
[[nodiscard]] std::optional<DetailLevel>   DetailLevelFromString(std::string_view text);

// Dynamic resolution: the scene renders at a scale (minScale .. TaaSettings::renderScale) that keeps
// the GPU below the frame budget; TAA reconstructs the output size. Needs TAA and GPU timestamps.
struct DynamicResolutionSettings {
    bool  enabled   = false;
    float targetFps = 60.0f;
    float minScale  = 0.5f; // 0.5..1

    bool operator==(const DynamicResolutionSettings&) const = default;
};

// Chooses the scale from measured GPU times. Scales move in steps of kStep and rest between changes:
// every change recreates the scene-sized targets.
class RenderScaleController {
public:
    static constexpr float         kStep          = 0.05f;
    static constexpr std::uint32_t kSettleFrames  = 6;   // after a change: timings of the old scale are still arriving
    static constexpr std::uint32_t kAverageFrames = 12;  // timings per decision
    static constexpr std::uint32_t kRetryFrames   = 600; // no way up again after a step up that did not fit

    // Once per frame with the last measured GPU frame time (<= 0: none). Returns the scale to use,
    // `maxScale` while dynamic resolution is off.
    float Update(const DynamicResolutionSettings& settings, float maxScale, double gpuMilliseconds);
    void  Reset() { *this = {}; }

private:
    float         m_Scale   = 0.0f; // 0: not started
    std::uint32_t m_Settle  = 0;
    std::uint32_t m_Samples = 0;
    std::uint32_t m_NoRaise = 0; // frames without a step up
    bool          m_Raised  = false; // the last change was a step up
    double        m_Sum     = 0.0;
};

} // namespace Engine
