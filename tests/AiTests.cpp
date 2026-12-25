// Enemies and life: behaviors (.ubehavior), senses, the list's rules, Health, the player's figure.
#include "BlueprintTestUtil.h"
#include "Test.h"

#include "Engine/AI/AiWorld.h"
#include "Engine/AI/Behavior.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/ThreadPool.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Game/PlayerControl.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace Engine;
namespace fs = std::filesystem;

namespace {

fs::path AiDir(const char* name)
{
    const fs::path  dir = fs::temp_directory_path() / "ungine_tests" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

BehaviorNode Entry(BehaviorKind kind, std::vector<BehaviorCondition> conditions = {}, std::vector<BehaviorNode> children = {})
{
    BehaviorNode node = MakeBehaviorNode(kind);
    node.conditions   = std::move(conditions);
    node.children     = std::move(children);
    return node;
}

// A floor of 60 x 60 m, a navmesh on it (optional) and everything that runs a scene with enemies.
struct Arena {
    EventBus             events;
    ThreadPool           jobs{2};
    PhysicsWorld         physics{jobs, events};
    NavigationWorld      navigation{nullptr, nullptr, &physics};
    AiWorld              ai{&events, &physics, &navigation};
    Scene                scene;
    PlayerControl        control;
    PlayerInput          input;
    Entity               player = NullEntity;
    std::vector<AiEvent> log;
    Subscription         subscription = events.Subscribe<AiEvent>([this](const AiEvent& e) { log.push_back(e); });
    fs::path             dir;

    explicit Arena(const char* name, bool navmesh = true) : dir(AiDir(name))
    {
        ai.SetRandomSeed(7);
        navigation.SetRandomSeed(7);
        Wall({0.0f, -0.5f, 0.0f}, {30.0f, 0.5f, 30.0f});
        if (navmesh) {
            const Entity bounds = scene.CreateEntity("Bounds");
            scene.GetRegistry().Emplace<NavMeshBounds>(bounds, NavMeshBounds{.halfExtents = {32.0f, 4.0f, 32.0f}});
        }
    }
    Registry& R() { return scene.GetRegistry(); }
    Entity    Wall(const glm::vec3& position, const glm::vec3& half)
    {
        const Entity e = scene.CreateEntity("Wall");
        scene.EditTransform(e).position = position;
        R().Emplace<RigidBody>(e, RigidBody{.type = BodyType::Static});
        Collider c;
        c.halfExtents = half;
        R().Emplace<Collider>(e, c);
        return e;
    }
    Entity Player(const glm::vec3& position, const Health& health = {})
    {
        player = scene.CreateEntity("Player");
        scene.EditTransform(player).position = position;
        R().Emplace<CharacterController>(player);
        R().Emplace<PlayerController>(player);
        R().Emplace<Health>(player, health);
        return player;
    }
    // Looks along -Z unless turned.
    Entity Enemy(const glm::vec3& position, const std::optional<BehaviorAsset>& behavior = std::nullopt, float yaw = 0.0f,
                 const AiSenses& senses = {})
    {
        const Entity e = scene.CreateEntity("Enemy");
        Transform&   t = scene.EditTransform(e);
        t.position     = position;
        t.rotation     = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
        R().Emplace<CharacterController>(e, CharacterController{.rotation = CharacterRotation::Script});
        R().Emplace<NavAgent>(e);
        R().Emplace<AiSenses>(e, senses);
        R().Emplace<Health>(e, Health{.team = kTeamEnemies});
        if (behavior) {
            const fs::path file = dir / ("b" + std::to_string(static_cast<std::uint64_t>(e)) + ".ubehavior");
            CHECK(SaveBehavior(file, *behavior));
            R().Emplace<BehaviorTree>(e, BehaviorTree{.file = PathToUtf8(file)});
        }
        return e;
    }
    void Start()
    {
        scene.UpdateTransforms();
        physics.Sync(scene);
        navigation.Build(scene);
        control.Begin(scene, physics);
    }
    void Frame()
    {
        constexpr float dt = 1.0f / 60.0f;
        physics.Sync(scene);
        (void)control.Update(scene, physics, input, dt, &ai);
        physics.Step(scene, dt);
        physics.Interpolate(scene, 1.0f);
        control.UpdateView(scene, physics);
        ai.Update(scene, dt);
        navigation.Update(scene, dt);
        scene.UpdateTransforms();
    }
    void Run(float seconds)
    {
        for (int i = 0; i < static_cast<int>(std::round(seconds * 60.0f)); ++i)
            Frame();
    }
    template <class F>
    bool RunUntil(float seconds, F&& done)
    {
        for (int i = 0; i < static_cast<int>(std::round(seconds * 60.0f)); ++i) {
            if (done())
                return true;
            Frame();
        }
        return done();
    }
    glm::vec3 At(Entity e) { return R().Get<WorldTransform>(e).matrix[3]; }
    float     Distance(Entity a, Entity b) { return glm::distance(At(a), At(b)); }
    glm::vec3 Forward(Entity e) { return -glm::vec3(R().Get<WorldTransform>(e).matrix[2]); }
    int       Count(AiEvent::Type type, Entity e)
    {
        return static_cast<int>(std::ranges::count_if(log, [&](const AiEvent& x) { return x.type == type && x.entity == e; }));
    }
    BehaviorStatus Status(Entity e, std::size_t entry)
    {
        const AiDebug* debug = ai.Debug(e);
        return debug && entry < debug->status.size() ? debug->status[entry] : BehaviorStatus::Idle;
    }
};

} // namespace

TEST_CASE(Ai_BehaviorFileRoundtripAndLimits)
{
    BehaviorAsset asset = DefaultBehavior();
    BehaviorNode  value = Entry(BehaviorKind::SetValue, {{.check = BehaviorCheck::Value, .negate = true, .name = "Alarm",
                                                          .compare = BehaviorCompare::NotEqual, .number = 2.5f},
                                                         {.check = BehaviorCheck::Cooldown, .number = 4.0f}});
    value.name    = "Alarm";
    value.number  = -3.0f;
    value.label   = "Alarm an";
    value.enabled = false;
    asset.root.children.push_back(value);
    std::string                        error;
    const std::optional<BehaviorAsset> again = ParseBehavior(WriteBehavior(asset), &error);
    CHECK(again && *again == asset);
    CHECK(CountBehaviorNodes(asset.root) == 10);

    const fs::path file = AiDir("ai_file") / "Sub" / "A.ubehavior";
    CHECK(SaveBehavior(file, asset) && LoadBehavior(file) == asset);
    CHECK(IsBehaviorFile("x/Guard.UBEHAVIOR") && !IsBehaviorFile("Guard.json"));

    // Every kind and check survives the way through a file.
    for (std::size_t i = 0; i < kBehaviorKindCount; ++i) {
        BehaviorAsset one;
        one.root.children.push_back(MakeBehaviorNode(static_cast<BehaviorKind>(i)));
        for (std::size_t c = 0; c < kBehaviorCheckCount; ++c)
            one.root.children[0].conditions.push_back({.check = static_cast<BehaviorCheck>(c)});
        CHECK(ParseBehavior(WriteBehavior(one)) == one);
    }

    // Broken files: a message, no crash.
    for (const char* bad : {"", "[]", "{}", R"({"root":5})", R"({"root":{"kind":"dance"}})", R"({"root":{"kind":"wait"}})",
                            R"({"root":{"kind":"first","entries":[{"kind":"wait","entries":[{"kind":"wait"}]}]}})",
                            R"({"root":{"kind":"first","conditions":[7]}})",
                            R"({"root":{"kind":"first","conditions":[{"check":"value","compare":"~"}]}})"}) {
        error.clear();
        CHECK(!ParseBehavior(bad, &error) && !error.empty());
    }
    std::string deep = R"({"root":)";
    for (int i = 0; i < 40; ++i)
        deep += R"({"kind":"first","entries":[)";
    deep += R"({"kind":"wait"})";
    for (int i = 0; i < 40; ++i)
        deep += "]}";
    CHECK(!ParseBehavior(deep + "}", &error));
    // Numbers out of range are limited.
    const auto limited = ParseBehavior(R"({"root":{"kind":"first","entries":[{"kind":"move","distance":-5,"speed":5000}]}})");
    CHECK(limited && limited->root.children[0].distance == 0.0f && limited->root.children[0].speed == 100.0f);
    CHECK(!LoadBehavior("missing.ubehavior", &error) && error.find("missing.ubehavior") != std::string::npos);
}

TEST_CASE(Ai_ListEditing)
{
    // a, G{b, H{c, d}}, e
    const auto leaf = [](const char* name) {
        BehaviorNode n = MakeBehaviorNode(BehaviorKind::Event);
        n.name         = name;
        return n;
    };
    BehaviorNode root = MakeBehaviorNode(BehaviorKind::First);
    BehaviorNode g    = Entry(BehaviorKind::Sequence, {}, {leaf("b"), Entry(BehaviorKind::Random, {}, {leaf("c"), leaf("d")})});
    root.children     = {leaf("a"), g, leaf("e")};
    const auto text = [](const BehaviorNode& node) {
        const auto write = [](const auto& self, const BehaviorNode& n) -> std::string {
            if (!IsBehaviorGroup(n.kind))
                return n.name;
            std::string out = "(";
            for (const BehaviorNode& c : n.children)
                out += self(self, c);
            return out + ")";
        };
        return write(write, node);
    };
    CHECK(text(root) == "(a(b(cd))e)");
    const auto moved = [&](const BehaviorPath& from, const BehaviorPath& group, std::size_t index) {
        BehaviorNode copy = root;
        const auto   path = MoveBehaviorNode(copy, from, group, index);
        const BehaviorNode* was = FindBehaviorNode(root, from);
        CHECK(!path || *FindBehaviorNode(copy, *path) == *was); // the returned place is right
        CHECK(path || copy == root);
        return path ? text(copy) : std::string("no");
    };
    CHECK(moved({0}, {}, 3) == "((b(cd))ea)" && moved({0}, {}, 1) == "(a(b(cd))e)" && moved({2}, {}, 0) == "(ea(b(cd)))");
    CHECK(moved({0}, {1}, 1) == "((ba(cd))e)" && moved({0}, {1, 1}, 0) == "((b(acd))e)");
    CHECK(moved({1, 0}, {1, 1}, 1) == "(a((cbd))e)" && moved({1, 1, 0}, {}, 0) == "(ca(b(d))e)");
    CHECK(moved({1}, {1, 1}, 0) == "no" && moved({1}, {1}, 0) == "no" && moved({}, {1}, 0) == "no" && moved({0}, {2}, 0) == "no" &&
          moved({7}, {}, 0) == "no");
    CHECK(RemoveBehaviorNode(root, {1, 1, 0}) && text(root) == "(a(b(d))e)" && !RemoveBehaviorNode(root, {}) && !RemoveBehaviorNode(root, {9}));
    CHECK(InsertBehaviorNode(root, {1, 1}, 99, leaf("x")) == BehaviorPath({1, 1, 1}) && !InsertBehaviorNode(root, {0}, 0, leaf("x")));
}

TEST_CASE(Ai_ComponentsRoundtripInScenes)
{
    Scene        scene;
    const Entity e = scene.CreateEntity("Guard");
    Registry&    r = scene.GetRegistry();
    r.Emplace<Health>(e, Health{.max = 50.0f, .current = 20.0f, .team = 3, .removeAfter = 2.0f, .respawnAfter = 5.0f, .fallOver = true});
    r.Emplace<AiSenses>(e, AiSenses{.sightRange = 9.0f, .sightAngle = 1.0f, .hearing = 0.5f, .memory = 3.0f, .alertRange = 0.0f});
    const fs::path dir = AiDir("ai_scene");
    r.Emplace<BehaviorTree>(e, BehaviorTree{.file = PathToUtf8(dir / "Guard.ubehavior"), .enabled = false});
    r.Emplace<PlayerController>(e, PlayerController{.noise = 0.5f, .attackDamage = 30.0f, .attackRange = 3.0f, .showHealth = false});
    CHECK(SaveBehavior(dir / "Guard.ubehavior", DefaultBehavior()));
    const std::uint64_t uuid = r.Get<Uuid>(e).value;
    const fs::path      file = dir / "A.scene.json";
    SaveSceneFile(file, scene, static_cast<const AssetManager*>(nullptr));
    std::ifstream     in(file);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    CHECK(text.find("\"Guard.ubehavior\"") != std::string::npos); // relative to the scene
    Scene loaded;
    (void)LoadSceneFile(file, loaded, static_cast<AssetManager*>(nullptr));
    const Entity    copy = loaded.FindByUuid(uuid);
    const Registry& l    = loaded.GetRegistry();
    CHECK(copy != NullEntity && l.Get<Health>(copy) == r.Get<Health>(e) && l.Get<AiSenses>(copy) == r.Get<AiSenses>(e) &&
          l.Get<BehaviorTree>(copy) == r.Get<BehaviorTree>(e) && l.Get<PlayerController>(copy) == r.Get<PlayerController>(e));
}

TEST_CASE(Ai_SeesWithinTheConeNotThroughWalls)
{
    Arena        a("ai_sight");
    const Entity player = a.Player({0.0f, 0.0f, -8.0f});
    const Entity front  = a.Enemy({0.0f, 0.0f, 0.0f}); // looks at the player
    const Entity away   = a.Enemy({3.0f, 0.0f, 0.0f}, std::nullopt, glm::pi<float>(), AiSenses{.alertRange = 0.0f});
    const Entity blind  = a.Enemy({-6.0f, 0.0f, 0.0f}, std::nullopt, 0.0f, AiSenses{.sightRange = 5.0f});
    a.R().Get<AiSenses>(front).alertRange = 0.0f;
    a.Start();
    a.Run(0.15f);
    CHECK(a.ai.Target(front) == NullEntity); // reaction time
    a.Run(0.6f);
    CHECK(a.ai.Target(front) == player && a.ai.SeesTarget(front));
    CHECK(a.ai.Target(away) == NullEntity && a.ai.Target(blind) == NullEntity);
    CHECK(a.Count(AiEvent::Type::TargetSeen, front) == 1 && a.Count(AiEvent::Type::TargetSeen, away) == 0);

    // A wall in between: it remembers the place for a while, then forgets.
    const Entity wall = a.Wall({0.0f, 1.5f, -4.0f}, {8.0f, 1.5f, 0.2f});
    a.Run(0.3f);
    CHECK(!a.ai.SeesTarget(front) && a.ai.Target(front) == player);
    a.Run(8.5f);
    CHECK(a.ai.Target(front) == NullEntity && a.Count(AiEvent::Type::TargetLost, front) == 1);

    // Close behind it: noticed all the same.
    a.scene.DestroyEntity(wall);
    a.scene.EditTransform(player).position = {3.0f, 0.0f, -1.2f};
    a.scene.EditTransform(front).position  = {20.0f, 0.0f, 20.0f};
    a.Run(0.3f);
    CHECK(a.ai.SeesTarget(away));

    // The dead and the neutral are nobody's target.
    a.R().Get<Health>(player).team = kTeamNeutral;
    a.Run(0.2f);
    CHECK(a.ai.Target(away) == NullEntity);
    a.R().Get<Health>(player).team = kTeamPlayer;
    a.Run(0.3f);
    CHECK(a.ai.Target(away) == player);
    a.R().Get<Health>(player).current = 0.0f;
    a.Run(0.1f);
    CHECK(a.ai.Target(away) == NullEntity);
}

TEST_CASE(Ai_TellsItsTeamAndHearsNoises)
{
    Arena        a("ai_team");
    const Entity player = a.Player({0.0f, 0.0f, -8.0f});
    const Entity guard  = a.Enemy({0.0f, 0.0f, 0.0f});
    const Entity near   = a.Enemy({6.0f, 0.0f, 0.0f}, std::nullopt, glm::pi<float>());
    const Entity far    = a.Enemy({24.0f, 0.0f, 6.0f}, std::nullopt, glm::pi<float>());
    a.Start();
    a.Run(0.7f);
    CHECK(a.ai.SeesTarget(guard));
    CHECK(a.ai.Target(near) == player && !a.ai.SeesTarget(near)); // told
    CHECK(a.ai.Target(far) == NullEntity);

    const auto heard = [&](Entity e) {
        bool result = false;
        a.ai.ForEachBrain([&](const AiDebug& d) { result |= d.entity == e && d.heard; });
        return result;
    };
    a.ai.ReportNoise(a.scene, {24.0f, 0.0f, -6.0f}, 10.0f, player); // 12 m away
    a.Run(0.05f);
    CHECK(!heard(far));
    a.ai.ReportNoise(a.scene, {24.0f, 0.0f, -6.0f}, 15.0f, near); // of a friend
    a.Run(0.05f);
    CHECK(!heard(far));
    a.ai.ReportNoise(a.scene, {24.0f, 0.0f, -6.0f}, 15.0f, player);
    a.Run(0.05f);
    CHECK(heard(far));
    a.Run(8.2f);
    CHECK(!heard(far)); // forgotten
    a.Wall({24.0f, 1.5f, 0.0f}, {5.0f, 1.5f, 0.2f});
    a.Run(0.05f);
    a.ai.ReportNoise(a.scene, {24.0f, 0.0f, -6.0f}, 15.0f, player); // a wall shortens it
    a.Run(0.05f);
    CHECK(!heard(far));
    a.ai.ReportNoise(a.scene, {24.0f, 0.0f, -6.0f}, 30.0f, player);
    a.Run(0.05f);
    CHECK(heard(far));
    a.ai.ReportNoise(a.scene, glm::vec3(std::nanf("")), 30.0f, player); // nonsense is ignored
}

TEST_CASE(Ai_StepsOfTheFigureAreHeard)
{
    Arena        a("ai_steps");
    const Entity player = a.Player({0.0f, 0.0f, 9.0f});
    const Entity guard  = a.Enemy({0.0f, 0.0f, 0.0f}, std::nullopt, 0.0f, AiSenses{.proximity = 0.0f}); // turned away
    a.Start();
    const auto heard = [&] {
        bool result = false;
        a.ai.ForEachBrain([&](const AiDebug& d) { result |= d.entity == guard && d.heard; });
        return result;
    };
    a.input.move = {1.0f, 0.0f};
    a.Run(0.8f);
    CHECK(!heard()); // walks 9 m away
    a.input.sprint = true;
    CHECK(a.RunUntil(1.0f, heard));
    a.input = {};
    a.Run(8.5f);
    CHECK(!heard());
    a.scene.EditTransform(player).position = {0.0f, 0.0f, 4.0f};
    a.input.crouch = true;
    a.input.move   = {1.0f, 0.0f};
    a.Run(0.8f);
    CHECK(!heard()); // sneaks
}

TEST_CASE(Ai_ListInterruptsRunsInOrderAndSkips)
{
    Arena         a("ai_list", false);
    BehaviorAsset asset;
    BehaviorNode  alarm = Entry(BehaviorKind::Wait, {{.check = BehaviorCheck::Value, .name = "Alarm", .number = 1.0f}});
    alarm.seconds       = 0.5f;
    BehaviorNode first = Entry(BehaviorKind::SetValue), second = Entry(BehaviorKind::Wait), skipped = Entry(BehaviorKind::SetValue),
                 third = Entry(BehaviorKind::SetValue);
    first.name     = "First";
    first.number   = 1.0f;
    second.seconds = 1.0f;
    skipped.name   = "Skipped";
    skipped.number = 1.0f;
    skipped.enabled = false;
    third.name     = "Third";
    third.number   = 1.0f;
    BehaviorNode once = Entry(BehaviorKind::Event, {{.check = BehaviorCheck::Cooldown, .number = 5.0f}});
    once.name         = "Hello";
    asset.root.children = {alarm, once, Entry(BehaviorKind::Sequence, {}, {first, second, skipped, third})};
    const Entity e = a.Enemy({0.0f, 0.0f, 0.0f}, asset);
    a.Start();
    a.ai.SetValue(a.scene, e, "Kept", 4.0f); // as BeginPlay does, before the first update
    a.Run(0.5f);
    CHECK(a.ai.Value(e, "Kept") == 4.0f);
    CHECK(a.ai.Value(e, "First") == 1.0f && a.ai.Value(e, "Third") == 0.0f);
    // root, alarm, once, sequence, first, second, skipped, third
    CHECK(a.Status(e, 0) == BehaviorStatus::Running && a.Status(e, 1) == BehaviorStatus::Failed &&
          a.Status(e, 3) == BehaviorStatus::Running && a.Status(e, 5) == BehaviorStatus::Running);
    CHECK(a.Count(AiEvent::Type::Custom, e) == 1); // the cooldown holds
    a.Run(0.7f);
    CHECK(a.ai.Value(e, "Third") == 1.0f && a.ai.Value(e, "Skipped") == 0.0f);

    a.ai.SetValue(a.scene, e, "Alarm", 1.0f); // a higher entry interrupts
    a.Run(0.05f);
    CHECK(a.Status(e, 1) == BehaviorStatus::Running && a.Status(e, 3) == BehaviorStatus::Idle && a.Status(e, 5) == BehaviorStatus::Idle);
    a.ai.SetValue(a.scene, e, "Alarm", 0.0f); // and stops when its condition no longer holds
    a.ai.SetValue(a.scene, e, "Third", 0.0f);
    a.Run(0.5f);
    CHECK(a.Status(e, 1) == BehaviorStatus::Failed && a.Status(e, 5) == BehaviorStatus::Running);
    CHECK(a.ai.Value(e, "Third") == 0.0f); // began again, did not go on where it was
    a.Run(4.5f);
    CHECK(a.Count(AiEvent::Type::Custom, e) == 2);

    a.R().Get<BehaviorTree>(e).enabled = false;
    a.Run(0.05f);
    CHECK(a.ai.Debug(e) == nullptr);
}

TEST_CASE(Ai_BehaviorReloadsWhilePlaying)
{
    Arena         a("ai_reload", false);
    BehaviorAsset asset;
    asset.root.children = {Entry(BehaviorKind::Wait)};
    const Entity e      = a.Enemy({0.0f, 0.0f, 0.0f}, asset);
    a.Start();
    a.Run(0.2f);
    CHECK(a.ai.Debug(e) && a.ai.Debug(e)->status.size() == 2);
    asset.root.children.push_back(Entry(BehaviorKind::Wait));
    const fs::path file = PathFromUtf8(a.R().Get<BehaviorTree>(e).file);
    CHECK(SaveBehavior(file, asset));
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(5));
    CHECK(a.RunUntil(4.0f, [&] { return a.ai.Debug(e) && a.ai.Debug(e)->status.size() == 3; }));
    std::ofstream(file) << "broken"; // the last good one goes on
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(10));
    a.Run(3.0f);
    CHECK(a.ai.Debug(e) && a.ai.Debug(e)->status.size() == 3);
}

