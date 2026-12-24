#include "Engine/AI/AiWorld.h"

#include "Engine/Core/FileReloadCache.h"
#include "Engine/Core/FlatMap.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/MathUtil.h"
#include "Engine/Core/Platform.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <random>
#include <utility>

namespace Engine {

namespace {

constexpr float  kLookInterval   = 0.1f;  // s between two looks of an entity
constexpr int    kMaxLooks       = 4;     // others checked with rays per look (the nearest)
constexpr float  kFollowSight    = 0.5f;  // s it still knows the way of what just went behind a corner
constexpr float  kAlertInterval  = 2.0f;
constexpr float  kWallDamping    = 0.5f;  // of a noise's range
constexpr float  kStepInterval   = 0.35f; // s between two noises of the player's steps
constexpr float  kStepRange      = 2.2f;  // m heard per m/s
constexpr float  kChanceInterval = 1.0f;  // s a roll of a Chance condition holds
constexpr float  kTurnSpeed      = glm::radians(540.0f); // without a CharacterController
constexpr double kNever          = -1e9;
constexpr float  kReachHeight    = 2.5f; // m of height that still count as "there"

glm::vec3 PositionOf(const Registry& r, Entity e) { return glm::vec3(r.Get<WorldTransform>(e).matrix[3]); }

glm::vec3 ForwardOf(const Registry& r, Entity e)
{
    const glm::vec3 f = -glm::vec3(r.Get<WorldTransform>(e).matrix[2]);
    const float     l = glm::length(f);
    return l > 1e-6f && IsFinite(f) ? f / l : glm::vec3(0.0f, 0.0f, -1.0f);
}

float YawTo(const glm::vec3& direction) { return std::atan2(-direction.x, -direction.z); }
float Flat(const glm::vec3& v) { return glm::length(glm::vec2(v.x, v.z)); }
float WrapAngle(float a) { return std::remainder(a, glm::two_pi<float>()); }

// Heights above the entity: the middle and the head.
std::pair<float, float> BodyHeights(const Registry& r, Entity e)
{
    if (const auto* c = r.TryGet<CharacterController>(e); c && std::isfinite(c->height) && c->height > 0.0f)
        return {0.5f * c->height, 0.9f * c->height};
    return {0.5f, 0.5f};
}

bool Dead(const Health& h) { return !(h.current > 0.0f); } // NaN is dead too

struct Tree {
    struct Entry {
        const BehaviorNode* node = nullptr;
        std::uint32_t       end  = 0; // behind its last descendant
    };
    BehaviorAsset      asset;
    std::vector<Entry> entries; // in the order of the list

    explicit Tree(BehaviorAsset a) : asset(std::move(a)) { Add(asset.root); }
    Tree(const Tree&)            = delete;
    Tree& operator=(const Tree&) = delete;

private:
    void Add(const BehaviorNode& node)
    {
        const std::size_t own = entries.size();
        entries.push_back({&node, 0});
        for (const BehaviorNode& child : node.children)
            Add(child);
        entries[own].end = static_cast<std::uint32_t>(entries.size());
    }
};

struct EntryState {
    bool          running = false;
    double         started = 0.0f;
    double         ended   = kNever;
    std::uint32_t child   = 0;      // Sequence, Random: the entry that runs
    int           phase   = 0;
    double         timer   = 0.0f;   // Patrol: waits until
    std::size_t   place   = 0;      // Patrol: next place (kept over interruptions)
    glm::vec3     goal{0.0f};
    float         yaw      = 0.0f;
    float         roll     = 0.0f;  // of Chance
    double         rolledAt = kNever;
};

struct Brain {
    Entity                      entity = NullEntity;
    bool                        seen   = false; // by this Update
    std::string                 file;
    std::shared_ptr<const Tree> tree;
    std::vector<EntryState>     entries;
    FlatMap<std::string, float> values;
    glm::vec3                   home{0.0f};

    // What it noticed.
    Entity    target       = NullEntity;
    bool      sees         = false;
    glm::vec3 targetPosition{0.0f};
    double     seenAt       = kNever;
    Entity    candidate    = NullEntity; // in sight, not noticed yet
    double     candidateAt  = 0.0f;
    bool      heard        = false;
    bool      noiseInUse   = false; // an entry looks after it
    glm::vec3 noise{0.0f};
    double     heardAt      = kNever;
    double     hitAt        = kNever;
    double     nextLook     = 0.0f;
    double     nextAlert    = 0.0f;

    // How it moves.
    static constexpr std::uint32_t kNobody = ~0u;
    std::uint32_t        walker = kNobody; // the entry that walks
    bool                 direct = false;   // straight ahead, without the navmesh
    glm::vec3            asked{0.0f};
    double                askedAt = kNever;
    glm::vec3            stuckFrom{0.0f};
    double                stuckAt = 0.0f;
    float                ownSpeed     = 3.0f; // of its NavAgent
    float                appliedSpeed = -1.0f;
    std::optional<float> wantYaw;

    AiDebug debug;
};

struct Life {
    bool                               seen  = false;
    bool                               dead  = false;
    double                              diedAt = 0.0f;
    Entity                             lastAttacker = NullEntity;
    glm::vec3                          position{0.0f}; // local, of the first Update
    glm::quat                          rotation{1.0f, 0.0f, 0.0f, 0.0f};
    std::optional<CharacterController> character; // while it lies on the ground
    std::optional<NavAgent>            agent;
};

} // namespace

struct AiWorld::Impl {
    EventBus*        events     = nullptr;
    PhysicsWorld*    physics    = nullptr;
    NavigationWorld* navigation = nullptr;

    double               clock = 0.0;
    std::map<Entity, Brain> brains; // stable addresses, stable order
    std::map<Entity, Life>  lives;
    std::vector<AiEvent>    queue;  // published at the end of Update / of the call
    std::mt19937_64         random{std::random_device{}()};
    AiStats                 stats;

    struct File {
        std::shared_ptr<const Tree> tree;
        bool                        failed = false;
    };
    std::map<std::string, File> files;
    FileReloadCache             watched{1.0, [this] { return clock; }};

    struct Step { // the player's figure
        Entity entity = NullEntity;
        double  next   = 0.0f;
    } step;

    struct Other { // that can be noticed
        Entity    entity = NullEntity;
        glm::vec3 position{0.0f};
        glm::vec3 middle{0.0f};
        glm::vec3 head{0.0f};
    };
    std::vector<Other> others;

