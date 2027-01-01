#pragma once
#include "Engine/Renderer/Vulkan/VkCommon.h"

#include <string_view>

namespace Engine {

class LoadMonitor;
class TextOverlay;

// The small display in games (F3 in the player): frame rate, processor, graphics card, memory and the longest frame of
// the last seconds, with a curve, in the upper right corner. Queues it; `scale`: pixels per point of the display.
void AddLoadDisplay(const LoadMonitor& load, TextOverlay& overlay, std::string_view graphicsCard, VkExtent2D screen, float scale);

} // namespace Engine
