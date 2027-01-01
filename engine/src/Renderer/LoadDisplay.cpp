#include "Engine/Renderer/LoadDisplay.h"

#include "Engine/Core/LoadMonitor.h"
#include "Engine/Renderer/TextOverlay.h"

#include <algorithm>
#include <format>

namespace Engine {

void AddLoadDisplay(const LoadMonitor& load, TextOverlay& overlay, std::string_view graphicsCard, VkExtent2D screen, float scale)
{
    constexpr std::size_t kBars = 120;  // frames on the curve
    constexpr double      kMean = 1.0;  // s the numbers are averaged over
    const auto&           all   = load.Frames();
    float                 frame = 0.0f, cpu = 0.0f, gpu = 0.0f, longest = 0.0f;
    std::size_t           count = 0, gpuCount = 0;
    for (std::size_t i = all.size(); i-- > 0 && all.back().seconds - all[i].seconds <= 5.0;) {
        longest = std::max(longest, all[i].frameMs);
        if (all.back().seconds - all[i].seconds > kMean)
            continue;
        frame += all[i].frameMs;
        cpu += all[i].cpuMs;
        ++count;
        if (all[i].gpuMs >= 0.0f) {
            gpu += all[i].gpuMs;
            ++gpuCount;
        }
    }
    const float n = static_cast<float>(std::max<std::size_t>(count, 1));
    std::string names = "Measuring...", values;
    if (count > 0) {
        names  = "Frame rate\nProcessor\nGraphics card\nLongest of 5 s\nMemory";
        values = std::format("{:.0f} FPS, {:.1f} ms\n{:.1f} ms, {:.0f} %\n{}\n{:.1f} ms\n{} MB", frame > 0.0f ? 1000.0f * n / frame : 0.0f, frame / n,
                             cpu / n, all.back().cpuPercent,
                             gpuCount > 0 ? std::format("{:.1f} ms", gpu / static_cast<float>(gpuCount)) : std::string("-"), longest,
                             all.back().memory / 1048576u);
    }
    const float     size = 1.5f * scale, pad = 8.0f * scale, curve = 40.0f * scale;
    const glm::vec2 first = TextOverlay::Measure(names, size), second = TextOverlay::Measure(values, size), card = TextOverlay::Measure(graphicsCard, size);
    const float     column = first.x + 2.0f * pad, width = std::max({column + second.x, card.x, 180.0f * scale});
    const glm::vec2 box(width + 2.0f * pad, first.y + card.y + curve + 4.0f * pad);
    const glm::vec2 at(std::max(static_cast<float>(screen.width) - box.x - pad, 0.0f), pad);
    const glm::vec4 ink(0.94f, 0.94f, 0.94f, 1.0f);
    overlay.AddRect(at, box, {0.05f, 0.05f, 0.05f, 0.75f});
    overlay.Add(names, at + pad, ink, size);
    if (!values.empty())
        overlay.Add(values, at + pad + glm::vec2(column, 0.0f), ink, size);
    overlay.Add(graphicsCard, at + pad + glm::vec2(0.0f, first.y + pad), ink, size);

    // One bar per frame, full height: 33 ms. The line is 60 FPS.
    const float floor = at.y + box.y - pad, left = at.x + pad, bar = width / static_cast<float>(kBars);
    for (std::size_t i = 0; i < std::min(kBars, all.size()); ++i) {
        const float ms     = all[all.size() - 1 - i].frameMs;
        const float height = std::max(std::min(ms / 33.3f, 1.0f) * curve, 1.0f);
        const bool  slow   = ms > 1.5f * frame / n;
        overlay.AddRect({left + static_cast<float>(kBars - 1 - i) * bar, floor - height}, {bar, height},
                        slow ? glm::vec4(0.91f, 0.4f, 0.14f, 1.0f) : glm::vec4(0.2f, 0.55f, 0.93f, 0.9f));
    }
    overlay.AddRect({left, floor - 0.5f * curve}, {width, std::max(scale, 1.0f)}, {0.61f, 0.61f, 0.61f, 0.8f});
}

} // namespace Engine