    float Unit() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(random); }

    void Publish()
    {
        const std::vector<AiEvent> now = std::exchange(queue, {});
        if (events)
            for (const AiEvent& e : now)
                events->Publish(e);
    }

    // --- Files ---

    void Load(const std::string& path, File& file)
    {
        watched.MarkLoaded(path);
        std::string error;
        if (auto asset = LoadBehavior(PathFromUtf8(path), &error)) {
            file.failed = false;
            if (!file.tree || !(file.tree->asset == *asset))
                file.tree = std::make_shared<const Tree>(std::move(*asset));
        } else {
            file.failed = true; // the last good version goes on
            ENGINE_ERROR("Behavior {}", error);
        }
    }

    std::shared_ptr<const Tree> TreeOf(const std::string& path)
    {
        if (path.empty())
            return nullptr;
        const auto [it, added] = files.try_emplace(path);
        if (added)
            Load(path, it->second);
        return it->second.tree;
    }

    // --- Noticing ---

    // Whether nothing but the two themselves is between the points.
    bool Clear(const Scene& scene, const glm::vec3& from, const glm::vec3& to, Entity self, Entity other)
    {
        if (!physics)
            return true;
        const Registry& r         = scene.GetRegistry();
        glm::vec3       origin    = from;
        const float     length    = glm::distance(from, to);
        if (!(length > 1e-3f))
            return true;
        const glm::vec3 direction = (to - from) / length;
        float           left      = length - 0.01f;
        for (int i = 0; i < 8 && left > 0.0f; ++i) { // own parts (a weapon, a hat) do not block
            ++stats.rays;
            const auto hit = physics->Raycast(origin, direction, left, self);
            if (!hit)
                return true;
            const auto part = [&](Entity of) {
                return of != NullEntity && r.Valid(hit->entity) && (hit->entity == of || scene.IsAncestor(of, hit->entity));
            };
            if (part(other))
                return true;
            if (!part(self))
                return false;
            const float advance = hit->distance + 0.02f;
            origin += direction * advance;
            left -= advance;
        }
        return left <= 0.0f;
    }

    void Notice(Brain& b, Entity target, const glm::vec3& position)
    {
        const bool changed = b.target != target;
        b.target         = target;
        b.targetPosition = position;
        b.seenAt         = clock;
        if (changed)
            queue.push_back({.type = AiEvent::Type::TargetSeen, .entity = b.entity, .other = target});
    }

    void Forget(Brain& b)
    {
        if (b.target != NullEntity)
            queue.push_back({.type = AiEvent::Type::TargetLost, .entity = b.entity, .other = b.target});
        b.target = NullEntity;
        b.sees   = false;
    }

    void CollectOthers(Scene& scene)
    {
        Registry& r = scene.GetRegistry();
        others.clear();
        const auto add = [&](Entity e) {
            if (TeamOf(scene, e) == kTeamNeutral || !Alive(scene, e))
                return;
            const glm::vec3 position = PositionOf(r, e);
            if (!IsFinite(position))
                return;
            const auto [middle, head] = BodyHeights(r, e);
            others.push_back({e, position, position + glm::vec3(0.0f, middle, 0.0f), position + glm::vec3(0.0f, head, 0.0f)});
        };
        r.ViewOf<Health, WorldTransform>().Each([&](Entity e, const Health&, const WorldTransform&) { add(e); });
        r.ViewOf<PlayerController, WorldTransform>().Each([&](Entity e, const PlayerController&, const WorldTransform&) {
            if (!r.Has<Health>(e))
                add(e);
        });
    }

    void Look(Scene& scene, Brain& b, const AiSenses& senses)
    {
        const Registry& r = scene.GetRegistry();
        const glm::vec3 eye     = b.debug.eye;
        const glm::vec3 forward = b.debug.forward;
        const float     range   = std::max(Finite(senses.sightRange, 0.0f), 0.0f);
        const float     near    = std::max(Finite(senses.proximity, 0.0f), 0.0f);
        const float     cosine  = std::cos(std::clamp(Finite(senses.sightAngle, 0.0f), 0.0f, glm::two_pi<float>()) * 0.5f);

        struct Hit {
            const Other* other = nullptr;
            float        distance = 0.0f;
            bool         close    = false;
        };
        std::vector<Hit> hits;
        const Other*     current = nullptr;
        for (const Other& o : others) {
            if (o.entity == b.target)
                current = &o;
            if (o.entity == b.entity || !Hostile(scene, b.entity, o.entity))
                continue;
            const glm::vec3 to       = o.middle - eye;
            const float     distance = glm::length(to);
            const bool      close    = glm::distance(o.position, PositionOf(r, b.entity)) <= near;
            if (close || (distance <= range && glm::dot(to, forward) >= cosine * distance))
                hits.push_back({&o, distance, close});
        }
        // The known target first: it keeps being the target while it is in sight.
        std::ranges::sort(hits, [&](const Hit& x, const Hit& y) {
            const bool a = x.other == current, c = y.other == current;
            return a != c ? a : x.distance < y.distance;
        });
        const Hit* found = nullptr;
        for (std::size_t i = 0; i < hits.size() && i < kMaxLooks && !found; ++i)
            if (Clear(scene, eye, hits[i].other->head, b.entity, hits[i].other->entity) ||
                Clear(scene, eye, hits[i].other->middle, b.entity, hits[i].other->entity))
                found = &hits[i];

        if (!found) {
            b.candidate = NullEntity;
            b.sees      = false;
            if (current && clock - b.seenAt < kFollowSight)
                b.targetPosition = current->position;
            return;
        }
        const Entity e = found->other->entity;
        if (e != b.target && !found->close) { // it takes a moment
            if (b.candidate != e) {
                b.candidate   = e;
                b.candidateAt = clock;
            }
            if (clock - b.candidateAt < Finite(senses.reaction, 0.0f))
                return;
        }
        const bool first = !b.sees || b.target != e;
        Notice(b, e, found->other->position);
        b.sees      = true;
        b.candidate = NullEntity;
        if (first)
            b.nextAlert = clock;
        if (senses.alertRange > 0.0f && clock >= b.nextAlert) {
            b.nextAlert = clock + kAlertInterval;
            Alert(scene, b, senses.alertRange);
        }
    }

