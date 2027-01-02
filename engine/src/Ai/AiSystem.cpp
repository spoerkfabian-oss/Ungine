#include "Engine/Ai/AiSystem.h"
#include "Lives.h"

#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Core/FileReloadCache.h"
#include "Engine/Core/FileSystem.h"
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
#include <functional>
#include <random>
#include <unordered_map>

namespace Engine {

namespace {

constexpr double kTick          = 0.1;  // s between two steps of an AI
constexpr double kSightGrace    = 0.4;  // s it still follows a target that just went out of sight
constexpr double kAlarmInterval = 1.0;  // s between two reports to the team while it sees the target
constexpr double kRetry         = 1.0;  // s before a branch whose action failed is tried again
constexpr double kHeardInterval = 1.0;  // s between two On AI Heard Noise of one AI
constexpr double kProblemTime   = 2.0;  // s a problem stays readable
constexpr float  kNear          = 2.0f; // m: this close neither darkness nor crouching hides
constexpr float  kTouch         = 0.25f; // m between two figures that touch
constexpr float  kTurnSpeed     = 6.3f; // rad/s without a character
constexpr float  kStrikeCone    = 0.6f; // cosine: what counts as in front of the figure
constexpr float  kStrikeHeight  = 2.5f; // m a hit reaches up and down

float WrapAngle(float a) { return std::remainder(a, glm::two_pi<float>()); }
float YawTowards(const glm::vec3& from, const glm::vec3& to) { return std::atan2(-(to.x - from.x), -(to.z - from.z)); }
float Flat(const glm::vec3& a, const glm::vec3& b) { return glm::length(glm::vec2(a.x - b.x, a.z - b.z)); }

// One tree, flattened (parents before children): a box's children are indices.
struct Program {
    struct Node {
        const BehaviorNode* node = nullptr;
        BehaviorNodeKind    kind = BehaviorNodeKind::Flow;
        std::vector<int>    children{}; // enabled ones
        int                 end      = 0;     // one past its last descendant
        bool                question = false; // a question or a "Not" around one (no side effects)
        bool                reactive = false; // starts with a question: re-checked while a later box runs
    };
    std::shared_ptr<const BehaviorTree> tree;
    std::vector<Node>                   nodes;

    explicit Program(std::shared_ptr<const BehaviorTree> source) : tree(std::move(source))
    {
        nodes.reserve(tree->Count());
        (void)Append(tree->root);
    }

    int Append(const BehaviorNode& node)
    {
        const auto index = static_cast<int>(nodes.size());
        nodes.push_back({.node = &node, .kind = Describe(node.type).kind});
        std::vector<int> children;
        for (const BehaviorNode& child : node.children)
            if (child.enabled)
                children.push_back(Append(child));
        Node& n    = nodes[static_cast<std::size_t>(index)];
        n.end      = static_cast<int>(nodes.size());
        n.children = std::move(children);
        const auto at = [&](std::size_t i) -> const Node& { return nodes[static_cast<std::size_t>(n.children[i])]; };
        n.question    = (n.kind == BehaviorNodeKind::Question && node.type != BehaviorNodeType::Chance) ||
                     (node.type == BehaviorNodeType::Invert && !n.children.empty() && at(0).question);
        n.reactive    = n.question;
        if (!n.question && !n.children.empty())
            for (std::size_t i = 0; i < (node.type == BehaviorNodeType::Selector ? n.children.size() : 1); ++i)
                n.reactive |= at(i).reactive;
        if (node.type == BehaviorNodeType::Random)
            n.reactive = false;
        return index;
    }
};

struct NodeState {
    bool           running = false;
    int            index   = 0; // flow: the running child; actions: their phase
    int            count   = 0;
    double         started = 0.0;
    double         until   = 0.0;
    double         blockedUntil = 0.0; // cooldown (kept when it starts again)
    double         retryAt      = 0.0; // an action below failed: not re-checked before
    glm::vec3      place{0.0f};
    float          number   = 0.0f;
    bool           asked    = false; // a walk was requested
    BehaviorStatus result   = BehaviorStatus::Idle;
    std::uint64_t  step     = 0; // the step `result` is from
};

struct Track { // somebody it notices
    Entity    entity    = NullEntity;
    float     awareness = 0.0f;
    bool      visible   = false;
    glm::vec3 place{0.0f};
};

struct Instance {
    Entity                         entity = NullEntity;
    std::string                    file;
    std::uint32_t                  version = 0;
    std::shared_ptr<const Program> program;
    std::vector<NodeState>         states;
    std::vector<BehaviorValue>     values;
    double                         last = 0.0, next = 0.0; // steps
    std::uint64_t                  step = 0;
    glm::vec3                      home{0.0f};
    float                          homeYaw = 0.0f;
    std::vector<Track>             tracks;
    // Memory
    Entity    target     = NullEntity;
    glm::vec3 lastKnown{0.0f};
    double    lastSeen   = -1e9;
    double    lastSensed = -1e9;
    AiSense   sense      = AiSense::None;
    bool      knows = false, sees = false, alarmed = false, heard = false;
    glm::vec3 noise{0.0f};
    double    noiseTime = -1e9, heardEvent = -1e9, hurtTime = -1e9, touchTime = -1e9, lastAlarm = -1e9;
    // Acting
    std::optional<float> faceYaw{};
    int                  mover = -1;    // the box whose walk the agent does
    std::optional<float> ownSpeed{};    // the agent's, while a box walks at another one
    std::size_t          patrolPoint = 0;
    bool                 patrolBack  = false;
    glm::vec3            goal{0.0f}; // of Walk around / Run away
    std::string          problem;
    double               problemTime = -1e9;
    glm::vec3            eye{0.0f}, forward{0.0f, 0.0f, -1.0f};
    std::uint64_t        visit = 0;
};

struct Target { // somebody who can be noticed, for one Update
    Entity               entity = NullEntity;
    std::string          team;
    glm::vec3            feet{0.0f};
    float                height = 1.8f, radius = 0.3f, visibility = 1.0f;
    float                noise = 0.0f; // m, its steps
    bool                 crouching = false;
    std::optional<float> light{};
};

struct Noise {
    glm::vec3                  place{0.0f};
    float                      radius = 0.0f;
    Entity                     source = NullEntity;
};

} // namespace

const char* ToString(AiSense sense)
{
    switch (sense) {
    case AiSense::Sight: return "Sight";
    case AiSense::Hearing: return "Hearing";
    case AiSense::Touch: return "Touch";
    case AiSense::Damage: return "Damage";
    case AiSense::Team: return "Team";
    case AiSense::None: break;
    }
    return "None";
}

struct AiSystem::Impl {
    EventBus*        events;
    PhysicsWorld*    physics;
    NavigationWorld* navigation;
    AnimationSystem* animation;
    Subscription     damageSub;
    AiLighting       lighting;
    std::mt19937_64  random{static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())};
    double           clock = 0.0;
    std::uint64_t    visit = 0;
    AiStats          stats;

    struct TreeRef {
        std::shared_ptr<const Program> file, provided;
        std::uint32_t                  version = 0;
        bool                           failed  = false;
    };
    std::unordered_map<std::string, TreeRef>                   trees;
    FileReloadCache                                            treeFiles{1.0, [this] { return clock; }};
    std::unordered_map<Entity, Instance>                       instances;
    std::unordered_map<Entity, std::vector<BehaviorValue>>     pendingValues;
    std::vector<Target>                                        targets;
    std::vector<Noise>                                         noises;
    std::vector<AiEvent>                                       damages, outgoing;
    Lives                                                      lives;
    std::function<void(Scene&, Entity)>                        removing;

    Impl(EventBus* e, PhysicsWorld* p, NavigationWorld* n, AnimationSystem* a) : events(e), physics(p), navigation(n), animation(a)
    {
        if (events)
            damageSub = events->Subscribe<AiEvent>([this](const AiEvent& event) {
                if (event.kind == AiEvent::Kind::Damage)
                    damages.push_back(event);
                return false;
            });
    }