TEST_CASE(Ai_EnemyPatrolsChasesAttacksAndSearches)
{
    Arena        a("ai_enemy");
    a.Wall({0.0f, 1.5f, -9.0f}, {6.0f, 1.5f, 0.25f});
    const Entity player = a.Player({0.0f, 0.0f, -20.0f}, Health{.max = 25.0f, .current = 25.0f, .respawnAfter = 1.0f});
    const Entity enemy  = a.Enemy({0.0f, 0.0f, 10.0f}, DefaultBehavior());
    a.Start();
    const glm::vec3 home = a.At(enemy);
    float           walked = 0.0f;
    glm::vec3       last   = home;
    for (int i = 0; i < 900; ++i) {
        a.Frame();
        walked += glm::distance(a.At(enemy), last);
        last = a.At(enemy);
        CHECK(glm::distance(last, home) < 11.0f);
    }
    CHECK(walked > 5.0f);
    CHECK(a.ai.Target(enemy) == NullEntity && a.Status(enemy, 8) == BehaviorStatus::Running); // the patrol

    // In sight behind the corner of the wall: runs there, faster than on patrol, and hits.
    a.scene.EditTransform(player).position = a.At(enemy) + a.Forward(enemy) * 5.0f;
    a.scene.EditTransform(player).position.y = 0.0f;
    CHECK(a.RunUntil(3.0f, [&] { return a.ai.SeesTarget(enemy); }));
    CHECK(a.RunUntil(4.0f, [&] { return a.Count(AiEvent::Type::Damaged, player) > 0; }));
    CHECK(a.Distance(player, enemy) < 2.2f && glm::dot(a.Forward(enemy), glm::normalize(a.At(player) - a.At(enemy))) > 0.9f);
    CHECK(a.Count(AiEvent::Type::Attack, enemy) >= 1);
    CHECK(a.R().Get<Health>(player).current == 15.0f);
    // One hit a second, until the player is dead and back at the first place.
    CHECK(a.RunUntil(4.0f, [&] { return a.Count(AiEvent::Type::Died, player) == 1; }));
    a.input.move = {0.0f, 1.0f};
    const glm::vec3 fell = a.At(player);
    a.Run(0.5f);
    CHECK(glm::distance(a.At(player), fell) < 0.1f); // the dead do not walk
    a.input = {};
    CHECK(a.RunUntil(1.5f, [&] { return a.Count(AiEvent::Type::Respawned, player) == 1; }));
    a.Run(0.1f);
    CHECK(glm::distance(a.At(player), {0.0f, 0.0f, -20.0f}) < 0.3f && a.R().Get<Health>(player).current == 25.0f);

    // Something makes noise: it looks there, then goes back on patrol.
    a.Run(1.0f);
    CHECK(a.ai.Target(enemy) == NullEntity);
    const glm::vec3 noise{12.0f, 0.0f, 20.0f};
    a.ai.ReportNoise(a.scene, noise, 60.0f, player);
    CHECK(a.RunUntil(12.0f, [&] { return glm::distance(a.At(enemy), noise) < 1.3f; }));
    a.Run(1.0f);
    CHECK(a.Status(enemy, 7) == BehaviorStatus::Running); // looks around there
    a.Run(3.0f);
    CHECK(a.Status(enemy, 5) == BehaviorStatus::Failed && a.Status(enemy, 8) == BehaviorStatus::Running);
    CHECK(a.R().Get<NavAgent>(enemy).maxSpeed == NavAgent{}.maxSpeed); // its own speed again
}