    // Tells the others of its team. They do not pass it on: only what one sees itself is told.
    void Alert(Scene& scene, const Brain& from, float range)
    {
        const Registry& r    = scene.GetRegistry();
        const glm::vec3 at   = PositionOf(r, from.entity);
        const auto      team = TeamOf(scene, from.entity);
        for (auto& [e, b] : brains)
            if (&b != &from && !b.sees && r.Valid(e) && r.Has<AiSenses>(e) && TeamOf(scene, e) == team && Alive(scene, e) &&
                glm::distance(PositionOf(r, e), at) <= range)
                Notice(b, from.target, from.targetPosition);
    }

    void Sense(Scene& scene, Brain& b, const AiSenses& senses)
    {
        const Registry& r = scene.GetRegistry();
        if (b.target != NullEntity && (!r.Valid(b.target) || !Alive(scene, b.target) || !Hostile(scene, b.entity, b.target)))
            Forget(b);
        if (clock >= b.nextLook) {
            b.nextLook = clock + kLookInterval;
            Look(scene, b, senses);
        }
        const float memory = std::max(Finite(senses.memory, 0.0f), 0.0f);
        if (b.target != NullEntity && !b.sees && clock - b.seenAt > memory)
            Forget(b);
        if (b.heard && !b.noiseInUse && clock - b.heardAt > memory)
            b.heard = false;
    }

    // --- Moving ---

    enum class Walk : std::uint8_t { Walking, Arrived, Failed };

    void StopWalking(Brain& b)
    {
        if (b.walker == Brain::kNobody)
            return;
        b.walker = Brain::kNobody;
        if (navigation)
            navigation->StopMovement(b.entity);
        if (physics)
            physics->SetCharacterInput(b.entity, glm::vec3(0.0f), false);
        b.askedAt = kNever;
    }

    float Speed(Registry& r, Brain& b, float wanted)
    {
        auto* agent = r.TryGet<NavAgent>(b.entity);
        if (!agent)
            return wanted > 0.0f ? wanted : b.ownSpeed;
        if (agent->maxSpeed != b.appliedSpeed) // set from outside (a script): that is its own speed now
            b.ownSpeed = std::clamp(Finite(agent->maxSpeed, 3.0f), 0.0f, 100.0f);
        const float speed = wanted > 0.0f ? wanted : b.ownSpeed;
        agent->maxSpeed = b.appliedSpeed = speed;
        return speed;
    }

    Walk WalkTo(Scene& scene, Brain& b, std::uint32_t entry, const glm::vec3& goal, float within, float speed, float dt)
    {
        Registry&       r        = scene.GetRegistry();
        const glm::vec3 position = PositionOf(r, b.entity);
        const glm::vec3 way      = goal - position;
        if (!IsFinite(way))
            return Walk::Failed;
        within = std::max(within, 0.1f);
        if (Flat(way) <= within && std::abs(way.y) < kReachHeight) {
            StopWalking(b);
            return Walk::Arrived;
        }
        const bool begins = b.walker != entry;
        b.walker          = entry;
        speed             = Speed(r, b, speed);
        if (navigation && navigation->HasAgent(b.entity)) {
            const bool moved = glm::distance(goal, b.asked) > 0.3f && clock - b.askedAt > 0.15f;
            if (begins || b.direct || moved || b.askedAt == kNever) {
                navigation->MoveTo(b.entity, goal, within);
                b.asked   = goal;
                b.askedAt = clock;
                b.direct  = false;
                return Walk::Walking;
            }
            switch (navigation->MoveStatus(b.entity)) {
            case NavMoveStatus::Arrived: return Walk::Arrived;
            case NavMoveStatus::Failed: return Walk::Failed;
            default: return Walk::Walking;
            }
        }
        if (begins || !b.direct || Flat(position - b.stuckFrom) > 0.2f) {
            b.stuckFrom = position;
            b.stuckAt   = clock;
        } else if (clock - b.stuckAt > 1.0f) {
            return Walk::Failed;
        }
        b.direct = true;
        const glm::vec3 direction = glm::vec3(way.x, 0.0f, way.z) / std::max(Flat(way), 1e-4f);
        if (physics && physics->GetCharacterState(b.entity)) {
            physics->SetCharacterInput(b.entity, direction * speed, false);
        } else if (!r.Has<CharacterController>(b.entity)) {
            const glm::vec3 offset = direction * std::min(speed * dt, Flat(way));
            const glm::mat4 parent = ParentMatrix(r, b.entity);
            scene.EditTransform(b.entity).position += glm::vec3(glm::inverse(parent) * glm::vec4(offset, 0.0f));
            b.wantYaw = b.wantYaw.value_or(YawTo(direction));
        }
        return Walk::Walking;
    }

    static glm::mat4 ParentMatrix(const Registry& r, Entity e)
    {
        const Entity parent = r.Get<Hierarchy>(e).parent;
        return parent != NullEntity && r.Valid(parent) ? r.Get<WorldTransform>(parent).matrix : glm::mat4(1.0f);
    }

    // Turns towards the wanted direction, else the one it walks in.
    void Turn(Scene& scene, Brain& b, float dt)
    {
        Registry&                           r         = scene.GetRegistry();
        const CharacterController*          character = r.TryGet<CharacterController>(b.entity);
        const std::optional<CharacterState> state = character && physics ? physics->GetCharacterState(b.entity) : std::nullopt;
        const float walking = state ? Flat(state->velocity - state->groundVelocity) : 0.0f;
        if (!b.wantYaw && walking > 0.3f)
            b.wantYaw = YawTo(state->velocity - state->groundVelocity);
        if (!b.wantYaw)
            return;
        const float yaw = *b.wantYaw;
        if (state && character->rotation == CharacterRotation::Script) {
            physics->SetCharacterYaw(b.entity, yaw);
            return;
        }
        if (state && character->rotation != CharacterRotation::None && walking > 0.3f)
            return; // the controller turns it
        if (!state && b.walker != Brain::kNobody && !b.direct)
            return; // the crowd agent does
        const float now   = YawTo(ForwardOf(r, b.entity));
        const float turn  = std::clamp(WrapAngle(yaw - now), -kTurnSpeed * dt, kTurnSpeed * dt);
        if (std::abs(turn) < 1e-3f)
            return;
        const glm::mat4 parent = ParentMatrix(r, b.entity);
        const glm::vec3 up     = glm::inverse(glm::mat3(parent)) * glm::vec3(0.0f, 1.0f, 0.0f);
        if (!IsFinite(up) || !(glm::length(up) > 1e-6f))
            return;
        Transform& t = scene.EditTransform(b.entity);
        t.rotation   = glm::normalize(glm::angleAxis(turn, glm::normalize(up)) * t.rotation);
    }