    float Random() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(random); }

    // --- Trees ---

    void Load(const std::string& key, TreeRef& ref)
    {
        treeFiles.MarkLoaded(key);
        std::string error;
        if (auto tree = LoadBehaviorTree(PathFromUtf8(key), &error)) {
            ref.failed = false;
            if (ref.file && *ref.file->tree == *tree)
                return;
            ref.file = std::make_shared<const Program>(std::make_shared<const BehaviorTree>(std::move(*tree)));
            if (!ref.provided)
                ++ref.version;
        } else {
            if (!ref.failed)
                ENGINE_WARN("AI: {}", error);
            ref.failed = true; // a broken edit keeps the last good version
        }
    }

    TreeRef* Find(const std::string& key)
    {
        if (key.empty())
            return nullptr;
        const auto [it, inserted] = trees.try_emplace(key);
        if (inserted)
            Load(key, it->second);
        return it->second.provided || it->second.file ? &it->second : nullptr;
    }

    void Bind(Scene& scene, Instance& ai, const std::string& file)
    {
        TreeRef*          ref     = Find(file);
        const std::uint32_t version = ref ? ref->version : 0;
        if (ai.file == file && ai.version == version && (ai.program != nullptr) == (ref != nullptr))
            return;
        AbortAll(scene, ai);
        ai.file    = file;
        ai.version = version;
        ai.program = ref ? (ref->provided ? ref->provided : ref->file) : nullptr;
        ai.states.assign(ai.program ? ai.program->nodes.size() : 0, NodeState{});
        ai.problemTime = -1e9;
        ai.problem = ref ? "" : file.empty() ? "no behavior chosen" : "the behavior file cannot be read";
        std::vector<BehaviorValue> previous = std::exchange(ai.values, {});
        if (ai.program)
            ai.values = ai.program->tree->values;
        if (const auto pending = pendingValues.find(ai.entity); pending != pendingValues.end()) {
            std::ranges::move(pending->second, std::back_inserter(previous));
            pendingValues.erase(pending);
        }
        for (const BehaviorValue& old : previous) // what was set stays
            for (BehaviorValue& value : ai.values)
                if (value.name == old.name && value.value.index() == old.value.index())
                    value.value = old.value;
    }

    // --- Scene helpers ---

    static glm::vec3 PositionOf(const Registry& registry, Entity e) { return glm::vec3(registry.Get<WorldTransform>(e).matrix[3]); }
    static bool Alive(const Registry& registry, Entity e)
    {
        return e != NullEntity && registry.Valid(e) && registry.Has<WorldTransform>(e);
    }
    static float YawOf(const Registry& registry, Entity e)
    {
        const glm::vec3 forward = -glm::vec3(registry.Get<WorldTransform>(e).matrix[2]);
        return glm::length(glm::vec2(forward.x, forward.z)) > 1e-6f ? std::atan2(-forward.x, -forward.z) : 0.0f;
    }
    // The nearest entity above `e` (or itself) that others can notice.
    static Entity Body(const Registry& registry, Entity e)
    {
        for (Entity x = e; Alive(registry, x); x = registry.Get<Hierarchy>(x).parent)
            if (AiSystem::TeamOf(registry, x))
                return x;
        return Alive(registry, e) ? e : NullEntity;
    }

    // Whether something solid is between the two points (hits on `a`, `b` and what is below them do not count).
    bool Blocked(const Scene& scene, const glm::vec3& from, const glm::vec3& to, Entity a, Entity b)
    {
        if (!physics)
            return false;
        const float     length = glm::distance(from, to);
        const glm::vec3 dir    = length > 1e-4f ? (to - from) / length : glm::vec3(0.0f);
        const auto      own    = [&](Entity hit, Entity body) {
            return body != NullEntity && (hit == body || (scene.GetRegistry().Valid(hit) && scene.IsAncestor(body, hit)));
        };
        glm::vec3 origin = from;
        Entity    ignore = a;
        for (int i = 0; i < 4; ++i) { // past the colliders of the two themselves
            const float left = length - glm::distance(from, origin);
            if (left < 0.02f)
                return false;
            ++stats.rays;
            const auto hit = physics->Raycast(origin, dir, left, ignore);
            if (!hit || own(hit->entity, b))
                return false;
            if (!own(hit->entity, a))
                return true;
            ignore = hit->entity;
            origin = hit->point + dir * 0.01f;
        }
        return true;
    }

    void GatherTargets(Scene& scene)
    {
        targets.clear();
        Registry&  registry = scene.GetRegistry();
        const auto add      = [&](Entity e) {
            if (std::ranges::any_of(targets, [&](const Target& t) { return t.entity == e; }))
                return;
            const std::optional<std::string> team = AiSystem::TeamOf(registry, e);
            if (!team || team->empty() || !registry.Has<WorldTransform>(e) || Lives::Dead(registry, e))
                return;
            const AiTarget* settings = registry.TryGet<AiTarget>(e);
            const AiTarget  look     = settings ? *settings : AiTarget{};
            Target          t{.entity = e, .team = *team, .feet = PositionOf(registry, e), .height = look.height, .visibility = look.visibility};
            if (const auto* character = registry.TryGet<CharacterController>(e)) {
                t.height = character->height;
                t.radius = character->radius;
                if (const auto state = physics ? physics->GetCharacterState(e) : std::nullopt) {
                    t.crouching = state->crouching;
                    if (t.crouching)
                        t.height = character->crouchHeight;
                    if (state->onGround) {
                        const glm::vec3 v     = state->velocity - state->groundVelocity;
                        const float     speed = glm::length(glm::vec2(v.x, v.z));
                        t.noise = speed > 0.3f ? speed * look.stepNoise * (t.crouching ? 0.25f : 1.0f) : 0.0f;
                    }
                }
            }
            if (IsFinite(t.feet))
                targets.push_back(std::move(t));
        };
        registry.ViewOf<AiTarget>().Each([&](Entity e, const AiTarget&) { add(e); });
        registry.ViewOf<PlayerController>().Each([&](Entity e, const PlayerController&) { add(e); });
        registry.ViewOf<AiController>().Each([&](Entity e, const AiController&) { add(e); });
    }

    // How well lit a target is: 0 darkness .. 1 bright (sun and sky with roofs, point and spot lights with walls).
    float LightOn(Scene& scene, Target& target)
    {
        if (target.light)
            return *target.light;
        const Registry& registry = scene.GetRegistry();
        const glm::vec3 chest    = target.feet + glm::vec3(0.0f, target.height * 0.7f, 0.0f);
        const auto      open     = [&](const glm::vec3& to) { return !Blocked(scene, chest, to, target.entity, NullEntity); };
        float           light    = 0.35f * std::max(Finite(lighting.skyIntensity, 0.0f), 0.0f);
        if (light > 0.0f && !open(chest + glm::vec3(0.0f, 50.0f, 0.0f)))
            light *= 0.25f; // below a roof
        const float length = glm::length(lighting.sunDirection);
        if (lighting.sunIntensity > 0.01f && length > 1e-4f && lighting.sunDirection.y < 0.0f &&
            open(chest - lighting.sunDirection / length * 200.0f))
            light += lighting.sunIntensity;
        scene.GetRegistry().ViewOf<Light, WorldTransform>().Each([&](Entity e, const Light& l, const WorldTransform& world) {
            const glm::vec3 position(world.matrix[3]);
            const glm::vec3 to       = chest - position;
            const float     distance = std::max(glm::length(to), 0.1f);
            if (light >= 0.5f || !(distance < EffectiveRange(l)))
                return;
            float add = l.intensity * std::max({l.color.r, l.color.g, l.color.b}) / (distance * distance);
            if (l.type == LightType::Spot) {
                const glm::vec3 axis = -glm::vec3(world.matrix[2]);
                const float     len  = glm::length(axis);
                const float     cone = len > 1e-6f ? glm::dot(to / distance, axis / len) : -1.0f;
                const float outer = std::cos(l.outerConeAngle), inner = std::max(std::cos(l.innerConeAngle), outer + 1e-3f);
                add *= std::clamp((cone - outer) / (inner - outer), 0.0f, 1.0f);
            }
            if (std::isfinite(add) && add > 0.02f && !Blocked(scene, position, chest, registry.Valid(e) ? e : NullEntity, target.entity))
                light += add;
        });
        target.light = std::sqrt(std::clamp(light / 0.5f, 0.0f, 1.0f));
        return *target.light;
    }

    // --- Senses ---

    void Publish(AiEvent event) { outgoing.push_back(std::move(event)); }

    // It is sure about `target` being at `place`.
    void Notice(Scene& scene, Instance& ai, Entity target, const glm::vec3& place, AiSense sense)
    {
        const bool fresh = !ai.knows || ai.target != target;
        ai.target        = target;
        ai.lastKnown     = place;
        ai.lastSensed    = clock;
        ai.sense         = sense;
        ai.knows         = true;
        if (sense != AiSense::Team)
            ai.alarmed = false;
        if (fresh)
            Publish({.kind = AiEvent::Kind::Spotted, .entity = ai.entity, .other = target, .sense = sense, .place = place});
        const AiController& settings = scene.GetRegistry().Get<AiController>(ai.entity);
        if (sense != AiSense::Team && settings.alarmRadius > 0.0f && clock - ai.lastAlarm >= kAlarmInterval)
            Alarm(scene, ai, settings.alarmRadius);
    }

    void Alarm(Scene& scene, Instance& ai, float radius)
    {
        ai.lastAlarm               = clock;
        const Registry&   registry = scene.GetRegistry();
        const std::string team     = registry.Get<AiController>(ai.entity).team;
        const glm::vec3   from     = PositionOf(registry, ai.entity);
        if (team.empty())
            return;
        for (auto& [entity, other] : instances) {
            const AiController* settings = Alive(registry, entity) ? registry.TryGet<AiController>(entity) : nullptr;
            if (entity == ai.entity || !settings || !settings->enabled || settings->team != team || other.sees ||
                glm::distance(PositionOf(registry, entity), from) > radius)
                continue;
            other.alarmed = true;
            Notice(scene, other, ai.target, ai.lastKnown, AiSense::Team);
        }
    }

    void Forget(Instance& ai)
    {
        if (ai.knows)
            Publish({.kind = AiEvent::Kind::Lost, .entity = ai.entity, .other = ai.target, .place = ai.lastKnown});
        ai.knows = ai.sees = ai.alarmed = ai.heard = false;
        ai.target                                  = NullEntity;
        ai.sense                                   = AiSense::None;
        ai.tracks.clear();
    }

    void Hear(Scene& scene, Instance& ai, const AiController& settings, const Noise& noise, const std::optional<std::string>& team)
    {
        if (noise.source == ai.entity || (team && !team->empty() && *team == settings.team))
            return;
        const float radius   = noise.radius * settings.hearing;
        const float distance = glm::distance(noise.place, ai.eye);
        if (!(distance <= radius) ||
            (distance > radius * 0.5f && Blocked(scene, ai.eye, noise.place + glm::vec3(0.0f, 0.3f, 0.0f), ai.entity, noise.source)))
            return;
        ai.heard     = true;
        ai.noise     = noise.place;
        ai.noiseTime = clock;
        if (clock - ai.heardEvent >= kHeardInterval) {
            ai.heardEvent = clock;
            Publish({.kind = AiEvent::Kind::Heard, .entity = ai.entity, .other = noise.source, .sense = AiSense::Hearing, .place = noise.place});
        }
        if (ai.knows && noise.source == ai.target && !ai.sees) { // still after it: follows the sound
            ai.lastKnown  = noise.place;
            ai.lastSensed = clock;
        }
    }

    void Feel(Scene& scene, const AiEvent& damage)
    {
        const Registry& registry = scene.GetRegistry();
        for (Entity e = damage.entity; Alive(registry, e); e = registry.Get<Hierarchy>(e).parent) {
            const auto          it       = instances.find(e);
            const AiController* settings = registry.TryGet<AiController>(e);
            if (it == instances.end() || !settings || !settings->enabled)
                continue;
            Instance& ai = it->second;
            if (!settings->feelsDamage)
                return;
            ai.hurtTime       = clock;
            const Entity from = Body(registry, damage.other);
            if (from == NullEntity || from == e)
                return;
            const std::optional<std::string> team = TeamOf(registry, from);
            if (team && !team->empty() && *team != settings->team) {
                if (!ai.sees || ai.target == from)
                    Notice(scene, ai, from, PositionOf(registry, from), AiSense::Damage);
            } else if (!team) { // a trap, a thrown thing: looks there
                ai.heard     = true;
                ai.noise     = PositionOf(registry, from);
                ai.noiseTime = clock;
            }
            return;
        }
    }

    void Sense(Scene& scene, Instance& ai, const AiController& settings, float dt)
    {
        const Registry& registry = scene.GetRegistry();
        const glm::vec3 position = PositionOf(registry, ai.entity);
        const float     cosine   = std::cos(glm::radians(std::clamp(settings.sightAngle, 0.0f, 360.0f)) * 0.5f);
        const auto*     own      = registry.TryGet<CharacterController>(ai.entity);
        for (Track& track : ai.tracks)
            track.visible = false;
        for (Target& target : targets) {
            if (target.entity == ai.entity || target.team == settings.team)
                continue;
            const auto known = std::ranges::find(ai.tracks, target.entity, &Track::entity);
            const bool sure  = known != ai.tracks.end() && known->awareness >= 1.0f;

            const float gap = Flat(position, target.feet) - target.radius - (own ? own->radius : 0.3f);
            if (settings.feelsTouch && gap < kTouch && std::abs(position.y - target.feet.y) < std::max(target.height, 1.0f)) {
                ai.touchTime = clock;
                if (!ai.sees || ai.target == target.entity) {
                    Notice(scene, ai, target.entity, target.feet, AiSense::Touch);
                    TrackOf(ai, target.entity).awareness = 1.0f;
                }
            }

            // Sight: range, field of view, then the line to the head or the middle.
            const glm::vec3 middle   = target.feet + glm::vec3(0.0f, target.height * 0.5f, 0.0f);
            const glm::vec3 to       = middle - ai.eye;
            const float     distance = glm::length(to);
            float           clarity  = 0.0f;
            if (target.visibility > 0.0f && distance <= settings.sightRange && (distance < 1e-3f || glm::dot(to / distance, ai.forward) >= cosine)) {
                const glm::vec3 head = target.feet + glm::vec3(0.0f, target.height * 0.9f, 0.0f);
                if (!Blocked(scene, ai.eye, head, ai.entity, target.entity) || !Blocked(scene, ai.eye, middle, ai.entity, target.entity)) {
                    clarity = target.visibility;
                    if (distance > kNear) {
                        if (target.crouching)
                            clarity *= 1.0f - settings.crouchEffect;
                        if (settings.lightEffect > 0.0f && clarity > 0.0f)
                            clarity *= glm::mix(1.0f, LightOn(scene, target), settings.lightEffect);
                    }
                    // Hidden things are only noticed closer up; somebody already noticed is easier to follow.
                    const float reach = settings.sightRange * std::min(sure ? clarity * 1.5f : clarity, 1.0f);
                    if (distance > kNear && distance > reach)
                        clarity = 0.0f;
                }
            }
            if (clarity > 0.0f) {
                Track& track  = TrackOf(ai, target.entity);
                track.visible = true;
                track.place   = target.feet;
                const float closeness = 1.0f - std::clamp(distance / std::max(settings.sightRange, 0.01f), 0.0f, 1.0f);
                track.awareness = settings.noticeTime > 0.0f
                                      ? std::min(track.awareness + dt / settings.noticeTime * clarity * (1.0f + 2.0f * closeness), 1.0f)
                                      : 1.0f;
            } else if (settings.hearing > 0.0f && target.noise > 0.0f) {
                Hear(scene, ai, settings, {target.feet, target.noise, target.entity}, target.team);
            }
        }
        // Not seen any more: less and less sure (3 s), gone things at once.
        std::erase_if(ai.tracks, [&](Track& track) {
            if (std::ranges::none_of(targets, [&](const Target& t) { return t.entity == track.entity && t.team != settings.team; }))
                return true;
            if (!track.visible && !(ai.knows && ai.target == track.entity))
                track.awareness -= dt / 3.0f;
            return track.awareness <= 0.0f;
        });

        // The nearest one it is sure about; the current one a little longer.
        const Track* best  = nullptr;
        float        score = 0.0f;
        for (const Track& track : ai.tracks) {
            if (!track.visible || track.awareness < 1.0f)
                continue;
            const float value = glm::distance(position, track.place) * (track.entity == ai.target ? 0.7f : 1.0f);
            if (!best || value < score) {
                best  = &track;
                score = value;
            }
        }
        if (best) {
            ai.lastSeen = clock;
            Notice(scene, ai, best->entity, best->place, AiSense::Sight);
        } else if (ai.knows && Alive(registry, ai.target) && !Lives::Dead(registry, ai.target) && clock - ai.lastSeen <= kSightGrace &&
                   glm::distance(PositionOf(registry, ai.target), ai.lastKnown) < kNear) { // (not after a teleport)
            ai.lastKnown  = PositionOf(registry, ai.target); // where it went around the corner
            ai.lastSensed = clock;
        }
        ai.sees = ai.knows && clock - ai.lastSeen <= kSightGrace && Alive(registry, ai.target);
        if (ai.knows && (!Alive(registry, ai.target) || Lives::Dead(registry, ai.target) || clock - ai.lastSensed > settings.memory)) {
            const bool      heard = ai.heard;
            const glm::vec3 noise = ai.noise;
            Forget(ai);
            ai.heard = heard;
            ai.noise = noise;
        }
        if (ai.heard && clock - ai.noiseTime > settings.memory)
            ai.heard = false;
    }

    static Track& TrackOf(Instance& ai, Entity entity)
    {
        const auto it = std::ranges::find(ai.tracks, entity, &Track::entity);
        return it != ai.tracks.end() ? *it : ai.tracks.emplace_back(Track{.entity = entity});
    }

    // Somebody it notices without being sure yet.
    static const Track* Suspect(const Instance& ai)
    {
        const Track* best = nullptr;
        for (const Track& track : ai.tracks)
            if (!best || track.awareness > best->awareness)
                best = &track;
        return best;
    }

    // --- The tree ---

    struct Run {
        Impl&               w;
        Scene&              scene;
        Instance&           ai;
        const AiController& settings;
        bool                acted = false; // an action ran below the box that asks (Tick, Cooldown)
        bool                stuck = false; // the last failure came from something it tried, not from a question

        using S = BehaviorStatus;

        const Program::Node& Node(int i) const { return ai.program->nodes[static_cast<std::size_t>(i)]; }
        NodeState&           State(int i) const { return ai.states[static_cast<std::size_t>(i)]; }

        void Complain(std::string text) const
        {
            ai.problem     = std::move(text);
            ai.problemTime = w.clock;
        }

        void Abort(int i)
        {
            for (int k = i; k < Node(i).end; ++k)
                if (NodeState& s = State(k); s.running) {
                    End(k);
                    s.running = false;
                }
        }

        S Tick(int i)
        {
            NodeState& s = State(i);
            if (!s.running) {
                const NodeState fresh{.blockedUntil = s.blockedUntil, .retryAt = s.retryAt};
                s         = fresh;
                s.running = true;
                s.started = w.clock;
            }
            const bool wasStuck = std::exchange(stuck, false);
            const S    result   = Step(i, *Node(i).node, s);
            if (result == S::Failure && stuck)
                s.retryAt = w.clock + kRetry; // every box on the way up: whichever a flow box re-checks
            else
                stuck = wasStuck;
            if (result != S::Running)
                Abort(i); // also ends it
            s.result = result;
            s.step   = ai.step;
            return result;
        }

        S Step(int i, const BehaviorNode& n, NodeState& s)
        {
            switch (Node(i).kind) {
            case BehaviorNodeKind::Flow: return Flow(i, n, s);
            case BehaviorNodeKind::Wrapper: return Wrapper(i, n, s);
            case BehaviorNodeKind::Question: return Question(n) ? S::Success : S::Failure;
            case BehaviorNodeKind::Action: {
                acted          = true;
                const S result = Act(n, s);
                stuck          = result == S::Failure;
                return result;
            }
            }
            return S::Failure;
        }

        S Flow(int i, const BehaviorNode& n, NodeState& s)
        {
            const std::vector<int>& children = Node(i).children;
            const auto              count    = static_cast<int>(children.size());
            const auto              child    = [&](int k) { return children[static_cast<std::size_t>(k)]; };
            if (count == 0)
                return S::Failure;
            switch (n.type) {
            case BehaviorNodeType::Selector: {
                const bool resumed = State(child(s.index)).running;
                for (int k = 0; k < count; ++k) {
                    const int c = child(k);
                    if (resumed && k < s.index && (!Node(c).reactive || w.clock < State(c).retryAt))
                        continue;
                    const S result = Tick(c);
                    if (result == S::Failure)
                        continue;
                    if (resumed && k < s.index)
                        Abort(child(s.index)); // something more important
                    s.index = result == S::Running ? k : 0;
                    return result;
                }
                s.index = 0;
                return S::Failure;
            }
            case BehaviorNodeType::Sequence:
                for (int k = 0; k < s.index; ++k)
                    if (Node(child(k)).question && Tick(child(k)) == S::Failure) {
                        Abort(child(s.index));
                        return S::Failure;
                    }
                while (s.index < count) {
                    const S result = Tick(child(s.index));
                    if (result == S::Running)
                        return result;
                    if (result == S::Failure) {
                        stuck = stuck || !Node(child(s.index)).question;
                        return result;
                    }
                    ++s.index;
                }
                return S::Success;
            case BehaviorNodeType::Parallel: {
                const S first = Tick(child(0));
                if (first != S::Running)
                    return first;
                for (int k = 1; k < count; ++k)
                    (void)Tick(child(k));
                return S::Running;
            }
            default: // Random
                if (s.count == 0) {
                    s.count = 1;
                    s.index = std::min(static_cast<int>(w.Random() * static_cast<float>(count)), count - 1);
                }
                return Tick(child(s.index));
            }
        }

        S Wrapper(int i, const BehaviorNode& n, NodeState& s)
        {
            if (Node(i).children.empty())
                return S::Failure;
            const int child = Node(i).children[0];
            switch (n.type) {
            case BehaviorNodeType::Invert: {
                const S result = Tick(child);
                return result == S::Running ? result : result == S::Success ? S::Failure : S::Success;
            }
            case BehaviorNodeType::Succeed: return Tick(child) == S::Running ? S::Running : S::Success;
            case BehaviorNodeType::Repeat: {
                if (Tick(child) == S::Running)
                    return S::Running;
                const float times = n.Number("times");
                return times >= 1.0f && ++s.count >= static_cast<int>(times) ? S::Success : S::Running;
            }
            case BehaviorNodeType::Cooldown: {
                if (w.clock < s.blockedUntil)
                    return S::Failure;
                const bool before = std::exchange(acted, false);
                const S    result = Tick(child);
                s.asked           = s.asked || acted; // something was done, not only asked: End starts the pause
                acted             = acted || before;
                return result;
            }
            default: { // TimeLimit
                if (w.clock - s.started >= static_cast<double>(n.Number("seconds"))) {
                    stuck = true;
                    return S::Failure;
                }
                return Tick(child);
            }
            }
        }

        bool Question(const BehaviorNode& n) const
        {
            switch (n.type) {
            case BehaviorNodeType::SeesTarget: return ai.sees;
            case BehaviorNodeType::RemembersTarget: return ai.knows;
            case BehaviorNodeType::Suspicious: {
                const Track* suspect = Suspect(ai);
                return !ai.knows && suspect && suspect->awareness >= n.Number("level");
            }
            case BehaviorNodeType::HeardNoise: return ai.heard;
            case BehaviorNodeType::WasHurt: return w.clock - ai.hurtTime <= static_cast<double>(n.Number("seconds"));
            case BehaviorNodeType::WasTouched: return w.clock - ai.touchTime <= static_cast<double>(n.Number("seconds"));
            case BehaviorNodeType::Alarmed: return ai.knows && ai.alarmed;
            case BehaviorNodeType::TargetWithin: return ai.knows && glm::distance(Position(), ai.lastKnown) <= n.Number("distance");
            case BehaviorNodeType::HealthBelow: {
                const Health* health = scene.GetRegistry().TryGet<Health>(ai.entity);
                return health && health->current < health->max * n.Number("percent") * 0.01f;
            }
            case BehaviorNodeType::Chance: return w.Random() * 100.0f < n.Number("percent");
            case BehaviorNodeType::Value: return Compare(n);
            default: return false;
            }
        }

        BehaviorValue* Value(const std::string& name) const
        {
            const auto it = std::ranges::find(ai.values, name, &BehaviorValue::name);
            return it == ai.values.end() ? nullptr : &*it;
        }

        bool Compare(const BehaviorNode& n) const
        {
            const BehaviorValue* value = Value(n.Text("value"));
            if (!value)
                return false;
            const std::string& how  = n.Text("compare");
            const AiValue&     v    = value->value;
            const Registry&    reg  = scene.GetRegistry();
            if (how == "set") {
                if (const Entity* e = std::get_if<Entity>(&v))
                    return Alive(reg, *e);
                return v != DefaultAiValue(TypeOf(v));
            }
            const std::optional<AiValue> with = ParseAiValue(n.Text("with"), TypeOf(v));
            if (!with)
                return false;
            if (how == "notEqual")
                return v != *with;
            const float *a = std::get_if<float>(&v), *b = std::get_if<float>(&*with);
            if (how == "greater")
                return a && *a > *b;
            if (how == "less")
                return a && *a < *b;
            return v == *with;
        }

        glm::vec3 Position() const { return PositionOf(scene.GetRegistry(), ai.entity); }

        std::optional<glm::vec3> Place(const BehaviorNode& n) const
        {
            const std::string& place = n.Text("place");
            if (place == "home")
                return ai.home;
            if (place == "noise")
                return ai.heard ? std::optional(ai.noise) : std::nullopt;
            if (place == "value") {
                const BehaviorValue* value = Value(n.Text("value"));
                if (const glm::vec3* v = value ? std::get_if<glm::vec3>(&value->value) : nullptr)
                    return *v;
                if (const Entity* e = value ? std::get_if<Entity>(&value->value) : nullptr; e && Alive(scene.GetRegistry(), *e))
                    return PositionOf(scene.GetRegistry(), *e);
                return std::nullopt;
            }
            if (ai.knows) // lastKnown, target
                return ai.lastKnown;
            const Track* suspect = Suspect(ai);
            return suspect ? std::optional(suspect->place) : std::nullopt;
        }

        NavAgent* Agent() const
        {
            NavAgent* agent = w.navigation ? scene.GetRegistry().TryGet<NavAgent>(ai.entity) : nullptr;
            if (!agent)
                Complain("it cannot walk: it has no Nav Agent");
            return agent;
        }

        // Walks to `place` (Success: arrived within `distance`).
        S Go(const BehaviorNode& n, NodeState& s, const glm::vec3& place, float distance)
        {
            const glm::vec3 at = Position();
            if (!IsFinite(place) || !Agent())
                return S::Failure;
            const bool there = Flat(at, place) <= distance && std::abs(at.y - place.y) < 2.0f;
            if (there) {
                Halt(s);
                return S::Success;
            }
            if (!s.asked || glm::distance(place, s.place) > 0.3f) {
                NavAgent* agent = Agent();
                RestoreSpeed(); // of a box this one replaces
                ai.mover = IndexOf(s);
                if (const float speed = n.Number("speed"); speed > 0.0f)
                    ai.ownSpeed = std::exchange(agent->maxSpeed, speed);
                w.navigation->MoveTo(ai.entity, place, distance);
                ai.faceYaw.reset();
                s.asked = true;
                s.place = place;
                return S::Running;
            }
            switch (w.navigation->MoveStatus(ai.entity)) {
            case NavMoveStatus::Moving: return S::Running;
            case NavMoveStatus::Arrived: return S::Success; // as close as the navmesh gets
            case NavMoveStatus::Idle:
            case NavMoveStatus::Failed: break;
            }
            Halt(s);
            Complain("there is no way to that place");
            return S::Failure;
        }

        int IndexOf(const NodeState& s) const { return static_cast<int>(&s - ai.states.data()); }

        void RestoreSpeed()
        {
            if (!ai.ownSpeed)
                return;
            Registry& registry = scene.GetRegistry();
            if (auto* agent = Alive(registry, ai.entity) ? registry.TryGet<NavAgent>(ai.entity) : nullptr)
                agent->maxSpeed = *ai.ownSpeed;
            ai.ownSpeed.reset();
        }

        void Halt(NodeState& s) // (another box may already walk: a more important one starts before this one ends)
        {
            if (ai.mover == IndexOf(s)) {
                if (w.navigation)
                    w.navigation->StopMovement(ai.entity);
                RestoreSpeed();
                ai.mover = -1;
            }
            s.asked = false;
        }

        // The end of an action, finished or not.
        void End(int i)
        {
            NodeState&          s = State(i);
            const BehaviorNode& n = *Node(i).node;
            if (n.type == BehaviorNodeType::Cooldown) {
                if (s.asked)
                    s.blockedUntil = w.clock + static_cast<double>(n.Number("seconds"));
                return;
            }
            if (Node(i).kind != BehaviorNodeKind::Action)
                return;
            Halt(s);
            if (n.type == BehaviorNodeType::LookAround || n.type == BehaviorNodeType::Face || n.type == BehaviorNodeType::Attack)
                ai.faceYaw.reset();
        }

        bool Passed(const NodeState& s, float seconds) const { return w.clock - s.started >= static_cast<double>(seconds) - 1e-6; }

        void FaceTo(const glm::vec3& place)
        {
            if (Flat(place, Position()) > 0.05f)
                ai.faceYaw = YawTowards(Position(), place);
        }

        S Act(const BehaviorNode& n, NodeState& s)
        {
            const Registry& registry = scene.GetRegistry();
            switch (n.type) {
            case BehaviorNodeType::MoveTo: {
                const auto place = Place(n);
                if (!place) {
                    Complain("it does not know that place");
                    return S::Failure;
                }
                return Go(n, s, *place, n.Number("distance"));
            }
            case BehaviorNodeType::Chase: {
                if (!ai.knows)
                    return S::Failure;
                const S result = Go(n, s, ai.lastKnown, n.Number("distance"));
                if (result != S::Success || !n.Flag("keep"))
                    return result;
                FaceTo(ai.lastKnown);
                return S::Running;
            }
            case BehaviorNodeType::Flee: return Flee(n, s);
            case BehaviorNodeType::Patrol: return Patrol(n, s);
            case BehaviorNodeType::Wander:
                if (s.index == 0) { // choose
                    const auto place = Reachable(ai.home, n.Number("radius"));
                    if (!place)
                        return S::Failure;
                    s.asked = false;
                    s.index = 1;
                    ai.goal = *place;
                }
                return Stroll(n, s, ai.goal);
            case BehaviorNodeType::LookAround: {
                if (s.count == 0) {
                    s.count  = 1;
                    s.number = YawOf(registry, ai.entity);
                }
                const float seconds = n.Number("seconds");
                if (Passed(s, seconds))
                    return S::Success;
                const float t = static_cast<float>(w.clock - s.started) / seconds; // left, right, back to the front
                ai.faceYaw    = WrapAngle(s.number + glm::radians(n.Number("angle")) * std::sin(t * glm::two_pi<float>()));
                return S::Running;
            }
            case BehaviorNodeType::Face: {
                const auto place = Place(n);
                if (!place)
                    return S::Failure;
                FaceTo(*place);
                const bool there = !ai.faceYaw || std::abs(WrapAngle(*ai.faceYaw - YawOf(registry, ai.entity))) < 0.1f;
                return there || Passed(s, 3.0f) ? S::Success : S::Running; // (some characters do not turn on the spot)
            }
            case BehaviorNodeType::Attack: return Attack(n, s);
            case BehaviorNodeType::Wait:
                if (s.count == 0) {
                    s.count  = 1;
                    s.number = n.Number("seconds") + w.Random() * n.Number("random");
                }
                return Passed(s, s.number) ? S::Success : S::Running;
            case BehaviorNodeType::Stop:
                if (w.navigation)
                    w.navigation->StopMovement(ai.entity);
                return S::Success;
            case BehaviorNodeType::CallTeam:
                if (!ai.knows)
                    return S::Failure;
                w.Alarm(scene, ai, n.Number("radius"));
                return S::Success;
            case BehaviorNodeType::MakeNoise:
                w.noises.push_back({Position(), n.Number("radius"), ai.entity});
                return S::Success;
            case BehaviorNodeType::Forget: w.Forget(ai); return S::Success;
            case BehaviorNodeType::RunEvent:
                if (s.count == 0) {
                    s.count = 1;
                    w.Publish({.kind = AiEvent::Kind::RunEvent, .entity = ai.entity, .other = ai.target, .name = n.Text("event")});
                }
                return Passed(s, n.Number("seconds")) ? S::Success : S::Running;
            case BehaviorNodeType::SetValue: {
                BehaviorValue* value  = Value(n.Text("value"));
                const auto     parsed = value ? ParseAiValue(n.Text("to"), TypeOf(value->value)) : std::nullopt;
                if (!parsed) {
                    Complain("the value '" + n.Text("value") + "' cannot be set to '" + n.Text("to") + "'");
                    return S::Failure;
                }
                value->value = *parsed;
                return S::Success;
            }
            case BehaviorNodeType::SavePlace: {
                BehaviorValue* value = Value(n.Text("value"));
                const auto     place = n.Text("place") == "value" ? std::nullopt : Place(n);
                if (value && std::holds_alternative<Entity>(value->value)) {
                    if (n.Text("place") != "target" || !ai.knows)
                        return S::Failure;
                    value->value = ai.target;
                    return S::Success;
                }
                if (!value || !place || !std::holds_alternative<glm::vec3>(value->value))
                    return S::Failure;
                value->value = *place;
                return S::Success;
            }
            case BehaviorNodeType::SetAnimation: return SetAnimation(n);
            default: return S::Failure;
            }
        }

        std::optional<glm::vec3> Reachable(const glm::vec3& center, float radius) const
        {
            const NavAgent* agent = Agent();
            if (!agent)
                return std::nullopt;
            const auto profile = static_cast<std::uint32_t>(w.navigation->Settings().Profile(agent->profile).value_or(0));
            return w.navigation->RandomPointInRadius(center, radius, profile, agent->areaMask);
        }

        S Flee(const BehaviorNode& n, NodeState& s)
        {
            if (!ai.knows)
                return S::Failure;
            const float     distance = n.Number("distance");
            const glm::vec3 at       = Position();
            if (Flat(at, ai.lastKnown) >= distance)
                return S::Success;
            const auto choose = [&] {
                std::optional<glm::vec3> best;
                float                    score = -1e9f;
                for (int i = 0; i < 12; ++i) {
                    const auto p = Reachable(at, distance);
                    if (!p)
                        continue;
                    const glm::vec2 away(at.x - ai.lastKnown.x, at.z - ai.lastKnown.z), way(p->x - at.x, p->z - at.z);
                    // Far from the target, not past it.
                    const float side  = glm::length(way) > 1e-3f && glm::length(away) > 1e-3f ? glm::dot(glm::normalize(away), glm::normalize(way)) : 0.0f;
                    const float value = Flat(*p, ai.lastKnown) + 0.5f * distance * side;
                    if (value > score) {
                        best  = p;
                        score = value;
                    }
                }
                return best;
            };
            if (s.index == 0 || Passed(s, s.number)) {
                const auto place = choose();
                if (!place)
                    return S::Failure;
                s.index       = 1;
                s.number      = static_cast<float>(w.clock - s.started) + 1.5f; // looks again: the target moves too
                ai.goal = *place;
            }
            const S result = Go(n, s, ai.goal, 0.5f);
            if (result == S::Success)
                s.index = 0; // next leg
            return result == S::Failure ? result : S::Running;
        }

        // Walks to `place` and waits there; then index 0 again.
        S Stroll(const BehaviorNode& n, NodeState& s, const glm::vec3& place)
        {
            if (s.index == 1) {
                const S result = Go(n, s, place, 0.4f);
                if (result == S::Running)
                    return result;
                if (result == S::Failure && !scene.GetRegistry().Has<NavAgent>(ai.entity))
                    return result;
                Halt(s);
                s.index = 2; // (no way there: waits, then the next one)
                s.until = w.clock + std::max(static_cast<double>(n.Number("pause")), result == S::Failure ? 0.5 : 0.0);
            }
            if (w.clock >= s.until)
                s.index = 0;
            return S::Running;
        }

        S Patrol(const BehaviorNode& n, NodeState& s)
        {
            const Registry&     registry = scene.GetRegistry();
            const Entity        route    = settings.patrolRoute ? scene.FindByUuid(settings.patrolRoute) : NullEntity;
            std::vector<Entity> points;
            if (Alive(registry, route) && route != ai.entity) {
                for (const Entity child : registry.Get<Hierarchy>(route).children)
                    if (Alive(registry, child))
                        points.push_back(child);
                if (points.empty())
                    points.push_back(route);
            }
            if (points.empty()) { // stands guard at home
                if (s.index == 0) {
                    const S result = Go(n, s, ai.home, 0.4f);
                    if (result == S::Failure)
                        return result;
                    s.index = result == S::Success ? 1 : 0;
                } else {
                    ai.faceYaw = ai.homeYaw;
                    if (Flat(Position(), ai.home) > 1.0f) // pushed away
                        s.index = 0;
                }
                return S::Running;
            }
            const std::size_t count = points.size();
            if (s.index == 0 && s.count > 0) { // been at one: the next
                if (count == 1) {
                    s.index = 2;
                    s.until = w.clock + 1.0;
                } else if (n.Flag("back")) {
                    if (ai.patrolBack ? ai.patrolPoint == 0 : ai.patrolPoint + 1 >= count)
                        ai.patrolBack = !ai.patrolBack;
                    ai.patrolPoint = ai.patrolBack ? ai.patrolPoint - 1 : ai.patrolPoint + 1;
                } else {
                    ai.patrolPoint = (ai.patrolPoint + 1) % count;
                }
            }
            ai.patrolPoint = std::min(ai.patrolPoint, count - 1);
            if (s.index == 0) {
                s.index = 1;
                s.count = 1;
            }
            return Stroll(n, s, PositionOf(registry, points[ai.patrolPoint]));
        }

        S Attack(const BehaviorNode& n, NodeState& s)
        {
            const Registry& registry = scene.GetRegistry();
            if (!ai.knows || !Alive(registry, ai.target) || Lives::Dead(registry, ai.target))
                return S::Failure;
            const auto near = [&] {
                const glm::vec3 a = Position(), b = PositionOf(registry, ai.target);
                return Flat(a, b) <= n.Number("reach") && std::abs(a.y - b.y) <= std::max(n.Number("reach"), 2.0f);
            };
            if (s.index == 0) {
                if (!near())
                    return S::Failure;
                s.index = 1;
                if (const std::string& event = n.Text("event"); !event.empty())
                    w.Publish({.kind = AiEvent::Kind::RunEvent, .entity = ai.entity, .other = ai.target, .name = event});
            }
            FaceTo(PositionOf(registry, ai.target));
            if (s.index == 1 && Passed(s, n.Number("windUp"))) {
                s.index = 2;
                if (near() && w.lives.Hurt(scene.GetRegistry(), ai.target, n.Number("damage"), ai.entity)) // else it dodged
                    w.Publish({.kind = AiEvent::Kind::Damage, .entity = ai.target, .other = ai.entity,
                               .place = PositionOf(registry, ai.target), .amount = n.Number("damage")});
            }
            return s.index == 2 && Passed(s, n.Number("windUp") + n.Number("pause")) ? S::Success : S::Running;
        }

        S SetAnimation(const BehaviorNode& n)
        {
            const Registry&     registry = scene.GetRegistry();
            std::vector<Entity> queue{ai.entity};
            for (std::size_t i = 0; w.animation && i < queue.size(); ++i) {
                const Entity e = queue[i];
                if (registry.Has<AnimationController>(e)) {
                    (void)w.animation->Prepare(scene, e);
                    const std::string& name   = n.Text("parameter");
                    const float        number = n.Number("number");
                    const auto         info   = w.animation->Inspect(e);
                    if (info)
                        for (const auto& [parameter, current] : info->parameters)
                            if (parameter.name == name) {
                                if (parameter.type == AnimParamType::Trigger)
                                    return number == 0.0f || w.animation->SetTrigger(e, name) ? S::Success : S::Failure;
                                return w.animation->SetFloat(e, name, parameter.type == AnimParamType::Bool ? (number != 0.0f ? 1.0f : 0.0f) : number)
                                           ? S::Success
                                           : S::Failure;
                            }
                    Complain("the animation graph has no parameter '" + name + "'");
                    return S::Failure;
                }
                queue.insert(queue.end(), registry.Get<Hierarchy>(e).children.begin(), registry.Get<Hierarchy>(e).children.end());
            }
            Complain("there is no Animation Controller on it");
            return S::Failure;
        }
    };

    void AbortAll(Scene& scene, Instance& ai)
    {
        if (!ai.program || ai.states.empty())
            return;
        static const AiController none;
        Run{*this, scene, ai, none}.Abort(0);
        ai.faceYaw.reset();
    }

    // Turns towards faceYaw: characters through the physics, others here.
    void Turn(Scene& scene, Instance& ai, float dt)
    {
        Registry& registry = scene.GetRegistry();
        if (const auto* character = registry.TryGet<CharacterController>(ai.entity); character && physics) {
            if (character->rotation == CharacterRotation::Movement) {
                physics->SetCharacterFacing(ai.entity, ai.faceYaw);
                return;
            }
            if (character->rotation == CharacterRotation::Script) {
                const glm::vec3 v = navigation ? navigation->AgentVelocity(ai.entity) : glm::vec3(0.0f);
                if (ai.faceYaw)
                    physics->SetCharacterYaw(ai.entity, *ai.faceYaw);
                else if (glm::length(glm::vec2(v.x, v.z)) > 0.1f)
                    physics->SetCharacterYaw(ai.entity, std::atan2(-v.x, -v.z));
                return;
            }
        }
        if (!ai.faceYaw || !(dt > 0.0f))
            return;
        const float yaw  = YawOf(registry, ai.entity);
        const float diff = std::clamp(WrapAngle(*ai.faceYaw - yaw), -kTurnSpeed * dt, kTurnSpeed * dt);
        if (std::abs(diff) < 1e-4f)
            return;
        glm::vec3 up(0.0f, 1.0f, 0.0f); // the world's up axis in the parent's space
        if (const Entity parent = registry.Get<Hierarchy>(ai.entity).parent; Alive(registry, parent))
            up = glm::transpose(glm::mat3(registry.Get<WorldTransform>(parent).matrix)) * up;
        if (!(glm::length(up) > 1e-6f))
            return;
        Transform& t = scene.EditTransform(ai.entity);
        t.rotation   = glm::normalize(glm::angleAxis(diff, glm::normalize(up)) * t.rotation);
    }

    void Step(Scene& scene, Instance& ai, const AiController& settings)
    {
        const float     dt    = static_cast<float>(std::clamp(clock - ai.last, 0.0, 0.5));
        const Registry& reg   = scene.GetRegistry();
        const float     yaw   = YawOf(reg, ai.entity);
        ai.last               = clock;
        ai.eye                = PositionOf(reg, ai.entity) + glm::vec3(0.0f, settings.eyeHeight, 0.0f);
        ai.forward            = {-std::sin(yaw), 0.0f, -std::cos(yaw)};
        Sense(scene, ai, settings, dt);
        ++ai.step;
        ++stats.ticks;
        if (!ai.program)
            return;
        if (clock - ai.problemTime > kProblemTime)
            ai.problem.clear();
        (void)Run{*this, scene, ai, settings}.Tick(0);
    }

    void Update(Scene& scene, float dt)
    {
        const auto begin = std::chrono::steady_clock::now();
        dt               = std::isfinite(dt) ? std::max(dt, 0.0f) : 0.0f;
        clock += static_cast<double>(dt);
        ++visit;
        stats.ticks = stats.rays = 0;
        for (const std::string& key : treeFiles.Poll())
            if (const auto it = trees.find(key); it != trees.end())
                Load(key, it->second);

        scene.UpdateTransforms();
        lives.Update(scene, clock, physics, [&](Entity e) {
            if (const auto it = instances.find(e); it != instances.end()) // gives its agent back as it was
                AbortAll(scene, it->second);
        }, outgoing, removing);
        Registry&             registry = scene.GetRegistry();
        std::vector<Instance*> due;
        registry.ViewOf<AiController, WorldTransform>().Each([&](Entity e, const AiController& settings, const WorldTransform&) {
            if (!settings.enabled || !IsFinite(PositionOf(registry, e)) || Lives::Dead(registry, e))
                return;
            const auto [it, inserted] = instances.try_emplace(e);
            Instance& ai              = it->second;
            if (inserted) {
                ai.entity  = e;
                ai.home    = PositionOf(registry, e);
                ai.homeYaw = YawOf(registry, e);
                ai.last    = clock;
                ai.next    = clock + kTick * static_cast<double>(instances.size() % 8) / 8.0; // spread over the frames
            }
            ai.visit = visit;
            if (clock >= ai.next)
                due.push_back(&ai);
        });
        for (auto it = instances.begin(); it != instances.end();) { // gone or switched off
            if (it->second.visit == visit) {
                ++it;
                continue;
            }
            AbortAll(scene, it->second);
            if (physics && Alive(registry, it->first))
                physics->SetCharacterFacing(it->first, std::nullopt);
            it = instances.erase(it);
        }
        std::erase_if(pendingValues, [&](const auto& p) { return !registry.Valid(p.first); });

        if (!due.empty() || !noises.empty() || !damages.empty())
            GatherTargets(scene);
        for (const AiEvent& damage : std::exchange(damages, {}))
            Feel(scene, damage);
        for (const Noise& noise : std::exchange(noises, {})) {
            const Entity body = Body(registry, noise.source);
            for (auto& [entity, ai] : instances) {
                const AiController& settings = registry.Get<AiController>(entity);
                ai.eye = PositionOf(registry, entity) + glm::vec3(0.0f, settings.eyeHeight, 0.0f);
                if (settings.hearing > 0.0f)
                    Hear(scene, ai, settings, {noise.place, noise.radius, body},
                         body == NullEntity ? std::nullopt : TeamOf(registry, body));
            }
        }
        for (Instance* ai : due) {
            ai->next = std::max(ai->next + kTick, clock);
            const AiController settings = registry.Get<AiController>(ai->entity);
            Bind(scene, *ai, settings.behavior);
            Step(scene, *ai, settings);
        }
        for (auto& [entity, ai] : instances)
            Turn(scene, ai, dt);
        scene.UpdateTransforms();
        stats.agents = static_cast<std::uint32_t>(instances.size());
        stats.trees  = static_cast<std::uint32_t>(trees.size());
        if (events)
            for (const AiEvent& event : std::exchange(outgoing, {}))
                events->Publish(event);
        outgoing.clear();
        stats.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }
};

