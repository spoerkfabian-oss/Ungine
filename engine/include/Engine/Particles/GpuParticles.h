#pragma once
#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <queue>
#include <vector>

namespace Engine {

// GPU-simulated emitters (ParticleEmitter::gpu). The CPU keeps what needs no per-frame work per
// particle: it spawns (same modules and random numbers as CPU emitters), knows every particle's
// lifetime and so which slot is free. The GPU ages, moves, colors and sorts the particles
// (particle_simulate.comp / particle_sort.comp, driven by ParticleRenderer).

// One simulated particle, in the emitter's space (localSpace) or world space. Mirrors
// ParticleState in particle_simulate.comp.
struct GpuParticleState {
    glm::vec3     position{0.0f};
    float         age = 0.0f;
    glm::vec3     velocity{0.0f};
    float         lifetime = 0.0f; // age >= lifetime: dead
    glm::vec4     color{1.0f};
    glm::vec3     size{0.1f};
    float         rotation = 0.0f;
    glm::vec3     axis{0.0f, 1.0f, 0.0f};
    float         rotationRate = 0.0f;
    float         frame   = 0.0f;
    float         pending = -1.0f; // new particles: seconds since they were spawned; < 0: simulated before
    std::uint32_t slot    = 0;     // new particles: where they go
    float         pad     = 0.0f;
};
static_assert(sizeof(GpuParticleState) == 96);

// A force or kill volume (types: ENGINE_PGPU_* in engine_shared.h). Mirrors ParticleOp.
struct GpuParticleOp {
    std::uint32_t type = 0;
    float         a = 0.0f, b = 0.0f, c = 0.0f;
    glm::vec4     v{0.0f};
    glm::vec4     w{0.0f};
};
static_assert(sizeof(GpuParticleOp) == 48);

inline constexpr std::uint32_t kGpuParticleCurveSamples = 128; // ENGINE_PGPU_CURVE_SAMPLES

// Per emitter and frame. Mirrors ParticleParams in particle_simulate.comp (followed by the ops).
struct GpuParticleParams {
    glm::mat4     toWorld{1.0f};   // particle space -> world (identity unless localSpace)
    glm::mat4     toEmitter{1.0f}; // particle space -> emitter space (kill volumes)
    float         time    = 0.0f;  // the effect's time (noise)
    float         elapsed = 0.0f;  // seconds since the last GPU simulation
    float         step    = 1.0f / 60.0f; // longest integration step
    float         subUvRate = 0.0f;       // over life: cycles, else frames per second
    float         frames  = 1.0f;         // of the sprite sheet
    std::uint32_t flags   = 0;            // ENGINE_PGPU_FLAG_*
    std::uint32_t forceCount = 0;         // ops [0, forceCount): forces, then killCount kill volumes
    std::uint32_t killCount  = 0;
    std::array<glm::vec4, kGpuParticleCurveSamples> color; // over life, incl. the tint
    std::array<float, kGpuParticleCurveSamples>     size;  // over life, incl. the size scale
};
static_assert(sizeof(GpuParticleParams) == 160 + kGpuParticleCurveSamples * 20);

// What one GPU emitter instance hands from ParticleWorld to the renderer: new particles, elapsed
// time and parameters. ParticleWorld writes it while simulating; the first ParticleRenderer that
// records a frame takes the pending work (several views of one world share the simulation).
class GpuParticleFeed {
public:
    explicit GpuParticleFeed(std::uint32_t maxParticles) : m_MaxParticles(maxParticles) {}

    // --- ParticleWorld ---
    // Time passes: particles whose lifetime ended free their slots. Returns how many.
    std::uint32_t Advance(float dt);
    [[nodiscard]] bool Full() const { return m_Alive >= m_MaxParticles; }
    // `reach`: upper bound of the distance it can travel in its life; `speed` of its velocity.
    void Spawn(const GpuParticleState& state, float reach, float speed);
    void Publish() { ++m_Version; } // params / ops are up to date

    // Not killed by their lifetime yet. Particles the GPU kills early (kill volumes, attractors)
    // count until their lifetime ends.
    [[nodiscard]] std::uint32_t Alive() const { return m_Alive; }
    // Slots [0, SlotCount) may hold living particles.
    [[nodiscard]] std::uint32_t SlotCount() const { return m_SlotCount; }
    // Conservative bounds of all living particles in particle space (without their size).
    [[nodiscard]] bool  Bounds(glm::vec3& lo, glm::vec3& hi) const;
    [[nodiscard]] float MaxSize() const { return std::max(m_Window[0].size, m_Window[1].size); }
    [[nodiscard]] float MaxSpeed() const { return std::max(m_Window[0].speed, m_Window[1].speed); }

    GpuParticleParams          params;
    std::vector<GpuParticleOp> ops;

    // --- Renderer ---
    struct Work {
        std::vector<GpuParticleState> spawns;
        float                         elapsed = 0.0f; // for particles simulated before
        std::uint32_t                 range   = 0;    // slots to simulate
    };
    // False: this version was simulated already (another view, or the world is paused).
    [[nodiscard]] bool Take(Work& work);
    std::shared_ptr<void> storage; // the GPU buffers (ParticleRenderer)

private:
    struct Spawned {
        GpuParticleState state;
        double           spawnedAt = 0.0, diesAt = 0.0;
    };
    struct Death {
        double        at   = 0.0;
        std::uint32_t slot = 0;
        bool operator>(const Death& o) const { return at > o.at; }
    };
    // Bounds of the particles spawned within a time window at least as long as their lifetimes: the
    // union of the current and the previous window covers everything alive.
    struct Window {
        glm::vec3 lo{std::numeric_limits<float>::max()}, hi{-std::numeric_limits<float>::max()};
        float     size = 0.0f, speed = 0.0f, lifetime = 0.0f;
    };

    std::uint32_t        m_MaxParticles;
    std::uint32_t        m_Alive     = 0;
    std::uint32_t        m_SlotCount = 0;
    std::uint32_t        m_NextSlot  = 0; // never used so far
    std::vector<bool>    m_Used;
    std::priority_queue<std::uint32_t, std::vector<std::uint32_t>, std::greater<>> m_Free; // lowest first
    std::priority_queue<Death, std::vector<Death>, std::greater<>>                 m_Deaths;
    std::vector<Spawned> m_Spawned; // not taken by a renderer yet
    double               m_Clock    = 0.0;
    double               m_Taken    = 0.0; // clock of the last Take
    std::uint64_t        m_Version  = 0, m_TakenVersion = 0;
    std::array<Window, 2> m_Window; // current, previous
    double               m_WindowStart = 0.0;
    // Slot counts of the last takes: a slot freed since is simulated a few more times, so that its
    // particle is dead on the GPU as well (float ages differ from the clock here by rounding).
    std::array<std::uint32_t, 4> m_Ranges{};
};

} // namespace Engine