    std::optional<glm::vec3> Somewhere(const Registry& r, Brain& b, float radius)
    {
        radius = std::max(radius, 0.5f);
        if (navigation && navigation->HasAgent(b.entity)) {
            const auto* agent   = r.TryGet<NavAgent>(b.entity);
            const auto  profile = agent ? navigation->Settings().Profile(agent->profile) : std::nullopt;
            return navigation->RandomPointInRadius(b.home, radius, static_cast<std::uint32_t>(profile.value_or(0)),
                                                   agent ? agent->areaMask : 0xFFFFFFFFu);
        }
        const float angle    = Unit() * glm::two_pi<float>();
        const float distance = radius * std::sqrt(Unit());
        return b.home + glm::vec3(std::cos(angle), 0.0f, std::sin(angle)) * distance;
    }

    // --- The list ---

    bool Holds(const Scene& scene, Brain& b, std::uint32_t index, const BehaviorCondition& c)
    {
        const Registry& r     = scene.GetRegistry();
        EntryState&     state = b.entries[index];
        bool            holds = false;
        switch (c.check) {
        case BehaviorCheck::SeesTarget: holds = b.sees; break;
        case BehaviorCheck::KnowsTarget: holds = b.target != NullEntity; break;
        case BehaviorCheck::HeardNoise: holds = b.heard; break;
        case BehaviorCheck::WasHit: holds = clock - b.hitAt <= c.number; break;
        case BehaviorCheck::TargetWithin:
            holds = b.target != NullEntity && glm::distance(b.targetPosition, PositionOf(r, b.entity)) <= c.number;
            break;
        case BehaviorCheck::HealthBelow: {
            const auto* health = r.TryGet<Health>(b.entity);
            holds              = health && health->max > 0.0f && health->current < health->max * c.number * 0.01f;
            break;
        }
        case BehaviorCheck::Value: {
            const auto  it    = b.values.find(c.name);
            const float value = it != b.values.end() ? it->second : 0.0f;
            switch (c.compare) {
            case BehaviorCompare::Less: holds = value < c.number; break;
            case BehaviorCompare::LessEqual: holds = value <= c.number; break;
            case BehaviorCompare::Equal: holds = value == c.number; break;
            case BehaviorCompare::NotEqual: holds = value != c.number; break;
            case BehaviorCompare::GreaterEqual: holds = value >= c.number; break;
            case BehaviorCompare::Greater: holds = value > c.number; break;
            }
            break;
        }
        // These two decide about the start only.
        case BehaviorCheck::Chance:
            if (state.running)
                return true;
            if (clock - state.rolledAt >= kChanceInterval) {
                state.roll     = Unit();
                state.rolledAt = clock;
            }
            holds = state.roll * 100.0f < c.number;
            break;
        case BehaviorCheck::Cooldown:
            if (state.running)
                return true;
            holds = clock - state.ended >= c.number;
            break;
        }
        return holds != c.negate;
    }

    void Finish(Brain& b, std::uint32_t index)
    {
        EntryState& state = b.entries[index];
        state.running     = false;
        state.ended       = clock;
        state.rolledAt    = kNever;
        if (b.walker == index)
            StopWalking(b);
    }

    // Ends the entry and what runs below it.
    void Abort(Brain& b, std::uint32_t index)
    {
        for (std::uint32_t i = index; i < b.tree->entries[index].end; ++i)
            if (b.entries[i].running) {
                Finish(b, i);
                b.debug.status[i] = BehaviorStatus::Idle;
            }
    }

    BehaviorStatus Tick(Scene& scene, Brain& b, std::uint32_t index, float dt)
    {
        const BehaviorNode& node  = *b.tree->entries[index].node;
        EntryState&         state = b.entries[index];
        BehaviorStatus&     shown = b.debug.status[index];
        const bool holds = std::ranges::all_of(node.conditions, [&](const BehaviorCondition& c) { return Holds(scene, b, index, c); });
        if (!holds) {
            Abort(b, index);
            return shown = BehaviorStatus::Failed;
        }
        const bool begins = !state.running;
        if (begins) {
            state.running = true;
            state.started = clock;
            state.phase   = 0;
        }
        const bool noise = std::ranges::any_of(
            node.conditions, [](const BehaviorCondition& c) { return c.check == BehaviorCheck::HeardNoise && !c.negate; });
        if (noise)
            b.noiseInUse = true;
        const BehaviorStatus result = Run(scene, b, index, node, state, begins, dt);
        if (result != BehaviorStatus::Running) {
            Finish(b, index);
            if (noise)
                b.heard = false; // looked after
        }
        return shown = result;
    }

