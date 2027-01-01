#include "Engine/Terrain/TerrainGenerator.h"

#include "Engine/Core/Profiling.h"
#include "Engine/Core/ThreadPool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <numeric>

namespace Engine {

namespace {

// --- Work sharing ---------------------------------------------------------------------------------

// fn(row) for all rows, `batch` at a time. The caller works too and waits only for rows that were taken, never for a
// helper that has not started: safe on a pool thread. Helpers that come too late touch nothing.
template <class F>
void ParallelRows(ThreadPool* jobs, std::uint32_t rows, const F& fn, std::uint32_t batch = 8)
{
    if (!jobs || rows <= batch) {
        for (std::uint32_t row = 0; row < rows; ++row)
            fn(row);
        return;
    }
    struct Shared {
        std::atomic<std::uint32_t> next{0};
        std::uint32_t              done = 0;
        std::exception_ptr         failed;
        std::mutex                 mutex;
        std::condition_variable    finished;
    };
    auto       shared = std::make_shared<Shared>();
    const auto work   = [shared, rows, batch, &fn] {
        for (;;) {
            const std::uint32_t first = shared->next.fetch_add(batch);
            if (first >= rows)
                return;
            const std::uint32_t end = std::min(first + batch, rows);
            std::exception_ptr  failed;
            try {
                for (std::uint32_t row = first; row < end; ++row)
                    fn(row);
            } catch (...) {
                failed = std::current_exception();
            }
            const std::scoped_lock lock(shared->mutex);
            shared->done += end - first;
            if (failed)
                shared->failed = failed;
            if (shared->done == rows)
                shared->finished.notify_all();
        }
    };
    const std::uint32_t helpers = std::min(jobs->ThreadCount(), (rows - 1) / batch);
    for (std::uint32_t i = 0; i < helpers; ++i)
        jobs->Enqueue(work);
    work();
    std::unique_lock lock(shared->mutex);
    shared->finished.wait(lock, [&] { return shared->done == rows; });
    if (shared->failed)
        std::rethrow_exception(shared->failed);
}

// --- Noise ----------------------------------------------------------------------------------------

std::uint32_t Hash(std::int32_t x, std::int32_t y, std::uint32_t seed)
{
    std::uint32_t h = seed * 0x9E3779B1u ^ static_cast<std::uint32_t>(x) * 0x85EBCA77u ^ static_cast<std::uint32_t>(y) * 0xC2B2AE3Du;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    return h ^ (h >> 15);
}

float GradientDot(std::uint32_t hash, float x, float y)
{
    static constexpr float kD = 0.70710678f, kC = 0.92387953f, kS = 0.38268343f;
    static constexpr std::array<std::array<float, 2>, 16> kDirections{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {kD, kD}, {-kD, kD}, {kD, -kD},
                                                                       {-kD, -kD}, {kC, kS}, {-kC, kS}, {kC, -kS}, {-kC, -kS}, {kS, kC},
                                                                       {-kS, kC}, {kS, -kC}, {-kS, -kC}}};
    const auto& d = kDirections[hash >> 28];
    return d[0] * x + d[1] * y;
}

// Cell of a coordinate; far away it stops changing instead of overflowing.
std::int32_t Cell(float value) { return static_cast<std::int32_t>(std::floor(std::clamp(value, -1.0e9f, 1.0e9f))); }

float Perlin(glm::vec2 p, std::uint32_t seed) // about -1..1
{
    const std::int32_t x = Cell(p.x), y = Cell(p.y);
    const float        fx = p.x - static_cast<float>(x), fy = p.y - static_cast<float>(y);
    const auto         fade = [](float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); };
    const float a = GradientDot(Hash(x, y, seed), fx, fy), b = GradientDot(Hash(x + 1, y, seed), fx - 1.0f, fy);
    const float c = GradientDot(Hash(x, y + 1, seed), fx, fy - 1.0f), d = GradientDot(Hash(x + 1, y + 1, seed), fx - 1.0f, fy - 1.0f);
    const float u = fade(fx);
    return std::lerp(std::lerp(a, b, u), std::lerp(c, d, u), fade(fy)) * 1.5f;
}

float Simplex(glm::vec2 p, std::uint32_t seed) // about -1..1
{
    constexpr float    kSkew = 0.36602540f, kUnskew = 0.21132487f;
    const float        s = (p.x + p.y) * kSkew;
    const std::int32_t i = Cell(p.x + s), j = Cell(p.y + s);
    const float        t = (static_cast<float>(i) + static_cast<float>(j)) * kUnskew;
    const glm::vec2    a = p - glm::vec2(static_cast<float>(i) - t, static_cast<float>(j) - t);
    const bool         right = a.x > a.y;
    const glm::vec2    b = a - glm::vec2(right ? 1.0f : 0.0f, right ? 0.0f : 1.0f) + kUnskew;
    const glm::vec2    c = a - 1.0f + 2.0f * kUnskew;
    const auto         corner = [&](glm::vec2 d, std::int32_t x, std::int32_t y) {
        const float falloff = 0.5f - glm::dot(d, d);
        return falloff <= 0.0f ? 0.0f : falloff * falloff * falloff * falloff * GradientDot(Hash(x, y, seed), d.x, d.y);
    };
    return 99.0f * (corner(a, i, j) + corner(b, i + (right ? 1 : 0), j + (right ? 0 : 1)) + corner(c, i + 1, j + 1));
}