TEST_CASE(Ai_WalksStraightWithoutANavmesh)
{
    Arena        a("ai_straight", false);
    const Entity player = a.Player({0.0f, 0.0f, -8.0f});
    const Entity enemy  = a.Enemy({0.0f, 0.0f, 0.0f}, DefaultBehavior());
    a.Start();
    CHECK(a.RunUntil(6.0f, [&] { return a.Count(AiEvent::Type::Damaged, player) > 0; }));
    // Without a character (a turret, a drone) the entity itself moves.
    BehaviorAsset asset;
    BehaviorNode  home  = Entry(BehaviorKind::Move);
    home.goal           = BehaviorGoal::Home;
    asset.root.children = {home};
    const Entity drone  = a.scene.CreateEntity("Drone");
    a.scene.EditTransform(drone).position = {10.0f, 0.0f, 10.0f};
    CHECK(SaveBehavior(a.dir / "drone.ubehavior", asset));
    a.R().Emplace<BehaviorTree>(drone, BehaviorTree{.file = PathToUtf8(a.dir / "drone.ubehavior")});
    a.Run(0.1f);
    a.scene.EditTransform(drone).position = {10.0f, 0.0f, 16.0f};
    a.Run(3.0f);
    CHECK(glm::distance(a.At(drone), {10.0f, 0.0f, 10.0f}) < 1.3f);
    (void)enemy;
}

