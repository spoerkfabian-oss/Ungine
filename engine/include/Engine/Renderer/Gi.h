#pragma once
// Bounced light: light that walls, floors and the sky throw back. A grid of probes stores what arrives
// from every side; surfaces read the eight probes around them. Three ways to fill it.
#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

enum class GiMethod : std::uint8_t {
    Off,        // the sky's light only, everywhere the same
    Live,       // traced every frame through the engine's own ray tree: every graphics card
    RayTracing, // the same with the graphics card's ray tracing: full detail, more rays (else like Live)
    Baked,      // computed beforehand in the editor, stored next to the scene
    Count
};
[[nodiscard]] const char*             ToString(GiMethod method); // names in scene files
[[nodiscard]] std::optional<GiMethod> GiMethodFromString(std::string_view text);

struct GiSettings {
    GiMethod      method          = GiMethod::Off;
    float         intensity       = 1.0f;
    float         spacing         = 2.0f;  // meters between probes: smaller = finer, more work
    float         distance        = 24.0f; // live: meters covered around the camera
    std::uint32_t probesPerFrame  = 512;   // live: updates per frame (64 rays each): more = reacts faster

    bool operator==(const GiSettings&) const = default;
};
// Finite and inside the ranges the renderer and the editor use.
[[nodiscard]] GiSettings Sanitized(const GiSettings& settings);

// What runs (diagnostics).
struct GiStats {
    GiMethod      method    = GiMethod::Off; // without hardware rays or baked data not the chosen one
    std::uint32_t probes    = 0;
    std::uint32_t updated   = 0; // probes that got rays this frame
    std::uint32_t instances = 0; // in the scene for the rays
    std::uint32_t triangles = 0;
    std::uint32_t pending   = 0; // meshes being prepared
};

// What a bake computed. Probes in x, y, z order.
struct GiBakedProbe {
    std::array<std::uint16_t, 12> light{}; // half floats: mean radiance rgb, then radiance * direction x, y, z (rgb each)
    std::array<std::uint8_t, 128> distances{}; // per texel: mean distance and deviation, unorm8 of `longest`
    std::uint32_t                 valid = 0; // 0: inside a wall
};
static_assert(sizeof(GiBakedProbe) == 156);

struct BakedGi {
    glm::vec3                 origin{0.0f};
    float                     spacing = 1.0f;
    glm::uvec3                dims{0u};
    float                     longest = 1.0f; // distance a stored 255 stands for
    std::vector<GiBakedProbe> probes;
};
inline constexpr std::uint32_t kMaxBakedGiProbes = 65536;

// "Levels/Main.scene.json" -> "Levels/Main.ugi".
[[nodiscard]] std::filesystem::path  GiFileFor(const std::filesystem::path& scene);
[[nodiscard]] std::vector<std::byte> EncodeBakedGi(const BakedGi& baked);
[[nodiscard]] std::optional<BakedGi> DecodeBakedGi(std::span<const std::byte> bytes, std::string* error = nullptr);
bool                                 SaveBakedGi(const std::filesystem::path& file, const BakedGi& baked, std::string* error = nullptr);
// Through the VFS. Null without a file or when it is damaged (then `error` says why).
[[nodiscard]] std::shared_ptr<const BakedGi> LoadBakedGi(const std::filesystem::path& file, std::string* error = nullptr);

// Grid of a bake: covers the box, `spacing` grows until it fits into kMaxBakedGiProbes.
struct GiGrid {
    glm::vec3  origin{0.0f};
    float      spacing = 1.0f;
    glm::uvec3 dims{0u};
};
[[nodiscard]] GiGrid GiBakeGrid(const glm::vec3& boundsMin, const glm::vec3& boundsMax, float spacing);

} // namespace Engine