float Fractal(const TerrainStep& step, std::uint32_t seed, glm::vec2 p) // 0..1
{
    float sum = 0.0f, range = 0.0f, amplitude = 1.0f, weight = 1.0f;
    for (std::uint32_t o = 0; o < step.octaves; ++o) {
        const std::uint32_t octaveSeed = seed + o * 101u;
        float n = step.noise == TerrainNoise::Simplex ? Simplex(p, octaveSeed) : Perlin(p, octaveSeed);
        switch (step.noise) {
        case TerrainNoise::Ridged: // crests stay sharp, detail grows on them and not in the valleys
            n = 1.0f - std::min(std::abs(n), 1.0f);
            n *= n * weight;
            weight = std::clamp(n * 2.0f, 0.0f, 1.0f);
            break;
        case TerrainNoise::Billow: n = std::min(std::abs(n), 1.0f); break;
        default: n = 0.5f + 0.5f * n; break;
        }
        sum += n * amplitude;
        range += amplitude;
        amplitude *= step.gain;
        p *= step.lacunarity;
        p += glm::vec2(17.13f, 31.71f); // the octaves' grid points must not meet at the origin
    }
    return std::clamp(sum / range, 0.0f, 1.0f);
}

// --- Generator ------------------------------------------------------------------------------------

struct Cancelled {};

class Generator {
public:
    Generator(const TerrainGeneratorInput& input, const TerrainGeneratorControl& control)
        : m_Input(input), m_Control(control), m_N(input.resolution), m_Cell(input.size / static_cast<float>(input.resolution - 1)),
          m_H(static_cast<std::size_t>(m_N) * m_N, 0.0f)
    {
    }

    GeneratedTerrain Run()
    {
        PROFILE_ZONE("Generate terrain");
        const TerrainRecipe& recipe = m_Input.recipe;
        if ((recipe.fromCurrent || recipe.steps.empty()) && m_Input.current.size() == m_H.size())
            std::ranges::transform(m_Input.current, m_H.begin(), [](std::uint16_t v) { return static_cast<float>(v) / 65535.0f; });
        // Shares of the progress bar: erosion takes nearly all of the time.
        const auto cost = [](const TerrainStep& s) {
            return !s.enabled ? 0.0f : s.type == TerrainStepType::Hydraulic ? 40.0f * s.density
                   : s.type == TerrainStepType::Thermal || s.type == TerrainStepType::Smooth ? 0.2f * static_cast<float>(s.count) : 1.0f;
        };
        m_Total = 2.0f;
        for (const TerrainStep& s : recipe.steps)
            m_Total += cost(s);
        for (const TerrainStep& s : recipe.steps) {
            if (!s.enabled)
                continue;
            m_Share = cost(s);
            Report(0.0f);
            Apply(s);
            m_Done += m_Share;
        }
        m_Share = 2.0f;
        Report(0.0f);

        GeneratedTerrain out;
        out.heights.resize(m_H.size());
        std::size_t clipped = 0;
        for (std::size_t i = 0; i < m_H.size(); ++i) {
            const float h = std::isfinite(m_H[i]) ? m_H[i] : 0.0f;
            clipped += h < -1e-4f || h > 1.0001f ? 1u : 0u;
            out.heights[i] = static_cast<std::uint16_t>(std::clamp(h, 0.0f, 1.0f) * 65535.0f + 0.5f);
        }
        out.clipped = static_cast<float>(clipped) / static_cast<float>(m_H.size());
        if (std::ranges::any_of(recipe.rules, &TerrainRule::enabled))
            Paint(out);
        Report(1.0f);
        return out;
    }

private:
    [[nodiscard]] std::size_t At(std::uint32_t x, std::uint32_t z) const { return static_cast<std::size_t>(z) * m_N + x; }

    void CheckCancel() const
    {
        if (m_Control.cancel && m_Control.cancel->load(std::memory_order_relaxed))
            throw Cancelled{};
    }

    void Report(float part)
    {
        CheckCancel();
        if (m_Control.progress)
            m_Control.progress->store(std::min((m_Done + m_Share * part) / m_Total, 1.0f), std::memory_order_relaxed);
    }