TEST_CASE(Ai_PatrolsAPathAndFlees)
{
    Arena        a("ai_path");
    const Entity path = a.scene.CreateEntity("Route");
    for (const glm::vec3& at : {glm::vec3(6.0f, 0.0f, 0.0f), glm::vec3(6.0f, 0.0f, 6.0f), glm::vec3(-3.0f, 0.0f, 6.0f)})
        a.scene.EditTransform(a.scene.CreateEntity("Point", path)).position = at;
    BehaviorAsset asset;
    BehaviorNode  flee   = Entry(BehaviorKind::Flee, {{.check = BehaviorCheck::HealthBelow, .number = 30.0f}});
    BehaviorNode  patrol = Entry(BehaviorKind::Patrol);
    patrol.name          = "Route";
    patrol.seconds       = 0.2f;
    asset.root.children  = {flee, patrol};
    const Entity e       = a.Enemy({0.0f, 0.0f, 0.0f}, asset);
    a.Start();
    for (const glm::vec3& at : {glm::vec3(6.0f, 0.0f, 0.0f), glm::vec3(6.0f, 0.0f, 6.0f), glm::vec3(-3.0f, 0.0f, 6.0f), glm::vec3(6.0f, 0.0f, 0.0f)})
        CHECK(a.RunUntil(8.0f, [&] { return glm::distance(a.At(e), at) < 0.9f; }));
    // Hit from behind, nearly dead: runs from who did it.
    const Entity player = a.Player(a.At(e) - a.Forward(e) * 2.5f);
    a.R().Get<AiSenses>(e).proximity = 0.0f;
    CHECK(a.ai.ApplyDamage(a.scene, e, 80.0f, player));
    CHECK(a.ai.Target(e) == player);
    CHECK(a.RunUntil(8.0f, [&] { return a.Distance(e, player) > 11.0f; }));
}

