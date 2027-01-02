#pragma once
#include "Engine/Ai/BehaviorTree.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

class AnimationSystem;
class EventBus;
class NavigationWorld;
class PhysicsWorld;
class Registry;
class Scene;

enum class AiSense : std::uint8_t { None, Sight, Hearing, Touch, Damage, Team };
[[nodiscard]] const char* ToString(AiSense sense);

// Published on the EventBus (main thread); blueprints get them as On AI Target Spotted, On AI
// Target Lost, On AI Heard Noise, On Damage, On Death, On Respawn and (RunEvent) as a custom event.
struct AiEvent {
    enum class Kind : std::uint8_t { Spotted, Lost, Heard, Damage, RunEvent, Died, Respawned };
    Kind        kind   = Kind::Spotted;
    Entity      entity = NullEntity; // who it happens to
    Entity      other  = NullEntity; // the target / source / attacker (may be none)
    AiSense     sense  = AiSense::None;
    glm::vec3   place{0.0f};
    float       amount = 0.0f; // Damage
    std::string name{};        // RunEvent
};

// The sun and the sky for "how well is it lit" (SkySettings of the scene).
struct AiLighting {
    glm::vec3 sunDirection{-0.45f, -0.75f, -0.5f}; // the light travels this way
    float     sunIntensity = 3.0f;
    float     skyIntensity = 1.0f;
};

enum class BehaviorStatus : std::uint8_t { Idle, Running, Success, Failure };

// What an AI knows and does right now (scripts, inspector, overlay, behavior window).
struct AiInfo {
    std::string behavior;          // its file ("" while there is none / it cannot be read)
    std::string action;            // what it does ("Chase the target", "-")
    std::string problem;           // why its last action could not work ("" when fine)
    Entity      target    = NullEntity;
    bool        sees      = false;
    bool        knows     = false; // remembers the target
    bool        alarmed   = false;
    bool        heard     = false; // a noise it has not forgotten
    AiSense     sense     = AiSense::None; // how it noticed the target last
    float       awareness = 0.0f;  // 0..1 of the most noticed target
    glm::vec3   lastKnown{0.0f};
    glm::vec3   noise{0.0f};
    glm::vec3   eye{0.0f}, forward{0.0f, 0.0f, -1.0f};
    std::vector<BehaviorValue>                             values;
    std::vector<std::pair<std::uint32_t, BehaviorStatus>> nodes; // box id -> its result in the last step (Idle: not visited)
};

struct AiStats {
    std::uint32_t agents = 0, trees = 0;
    std::uint32_t ticks = 0, rays = 0; // last Update
    double        updateMs = 0.0;
};

// Runs AiController components while playing: ten times a second (spread over the frames) the
// senses - sight with field of view, walls, light and crouching; hearing; touch; damage; alarms of
// the team - and a memory that forgets, then one step of the behavior tree. Walking goes through the
// NavigationWorld, attacks and what the senses notice through the EventBus. Trees load through the
// VFS, cached by path and reloaded when the file changes (checked 1/s). Main thread.
class AiSystem {
public:
    explicit AiSystem(EventBus* events = nullptr, PhysicsWorld* physics = nullptr, NavigationWorld* navigation = nullptr,
                      AnimationSystem* animation = nullptr);
    ~AiSystem();

    // Called before a dead entity is removed (Health::removeAfter): End Play of its scripts.
    void SetRemoveHook(std::function<void(Scene&, Entity)> hook);

    AiSystem(const AiSystem&)            = delete;
    AiSystem& operator=(const AiSystem&) = delete;

    void SetLighting(const AiLighting& lighting);
    void SetRandomSeed(std::uint64_t seed); // tests; otherwise seeded from the clock

    // While playing: after the scripts, before NavigationWorld::Update.
    void Update(Scene& scene, float dt);
    // Forgets every AI (play starts / ends, scene cleared).
    void Reset();

    // --- Gameplay / scripts. Heard and felt in the next Update.
    // Everybody within `radius` hears it (times their hearing, half through walls); the team of
    // `source` ignores it.
    void MakeNoise(const glm::vec3& place, float radius, Entity source = NullEntity);
    // Takes Health (of the target or the nearest entity above that has some), then On Damage for the
    // target's blueprint; the target's AI feels it (and knows `from`). The dead feel nothing.
    void ApplyDamage(Scene& scene, Entity target, float amount, Entity from = NullEntity);
    // Gives Health back, at most up to its maximum. False: no Health, or dead.
    static bool Heal(Registry& registry, Entity target, float amount);
    // False: it has Health and that is used up.
    [[nodiscard]] static bool Alive(const Registry& registry, Entity entity);
    // `attacker` hits the nearest one within `reach` meters in `direction` (flat) that is not of its team
    // and that no wall covers: whoever has Health, an AI Controller or an AI Target. Returns whom.
    Entity Strike(Scene& scene, Entity attacker, const glm::vec3& direction, float reach, float damage);
    // Tells the team of `entity` about its target. False: it has none.
    bool CallTeam(Scene& scene, Entity entity, float radius);
    void Forget(Entity entity);

    // Values of the entity's tree. Set before its first Update they are kept for it. False: no such
    // value (or of another type).
    bool                                 SetValue(Entity entity, std::string_view name, const AiValue& value);
    [[nodiscard]] std::optional<AiValue> Value(Entity entity, std::string_view name) const;

    [[nodiscard]] std::optional<AiInfo> Inspect(Entity entity) const;
    [[nodiscard]] const AiStats&        Stats() const;

    // Editor: an unsaved version of a file (null: back to the file). AIs running it start it again.
    void Provide(const std::string& path, std::shared_ptr<const BehaviorTree> tree);

    // The team others see in the entity (AiTarget, AiController, PlayerController); nullopt: no target.
    [[nodiscard]] static std::optional<std::string> TeamOf(const Registry& registry, Entity entity);

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace Engine