AiSystem::AiSystem(EventBus* events, PhysicsWorld* physics, NavigationWorld* navigation, AnimationSystem* animation)
    : m_Impl(std::make_unique<Impl>(events, physics, navigation, animation))
{
}
AiSystem::~AiSystem() = default;

void AiSystem::SetLighting(const AiLighting& lighting) { m_Impl->lighting = lighting; }
void AiSystem::SetRandomSeed(std::uint64_t seed) { m_Impl->random.seed(seed); }
void AiSystem::Update(Scene& scene, float dt) { m_Impl->Update(scene, dt); }

void AiSystem::Reset()
{
    Impl& w = *m_Impl;
    w.instances.clear();
    w.pendingValues.clear();
    w.targets.clear();
    w.noises.clear();
    w.damages.clear();
    w.outgoing.clear();
    w.lives.Clear();
    w.stats = {};
    for (auto& [key, tree] : w.trees) // changed since: the next game starts with it
        if (w.treeFiles.Changed(key))
            w.Load(key, tree);
}

void AiSystem::MakeNoise(const glm::vec3& place, float radius, Entity source)
{
    if (IsFinite(place) && std::isfinite(radius) && radius > 0.0f)
        m_Impl->noises.push_back({place, radius, source});
}

void AiSystem::ApplyDamage(Scene& scene, Entity target, float amount, Entity from)
{
    if (!Impl::Alive(scene.GetRegistry(), target) || !std::isfinite(amount) ||
        !m_Impl->lives.Hurt(scene.GetRegistry(), target, amount, from) || !m_Impl->events)
        return;
    m_Impl->events->Publish(AiEvent{.kind = AiEvent::Kind::Damage, .entity = target, .other = from,
                                    .place = Impl::PositionOf(scene.GetRegistry(), target), .amount = amount});
}