    BehaviorStatus Run(Scene& scene, Brain& b, std::uint32_t index, const BehaviorNode& node, EntryState& state, bool begins, float dt)
    {
        const std::vector<Tree::Entry>& entries = b.tree->entries;
        const std::uint32_t             end     = entries[index].end;
        Registry&                       r       = scene.GetRegistry();
        const float                     passed  = static_cast<float>(clock - state.started);
        const auto next = [&](std::uint32_t child) { // the next entry that is switched on
            while (child < end && !entries[child].node->enabled)
                child = entries[child].end;
            return child;
        };
        const auto face = [&] {
            const glm::vec3 to = b.targetPosition - PositionOf(r, b.entity);
            if (Flat(to) > 0.05f)
                b.wantYaw = YawTo(to);
        };

        switch (node.kind) {
        case BehaviorKind::First:
            for (std::uint32_t c = next(index + 1); c < end; c = next(entries[c].end)) {
                const BehaviorStatus result = Tick(scene, b, c, dt);
                if (result == BehaviorStatus::Failed)
                    continue;
                for (std::uint32_t below = entries[c].end; below < end; below = entries[below].end)
                    Abort(b, below);
                return result;
            }
            return BehaviorStatus::Failed;

        case BehaviorKind::Sequence:
            if (begins)
                state.child = index + 1;
            for (std::uint32_t c = next(state.child); c < end; c = next(entries[c].end)) {
                state.child                 = c;
                const BehaviorStatus result = Tick(scene, b, c, dt);
                if (result != BehaviorStatus::Done)
                    return result;
            }
            return BehaviorStatus::Done;

        case BehaviorKind::Random: {
            if (begins) {
                std::vector<std::uint32_t> children;
                for (std::uint32_t c = next(index + 1); c < end; c = next(entries[c].end))
                    if (std::ranges::all_of(entries[c].node->conditions,
                                            [&](const BehaviorCondition& condition) { return Holds(scene, b, c, condition); }))
                        children.push_back(c);
                if (children.empty())
                    return BehaviorStatus::Failed;
                state.child = children[std::min(static_cast<std::size_t>(Unit() * static_cast<float>(children.size())), children.size() - 1)];
            }
            return Tick(scene, b, state.child, dt);
        }

        case BehaviorKind::Move: {
            const bool follows = node.goal == BehaviorGoal::Target || node.goal == BehaviorGoal::Noise;
            switch (node.goal) {
            case BehaviorGoal::Target:
                if (b.target == NullEntity)
                    return BehaviorStatus::Failed;
                state.goal = b.targetPosition;
                break;
            case BehaviorGoal::Noise:
                if (b.heardAt == kNever)
                    return BehaviorStatus::Failed;
                state.goal = b.noise;
                break;
            case BehaviorGoal::Home: state.goal = b.home; break;
            case BehaviorGoal::Random:
                if (begins) {
                    const auto place = Somewhere(r, b, node.distance);
                    if (!place)
                        return BehaviorStatus::Failed;
                    state.goal = *place;
                }
                break;
            }
            const float within = node.goal == BehaviorGoal::Random ? 0.5f : node.distance;
            switch (WalkTo(scene, b, index, state.goal, within, node.speed, dt)) {
            case Walk::Walking: return BehaviorStatus::Running;
            case Walk::Arrived: return BehaviorStatus::Done;
            // Out of reach (on a roof): it went as near as it could.
            case Walk::Failed: return follows ? BehaviorStatus::Done : BehaviorStatus::Failed;
            }
            return BehaviorStatus::Failed;
        }

        case BehaviorKind::Patrol: {
            if (state.phase == 2) { // stands at a place
                if (clock < state.timer)
                    return BehaviorStatus::Running;
                state.phase = 0;
            }
            if (state.phase == 0) { // where to
                std::vector<glm::vec3> places;
                if (!node.name.empty())
                    places = Places(scene, node.name);
                if (!places.empty()) {
                    state.goal = places[state.place % places.size()];
                } else if (const auto place = Somewhere(r, b, node.distance)) {
                    state.goal = *place;
                } else {
                    state.goal = b.home;
                }
                state.phase = 1;
            }
            const Walk walk = WalkTo(scene, b, index, state.goal, 0.6f, node.speed, dt);
            if (walk != Walk::Walking) {
                StopWalking(b);
                ++state.place;
                state.phase = 2;
                state.timer = clock + std::max(node.seconds, walk == Walk::Failed ? 0.5f : 0.0f);
            }
            return BehaviorStatus::Running;
        }

        case BehaviorKind::Wait: return passed >= node.seconds ? BehaviorStatus::Done : BehaviorStatus::Running;

        case BehaviorKind::LookAround:
            if (begins)
                state.yaw = YawTo(ForwardOf(r, b.entity));
            if (b.sees)
                face();
            else if (node.seconds > 0.0f)
                b.wantYaw = state.yaw + std::sin(passed / node.seconds * glm::two_pi<float>()) * glm::radians(70.0f);
            return passed >= node.seconds ? BehaviorStatus::Done : BehaviorStatus::Running;

        case BehaviorKind::Attack: {
            if (b.target == NullEntity)
                return BehaviorStatus::Failed;
            face();
            if (begins)
                queue.push_back({.type = AiEvent::Type::Attack, .entity = b.entity, .other = b.target, .amount = node.damage});
            // The hit comes after a moment in which the target can step back.
            if (state.phase == 0 && passed >= std::min(0.3f, node.seconds * 0.4f)) {
                state.phase        = 1;
                const glm::vec3 to = b.targetPosition - PositionOf(r, b.entity);
                if (b.sees && Flat(to) <= node.distance * 1.15f && std::abs(to.y) < kReachHeight)
                    (void)Damage(scene, b.target, node.damage, b.entity);
            }
            return passed >= node.seconds ? BehaviorStatus::Done : BehaviorStatus::Running;
        }

        case BehaviorKind::Face: {
            if (b.target == NullEntity)
                return BehaviorStatus::Failed;
            face();
            const bool there = !b.wantYaw || std::abs(WrapAngle(*b.wantYaw - YawTo(ForwardOf(r, b.entity)))) < glm::radians(8.0f);
            return there ? BehaviorStatus::Done : BehaviorStatus::Running;
        }

        case BehaviorKind::Flee: {
            if (b.target == NullEntity)
                return BehaviorStatus::Failed;
            const glm::vec3 position = PositionOf(r, b.entity);
            glm::vec3       away     = position - b.targetPosition;
            away.y                   = 0.0f;
            if (Flat(away) >= node.distance)
                return BehaviorStatus::Done;
            if (begins || clock >= state.timer) { // again and again: the target follows
                state.timer = clock + 1.0f;
                state.goal  = FleeTo(b, position, Flat(away) > 0.05f ? glm::normalize(away) : -ForwardOf(r, b.entity), node.distance);
            }
            if (WalkTo(scene, b, index, state.goal, 0.6f, node.speed, dt) != Walk::Walking)
                state.timer = std::min(state.timer, clock + 0.25);
            return BehaviorStatus::Running;
        }

        case BehaviorKind::Event:
            if (!node.name.empty())
                queue.push_back({.type = AiEvent::Type::Custom, .entity = b.entity, .other = b.target, .name = node.name});
            return BehaviorStatus::Done;

        case BehaviorKind::SetValue:
            b.values[node.name] = node.number;
            return BehaviorStatus::Done;
        }
        return BehaviorStatus::Failed;
    }