TEST_CASE(Ai_HealthDamageDeathFallAndRemoval)
{
    Arena        a("ai_health", false);
    const Entity player = a.Player({0.0f, 0.0f, 0.0f});
    const Entity enemy  = a.Enemy({0.0f, 0.0f, -1.5f}, DefaultBehavior(), glm::pi<float>());
    Health&      health = a.R().Get<Health>(enemy);
    health.fallOver     = true;
    health.removeAfter  = 2.0f;
    a.R().Get<BehaviorTree>(enemy).enabled        = false;
    a.R().Get<PlayerController>(player).attackDamage = 40.0f;
    a.Start();
    a.Run(0.1f);
    CHECK(!a.ai.ApplyDamage(a.scene, enemy, std::nanf(""), player) && !a.ai.ApplyDamage(a.scene, a.scene.CreateEntity("Stone"), 5.0f));
    CHECK(a.ai.ApplyDamage(a.scene, enemy, -500.0f) && a.R().Get<Health>(enemy).current == 100.0f); // healing ends at the maximum

    // The figure looks along -Z, at the enemy; held down it hits twice a second.
    a.input.attack = true;
    a.Run(0.1f);
    CHECK(a.R().Get<Health>(enemy).current == 60.0f && a.ai.Target(enemy) == player);
    a.Run(1.2f);
    a.input.attack = false;
    CHECK(a.R().Get<Health>(enemy).current == 0.0f && a.Count(AiEvent::Type::Died, enemy) == 1);
    CHECK(!a.ai.ApplyDamage(a.scene, enemy, 5.0f, player)); // dead already
    // It lies on the ground.
    CHECK(!a.R().Has<CharacterController>(enemy) && a.R().Has<RigidBody>(enemy));
    a.Run(1.4f);
    CHECK(a.R().Valid(enemy) && glm::vec3(a.R().Get<WorldTransform>(enemy).matrix[1]).y < 0.5f);
    a.Run(1.0f);
    CHECK(!a.R().Valid(enemy));
    CHECK(a.ai.Stats().living == 1);

    // One that comes back stands again.
    const Entity boss = a.Enemy({10.0f, 0.0f, 0.0f});
    a.R().Get<Health>(boss) = Health{.max = 10.0f, .current = 10.0f, .team = kTeamEnemies, .respawnAfter = 1.0f, .fallOver = true};
    a.Run(0.1f);
    CHECK(a.ai.ApplyDamage(a.scene, boss, 50.0f));
    a.Run(0.5f);
    CHECK(!a.R().Has<CharacterController>(boss) && !a.R().Has<NavAgent>(boss));
    a.Run(1.0f);
    CHECK(a.R().Has<CharacterController>(boss) && a.R().Has<NavAgent>(boss) && !a.R().Has<RigidBody>(boss));
    CHECK(a.R().Get<Health>(boss).current == 10.0f && glm::distance(a.At(boss), {10.0f, 0.0f, 0.0f}) < 0.2f);
    CHECK(glm::vec3(a.R().Get<WorldTransform>(boss).matrix[1]).y > 0.99f);
}