    template <class F>
    void EachSample(const F& fn) // fn(x, z, height&)
    {
        ParallelRows(m_Control.jobs, m_N, [&](std::uint32_t z) {
            for (std::uint32_t x = 0; x < m_N; ++x)
                fn(x, z, m_H[At(x, z)]);
        });
    }

    void Apply(const TerrainStep& s)
    {
        switch (s.type) {
        case TerrainStepType::Noise: Noise(s); break;
        case TerrainStepType::Island: Island(s); break;
        case TerrainStepType::Levels: Levels(s); break;
        case TerrainStepType::Terraces: Terraces(s); break;
        case TerrainStepType::Smooth: Smooth(s); break;
        case TerrainStepType::Thermal: Thermal(s); break;
        case TerrainStepType::Hydraulic: Hydraulic(s); break;
        case TerrainStepType::Count: break;
        }
    }

    void Noise(const TerrainStep& s)
    {
        EachSample([&](std::uint32_t x, std::uint32_t z, float& h) {
            const float v = TerrainNoiseValue(s, m_Input.recipe.seed, glm::vec2(x, z) * m_Cell);
            switch (s.blend) {
            case TerrainBlend::Subtract: h -= v * s.amount; break;
            case TerrainBlend::Multiply: h *= std::lerp(1.0f, v, std::min(s.amount, 1.0f)); break;
            case TerrainBlend::Max: h = std::max(h, v * s.amount); break;
            case TerrainBlend::Min: h = std::min(h, v * s.amount); break;
            default: h += v * s.amount; break;
            }
        });
    }

    void Island(const TerrainStep& s)
    {
        const float center = 0.5f * static_cast<float>(m_N - 1);
        EachSample([&](std::uint32_t x, std::uint32_t z, float& h) {
            const float distance = glm::length((glm::vec2(x, z) - center) / center);
            const float inner    = s.radius * (1.0f - s.falloff);
            const float t        = std::clamp((distance - inner) / std::max(s.radius - inner, 1e-4f), 0.0f, 1.0f);
            h *= 1.0f - t * t * (3.0f - 2.0f * t) * s.strength;
        });
    }

    void Levels(const TerrainStep& s) // stretched to the whole range
    {
        const auto [low, high] = std::ranges::minmax(m_H);
        const float range      = high - low;
        if (!(range > 1e-6f))
            return;
        EachSample([&, base = low](std::uint32_t, std::uint32_t, float& h) {
            const float level = std::pow(std::clamp((h - base) / range, 0.0f, 1.0f), s.power);
            h = std::lerp(h, level, s.strength);
        });
    }

    void Terraces(const TerrainStep& s)
    {
        const auto count = static_cast<float>(s.count);
        EachSample([&](std::uint32_t, std::uint32_t, float& h) {
            const float level = std::floor(h * count), t = h * count - level;
            const float half  = 0.5f * (1.0f - 0.95f * s.strength); // the wall between two flats
            const float u     = std::clamp((t - 0.5f + half) / (2.0f * half), 0.0f, 1.0f);
            h = (level + std::lerp(t, u * u * (3.0f - 2.0f * u), s.strength)) / count;
        });
    }

    void Smooth(const TerrainStep& s)
    {
        std::vector<float> source;
        for (std::uint32_t pass = 0; pass < s.count; ++pass) {
            Report(static_cast<float>(pass) / static_cast<float>(s.count));
            source = m_H;
            EachSample([&](std::uint32_t x, std::uint32_t z, float& h) {
                const std::uint32_t x0 = x > 0 ? x - 1 : 0, x1 = std::min(x + 1, m_N - 1);
                const std::uint32_t z0 = z > 0 ? z - 1 : 0, z1 = std::min(z + 1, m_N - 1);
                const float sides   = source[At(x0, z)] + source[At(x1, z)] + source[At(x, z0)] + source[At(x, z1)];
                const float corners = source[At(x0, z0)] + source[At(x1, z0)] + source[At(x0, z1)] + source[At(x1, z1)];
                h = std::lerp(h, (4.0f * h + 2.0f * sides + corners) / 16.0f, s.strength);
            });
        }
    }

