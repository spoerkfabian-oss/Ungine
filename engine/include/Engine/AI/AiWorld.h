#pragma once
#include "Engine/AI/Behavior.h"
#include "Engine/ECS/Entity.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

class EventBus;
class NavigationWorld;
class PhysicsWorld;
class Scene;

// Published (EventBus::Publish) while a scene plays; the Blueprint events of the same names.
struct AiEvent {
    enum class Type : std::uint8_t { Damaged, Died, Respawned, TargetSeen, TargetLost, Attack, Custom };
    Type        type   = Type::Damaged;
    Entity      entity = NullEntity; // whose event it is
    Entity      other  = NullEntity; // who did it / the target
    float       amount = 0.0f;       // damage
    std::string name{};              // Custom: the event's name
};

// What an entry did in the last update.
enum class BehaviorStatus : std::uint8_t { Idle, Running, Done, Failed };

// One thinking entity (editor overlay and window, tests).
struct AiDebug {
    Entity    entity = NullEntity;
    glm::vec3 eye{0.0f};
    glm::vec3 forward{0.0f, 0.0f, -1.0f};
    Entity    target = NullEntity; // known
    bool      sees   = false;
    glm::vec3 targetPosition{0.0f}; // last known (with a target)
    bool      heard  = false;
    glm::vec3 noise{0.0f};
    std::vector<BehaviorStatus> status; // per entry, in the order of the list (the root first)
};

struct AiStats {
    std::uint32_t brains   = 0;
    std::uint32_t living   = 0; // entities with Health above 0
    std::uint32_t rays     = 0; // of the last update
    double        updateMs = 0.0;
};

// Enemies and life: what entities with AiSenses notice, what their BehaviorTree makes them do, and
// the Health of everything. Update runs once per frame of a playing scene, after the scripts and
// before NavigationWorld::Update (which walks the agents). Main thread.
class AiWorld {
public:
    // All optional: without physics nothing blocks the view, without navigation everybody walks straight.
    explicit AiWorld(EventBus* events = nullptr, PhysicsWorld* physics = nullptr, NavigationWorld* navigation = nullptr);
    ~AiWorld();

    AiWorld(const AiWorld&)            = delete;
    AiWorld& operator=(const AiWorld&) = delete;

    void Update(Scene& scene, float dt);
    void Reset(); // another scene, or the end of Play

    // Takes hit points (negative: gives some back). An entity with AiSenses learns who did it.
    // False when it has no Health, is dead already or the amount is no number.
    bool ApplyDamage(Scene& scene, Entity entity, float amount, Entity from = NullEntity);
    // Everything of another team that is not farther than `radius` (metres; walls shorten it) hears it.
    void ReportNoise(Scene& scene, const glm::vec3& position, float radius, Entity source = NullEntity);
    // Hits the nearest enemy of `attacker` in front of it; what was hit.
    Entity Strike(Scene& scene, Entity attacker, const glm::vec3& direction, float range, float damage);

    // The target it knows of (NullEntity: none) and whether it sees it now.
    [[nodiscard]] Entity Target(Entity entity) const;
    [[nodiscard]] bool   SeesTarget(Entity entity) const;
    // Numbers the entity remembers (conditions and entries of its behavior; 0 when never set).
    void                SetValue(const Scene& scene, Entity entity, std::string_view name, float value);
    [[nodiscard]] float Value(Entity entity, std::string_view name) const;

    // Whether two entities fight: different teams, neither neutral.
    [[nodiscard]] static bool         Hostile(const Scene& scene, Entity a, Entity b);
    // Without Health: the player's figure is on the player's side, thinking entities are enemies.
    [[nodiscard]] static std::int32_t TeamOf(const Scene& scene, Entity entity);
    [[nodiscard]] static bool         Alive(const Scene& scene, Entity entity); // no Health: yes

    void SetRandomSeed(std::uint64_t seed); // tests
    [[nodiscard]] const AiStats& Stats() const;
    void ForEachBrain(const std::function<void(const AiDebug&)>& fn) const;
    // Status of the entries of the entity's behavior; null without one that runs.
    [[nodiscard]] const AiDebug* Debug(Entity entity) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace Engine