    // Away from the target; around corners when straight on is no way.
    glm::vec3 FleeTo(Brain& b, const glm::vec3& position, const glm::vec3& away, float distance)
    {
        const float step = std::clamp(distance * 0.5f, 2.0f, 8.0f);
        if (!navigation || !navigation->HasAgent(b.entity))
            return position + away * step;
        glm::vec3 best      = position;
        float     bestScore = -1.0f;
        for (const float degrees : {0.0f, 35.0f, -35.0f, 75.0f, -75.0f, 120.0f, -120.0f}) {
            const glm::vec3 direction = glm::angleAxis(glm::radians(degrees), glm::vec3(0.0f, 1.0f, 0.0f)) * away;
            if (const auto place = navigation->ProjectPoint(position + direction * step)) {
                const float score = glm::distance(*place, b.targetPosition);
                if (score > bestScore + 0.5f) {
                    best      = *place;
                    bestScore = score;
                }
            }
        }
        return best;
    }

    // The children of the entity with that name, in their order, else the entity itself.
    static std::vector<glm::vec3> Places(Scene& scene, const std::string& name)
    {
        Registry&     r    = scene.GetRegistry();
        Entity        path = NullEntity;
        std::uint64_t uuid = 0;
        r.ViewOf<Name, Uuid>().Each([&](Entity e, const Name& n, const Uuid& id) {
            if (n.value == name && (path == NullEntity || id.value < uuid)) {
                path = e;
                uuid = id.value;
            }
        });
        std::vector<glm::vec3> places;
        if (path == NullEntity)
            return places;
        for (const Entity child : r.Get<Hierarchy>(path).children)
            places.push_back(PositionOf(r, child));
        if (places.empty())
            places.push_back(PositionOf(r, path));
        return places;
    }

    // --- Brains ---

    Brain& BrainOf(const Registry& r, Entity e)
    {
        const auto [it, added] = brains.try_emplace(e);
        Brain& b               = it->second;
        if (added) {
            b.entity       = e;
            b.debug.entity = e;
            b.home         = PositionOf(r, e);
            b.nextLook     = clock + kLookInterval * Unit(); // not all in the same frame
            if (const auto* agent = r.TryGet<NavAgent>(e))
                b.ownSpeed = std::clamp(Finite(agent->maxSpeed, 3.0f), 0.0f, 100.0f);
        }
        return b;
    }

    void Rest(Brain& b)
    {
        if (b.tree && !b.entries.empty())
            Abort(b, 0);
        StopWalking(b);
        std::ranges::fill(b.debug.status, BehaviorStatus::Idle);
    }

    void Think(Scene& scene, Entity e, float dt)
    {
        Registry& r = scene.GetRegistry();
        Brain&    b = BrainOf(r, e);
        b.seen      = true;
        const AiSenses* senses = r.TryGet<AiSenses>(e);
        const glm::vec3 position = PositionOf(r, e);
        b.debug.forward = ForwardOf(r, e);
        b.debug.eye     = position + glm::vec3(0.0f, senses ? std::clamp(Finite(senses->eyeHeight, 1.6f), 0.0f, 100.0f) : 1.6f, 0.0f);
        b.wantYaw.reset();

        if (!Alive(scene, e) || !IsFinite(position)) {
            Rest(b);
            b.target = b.candidate = NullEntity;
            b.sees = b.heard = false;
        } else {
            if (senses) {
                const AiSenses own = *senses;
                Sense(scene, b, own);
            } else {
                b.target = NullEntity;
                b.sees = b.heard = false;
            }
            const BehaviorTree* behavior = r.TryGet<BehaviorTree>(e);
            const auto          tree     = behavior && behavior->enabled ? TreeOf(behavior->file) : nullptr;
            if (tree != b.tree) {
                Rest(b);
                b.tree = tree;
                b.entries.assign(tree ? tree->entries.size() : 0, {});
                b.debug.status.assign(b.entries.size(), BehaviorStatus::Idle);
            }
            b.noiseInUse = false;
            if (b.tree) {
                std::ranges::fill(b.debug.status, BehaviorStatus::Idle);
                (void)Tick(scene, b, 0, dt);
                Turn(scene, b, dt);
            }
        }
        b.debug.target         = b.target;
        b.debug.sees           = b.sees;
        b.debug.targetPosition = b.targetPosition;
        b.debug.heard          = b.heard;
        b.debug.noise          = b.noise;
    }

    // --- Life ---

    bool Damage(Scene& scene, Entity entity, float amount, Entity from)
    {
        Registry& r = scene.GetRegistry();
        if (!r.Valid(entity) || !std::isfinite(amount) || amount == 0.0f)
            return false;
        Health* health = r.TryGet<Health>(entity);
        if (!health || Dead(*health))
            return false;
        const float max = std::max(Finite(health->max, 100.0f), 0.0f);
        health->current = std::clamp(health->current - amount, 0.0f, std::max(max, std::min(health->current, 1e9f)));
        if (amount < 0.0f)
            return true;
        if (!r.Valid(from))
            from = NullEntity;
        lives[entity].lastAttacker = from;
        queue.push_back({.type = AiEvent::Type::Damaged, .entity = entity, .other = from, .amount = amount});
        if (Dead(*health) || !r.Has<AiSenses>(entity))
            return true;
        Brain& b = BrainOf(r, entity);
        b.hitAt  = clock;
        if (from != NullEntity && !b.sees && Hostile(scene, entity, from) && Alive(scene, from))
            Notice(b, from, PositionOf(r, from));
        return true;
    }