    // Loose ground slides down where the slope is steeper than the angle. Nothing gets lost.
    void Thermal(const TerrainStep& s)
    {
        struct Neighbor {
            int   x, z;
            float distance;
        };
        static constexpr std::array<Neighbor, 8> kNeighbors{{{-1, -1, 1.41421356f}, {0, -1, 1.0f}, {1, -1, 1.41421356f}, {-1, 0, 1.0f},
                                                             {1, 0, 1.0f}, {-1, 1, 1.41421356f}, {0, 1, 1.0f}, {1, 1, 1.41421356f}}};
        const float        rise = std::tan(glm::radians(s.angle)) * m_Cell / m_Input.heightScale; // per cell
        const auto         size = static_cast<int>(m_N);
        std::vector<float> source, share(m_H.size()); // share: moved amount per unit of excess
        const auto         excess = [&](std::size_t from, int x, int z, const Neighbor& n) {
            const int nx = x + n.x, nz = z + n.z;
            if (nx < 0 || nz < 0 || nx >= size || nz >= size)
                return 0.0f;
            return std::max(source[from] - source[At(static_cast<std::uint32_t>(nx), static_cast<std::uint32_t>(nz))] - rise * n.distance, 0.0f);
        };
        for (std::uint32_t pass = 0; pass < s.count; ++pass) {
            Report(static_cast<float>(pass) / static_cast<float>(s.count));
            source = m_H;
            ParallelRows(m_Control.jobs, m_N, [&](std::uint32_t z) {
                for (std::uint32_t x = 0; x < m_N; ++x) {
                    float total = 0.0f, most = 0.0f;
                    for (const Neighbor& n : kNeighbors) {
                        const float e = excess(At(x, z), static_cast<int>(x), static_cast<int>(z), n);
                        total += e;
                        most = std::max(most, e);
                    }
                    share[At(x, z)] = total > 0.0f ? 0.5f * s.strength * most / total : 0.0f;
                }
            });
            EachSample([&](std::uint32_t ux, std::uint32_t uz, float& h) {
                const int         x = static_cast<int>(ux), z = static_cast<int>(uz);
                const std::size_t own = At(ux, uz);
                float             change = 0.0f;
                for (const Neighbor& n : kNeighbors) {
                    if (share[own] > 0.0f)
                        change -= share[own] * excess(own, x, z, n);
                    const int nx = x + n.x, nz = z + n.z; // what slides in from there
                    if (nx < 0 || nz < 0 || nx >= size || nz >= size)
                        continue;
                    const std::size_t other = At(static_cast<std::uint32_t>(nx), static_cast<std::uint32_t>(nz));
                    if (share[other] > 0.0f)
                        change += share[other] * std::max(source[other] - source[own] - rise * n.distance, 0.0f);
                }
                h += change;
            });
        }
    }

