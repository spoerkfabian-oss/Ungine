#include "Lives.h"

#include "Engine/Core/MathUtil.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Scene.h"

#include <algorithm>
#include <utility>

namespace Engine {

namespace {
constexpr float kBodyMass = 70.0f;               // kg of somebody who fell over
constexpr float kTilt     = glm::radians(12.0f); // so that it cannot keep its balance

bool Empty(const Health& health) { return !(health.current > 0.0f); }

glm::vec3 PlaceOf(const Registry& registry, Entity e) { return glm::vec3(registry.Get<WorldTransform>(e).matrix[3]); }
} // namespace

Entity Lives::Owner(const Registry& registry, Entity hit)
{
    for (Entity e = hit; e != NullEntity && registry.Valid(e); e = registry.Get<Hierarchy>(e).parent)
        if (registry.Has<Health>(e))
            return e;
    return NullEntity;
}

bool Lives::Dead(const Registry& registry, Entity entity)
{
    const Entity owner = Owner(registry, entity);
    return owner != NullEntity && Empty(registry.Get<Health>(owner));
}

bool Lives::Hurt(Registry& registry, Entity hit, float amount, Entity from)
{
    const Entity owner = Owner(registry, hit);
    if (owner == NullEntity)
        return true;
    Health& health = registry.Get<Health>(owner);
    if (Empty(health))
        return false;
    if (amount > 0.0f) {
        health.current              = std::max(health.current - amount, 0.0f);
        m_Lives[owner].lastAttacker = from;
    }
    return true;
}

void Lives::FallOver(Scene& scene, Entity entity, Life& life)
{
    Registry&                  r         = scene.GetRegistry();
    const CharacterController* character = r.TryGet<CharacterController>(entity);
    if (!character || r.Has<PlayerController>(entity) || r.Has<RigidBody>(entity) || r.Has<Collider>(entity))
        return;
    life.character = *character;
    if (const auto* agent = r.TryGet<NavAgent>(entity))
        life.agent = *agent;
    r.Remove<CharacterController>(entity);
    if (life.agent)
        r.Remove<NavAgent>(entity);
    const float radius = std::clamp(Finite(life.character->radius, 0.3f), 0.01f, 100.0f);
    const float height = std::clamp(Finite(life.character->height, 1.8f), 2.0f * radius, 1000.0f);
    Collider    body;
    body.shape      = ColliderShape::Capsule;
    body.radius     = radius;
    body.halfHeight = std::max(0.5f * height - radius, 0.01f);
    body.center     = {0.0f, 0.5f * height, 0.0f};
    r.Emplace<Collider>(entity, std::move(body));
    r.Emplace<RigidBody>(entity, RigidBody{.type = BodyType::Dynamic, .mass = kBodyMass});

    glm::vec3 away(r.Get<WorldTransform>(entity).matrix[2]); // backwards
    if (life.lastAttacker != entity && r.Valid(life.lastAttacker) && r.Has<WorldTransform>(life.lastAttacker))
        away = PlaceOf(r, entity) - PlaceOf(r, life.lastAttacker);
    away.y = 0.0f;
    if (!IsFinite(away) || !(glm::length(away) > 1e-3f))
        away = {0.0f, 0.0f, 1.0f};
    glm::vec3 axis = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), glm::normalize(away));
    if (const Entity parent = r.Get<Hierarchy>(entity).parent; parent != NullEntity) // in the parent's space
        axis = glm::transpose(glm::mat3(r.Get<WorldTransform>(parent).matrix)) * axis;
    if (IsFinite(axis) && glm::length(axis) > 1e-6f) {
        Transform& t = scene.EditTransform(entity);
        t.rotation   = glm::normalize(glm::angleAxis(kTilt, glm::normalize(axis)) * t.rotation);
    }
}

void Lives::StandUp(Scene& scene, Entity entity, Life& life)
{
    if (!life.character)
        return;
    Registry& r = scene.GetRegistry();
    r.Remove<RigidBody>(entity);
    r.Remove<Collider>(entity);
    if (!r.Has<CharacterController>(entity))
        r.Emplace<CharacterController>(entity, *life.character);
    if (life.agent && !r.Has<NavAgent>(entity))
        r.Emplace<NavAgent>(entity, *life.agent);
    life.character.reset();
    life.agent.reset();
    scene.EditTransform(entity).rotation = life.start.rotation;
}

void Lives::Update(Scene& scene, double clock, PhysicsWorld* physics, const std::function<void(Entity)>& resting, std::vector<AiEvent>& events,
                   const std::function<void(Scene&, Entity)>& removing)
{
    Registry&           r = scene.GetRegistry();
    std::vector<Entity> all;
    r.ViewOf<Health, WorldTransform>().Each([&](Entity e, const Health&, const WorldTransform&) { all.push_back(e); });
    bool moved = false;
    for (const Entity e : all) {
        if (!r.Valid(e)) // went with a parent that was removed
            continue;
        Life& life = m_Lives[e];
        life.seen  = true;
        if (!std::exchange(life.known, true))
            life.start = r.Get<Transform>(e);
        const Health health = r.Get<Health>(e);
        if (!Empty(health)) {
            if (std::exchange(life.dead, false)) { // a script gave it hit points
                StandUp(scene, e, life);
                moved = true;
                events.push_back({.kind = AiEvent::Kind::Respawned, .entity = e, .place = PlaceOf(r, e)});
            }
            continue;
        }
        if (!life.dead) {
            life.dead   = true;
            life.diedAt = clock;
            resting(e);
            if (physics)
                physics->SetCharacterInput(e, glm::vec3(0.0f), false);
            events.push_back({.kind = AiEvent::Kind::Died, .entity = e, .other = r.Valid(life.lastAttacker) ? life.lastAttacker : NullEntity,
                              .place = PlaceOf(r, e)});
            if (health.fallOver) {
                FallOver(scene, e, life);
                moved = true;
            }
            continue;
        }
        const double dead = clock - life.diedAt;
        if (health.respawnAfter > 0.0f && dead >= static_cast<double>(health.respawnAfter)) {
            life.dead = false;
            StandUp(scene, e, life);
            Transform& t             = scene.EditTransform(e);
            t.position               = life.start.position;
            t.rotation               = life.start.rotation;
            r.Get<Health>(e).current = std::max(Finite(health.max, 100.0f), 1.0f);
            scene.UpdateTransforms();
            events.push_back({.kind = AiEvent::Kind::Respawned, .entity = e, .place = PlaceOf(r, e)});
        } else if (!(health.respawnAfter > 0.0f) && health.removeAfter > 0.0f && dead >= static_cast<double>(health.removeAfter)) {
            if (removing)
                removing(scene, e);
            scene.DestroyEntity(e);
        }
    }
    std::erase_if(m_Lives, [](auto& entry) { return !std::exchange(entry.second.seen, false); });
    if (moved)
        scene.UpdateTransforms();
}

} // namespace Engine