bool AiSystem::Heal(Registry& registry, Entity target, float amount)
{
    const Entity owner = Lives::Owner(registry, target);
    if (owner == NullEntity || !std::isfinite(amount) || !(amount > 0.0f) || Lives::Dead(registry, owner))
        return false;
    Health& health = registry.Get<Health>(owner);
    health.current = std::max(health.current, std::min(health.current + amount, Finite(health.max, 100.0f)));
    return true;
}

void AiSystem::SetRemoveHook(std::function<void(Scene&, Entity)> hook) { m_Impl->removing = std::move(hook); }

bool AiSystem::Alive(const Registry& registry, Entity entity) { return !Lives::Dead(registry, entity); }

Entity AiSystem::Strike(Scene& scene, Entity attacker, const glm::vec3& direction, float reach, float damage)
{
    const Registry& registry = scene.GetRegistry();
    const float     length   = glm::length(glm::vec2(direction.x, direction.z));
    if (!Impl::Alive(registry, attacker) || Lives::Dead(registry, attacker) || !std::isfinite(length) || !(length > 1e-4f) ||
        !std::isfinite(reach) || !std::isfinite(damage) || !(damage > 0.0f))
        return NullEntity;
    const auto middle = [&](Entity e) { // of its body
        const auto* character = registry.TryGet<CharacterController>(e);
        const auto* target    = registry.TryGet<AiTarget>(e);
        const float height    = character ? character->height : target ? target->height : 0.0f;
        return Impl::PositionOf(registry, e) + glm::vec3(0.0f, 0.5f * std::clamp(Finite(height, 0.0f), 0.0f, 100.0f), 0.0f);
    };
    const glm::vec2                  ahead   = glm::vec2(direction.x, direction.z) / length;
    const glm::vec3                  from    = middle(attacker);
    const std::optional<std::string> team    = TeamOf(registry, attacker);
    Entity                           hit     = NullEntity;
    float                            nearest = reach;
    const auto                       consider = [&](Entity e) {
        if (e == attacker || !registry.Has<WorldTransform>(e) || Lives::Dead(registry, e) || scene.IsAncestor(attacker, e))
            return;
        if (const auto other = TeamOf(registry, e); team && !team->empty() && other == team)
            return;
        const glm::vec3 to       = middle(e) - from;
        const glm::vec2 flat     = {to.x, to.z};
        const float     distance = glm::length(flat);
        if (!IsFinite(to) || distance > nearest || std::abs(to.y) > kStrikeHeight ||
            (distance > 0.5f && glm::dot(flat, ahead) < kStrikeCone * distance) || m_Impl->Blocked(scene, from, from + to, attacker, e))
            return;
        hit     = e;
        nearest = distance;
    };
    scene.GetRegistry().ViewOf<Health>().Each([&](Entity e, const Health&) { consider(e); });
    scene.GetRegistry().ViewOf<AiController>().Each([&](Entity e, const AiController&) { consider(e); });
    scene.GetRegistry().ViewOf<AiTarget>().Each([&](Entity e, const AiTarget&) { consider(e); });
    if (hit != NullEntity)
        ApplyDamage(scene, hit, damage, attacker);
    return hit;
}

