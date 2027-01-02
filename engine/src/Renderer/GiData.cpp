#include "Engine/Core/BinaryReader.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Renderer/Gi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <format>

namespace Engine {

namespace {
constexpr std::array<const char*, static_cast<std::size_t>(GiMethod::Count)> kMethodNames{"off", "live", "rayTracing", "baked"};
constexpr std::uint32_t kMagic   = 0x30494755u; // "UGI0"
constexpr std::uint32_t kVersion = 1;
} // namespace

const char* ToString(GiMethod method)
{
    const auto i = static_cast<std::size_t>(method);
    return i < kMethodNames.size() ? kMethodNames[i] : "?";
}

std::optional<GiMethod> GiMethodFromString(std::string_view text)
{
    for (std::size_t i = 0; i < kMethodNames.size(); ++i)
        if (text == kMethodNames[i])
            return static_cast<GiMethod>(i);
    return std::nullopt;
}

GiSettings Sanitized(const GiSettings& settings)
{
    const GiSettings standard;
    GiSettings       s      = settings;
    const auto       finite = [](float v, float fallback, float lo, float hi) { return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; };
    if (s.method >= GiMethod::Count)
        s.method = GiMethod::Off;
    s.intensity      = finite(s.intensity, standard.intensity, 0.0f, 10.0f);
    s.spacing        = finite(s.spacing, standard.spacing, 0.25f, 32.0f);
    s.distance       = finite(s.distance, standard.distance, 2.0f, 500.0f);
    s.probesPerFrame = std::clamp(s.probesPerFrame, 16u, 8192u);
    return s;
}

std::filesystem::path GiFileFor(const std::filesystem::path& scene)
{
    std::string name = PathToUtf8(scene.filename());
    for (const std::string_view suffix : {".json", ".scene", ".uscene"})
        if (name.size() > suffix.size() && name.ends_with(suffix))
            name.resize(name.size() - suffix.size());
    return scene.parent_path() / PathFromUtf8(name + ".ugi");
}

std::vector<std::byte> EncodeBakedGi(const BakedGi& baked)
{
    std::vector<std::byte> out;
    const auto             put = [&](const void* data, std::size_t size) {
        const std::size_t at = out.size();
        out.resize(at + size);
        if (size > 0)
            std::memcpy(out.data() + at, data, size);
    };
    put(&kMagic, 4);
    put(&kVersion, 4);
    put(&baked.origin, sizeof baked.origin);
    put(&baked.spacing, 4);
    put(&baked.dims, sizeof baked.dims);
    put(&baked.longest, 4);
    put(baked.probes.data(), baked.probes.size() * sizeof(GiBakedProbe));
    return out;
}

std::optional<BakedGi> DecodeBakedGi(std::span<const std::byte> bytes, std::string* error)
{
    const auto fail = [&](const char* what) -> std::optional<BakedGi> {
        if (error)
            *error = what;
        return std::nullopt;
    };
    BinaryReader  in(bytes);
    BakedGi       baked;
    std::uint32_t magic = 0, version = 0;
    if (!in.Read(magic) || magic != kMagic)
        return fail("no bounced light file");
    if (!in.Read(version) || version != kVersion)
        return fail("bounced light of another engine version: compute it again");
    if (!in.Read(baked.origin) || !in.Read(baked.spacing) || !in.Read(baked.dims) || !in.Read(baked.longest))
        return fail("the bounced light file is damaged");
    const glm::uvec3 d = baked.dims;
    const auto       good = [](float v) { return std::isfinite(v) && std::abs(v) < 1.0e7f; };
    if (!good(baked.origin.x) || !good(baked.origin.y) || !good(baked.origin.z) || !good(baked.spacing) || baked.spacing < 0.01f ||
        !good(baked.longest) || baked.longest <= 0.0f || std::min({d.x, d.y, d.z}) == 0 || std::max({d.x, d.y, d.z}) > kMaxBakedGiProbes ||
        std::uint64_t{d.x} * d.y > kMaxBakedGiProbes || std::uint64_t{d.x} * d.y * d.z > kMaxBakedGiProbes)
        return fail("the bounced light file is damaged");
    const std::size_t count = std::size_t{d.x} * d.y * d.z;
    if (in.Remaining() != count * sizeof(GiBakedProbe))
        return fail("the bounced light file is damaged");
    std::span<const std::byte> data;
    (void)in.Bytes(count * sizeof(GiBakedProbe), data);
    baked.probes.resize(count);
    std::memcpy(baked.probes.data(), data.data(), data.size());
    for (GiBakedProbe& p : baked.probes)
        for (std::uint16_t& h : p.light)
            if ((h & 0x7C00u) == 0x7C00u) // infinite or no number: would spread over the picture
                p.valid = 0, h = 0;
    return baked;
}

bool SaveBakedGi(const std::filesystem::path& file, const BakedGi& baked, std::string* error)
{
    return WriteFileAtomic(file, std::span<const std::byte>(EncodeBakedGi(baked)), error);
}

std::shared_ptr<const BakedGi> LoadBakedGi(const std::filesystem::path& file, std::string* error)
{
    try {
        if (!Vfs::Exists(file))
            return nullptr;
        const std::optional<std::vector<std::byte>> bytes = Vfs::Read(file);
        if (!bytes) {
            if (error)
                *error = "cannot read the file";
            return nullptr;
        }
        if (std::optional<BakedGi> baked = DecodeBakedGi(*bytes, error))
            return std::make_shared<const BakedGi>(std::move(*baked));
    } catch (const std::exception& e) {
        if (error)
            *error = e.what();
    }
    return nullptr;
}

GiGrid GiBakeGrid(const glm::vec3& boundsMin, const glm::vec3& boundsMax, float spacing)
{
    // Not on the planes of walls and floors, which like to lie on whole numbers.
    constexpr float kBorder = 0.37f;
    GiGrid          grid;
    spacing = std::isfinite(spacing) ? std::max(spacing, 0.25f) : 2.0f;
    const glm::vec3 extent = glm::max(boundsMax - boundsMin, glm::vec3(0.0f));
    if (!std::isfinite(extent.x + extent.y + extent.z) || std::max({extent.x, extent.y, extent.z}) > 1.0e6f)
        return grid;
    for (;;) {
        const glm::vec3 cells = glm::ceil(extent / spacing + 2.0f * kBorder) + 1.0f;
        if (double{cells.x} * double{cells.y} * double{cells.z} <= double{kMaxBakedGiProbes}) {
            grid = {.origin = boundsMin - kBorder * spacing, .spacing = spacing, .dims = glm::uvec3(cells)};
            return grid;
        }
        spacing *= 1.1f;
    }
}

} // namespace Engine