    // Raindrops run downhill, take ground along where they are fast and leave it where they slow
    // down. Each one meets the bed of those before it, so the terrain is worked on in tiles: tiles at
    // the same time are so far apart that their drops never meet. That keeps the result independent
    // of the threads. Many rounds with few drops each: no seams between the tiles.
    void Hydraulic(const TerrainStep& s)
    {
        constexpr float kInertia = 0.05f, kDeposit = 0.3f, kEvaporation = 0.015f, kGravity = 4.0f, kMinSlope = 0.01f;
        constexpr int   kRadius = 3;
        // Heights in cells / 100: the same slope erodes alike at every resolution and size.
        const float unit    = m_Cell * 100.0f / m_Input.heightScale;
        const float toUnits = 1.0f / unit;
        for (float& h : m_H)
            h *= toUnits;

        struct BrushCell {
            int   x, z;
            float weight;
        };
        std::vector<BrushCell> brush;
        float                  weights = 0.0f;
        for (int z = -kRadius; z <= kRadius; ++z)
            for (int x = -kRadius; x <= kRadius; ++x)
                if (const float w = static_cast<float>(kRadius) - std::sqrt(static_cast<float>(x * x + z * z)); w > 0.0f) {
                    brush.push_back({x, z, w});
                    weights += w;
                }
        for (BrushCell& b : brush)
            b.weight /= weights;

        const int           last     = static_cast<int>(m_N) - 1;
        const std::uint32_t lifetime = std::clamp(30u * m_N / 256u, 30u, 128u);
        const float         erode    = 0.6f * s.strength, capacityFactor = 8.0f * s.carry;
        const std::uint32_t seed     = m_Input.recipe.seed + s.seed;

        constexpr std::uint32_t kRounds = 16;
        const std::uint32_t     reach   = lifetime + static_cast<std::uint32_t>(kRadius) + 2; // how far a drop gets
        const std::uint32_t     tiles   = std::max(m_N / (2 * reach), 1u);                    // per side
        const float             tileSize = static_cast<float>(last) / static_cast<float>(tiles);
        const double            perTile  = static_cast<double>(s.density) * static_cast<double>(m_H.size()) / (static_cast<double>(tiles) * tiles);

        const auto runDrop = [&](glm::vec2 p) {
            glm::vec2       dir(0.0f);
            float           speed = 1.0f, water = 1.0f, sediment = 0.0f;
            for (std::uint32_t life = 0; life < lifetime; ++life) {
                const int         x = std::min(static_cast<int>(p.x), last - 1), z = std::min(static_cast<int>(p.y), last - 1);
                const float       u = p.x - static_cast<float>(x), v = p.y - static_cast<float>(z);
                const std::size_t i = static_cast<std::size_t>(z) * m_N + static_cast<std::size_t>(x);
                const float       a = m_H[i], b = m_H[i + 1], c = m_H[i + m_N], d = m_H[i + m_N + 1];
                const float       height = (a * (1 - u) + b * u) * (1 - v) + (c * (1 - u) + d * u) * v;
                const glm::vec2   gradient((b - a) * (1 - v) + (d - c) * v, (c - a) * (1 - u) + (d - b) * u);
                dir = dir * kInertia - gradient * (1.0f - kInertia);
                if (const float length = glm::length(dir); length > 1e-9f)
                    dir /= length;
                else
                    break; // flat ground
                const auto put = [&](float ground) { // into the cell's corners
                    m_H[i] += ground * (1 - u) * (1 - v);
                    m_H[i + 1] += ground * u * (1 - v);
                    m_H[i + m_N] += ground * (1 - u) * v;
                    m_H[i + m_N + 1] += ground * u * v;
                };
                p += dir;
                if (!(p.x >= 0.0f && p.y >= 0.0f && p.x < static_cast<float>(last) && p.y < static_cast<float>(last)))
                    break; // over the edge
                const int   nx = std::min(static_cast<int>(p.x), last - 1), nz = std::min(static_cast<int>(p.y), last - 1);
                const float nu = p.x - static_cast<float>(nx), nv = p.y - static_cast<float>(nz);
                const std::size_t ni   = static_cast<std::size_t>(nz) * m_N + static_cast<std::size_t>(nx);
                const float       next = (m_H[ni] * (1 - nu) + m_H[ni + 1] * nu) * (1 - nv) + (m_H[ni + m_N] * (1 - nu) + m_H[ni + m_N + 1] * nu) * nv;
                const float       fall = height - next; // > 0: downhill
                const float       capacity = std::max(fall, kMinSlope * 0.01f) * speed * water * capacityFactor;
                if (fall < 0.0f || sediment > capacity) {
                    // Uphill: fill the pit it came from, at most up to the next height.
                    const float ground = fall < 0.0f ? std::min(-fall, sediment) : (sediment - capacity) * kDeposit;
                    sediment -= ground;
                    put(ground);
                } else {
                    const float ground = std::min((capacity - sediment) * erode, fall); // never deeper than the next place
                    for (const BrushCell& cell : brush) {
                        const int bx = x + cell.x, bz = z + cell.z;
                        if (bx < 0 || bz < 0 || bx > last || bz > last)
                            continue;
                        float&      h    = m_H[static_cast<std::size_t>(bz) * m_N + static_cast<std::size_t>(bx)];
                        const float take = std::min(h, ground * cell.weight); // the terrain has no ground below 0
                        if (take > 0.0f) {
                            h -= take;
                            sediment += take;
                        }
                    }
                }
                speed = std::sqrt(std::max(speed * speed + fall * kGravity, 0.0f));
                water *= 1.0f - kEvaporation;
            }
        };
        for (std::uint32_t round = 0; round < kRounds; ++round) {
            const auto first = static_cast<std::uint32_t>(perTile * round / kRounds), end = static_cast<std::uint32_t>(perTile * (round + 1) / kRounds);
            for (std::uint32_t phase = 0; phase < 4; ++phase) {
                Report(static_cast<float>(round * 4 + phase) / static_cast<float>(kRounds * 4));
                std::vector<glm::uvec2> now;
                for (std::uint32_t z = phase / 2; z < tiles; z += 2)
                    for (std::uint32_t x = phase % 2; x < tiles; x += 2)
                        now.emplace_back(x, z);
                ParallelRows(m_Control.jobs, static_cast<std::uint32_t>(now.size()), [&](std::uint32_t t) {
                    const std::uint32_t tileSeed = Hash(static_cast<std::int32_t>(now[t].x), static_cast<std::int32_t>(now[t].y), seed);
                    for (std::uint32_t drop = first; drop < end; ++drop) {
                        if (drop % 1024 == 0)
                            CheckCancel();
                        const auto random = [&](std::int32_t salt) {
                            return static_cast<float>(Hash(static_cast<std::int32_t>(drop), salt, tileSeed) >> 8) / 16777216.0f;
                        };
                        runDrop(glm::min((glm::vec2(now[t]) + glm::vec2(random(1), random(2))) * tileSize, glm::vec2(static_cast<float>(last) - 0.001f)));
                    }
                }, 1);
            }
        }
        for (float& h : m_H)
            h *= unit;
    }