TEST_CASE(Ai_FigureShowsItsHealth)
{
    Arena        a("ai_bar", false);
    const Entity player = a.Player({0.0f, 0.0f, 0.0f});
    a.Start();
    a.Run(0.1f);
    const auto bar = [&]() -> const UiWidget* {
        const UiWidget* found = nullptr;
        a.R().ViewOf<UiWidget>().Each([&](Entity, const UiWidget& w) {
            if (w.type == UiWidgetType::ProgressBar)
                found = &w;
        });
        return found;
    };
    CHECK(bar() && bar()->value == 1.0f && !bar()->interactable);
    CHECK(a.ai.ApplyDamage(a.scene, player, 75.0f));
    a.Run(0.05f);
    CHECK(bar() && std::abs(bar()->value - 0.25f) < 1e-4f);
    a.R().Get<PlayerController>(player).showHealth = false;
    a.Run(0.05f);
    CHECK(!bar());
    a.R().Get<PlayerController>(player).showHealth = true;
    a.Run(0.05f);
    CHECK(bar());
    a.control.Leave(a.scene, a.physics);
    CHECK(!bar());
}

TEST_CASE(Ai_BlueprintNodesAndEvents)
{
    using namespace BlueprintTest;
    Runner       r;
    PhysicsWorld* const none = nullptr;
    AiWorld      ai{&r.bus, none, nullptr};
    r.scripts.SetAiWorld(&ai);

    Graph      g;
    const auto say = [&](std::uint32_t event, const char* text) {
        const auto print = g.Node("Debug.Print");
        g.Set(print, "Text", std::string(text));
        g.Link(event, "Out", print, "In");
        return print;
    };
    say(g.Node("Event.TargetSeen"), "seen");
    say(g.Node("Event.TargetLost"), "lost");
    say(g.Node("Event.AiAttack"), "attack");
    say(g.Node("Event.Custom", "Shout"), "shout");
    say(g.Node("Event.Died"), "died");
    say(g.Node("Event.Respawned"), "back");
    const auto damaged = say(g.Node("Event.Damaged"), "hurt");
    const auto get     = g.Node("Health.Get");
    const auto numbers = g.Node("Debug.Print");
    g.Link(damaged, "Then", numbers, "In");
    g.Link(get, "Current", numbers, "Text");
    const auto begin = g.Node("Event.BeginPlay");
    const auto set   = g.Node("AI.SetValue", "Brave");
    g.Set(set, "Value", 2.0f);
    const auto value = g.Node("AI.GetValue", "Brave");
    const auto brave = g.Node("Debug.Print");
    g.Link(begin, "Out", set, "In");
    g.Link(set, "Then", brave, "In");
    g.Link(value, "Value", brave, "Text");
    const auto hurt = g.Node("Health.ApplyDamage"); // itself, by itself
    g.Set(hurt, "Amount", 30.0f);
    const auto heal = g.Node("Health.Heal");
    g.Set(heal, "Amount", 5.0f);
    g.Link(brave, "Then", hurt, "In");
    g.Link(hurt, "Then", heal, "In");
    const auto noise = g.Node("AI.MakeNoise");
    g.Link(heal, "Then", noise, "In");
    CHECK(g.Valid());

    const Entity  guard = r.Add("Guard", "guard.ugraph", g.g);
    BehaviorAsset asset;
    BehaviorNode  shout = Entry(BehaviorKind::Event, {{.check = BehaviorCheck::Cooldown, .number = 60.0f}});
    shout.name          = "Shout";
    asset.root.children = {shout, Entry(BehaviorKind::Attack, {{.check = BehaviorCheck::SeesTarget}})};
    const fs::path file = AiDir("ai_nodes") / "Guard.ubehavior";
    CHECK(SaveBehavior(file, asset));
    Registry& reg = r.scene.GetRegistry();
    reg.Emplace<Health>(guard, Health{.team = kTeamEnemies, .respawnAfter = 0.5f});
    reg.Emplace<AiSenses>(guard);
    reg.Emplace<BehaviorTree>(guard, BehaviorTree{.file = PathToUtf8(file)});
    const Entity victim = r.scene.CreateEntity("Victim");
    r.scene.EditTransform(victim).position = {0.0f, 0.0f, -1.5f};
    reg.Emplace<Health>(victim);
    const auto run = [&](float seconds) {
        for (float t = 0.0f; t < seconds; t += 0.05f) {
            r.scripts.Update(r.scene, 0.05f);
            ai.Update(r.scene, 0.05f);
        }
    };
    r.scene.UpdateTransforms();
    r.scripts.Begin(r.scene);
    run(1.2f);
    CHECK(r.scripts.Stats().errors == 0);
    CHECK(reg.Get<Health>(guard).current == 75.0f);
    for (const char* text : {"seen", "attack", "shout", "hurt"})
        CHECK(r.Printed(text));
    CHECK(r.Printed("2") || r.Printed("2.0") || r.Printed("2.000"));
    CHECK(reg.Get<Health>(victim).current < 100.0f && !r.Printed("lost"));
    CHECK(ai.ApplyDamage(r.scene, victim, 500.0f));
    run(0.1f);
    CHECK(r.Printed("lost"));
    CHECK(ai.ApplyDamage(r.scene, guard, 500.0f));
    run(1.0f);
    CHECK(r.Printed("died") && r.Printed("back"));

    r.scripts.End(r.scene);
    r.scripts.SetAiWorld(nullptr); // reported, no crash
    r.scripts.Begin(r.scene);
    run(0.1f);
    CHECK(r.scripts.Stats().errors > 0);
}
