#include "Engine/Renderer/RenderQuality.h"
#include "Engine/Renderer/SceneRenderer.h"

#include <algorithm>
#include <cmath>

namespace Engine {

float RenderScaleController::Update(const DynamicResolutionSettings& settings, float maxScale, double gpuMilliseconds)
{
    maxScale = std::isfinite(maxScale) ? std::clamp(maxScale, 0.5f, 1.0f) : 1.0f;
    if (!settings.enabled || !(settings.targetFps > 0.0f)) {
        Reset();
        return maxScale;
    }
    const float minScale = std::isfinite(settings.minScale) ? std::clamp(settings.minScale, 0.5f, maxScale) : 0.5f;
    if (m_Scale == 0.0f)
        m_Scale = maxScale;
    m_Scale = std::clamp(m_Scale, minScale, maxScale);
    m_NoRaise -= m_NoRaise > 0 ? 1u : 0u;
    if (m_Settle > 0) {
        --m_Settle;
        return m_Scale;
    }
    if (!(gpuMilliseconds > 0.0) || !std::isfinite(gpuMilliseconds))
        return m_Scale;
    m_Sum += gpuMilliseconds;
    if (++m_Samples < kAverageFrames)
        return m_Scale;
    const double average = m_Sum / m_Samples;
    m_Sum                = 0.0;
    m_Samples            = 0;

    // 8 % headroom: a GPU that needs the whole interval misses every other one.
    const double budget = 0.92 * 1000.0 / static_cast<double>(settings.targetFps);
    float        next   = m_Scale;
    if (average > budget) {
        // Time ~ pixels = scale^2 at best (shadow maps do not shrink): at least one step down.
        const float wanted = m_Scale * static_cast<float>(std::sqrt(budget / average));
        next               = std::min(std::floor(wanted / kStep + 1.0e-3f) * kStep, m_Scale - kStep);
        if (m_Raised) // the last step up was one too many
            m_NoRaise = kRetryFrames;
    } else if (m_NoRaise == 0 && m_Scale < maxScale) {
        const float  up        = m_Scale + kStep;
        const double predicted = average * static_cast<double>((up * up) / (m_Scale * m_Scale));
        if (predicted < 0.95 * budget)
            next = up;
    }
    next = std::clamp(next, minScale, maxScale);
    if (std::abs(next - m_Scale) > 1.0e-4f) {
        m_Raised = next > m_Scale;
        m_Scale  = next;
        m_Settle = kSettleFrames;
    }
    return m_Scale;
}

namespace {
constexpr std::array<const char*, kGraphicsTopicCount> kTopicNames{"shadows", "ambientOcclusion", "reflections", "fog", "antiAliasing", "meshDetail", "bouncedLight"};
constexpr std::array<const char*, 5>                   kLevelNames{"auto", "off", "low", "medium", "high"};
} // namespace

const char* ToString(GraphicsTopic topic)
{
    const auto i = static_cast<std::size_t>(topic);
    return i < kTopicNames.size() ? kTopicNames[i] : "?";
}

const char* ToString(DetailLevel level)
{
    const auto i = static_cast<std::size_t>(level);
    return i < kLevelNames.size() ? kLevelNames[i] : "?";
}

std::optional<GraphicsTopic> GraphicsTopicFromString(std::string_view text)
{
    for (std::size_t i = 0; i < kTopicNames.size(); ++i)
        if (text == kTopicNames[i])
            return static_cast<GraphicsTopic>(i);
    return std::nullopt;
}

std::optional<DetailLevel> DetailLevelFromString(std::string_view text)
{
    for (std::size_t i = 0; i < kLevelNames.size(); ++i)
        if (text == kLevelNames[i])
            return static_cast<DetailLevel>(i);
    return std::nullopt;
}

bool HasLevel(GraphicsTopic topic, DetailLevel level)
{
    switch (topic) {
    case GraphicsTopic::Fog:
    case GraphicsTopic::AntiAliasing: return level == DetailLevel::Auto || level == DetailLevel::Off || level == DetailLevel::High;
    case GraphicsTopic::MeshDetail: return level != DetailLevel::Off;
    default: return true;
    }
}

DetailLevel Sanitized(GraphicsTopic topic, DetailLevel level)
{
    if (level > DetailLevel::High)
        return DetailLevel::Auto;
    if (HasLevel(topic, level))
        return level;
    return level == DetailLevel::Off ? DetailLevel::Low : DetailLevel::High; // mesh detail : on / off topics
}

DetailLevel LevelOf(GraphicsTopic topic, GraphicsQuality quality)
{
    if (quality == GraphicsQuality::High)
        return DetailLevel::High;
    if (quality == GraphicsQuality::Medium)
        return Sanitized(topic, DetailLevel::Medium);
    switch (topic) {
    case GraphicsTopic::AmbientOcclusion:
    case GraphicsTopic::Reflections:
    case GraphicsTopic::Fog: return DetailLevel::Off;
    default: return Sanitized(topic, DetailLevel::Low);
    }
}

void LimitQuality(SceneFeatures& f, GraphicsQuality quality, const GraphicsDetails& details)
{
    const auto level = [&](GraphicsTopic topic) {
        const DetailLevel chosen = Sanitized(topic, details[topic]);
        return chosen == DetailLevel::Auto ? LevelOf(topic, quality) : chosen;
    };
    if (const DetailLevel l = level(GraphicsTopic::Shadows); l == DetailLevel::Off) {
        f.shadows.enabled = f.localShadows.enabled = false;
    } else if (l != DetailLevel::High) {
        const bool low       = l == DetailLevel::Low;
        f.shadows.resolution = std::min(f.shadows.resolution, low ? 1024u : 2048u);
        if (low)
            f.shadows.sunAngle = 0.0f; // fixed PCF instead of PCSS
        f.localShadows.atlasSize   = std::min(f.localShadows.atlasSize, low ? 1024u : 2048u);
        f.localShadows.maxTileSize = std::min(f.localShadows.maxTileSize, low ? 256u : 512u);
        f.localShadows.minTileSize = std::min(f.localShadows.minTileSize, f.localShadows.maxTileSize);
        f.localShadows.maxLights   = std::min(f.localShadows.maxLights, low ? 2u : 4u);
    }
    if (const DetailLevel l = level(GraphicsTopic::AmbientOcclusion); l == DetailLevel::Off) {
        f.ao.enabled = false;
    } else if (l != DetailLevel::High) {
        f.ao.stepsPerSide = std::min(f.ao.stepsPerSide, l == DetailLevel::Low ? 2u : 3u);
        f.ao.sliceCount   = std::min(f.ao.sliceCount, l == DetailLevel::Low ? 1u : 2u);
    }
    if (const DetailLevel l = level(GraphicsTopic::Reflections); l == DetailLevel::Off)
        f.ssr.enabled = false;
    else if (l != DetailLevel::High)
        f.ssr.maxSteps = std::min(f.ssr.maxSteps, l == DetailLevel::Low ? 16u : 32u);
    if (level(GraphicsTopic::Fog) == DetailLevel::Off)
        f.fog.volumetric = false; // the analytic height fog stays
    if (level(GraphicsTopic::AntiAliasing) == DetailLevel::Off)
        f.taa.enabled = false;
    if (const DetailLevel l = level(GraphicsTopic::MeshDetail); l != DetailLevel::High)
        f.culling.lodPixelError = std::max(f.culling.lodPixelError, l == DetailLevel::Low ? 2.0f : 1.5f);
    if (const DetailLevel l = level(GraphicsTopic::BouncedLight); l == DetailLevel::Off)
        f.gi.method = GiMethod::Off;
    else if (l != DetailLevel::High) { // computed beforehand costs next to nothing: it stays
        f.gi.probesPerFrame = std::max(f.gi.probesPerFrame / (l == DetailLevel::Low ? 4u : 2u), 16u);
        f.gi.spacing        = std::isfinite(f.gi.spacing) ? f.gi.spacing * (l == DetailLevel::Low ? 1.5f : 1.0f) : f.gi.spacing;
    }
    if (quality == GraphicsQuality::Low)
        f.taa.renderScale = std::min(f.taa.renderScale, 0.75f);
}

} // namespace Engine