    void Paint(GeneratedTerrain& out)
    {
        const TerrainRecipe& recipe = m_Input.recipe;
        const bool           needsMoisture = std::ranges::any_of(recipe.rules, [](const TerrainRule& r) {
            return r.enabled && (r.minMoisture > 0.0f || r.maxMoisture < 1.0f);
        });
        const std::vector<float> moisture = needsMoisture ? TerrainMoisture(out.heights, m_N) : std::vector<float>{};
        Report(0.5f);
        const std::uint32_t size   = m_Input.splatResolution;
        const std::uint32_t layers = std::clamp(m_Input.layers, 1u, kMaxTerrainLayers);
        const auto          inside = [](float value, float low, float high, float limit, float softness) {
            // An end at the end of the range has no edge. Otherwise the soft edge lies around it.
            const float soft = std::max(softness * 0.25f * limit, 1e-5f);
            const auto  edge = [soft](float distance) {
                const float t = std::clamp(distance / soft + 0.5f, 0.0f, 1.0f);
                return t * t * (3.0f - 2.0f * t);
            };
            return (low <= 0.0f ? 1.0f : edge(value - low)) * (high >= limit ? 1.0f : edge(high - value));
        };
        out.splat.assign(static_cast<std::size_t>(size) * size * kMaxTerrainLayers, 0);
        ParallelRows(m_Control.jobs, size, [&](std::uint32_t z) {
            for (std::uint32_t x = 0; x < size; ++x) {
                // Texel centers over the terrain.
                const glm::vec2     at = (glm::vec2(x, z) + 0.5f) / static_cast<float>(size) * static_cast<float>(m_N - 1);
                const std::uint32_t sx = std::min(static_cast<std::uint32_t>(at.x), m_N - 2), sz = std::min(static_cast<std::uint32_t>(at.y), m_N - 2);
                const glm::vec2     t  = at - glm::vec2(sx, sz);
                const auto          sample = [&](const auto& values) {
                    const auto v = [&](std::uint32_t dx, std::uint32_t dz) { return static_cast<float>(values[At(sx + dx, sz + dz)]); };
                    return std::lerp(std::lerp(v(0, 0), v(1, 0), t.x), std::lerp(v(0, 1), v(1, 1), t.x), t.y);
                };
                const auto      h = [&](std::uint32_t dx, std::uint32_t dz) { return static_cast<float>(out.heights[At(sx + dx, sz + dz)]); };
                const glm::vec2 gradient = glm::vec2(std::lerp(h(1, 0) - h(0, 0), h(1, 1) - h(0, 1), t.y),
                                                     std::lerp(h(0, 1) - h(0, 0), h(1, 1) - h(1, 0), t.x)) *
                                           (m_Input.heightScale / 65535.0f / m_Cell);
                const float height = sample(out.heights) / 65535.0f;
                const float slope  = glm::degrees(std::atan(glm::length(gradient)));
                const float wet    = moisture.empty() ? 0.0f : sample(moisture);

                std::array<float, kMaxTerrainLayers> weights{1.0f};
                for (const TerrainRule& r : recipe.rules) {
                    if (!r.enabled || r.layer >= layers)
                        continue;
                    const float w = r.strength * inside(height, r.minHeight, r.maxHeight, 1.0f, r.softness) *
                                    inside(slope, r.minSlope, r.maxSlope, 90.0f, r.softness) *
                                    inside(wet, r.minMoisture, r.maxMoisture, 1.0f, r.softness);
                    for (float& other : weights)
                        other *= 1.0f - w;
                    weights[r.layer] += w;
                }
                // Whole numbers that sum to 255; the rest of the rounding goes to the strongest layer.
                std::uint8_t* texel = &out.splat[(static_cast<std::size_t>(z) * size + x) * kMaxTerrainLayers];
                int           rest  = 255;
                for (std::uint32_t l = 0; l < kMaxTerrainLayers; ++l) {
                    const int value = std::clamp(static_cast<int>(weights[l] * 255.0f), 0, rest);
                    texel[l]        = static_cast<std::uint8_t>(value);
                    rest -= value;
                }
                const auto strongest = static_cast<std::size_t>(std::ranges::max_element(weights) - weights.begin());
                texel[strongest]     = static_cast<std::uint8_t>(texel[strongest] + rest);
            }
        });
    }

    const TerrainGeneratorInput&   m_Input;
    const TerrainGeneratorControl& m_Control;
    std::uint32_t                  m_N;
    float                          m_Cell; // meters
    std::vector<float>             m_H;    // fractions of the height scale
    float                          m_Done = 0.0f, m_Share = 1.0f, m_Total = 1.0f;
};

} // namespace

float TerrainNoiseValue(const TerrainStep& step, std::uint32_t seed, glm::vec2 meters)
{
    const std::uint32_t own = seed + step.seed * 7919u;
    if (step.warp > 0.0f) { // bent by two slower noises
        const glm::vec2 q = meters / (step.scale * 1.5f);
        meters += glm::vec2(Perlin(q, own + 5001u), Perlin(q + 9.7f, own + 5002u)) * step.warp;
    }
    return Fractal(step, own, meters / step.scale);
}