bool AiSystem::CallTeam(Scene& scene, Entity entity, float radius)
{
    const auto it = m_Impl->instances.find(entity);
    if (it == m_Impl->instances.end() || !it->second.knows || !std::isfinite(radius) || !Impl::Alive(scene.GetRegistry(), entity) ||
        !scene.GetRegistry().Has<AiController>(entity))
        return false;
    m_Impl->Alarm(scene, it->second, radius);
    return true;
}

void AiSystem::Forget(Entity entity)
{
    if (const auto it = m_Impl->instances.find(entity); it != m_Impl->instances.end())
        m_Impl->Forget(it->second);
}

bool AiSystem::SetValue(Entity entity, std::string_view name, const AiValue& value)
{
    if ((std::holds_alternative<float>(value) && !std::isfinite(std::get<float>(value))) ||
        (std::holds_alternative<glm::vec3>(value) && !IsFinite(std::get<glm::vec3>(value))))
        return false;
    const auto it = m_Impl->instances.find(entity);
    if (it == m_Impl->instances.end() || !it->second.program) {
        std::vector<BehaviorValue>& pending = m_Impl->pendingValues[entity];
        std::erase_if(pending, [&](const BehaviorValue& v) { return v.name == name; });
        pending.push_back({std::string(name), value});
        return true;
    }
    for (BehaviorValue& v : it->second.values)
        if (v.name == name && v.value.index() == value.index()) {
            v.value = value;
            return true;
        }
    return false;
}

