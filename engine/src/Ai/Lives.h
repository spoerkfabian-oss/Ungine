#pragma once
#include "Engine/Ai/AiSystem.h"
#include "Engine/Scene/Components.h"

#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace Engine {

class PhysicsWorld;

// Who has Health: loses it, dies once, falls over, lives again or goes. Part of the AiSystem, which
// calls Update first in its own.
class Lives {
public:
    // The entity whose Health a hit on `hit` costs: itself or the nearest one above. NullEntity: none.
    [[nodiscard]] static Entity Owner(const Registry& registry, Entity hit);
    [[nodiscard]] static bool   Dead(const Registry& registry, Entity entity); // or what it is a part of; false without Health

    // Takes `amount` away. False: it is dead already (the hit does not count).
    bool Hurt(Registry& registry, Entity hit, float amount, Entity from);
    // `removing`: called before a dead entity is destroyed (Health::removeAfter).
    // `resting`: the AI of the entity stops what it does (before its components change).
    void Update(Scene& scene, double clock, PhysicsWorld* physics, const std::function<void(Entity)>& resting, std::vector<AiEvent>& events,
                const std::function<void(Scene&, Entity)>& removing = {});
    void Clear() { m_Lives.clear(); }

private:
    struct Life {
        bool      known = false, dead = false, seen = false;
        Transform start{}; // where it was at first: it lives again there
        double    diedAt       = 0.0;
        Entity    lastAttacker = NullEntity;
        std::optional<CharacterController> character{}; // while it lies there as a body
        std::optional<NavAgent>            agent{};
    };
    static void FallOver(Scene& scene, Entity entity, Life& life);
    static void StandUp(Scene& scene, Entity entity, Life& life);

    std::unordered_map<Entity, Life> m_Lives;
};

} // namespace Engine