TerrainGeneratorInput MakeGeneratorInput(const TerrainData& terrain)
{
    TerrainGeneratorInput input{.recipe          = terrain.generator,
                                .resolution      = terrain.resolution,
                                .size            = terrain.size,
                                .heightScale     = terrain.heightScale,
                                .splatResolution = terrain.splatResolution,
                                .layers          = static_cast<std::uint32_t>(terrain.layers.size()),
                                .current         = {}};
    if (terrain.generator.fromCurrent || terrain.generator.steps.empty())
        input.current = terrain.heights;
    return input;
}

std::optional<GeneratedTerrain> GenerateTerrain(const TerrainGeneratorInput& original, const TerrainGeneratorControl& control)
{
    TerrainGeneratorInput input = original;
    SanitizeTerrainRecipe(input.recipe);
    input.resolution      = std::clamp(input.resolution, kMinTerrainResolution, kMaxTerrainResolution);
    input.splatResolution = std::clamp(input.splatResolution, 16u, 4096u);
    input.size            = std::isfinite(input.size) ? std::clamp(input.size, 1.0f, 100000.0f) : 256.0f;
    input.heightScale     = std::isfinite(input.heightScale) ? std::clamp(input.heightScale, 0.01f, 100000.0f) : 64.0f;
    try {
        return Generator(input, control).Run();
    } catch (const Cancelled&) {
        return std::nullopt;
    }
}

std::vector<float> TerrainMoisture(std::span<const std::uint16_t> heights, std::uint32_t resolution)
{
    const std::size_t count = static_cast<std::size_t>(resolution) * resolution;
    if (resolution < 2 || heights.size() != count)
        return {};
    // Every sample gets one unit of rain and passes all its water to the lowest neighbor. Counting
    // sort from high to low; equal heights keep their order, so the result does not vary.
    std::vector<std::uint32_t> start(65537, 0), order(count);
    for (std::uint16_t h : heights)
        ++start[65536u - h];
    std::partial_sum(start.begin(), start.end(), start.begin());
    for (std::size_t i = 0; i < count; ++i)
        order[start[65535u - heights[i]]++] = static_cast<std::uint32_t>(i);

    std::vector<float> water(count, 1.0f);
    const auto         n = static_cast<int>(resolution);
    for (std::uint32_t i : order) {
        const int   x = static_cast<int>(i % resolution), z = static_cast<int>(i / resolution);
        float       steepest = 0.0f;
        std::size_t target   = count;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                if ((dx == 0 && dz == 0) || x + dx < 0 || z + dz < 0 || x + dx >= n || z + dz >= n)
                    continue;
                const std::size_t other = static_cast<std::size_t>(z + dz) * resolution + static_cast<std::size_t>(x + dx);
                const float       fall  = (static_cast<float>(heights[i]) - static_cast<float>(heights[other])) * (dx != 0 && dz != 0 ? 0.70710678f : 1.0f);
                if (fall > steepest) {
                    steepest = fall;
                    target   = other;
                }
            }
        if (target != count)
            water[target] += water[i];
    }
    // Logarithmic: 1 where the water of about two percent of the terrain runs together.
    const float scale = 1.0f / std::log(std::max(0.02f * static_cast<float>(count), 8.0f));
    for (float& w : water)
        w = std::clamp(std::log(w) * scale, 0.0f, 1.0f);
    // The ground next to a stream is wet too.
    std::vector<float> source;
    for (int pass = 0; pass < 3; ++pass) {
        source = water;
        for (std::uint32_t z = 0; z < resolution; ++z)
            for (std::uint32_t x = 0; x < resolution; ++x) {
                const std::size_t i = static_cast<std::size_t>(z) * resolution + x;
                const float       around = source[x > 0 ? i - 1 : i] + source[x + 1 < resolution ? i + 1 : i] + source[z > 0 ? i - resolution : i] +
                                     source[z + 1 < resolution ? i + resolution : i];
                water[i] = std::max(source[i], 0.5f * source[i] + 0.125f * around);
            }
    }
    return water;
}

const char* ToString(TerrainPreset preset)
{
    static constexpr std::array kNames{"Hills", "Mountains", "Island", "Mesas", "Dunes"};
    static_assert(kNames.size() == static_cast<std::size_t>(TerrainPreset::Count));
    return kNames[std::min(static_cast<std::size_t>(preset), kNames.size() - 1)];
}