std::optional<AiValue> AiSystem::Value(Entity entity, std::string_view name) const
{
    const auto find = [&](const std::vector<BehaviorValue>& values) -> std::optional<AiValue> {
        const auto it = std::ranges::find(values, name, &BehaviorValue::name);
        return it == values.end() ? std::nullopt : std::optional(it->value);
    };
    if (const auto it = m_Impl->pendingValues.find(entity); it != m_Impl->pendingValues.end())
        if (auto value = find(it->second))
            return value;
    const auto it = m_Impl->instances.find(entity);
    return it == m_Impl->instances.end() ? std::nullopt : find(it->second.values);
}

std::optional<AiInfo> AiSystem::Inspect(Entity entity) const
{
    const auto it = m_Impl->instances.find(entity);
    if (it == m_Impl->instances.end())
        return std::nullopt;
    const Instance& ai = it->second;
    AiInfo          info{.behavior = ai.program ? ai.file : std::string(),
                         .action   = "-",
                         .problem  = ai.problem,
                         .target   = ai.target,
                         .sees     = ai.sees,
                         .knows    = ai.knows,
                         .alarmed  = ai.alarmed,
                         .heard    = ai.heard,
                         .sense    = ai.sense,
                         .lastKnown = ai.lastKnown,
                         .noise     = ai.noise,
                         .eye       = ai.eye,
                         .forward   = ai.forward,
                         .values    = ai.values,
                         .nodes     = {}};
    for (const Track& track : ai.tracks)
        info.awareness = std::max(info.awareness, track.awareness);
    if (ai.knows)
        info.awareness = 1.0f;
    for (std::size_t i = 0; ai.program && i < ai.states.size(); ++i) {
        const Program::Node& node   = ai.program->nodes[i];
        const NodeState&     state  = ai.states[i];
        const BehaviorStatus result = state.step == ai.step && ai.step > 0 ? state.result : BehaviorStatus::Idle;
        info.nodes.emplace_back(node.node->id, result);
        if (node.kind == BehaviorNodeKind::Action && result == BehaviorStatus::Running && info.action == "-")
            info.action = node.node->Title();
    }
    return info;
}

