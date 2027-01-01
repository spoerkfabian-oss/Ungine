#pragma once
// What is different between two texts of the same scene (SceneFileText): for people, not for patching.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

struct SceneChange {
    enum class Kind : std::uint8_t { Added, Removed, Changed };
    Kind                     kind = Kind::Changed;
    std::uint64_t            uuid = 0; // 0: the settings of the scene
    std::string              name;
    std::vector<std::string> details; // Changed: "Rigid body, mass: 1 -> 5"; at most kMaxChangeDetails
    std::size_t              more = 0; // details left out
};
inline constexpr std::size_t kMaxChangeDetails = 12;

// Settings first, then the entities in the order of `after`, removed ones last. The editor camera is
// not compared. Throws std::runtime_error if a text is not a scene.
[[nodiscard]] std::vector<SceneChange> CompareScenes(std::string_view before, std::string_view after);

} // namespace Engine