void SetTerrainPreset(TerrainPreset preset, float size, TerrainRecipe& recipe, std::vector<TerrainLayer>& layers)
{
    using Type = TerrainStepType;
    const auto noise = [&](TerrainNoise kind, float amount, float scale, std::uint32_t octaves, float warp, std::uint32_t seed,
                           TerrainBlend blend = TerrainBlend::Add) {
        return TerrainStep{.noise = kind, .blend = blend, .amount = amount, .scale = scale * size, .octaves = octaves, .warp = warp * size, .seed = seed};
    };
    const TerrainStep thermal{.type = Type::Thermal, .strength = 0.6f, .count = 20, .angle = 38.0f};
    const TerrainStep water{.type = Type::Hydraulic, .strength = 0.5f, .density = 0.7f, .carry = 0.5f};

    if (layers.size() == 1 && layers[0].albedo.empty() && layers[0].normal.empty() && layers[0].orm.empty() && layers[0].name == "Ground")
        layers.clear();
    const auto layer = [&](const char* name, glm::vec3 tint, float roughness) -> std::uint32_t {
        const auto it = std::ranges::find(layers, name, &TerrainLayer::name);
        if (it != layers.end())
            return static_cast<std::uint32_t>(it - layers.begin());
        if (layers.size() >= kMaxTerrainLayers)
            return kMaxTerrainLayers; // no room: its rule is left out
        layers.push_back(TerrainLayer{.name = name, .tint = tint, .roughness = roughness});
        return static_cast<std::uint32_t>(layers.size() - 1);
    };
    const auto grass = [&] { return layer("Grass", {0.09f, 0.17f, 0.04f}, 0.95f); };
    const auto rock  = [&] { return layer("Rock", {0.18f, 0.16f, 0.14f}, 0.85f); };
    const auto sand  = [&] { return layer("Sand", {0.48f, 0.36f, 0.20f}, 0.95f); };
    const auto snow  = [&] { return layer("Snow", {0.86f, 0.89f, 0.94f}, 0.55f); };

    recipe.fromCurrent = false;
    recipe.steps.clear();
    recipe.rules.clear();
    const auto rule = [&](std::uint32_t index, TerrainRule r) {
        r.layer = index;
        if (index < kMaxTerrainLayers)
            recipe.rules.push_back(r);
    };
    switch (preset) {
    case TerrainPreset::Mountains:
        recipe.steps = {noise(TerrainNoise::Ridged, 0.75f, 0.55f, 7, 0.08f, 0), noise(TerrainNoise::Perlin, 0.9f, 0.9f, 3, 0.0f, 1, TerrainBlend::Multiply),
                        {.type = Type::Levels, .strength = 1.0f, .power = 1.15f}, water, thermal};
        rule(grass(), {});
        rule(rock(), {.minSlope = 33.0f, .softness = 0.35f});
        rule(snow(), {.minHeight = 0.62f, .maxSlope = 48.0f, .softness = 0.35f});
        break;
    case TerrainPreset::Island:
        recipe.steps = {noise(TerrainNoise::Simplex, 0.7f, 0.5f, 6, 0.05f, 0), {.type = Type::Levels, .strength = 1.0f, .power = 1.2f},
                        {.type = Type::Island, .strength = 1.0f, .radius = 0.95f, .falloff = 0.75f}, water, thermal};
        rule(grass(), {});
        rule(rock(), {.minSlope = 33.0f, .softness = 0.35f});
        rule(sand(), {.maxHeight = 0.05f, .softness = 0.12f});
        break;
    case TerrainPreset::Mesas:
        recipe.steps = {noise(TerrainNoise::Perlin, 0.9f, 0.45f, 5, 0.06f, 0), {.type = Type::Levels, .strength = 1.0f, .power = 1.3f},
                        {.type = Type::Terraces, .strength = 0.85f, .count = 5}, {.type = Type::Hydraulic, .strength = 0.35f, .density = 0.4f, .carry = 0.35f}};
        rule(sand(), {});
        rule(rock(), {.minSlope = 30.0f, .softness = 0.3f});
        rule(grass(), {.maxSlope = 20.0f, .minMoisture = 0.5f, .softness = 0.4f, .strength = 0.8f});
        break;
    case TerrainPreset::Dunes:
        recipe.steps = {noise(TerrainNoise::Billow, 0.2f, 0.18f, 2, 0.1f, 0), noise(TerrainNoise::Perlin, 0.15f, 0.6f, 2, 0.0f, 1),
                        {.type = Type::Thermal, .strength = 0.8f, .count = 40, .angle = 30.0f}, {.type = Type::Smooth, .strength = 0.5f, .count = 2}};
        rule(sand(), {});
        break;
    case TerrainPreset::Hills:
    case TerrainPreset::Count:
        recipe.steps = {noise(TerrainNoise::Perlin, 0.45f, 0.5f, 5, 0.04f, 0), water, {.type = Type::Smooth, .strength = 0.5f, .count = 1}};
        rule(grass(), {});
        rule(rock(), {.minSlope = 36.0f, .softness = 0.3f});
        break;
    }
}

} // namespace Engine