const AiStats& AiSystem::Stats() const { return m_Impl->stats; }

void AiSystem::Provide(const std::string& path, std::shared_ptr<const BehaviorTree> tree)
{
    if (!tree) {
        const auto it = m_Impl->trees.find(path);
        if (it == m_Impl->trees.end() || !it->second.provided)
            return;
        it->second.provided.reset();
        ++it->second.version;
        if (std::error_code ec; std::filesystem::exists(PathFromUtf8(path), ec)) // (the editor may just have renamed it)
            m_Impl->Load(path, it->second);
        return;
    }
    const auto [it, inserted] = m_Impl->trees.try_emplace(path);
    if (inserted)
        m_Impl->treeFiles.MarkLoaded(path);
    it->second.provided = std::make_shared<const Program>(std::move(tree));
    ++it->second.version;
}

std::optional<std::string> AiSystem::TeamOf(const Registry& registry, Entity entity)
{
    const auto* target = registry.TryGet<AiTarget>(entity);
    if (const auto* ai = registry.TryGet<AiController>(entity)) {
        if (!ai->enabled)
            return std::nullopt;
        return target && target->team.empty() ? std::string() : ai->team;
    }
    if (target)
        return target->team;
    if (registry.Has<PlayerController>(entity))
        return std::string("Player");
    return std::nullopt;
}

} // namespace Engine