    void FallOver(Scene& scene, Entity e, Life& life)
    {
        Registry&                  r         = scene.GetRegistry();
        const CharacterController* character = r.TryGet<CharacterController>(e);
        if (!character || r.Has<PlayerController>(e) || r.Has<RigidBody>(e) || r.Has<Collider>(e))
            return;
        life.character = *character;
        if (const auto* agent = r.TryGet<NavAgent>(e))
            life.agent = *agent;
        r.Remove<CharacterController>(e);
        if (life.agent)
            r.Remove<NavAgent>(e);
        const float radius = std::clamp(Finite(life.character->radius, 0.3f), 0.01f, 100.0f);
        const float height = std::clamp(Finite(life.character->height, 1.8f), 2.0f * radius, 1000.0f);
        Collider    body;
        body.shape      = ColliderShape::Capsule;
        body.radius     = radius;
        body.halfHeight = std::max(0.5f * height - radius, 0.01f);
        body.center     = {0.0f, 0.5f * height, 0.0f};
        r.Emplace<Collider>(e, std::move(body));
        r.Emplace<RigidBody>(e, RigidBody{.type = BodyType::Dynamic, .mass = 70.0f});
        // Tilted a little, away from who did it: it cannot keep its balance.
        glm::vec3 away = ForwardOf(r, e) * -1.0f;
        if (r.Valid(life.lastAttacker))
            away = PositionOf(r, e) - PositionOf(r, life.lastAttacker);
        away.y = 0.0f;
        if (!(Flat(away) > 1e-3f))
            away = {0.0f, 0.0f, 1.0f};
        const glm::vec3 axis = glm::inverse(glm::mat3(ParentMatrix(r, e))) * glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), glm::normalize(away));
        if (IsFinite(axis) && glm::length(axis) > 1e-6f) {
            Transform& t = scene.EditTransform(e);
            t.rotation   = glm::normalize(glm::angleAxis(glm::radians(12.0f), glm::normalize(axis)) * t.rotation);
        }
    }

    void StandUp(Scene& scene, Entity e, Life& life)
    {
        Registry& r = scene.GetRegistry();
        if (!life.character)
            return;
        r.Remove<RigidBody>(e);
        r.Remove<Collider>(e);
        if (!r.Has<CharacterController>(e))
            r.Emplace<CharacterController>(e, *life.character);
        if (life.agent && !r.Has<NavAgent>(e))
            r.Emplace<NavAgent>(e, *life.agent);
        life.character.reset();
        life.agent.reset();
        scene.EditTransform(e).rotation = life.rotation;
    }

    void UpdateLives(Scene& scene)
    {
        Registry&           r = scene.GetRegistry();
        std::vector<Entity> all;
        r.ViewOf<Health, WorldTransform>().Each([&](Entity e, const Health&, const WorldTransform&) { all.push_back(e); });
        stats.living = 0;
        for (const Entity e : all) {
            if (!r.Valid(e)) // went with a parent that was removed
                continue;
            const auto [it, added] = lives.try_emplace(e);
            Life&  life            = it->second;
            life.seen              = true;
            if (added) {
                life.position = r.Get<Transform>(e).position;
                life.rotation = r.Get<Transform>(e).rotation;
            }
            const Health health = r.Get<Health>(e);
            if (!Dead(health)) {
                ++stats.living;
                if (life.dead) { // a script gave it hit points
                    life.dead = false;
                    StandUp(scene, e, life);
                }
                continue;
            }
            if (!life.dead) {
                life.dead   = true;
                life.diedAt = clock;
                if (physics)
                    physics->SetCharacterInput(e, glm::vec3(0.0f), false);
                queue.push_back({.type = AiEvent::Type::Died, .entity = e, .other = r.Valid(life.lastAttacker) ? life.lastAttacker : NullEntity});
                if (const auto b = brains.find(e); b != brains.end())
                    Rest(b->second);
                if (health.fallOver)
                    FallOver(scene, e, life);
                continue;
            }
            const double dead = clock - life.diedAt;
            if (health.respawnAfter > 0.0f && dead >= health.respawnAfter) {
                life.dead = false;
                StandUp(scene, e, life);
                Transform& t = scene.EditTransform(e);
                t.position   = life.position;
                t.rotation   = life.rotation;
                r.Get<Health>(e).current = std::max(Finite(health.max, 100.0f), 1.0f);
                ++stats.living;
                queue.push_back({.type = AiEvent::Type::Respawned, .entity = e});
            } else if (!(health.respawnAfter > 0.0f) && health.removeAfter > 0.0f && dead >= health.removeAfter) {
                scene.DestroyEntity(e);
            }
        }
        std::erase_if(lives, [](auto& entry) { return !std::exchange(entry.second.seen, false); });
        scene.UpdateTransforms();
    }

    void PlayerSteps(Scene& scene, AiWorld& world)
    {
        if (!physics)
            return;
        Registry& r = scene.GetRegistry();
        struct Noise {
            Entity    entity = NullEntity;
            glm::vec3 position{0.0f};
            float     range = 0.0f;
        };
        std::vector<Noise> noises;
        r.ViewOf<PlayerController, CharacterController, WorldTransform>().Each(
            [&](Entity e, const PlayerController& player, const CharacterController&, const WorldTransform& at) {
                const auto state = physics->GetCharacterState(e);
                if (!state || !state->onGround || state->crouching || !(player.noise > 0.0f))
                    return;
                const float speed = Flat(state->velocity - state->groundVelocity);
                if (speed > 0.5f && (step.entity != e || clock >= step.next))
                    noises.push_back({e, glm::vec3(at.matrix[3]), std::min(speed * kStepRange, 25.0f) * std::min(player.noise, 100.0f)});
            });
        for (const Noise& n : noises) {
            step = {n.entity, clock + kStepInterval};
            world.ReportNoise(scene, n.position, n.range, n.entity);
        }
    }
};

AiWorld::AiWorld(EventBus* events, PhysicsWorld* physics, NavigationWorld* navigation) : m_Impl{std::make_unique<Impl>()}
{
    m_Impl->events     = events;
    m_Impl->physics    = physics;
    m_Impl->navigation = navigation;
}

AiWorld::~AiWorld() = default;

void AiWorld::Reset()
{
    Impl& I = *m_Impl;
    I.brains.clear();
    I.lives.clear();
    I.queue.clear();
    I.others.clear();
    I.files.clear();
    I.watched.Clear();
    I.step  = {};
    I.stats = {};
}

void AiWorld::Update(Scene& scene, float dt)
{
    Impl&      I     = *m_Impl;
    const auto start = std::chrono::steady_clock::now();
    if (!std::isfinite(dt) || dt < 0.0f)
        dt = 0.0f;
    I.clock += dt;
    I.stats.rays = 0;
    scene.UpdateTransforms();
    for (const std::string& path : I.watched.Poll())
        I.Load(path, I.files[path]);

    I.UpdateLives(scene);
    I.PlayerSteps(scene, *this);

    Registry&           r = scene.GetRegistry();
    std::vector<Entity> thinking;
    r.ViewOf<AiSenses, WorldTransform>().Each([&](Entity e, const AiSenses&, const WorldTransform&) { thinking.push_back(e); });
    r.ViewOf<BehaviorTree, WorldTransform>().Each([&](Entity e, const BehaviorTree&, const WorldTransform&) {
        if (!r.Has<AiSenses>(e))
            thinking.push_back(e);
    });
    if (!thinking.empty())
        I.CollectOthers(scene);
    for (const Entity e : thinking)
        I.Think(scene, e, dt);
    std::erase_if(I.brains, [](auto& entry) { return !std::exchange(entry.second.seen, false); });
    scene.UpdateTransforms();

    I.stats.brains   = static_cast<std::uint32_t>(I.brains.size());
    I.stats.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    I.Publish(); // last: a handler may change the scene
}

