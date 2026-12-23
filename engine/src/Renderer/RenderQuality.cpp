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

void LimitQuality(SceneFeatures& f, GraphicsQuality quality)
{
    if (quality == GraphicsQuality::High)
        return;
    const bool low = quality == GraphicsQuality::Low;
    f.shadows.resolution = std::min(f.shadows.resolution, low ? 1024u : 2048u);
    if (low)
        f.shadows.sunAngle = 0.0f; // fixed PCF instead of PCSS
    f.localShadows.atlasSize   = std::min(f.localShadows.atlasSize, low ? 1024u : 2048u);
    f.localShadows.maxTileSize = std::min(f.localShadows.maxTileSize, low ? 256u : 512u);
    f.localShadows.minTileSize = std::min(f.localShadows.minTileSize, f.localShadows.maxTileSize);
    f.localShadows.maxLights   = std::min(f.localShadows.maxLights, low ? 2u : 4u);
    f.ao.stepsPerSide          = std::min(f.ao.stepsPerSide, 3u);
    f.ao.sliceCount            = std::min(f.ao.sliceCount, 2u);
    f.ssr.maxSteps             = std::min(f.ssr.maxSteps, 32u);
    f.culling.lodPixelError    = std::max(f.culling.lodPixelError, low ? 2.0f : 1.5f);
    if (low) {
        f.ao.enabled      = false;
        f.ssr.enabled     = false;
        f.fog.volumetric  = false; // the analytic height fog stays
        f.taa.renderScale = std::min(f.taa.renderScale, 0.75f);
    }
}

} // namespace Engine