bool AiWorld::ApplyDamage(Scene& scene, Entity entity, float amount, Entity from)
{
    const bool applied = m_Impl->Damage(scene, entity, amount, from);
    m_Impl->Publish();
    return applied;
}

void AiWorld::ReportNoise(Scene& scene, const glm::vec3& position, float radius, Entity source)
{
    Impl&           I = *m_Impl;
    const Registry& r = scene.GetRegistry();
    if (!IsFinite(position) || !std::isfinite(radius) || radius <= 0.0f)
        return;
    if (!r.Valid(source))
        source = NullEntity;
    for (auto& [e, b] : I.brains) {
        const AiSenses* senses = r.Valid(e) ? r.TryGet<AiSenses>(e) : nullptr;
        if (!senses || e == source || !(senses->hearing > 0.0f) || !Alive(scene, e) ||
            (source != NullEntity && !Hostile(scene, e, source)))
            continue;
        const float     range    = radius * std::min(senses->hearing, 100.0f);
        const glm::vec3 ear      = PositionOf(r, e) + glm::vec3(0.0f, std::clamp(Finite(senses->eyeHeight, 1.6f), 0.0f, 100.0f), 0.0f);
        const glm::vec3 from     = position + glm::vec3(0.0f, 0.3f, 0.0f); // not in the ground
        const float     distance = glm::distance(ear, from);
        if (!(distance <= range) || (distance > range * kWallDamping && !I.Clear(scene, ear, from, e, source)))
            continue;
        b.heard   = true;
        b.noise   = position;
        b.heardAt = I.clock;
    }
}

Entity AiWorld::Strike(Scene& scene, Entity attacker, const glm::vec3& direction, float range, float damage)
{
    Impl&     I = *m_Impl;
    Registry& r = scene.GetRegistry();
    if (!r.Valid(attacker) || !IsFinite(direction) || !(Flat(direction) > 1e-4f) || !std::isfinite(range) || !(damage > 0.0f) ||
        !Alive(scene, attacker))
        return NullEntity;
    scene.UpdateTransforms();
    const glm::vec3 feet    = PositionOf(r, attacker);
    const glm::vec3 from    = feet + glm::vec3(0.0f, BodyHeights(r, attacker).second, 0.0f);
    const glm::vec3 forward = glm::normalize(glm::vec3(direction.x, 0.0f, direction.z));
    const auto      team    = TeamOf(scene, attacker);
    Entity          hit     = NullEntity;
    float           nearest = range;
    r.ViewOf<Health, WorldTransform>().Each([&](Entity e, const Health& health, const WorldTransform& at) {
        const glm::vec3 position(at.matrix[3]);
        const glm::vec3 to = position - feet;
        if (e == attacker || Dead(health) || TeamOf(scene, e) == team || !IsFinite(to) || std::abs(to.y) > kReachHeight)
            return;
        const float distance = Flat(to);
        if (distance > nearest || (distance > 0.5f && glm::dot(to, forward) < 0.6f * distance))
            return;
        if (I.Clear(scene, from, position + glm::vec3(0.0f, BodyHeights(r, e).first, 0.0f), attacker, e)) {
            hit     = e;
            nearest = distance;
        }
    });
    if (hit != NullEntity)
        (void)ApplyDamage(scene, hit, damage, attacker);
    return hit;
}

Entity AiWorld::Target(Entity entity) const
{
    const auto it = m_Impl->brains.find(entity);
    return it != m_Impl->brains.end() ? it->second.target : NullEntity;
}

bool AiWorld::SeesTarget(Entity entity) const
{
    const auto it = m_Impl->brains.find(entity);
    return it != m_Impl->brains.end() && it->second.sees;
}

void AiWorld::SetValue(const Scene& scene, Entity entity, std::string_view name, float value)
{
    const Registry& r = scene.GetRegistry();
    if (r.Valid(entity) && std::isfinite(value) && (r.Has<AiSenses>(entity) || r.Has<BehaviorTree>(entity)))
        m_Impl->BrainOf(r, entity).values[std::string(name)] = value; // BeginPlay runs before the first Update
}

float AiWorld::Value(Entity entity, std::string_view name) const
{
    const auto it = m_Impl->brains.find(entity);
    if (it == m_Impl->brains.end())
        return 0.0f;
    const auto value = it->second.values.find(name);
    return value != it->second.values.end() ? value->second : 0.0f;
}

std::int32_t AiWorld::TeamOf(const Scene& scene, Entity entity)
{
    const Registry& r = scene.GetRegistry();
    if (const auto* health = r.TryGet<Health>(entity))
        return health->team;
    if (r.Has<PlayerController>(entity))
        return kTeamPlayer;
    return r.Has<AiSenses>(entity) || r.Has<BehaviorTree>(entity) ? kTeamEnemies : kTeamNeutral;
}

bool AiWorld::Hostile(const Scene& scene, Entity a, Entity b)
{
    const std::int32_t x = TeamOf(scene, a), y = TeamOf(scene, b);
    return x != y && x != kTeamNeutral && y != kTeamNeutral;
}

bool AiWorld::Alive(const Scene& scene, Entity entity)
{
    const Health* health = scene.GetRegistry().TryGet<Health>(entity);
    return !health || !Dead(*health);
}

void AiWorld::SetRandomSeed(std::uint64_t seed) { m_Impl->random.seed(seed); }

const AiStats& AiWorld::Stats() const { return m_Impl->stats; }

void AiWorld::ForEachBrain(const std::function<void(const AiDebug&)>& fn) const
{
    for (const auto& [e, b] : m_Impl->brains)
        fn(b.debug);
}

const AiDebug* AiWorld::Debug(Entity entity) const
{
    const auto it = m_Impl->brains.find(entity);
    return it != m_Impl->brains.end() && it->second.tree ? &it->second.debug : nullptr;
}

} // namespace Engine
