#include "BlueprintTestUtil.h"
#include "Engine/Ai/AiSystem.h"
#include "Engine/Assets/AssetPaths.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/ThreadPool.h"
#include "Engine/Game/PlayerControl.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/SceneSerializer.h"

#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>

using namespace Engine;
namespace fs = std::filesystem;

namespace {

using Type = BehaviorNodeType;

BehaviorNode Box(Type type, std::vector<std::pair<std::string, BehaviorSetting>> settings = {}, std::vector<BehaviorNode> children = {})
{
    BehaviorNode node;
    node.type     = type;
    node.children = std::move(children);
    for (auto& [key, value] : settings)
        node.Set(key, std::move(value));
    return node;
}

BehaviorTree Tree(std::vector<BehaviorNode> children, std::vector<BehaviorValue> values = {}, Type root = Type::Selector)
{
    BehaviorTree tree;
    tree.root.type = root;
    tree.values    = std::move(values);
    for (BehaviorNode& child : children)
        CHECK(tree.Insert(1, std::move(child)) != 0);
    return tree;
}

// 40 x 40 m of ground, a guard at the origin looking along -Z and a figure to notice.
struct World {
    static constexpr float kFrame = 1.0f / 60.0f;
    ThreadPool           jobs{2};
    EventBus             bus;
    Scene                scene;
    PhysicsWorld         physics{jobs, bus, nullptr};
    NavigationWorld      nav{&jobs, nullptr, &physics};
    AiSystem             ai{&bus, &physics, &nav};
    std::vector<AiEvent> events;
    Subscription         sub;
    Entity               guard = NullEntity, figure = NullEntity;

    World()
    {
        sub = bus.Subscribe<AiEvent>([this](const AiEvent& e) { events.push_back(e); });
        Solid("Ground", {0.0f, -0.5f, 0.0f}, {20.0f, 0.5f, 20.0f});
        const Entity bounds = scene.CreateEntity("Bounds");
        scene.GetRegistry().Emplace<NavMeshBounds>(bounds, NavMeshBounds{.halfExtents = {21.0f, 4.0f, 21.0f}});
        ai.SetRandomSeed(3);
        nav.SetRandomSeed(3);
    }
    Entity Solid(const char* name, const glm::vec3& position, const glm::vec3& half)
    {
        const Entity e = scene.CreateEntity(name);
        scene.EditTransform(e).position = position;
        Collider c;
        c.halfExtents = half;
        scene.GetRegistry().Emplace<Collider>(e, c);
        scene.GetRegistry().Emplace<RigidBody>(e, RigidBody{.type = BodyType::Static});
        return e;
    }
    Entity Character(const char* name, const glm::vec3& position)
    {
        const Entity e = scene.CreateEntity(name);
        scene.EditTransform(e).position = position;
        scene.GetRegistry().Emplace<CharacterController>(e, CharacterController{.rotation = CharacterRotation::Movement});
        return e;
    }
    Entity Guard(const BehaviorTree& tree, const glm::vec3& position = {0.0f, 0.0f, 0.0f}, AiController settings = {})
    {
        const Entity e = Character("Guard", position);
        scene.GetRegistry().Emplace<NavAgent>(e);
        settings.behavior = "test_" + std::to_string(EntityIndex(e)) + ".ubt";
        ai.Provide(settings.behavior, std::make_shared<const BehaviorTree>(tree));
        scene.GetRegistry().Emplace<AiController>(e, settings);
        if (guard == NullEntity)
            guard = e;
        return e;
    }
    void Figure(const glm::vec3& position)
    {
        figure = Character("Figure", position);
        scene.GetRegistry().Emplace<AiTarget>(figure);
    }
    void Place(Entity e, const glm::vec3& position) { scene.EditTransform(e).position = position; }
    void Start()
    {
        scene.UpdateTransforms();
        physics.Sync(scene);
        nav.Build(scene);
    }
    void Run(float seconds)
    {
        for (float t = 0.0f; t < seconds - 1e-4f; t += kFrame) {
            physics.Step(scene, kFrame);
            ai.Update(scene, kFrame);
            nav.Update(scene, kFrame);
        }
    }
    // Runs until `done` or for at most `seconds`.
    template <class F>
    bool Until(float seconds, F&& done)
    {
        for (float t = 0.0f; t < seconds; t += kFrame) {
            Run(kFrame);
            if (done())
                return true;
        }
        return false;
    }
    glm::vec3 At(Entity e) { return glm::vec3(scene.GetRegistry().Get<WorldTransform>(e).matrix[3]); }
    AiInfo    Info() { return ai.Inspect(guard).value_or(AiInfo{}); }
    AiController& Settings() { return scene.GetRegistry().Get<AiController>(guard); }
    float     Distance() { return glm::distance(At(guard), At(figure)); }
    std::size_t Count(AiEvent::Kind kind) const
    {
        return static_cast<std::size_t>(std::ranges::count(events, kind, &AiEvent::kind));
    }
};

const BehaviorTree kIdle = Tree({Box(Type::Wait, {{"seconds", 1000.0f}})});

} // namespace

TEST_CASE(Ai_BehaviorTreeFilesAndEdits)
{
    // Every box type: named once, defaults that survive their own limits.
    std::set<std::string> ids;
    CHECK(BehaviorNodeTypes().size() == static_cast<std::size_t>(Type::Count));
    for (std::size_t i = 0; i < BehaviorNodeTypes().size(); ++i) {
        const BehaviorNodeDesc& d = BehaviorNodeTypes()[i];
        CHECK(static_cast<std::size_t>(d.type) == i && ids.insert(d.id).second && !d.title.empty() && !d.tooltip.empty());
        CHECK(FindBehaviorNodeType(d.id) == &d);
        BehaviorNode node = Box(d.type);
        for (const BehaviorSettingDesc& s : d.settings) {
            node.Set(s.key, s.fallback);
            CHECK(node.settings.empty()); // defaults are not stored
        }
    }

    // Files: what is written is read back; the presets have no problems.
    for (std::size_t p = 0; p < static_cast<std::size_t>(BehaviorPreset::Count); ++p) {
        const auto         preset = static_cast<BehaviorPreset>(p);
        const BehaviorTree tree   = MakeBehaviorTree(preset);
        const auto         read   = ParseBehaviorTree(BehaviorTreeToJson(tree));
        CHECK(read && *read == tree);
        CHECK(ValidateBehaviorTree(tree).empty() == (preset != BehaviorPreset::Empty));
    }
    BehaviorTree tree = Tree({Box(Type::Wait, {{"seconds", 3.5f}}), Box(Type::Patrol, {{"back", true}})},
                             {{"Ammo", 5.0f}, {"Mode", std::string("calm")}, {"Post", glm::vec3(1, 2, 3)}, {"Friend", NullEntity}, {"Angry", true}});
    tree.root.children[0].note    = "Breathe \"in\"";
    tree.root.children[0].enabled = false;
    const auto read = ParseBehaviorTree(BehaviorTreeToJson(tree));
    CHECK(read && *read == tree);

    // Edits.
    const std::uint32_t wait = tree.root.children[0].id, patrol = tree.root.children[1].id;
    const std::uint32_t sequence = tree.Add(1, Type::Sequence);
    CHECK(sequence != 0 && tree.Count() == 4 && tree.Parent(sequence) == &tree.root);
    CHECK(tree.Add(wait, Type::Wait) == 0); // actions have no children
    CHECK(tree.Move(wait, sequence, 0) && tree.Parent(wait)->id == sequence);
    CHECK(!tree.Move(sequence, wait, 0) && !tree.Move(sequence, sequence, 0) && !tree.Move(1, sequence, 0));
    CHECK(tree.Move(sequence, 1, 0) && tree.root.children[0].id == sequence && tree.root.children[1].id == patrol);
    CHECK(tree.Move(sequence, 1, 2) && tree.root.children[1].id == sequence); // index counts before the removal
    CHECK(tree.Move(patrol, sequence, 5) && tree.Find(sequence)->children.back().id == patrol);
    CHECK(tree.Wrap(wait, Type::Repeat) && tree.Parent(wait)->type == Type::Repeat);
    CHECK(tree.Add(tree.Parent(wait)->id, Type::Wait) == 0); // a wrapper holds one box
    CHECK(!tree.Wrap(wait, Type::Wait) && !tree.Wrap(1, Type::Sequence) && !tree.Remove(1));
    std::set<std::uint32_t> unique;
    for (const std::uint32_t id : {std::uint32_t{1}, sequence, wait, patrol, tree.Parent(wait)->id})
        CHECK(tree.Find(id) && unique.insert(id).second);
    CHECK(tree.Remove(sequence) && tree.Count() == 1);

    // Limits: depth and values.
    std::uint32_t at = 1;
    std::size_t   depth = 1;
    while (const std::uint32_t next = tree.Add(at, Type::Sequence)) {
        at = next;
        ++depth;
    }
    CHECK(depth == BehaviorTree::kMaxDepth);
    BehaviorNode node = Box(Type::MoveTo, {{"distance", 1e9f}, {"place", std::string("nowhere")}, {"speed", std::nanf("")}, {"other", 1.0f}});
    CHECK(node.Number("distance") == 100.0f && node.Text("place") == "lastKnown" && node.Number("speed") == 0.0f && node.settings.size() == 1);

    // Damaged files: nothing crashes, what can be used is.
    std::string              error;
    std::vector<std::string> warnings;
    for (const char* bad : {"", "[]", "{}", "{\"root\":5}", "{\"root\":{\"type\":\"wait\"}}", "{\"version\":99,\"root\":{\"type\":\"selector\"}}"}) {
        error.clear();
        CHECK(!ParseBehaviorTree(bad, &error) && !error.empty());
    }
    const auto partly = ParseBehaviorTree(R"({"root":{"type":"selector","id":1,"children":[{"type":"dance"},{"type":"wait","id":1,"settings":{"seconds":"x","y":1}},
        7,{"type":"wait","children":[{"type":"wait"}]}]},"values":[{"name":"A","type":"number","value":"x"},{"name":"A","type":"bool"},{"name":""},3,{"name":"B","type":"huge"}]})",
                                          &error, &warnings);
    CHECK(partly && partly->root.children.size() == 2 && partly->root.children[0].id != 1 && partly->root.children[1].children.empty());
    CHECK(partly && partly->values.size() == 1 && partly->values[0].value == AiValue(0.0f) && warnings.size() >= 5);

    // Numbers from a file stay in the setting's range.
    const auto wild = ParseBehaviorTree(R"({"root":{"type":"selector","id":1,"children":[{"type":"moveTo","settings":{"distance":1e39,"speed":-7}}]}})");
    CHECK(wild && wild->root.children.size() == 1 && wild->root.children[0].Number("distance") == 100.0f && wild->root.children[0].Number("speed") == 0.0f);

    const auto high = ParseBehaviorTree(R"({"root":{"type":"selector","id":1,"children":[{"type":"wait","id":4294967294},{"type":"wait"},{"type":"wait"}]}})");
    CHECK(high.has_value());
    if (high)
        for (const BehaviorNode& child : high->root.children)
            CHECK(child.id > 1 && child.id < 100);

    // What an author should know.
    const auto told = [](const BehaviorTree& t, std::string_view text) {
        return std::ranges::any_of(ValidateBehaviorTree(t), [&](const BehaviorProblem& p) { return p.message.find(text) != std::string::npos; });
    };
    CHECK(told(Tree({Box(Type::Patrol), Box(Type::Wait)}), "never ends"));
    CHECK(told(Tree({Box(Type::Sequence)}), "no boxes"));
    CHECK(told(Tree({Box(Type::SetValue, {{"value", std::string("Ammo")}})}), "no value 'Ammo'"));
    CHECK(told(Tree({Box(Type::SetValue, {{"value", std::string("Ammo")}, {"to", std::string("much")}})}, {{"Ammo", 1.0f}}), "does not fit"));
    CHECK(ParseAiValue("1, 2.5 -3", AiValueType::Place) == AiValue(glm::vec3(1.0f, 2.5f, -3.0f)) && !ParseAiValue("1 2", AiValueType::Place));
    CHECK(!ParseAiValue("nan", AiValueType::Number) && !ParseAiValue("3x", AiValueType::Number));
}

TEST_CASE(Ai_SightAngleWallsLightAndCrouching)
{
    World w;
    w.Figure({0.0f, 0.0f, -8.0f});
    w.Guard(kIdle);
    const Entity wall = w.Solid("Wall", {0.0f, 1.0f, -4.0f}, {2.0f, 1.0f, 0.2f});
    w.Start();
    w.Run(2.0f);
    CHECK(!w.Info().knows && w.Info().awareness == 0.0f); // behind the wall

    w.Place(wall, {0.0f, 1.0f, 15.0f});
    CHECK(w.Until(2.0f, [&] { return w.Info().awareness > 0.1f; }));
    CHECK(!w.Info().sees); // not at once
    CHECK(w.Until(1.0f, [&] { return w.Info().sees; }));
    CHECK(w.Info().target == w.figure && w.Info().sense == AiSense::Sight && w.Count(AiEvent::Kind::Spotted) == 1);

    // Behind its back; the last known place stays (it followed him a moment longer), then it forgets.
    w.Settings().memory = 2.0f;
    w.Place(w.figure, {0.0f, 0.0f, 8.0f});
    w.Run(1.0f);
    CHECK(!w.Info().sees && w.Info().knows);
    w.Run(2.0f);
    CHECK(!w.Info().knows && w.Count(AiEvent::Kind::Lost) == 1);

    // Out of range.
    w.Place(w.figure, {0.0f, 0.0f, -19.0f});
    w.Run(2.0f);
    CHECK(!w.Info().knows);

    // Darkness hides at 8 m, a lamp next to the figure does not; behind a roof the sun does not count.
    w.ai.SetLighting({.sunIntensity = 0.0f, .skyIntensity = 0.01f});
    w.Settings().lightEffect = 1.0f;
    w.Place(w.figure, {0.0f, 0.0f, -8.0f});
    w.Run(2.0f);
    CHECK(!w.Info().knows);
    const Entity lamp = w.scene.CreateEntity("Lamp");
    w.scene.EditTransform(lamp).position = {1.0f, 2.0f, -8.0f};
    w.scene.GetRegistry().Emplace<Light>(lamp, Light{.intensity = 20.0f, .range = 10.0f});
    CHECK(w.Until(2.0f, [&] { return w.Info().sees; }));
    w.scene.DestroyEntity(lamp);
    w.ai.Forget(w.guard);
    w.ai.SetLighting({.sunIntensity = 3.0f, .skyIntensity = 0.01f});
    const Entity roof = w.Solid("Roof", {0.0f, 4.0f, -8.0f}, {12.0f, 0.1f, 12.0f});
    w.Run(2.0f);
    CHECK(!w.Info().knows);
    w.Place(roof, {0.0f, -30.0f, 0.0f});
    CHECK(w.Until(2.0f, [&] { return w.Info().sees; }));

    // Crouching: noticed only closer up, but never invisible right in front.
    w.ai.Forget(w.guard);
    w.Settings().crouchEffect = 1.0f;
    w.physics.SetCharacterCrouch(w.figure, true);
    w.Run(0.3f);
    w.ai.Forget(w.guard);
    w.Run(2.0f);
    CHECK(!w.Info().knows);
    w.Place(w.figure, {0.0f, 0.0f, -1.5f});
    CHECK(w.Until(2.0f, [&] { return w.Info().sees; }));

    // Invisible, and gone.
    w.scene.GetRegistry().Get<AiTarget>(w.figure).visibility = 0.0f;
    w.Settings().feelsTouch = false;
    w.ai.Forget(w.guard);
    w.Run(1.0f);
    CHECK(!w.Info().knows);
    w.scene.GetRegistry().Get<AiTarget>(w.figure).visibility = 1.0f;
    CHECK(w.Until(2.0f, [&] { return w.Info().sees; }));
    w.scene.DestroyEntity(w.figure);
    w.Run(0.3f);
    CHECK(!w.Info().knows && w.Info().target == NullEntity);
}

TEST_CASE(Ai_HearingTouchDamageAndTeam)
{
    World w;
    w.Figure({0.0f, 0.0f, 9.0f}); // behind the guard
    w.Guard(kIdle, {}, {.alarmRadius = 6.0f});
    const Entity mate    = w.Guard(kIdle, {4.0f, 0.0f, 0.0f});
    const Entity distant = w.Guard(kIdle, {-15.0f, 0.0f, 0.0f});
    const Entity other   = w.Guard(kIdle, {4.0f, 0.0f, 3.0f}, {.team = "Wolves", .sightRange = 0.0f, .hearing = 0.0f});
    for (const Entity e : {w.guard, mate, distant}) // the wolf does not matter to them here
        w.scene.GetRegistry().Get<AiController>(e).sightRange = 0.0f;
    w.Start();
    w.Run(0.5f);
    CHECK(!w.Info().heard);

    // A noise: in its radius, not through walls, not of its own team; forgotten after a while.
    w.ai.MakeNoise({0.0f, 0.0f, 9.0f}, 5.0f, w.figure);
    w.Run(0.2f);
    CHECK(!w.Info().heard);
    w.ai.MakeNoise({0.0f, 0.0f, 9.0f}, 12.0f, mate);
    w.Run(0.2f);
    CHECK(!w.Info().heard);
    const Entity wall = w.Solid("Wall", {0.0f, 2.0f, 5.0f}, {3.0f, 2.0f, 0.2f});
    w.Run(0.1f);
    w.ai.MakeNoise({0.0f, 0.0f, 9.0f}, 12.0f, w.figure);
    w.Run(0.2f);
    CHECK(!w.Info().heard);
    w.Place(wall, {0.0f, -30.0f, 0.0f});
    w.Run(0.1f);
    w.ai.MakeNoise({0.0f, 0.0f, 9.0f}, 12.0f, w.figure);
    w.ai.MakeNoise({std::nanf(""), 0.0f, 0.0f}, 12.0f);
    w.Run(0.2f);
    CHECK(w.Info().heard && !w.Info().knows && w.Info().noise.z > 8.5f && w.Count(AiEvent::Kind::Heard) >= 1);
    w.Settings().memory = 0.5f;
    w.Run(1.0f);
    CHECK(!w.Info().heard);
    w.Settings().memory = 12.0f;

    // Steps: running is heard, sneaking is not.
    w.Place(w.figure, {-6.0f, 0.0f, 6.0f});
    w.Run(0.2f);
    w.physics.SetCharacterCrouch(w.figure, true);
    w.physics.SetCharacterInput(w.figure, {2.0f, 0.0f, 0.0f}, false);
    w.Run(1.0f);
    CHECK(!w.Info().heard);
    w.physics.SetCharacterCrouch(w.figure, false);
    w.physics.SetCharacterInput(w.figure, {6.0f, 0.0f, 0.0f}, false);
    w.Run(1.0f);
    CHECK(w.Info().heard);
    w.physics.SetCharacterInput(w.figure, glm::vec3(0.0f), false);
    w.Run(0.2f);
    w.ai.Forget(w.guard);

    // Touch from behind: it knows; mates near it are told, others and other teams are not.
    w.Place(w.figure, {0.0f, 0.0f, 0.7f});
    w.Run(0.4f);
    CHECK(w.Info().knows && w.Info().sense == AiSense::Touch && !w.Info().alarmed);
    CHECK(w.ai.Inspect(mate)->knows && w.ai.Inspect(mate)->alarmed && w.ai.Inspect(mate)->target == w.figure);
    CHECK(!w.ai.Inspect(distant)->knows && !w.ai.Inspect(other)->knows);

    // Damage from far away: it knows who did it. From itself or a mate: nobody to go for.
    w.Place(w.figure, {0.0f, 0.0f, 15.0f});
    w.Run(0.2f);
    for (const Entity e : {w.guard, mate, distant})
        w.ai.Forget(e);
    w.ai.ApplyDamage(w.scene, w.guard, 5.0f, mate);
    w.ai.ApplyDamage(w.scene, w.guard, 5.0f, w.guard);
    w.ai.ApplyDamage(w.scene, w.guard, std::nanf(""), w.figure);
    w.Run(0.2f);
    CHECK(!w.Info().knows);
    w.ai.ApplyDamage(w.scene, w.guard, 5.0f, w.figure);
    w.Run(0.2f);
    CHECK(w.Info().knows && w.Info().sense == AiSense::Damage && w.Info().target == w.figure);
    CHECK(w.Count(AiEvent::Kind::Damage) == 3);

    // An AI Target on an AI changes how easy it is noticed, not its side.
    w.scene.GetRegistry().Emplace<AiTarget>(mate, AiTarget{.visibility = 0.5f});
    CHECK(AiSystem::TeamOf(w.scene.GetRegistry(), mate) == "Enemies");
    w.scene.GetRegistry().Get<AiTarget>(mate).team.clear();
    CHECK(AiSystem::TeamOf(w.scene.GetRegistry(), mate) == ""); // nobody minds it

    // Switched off: forgets, and is no target itself.
    w.Settings().enabled = false;
    w.Run(0.2f);
    CHECK(!w.ai.Inspect(w.guard) && !AiSystem::TeamOf(w.scene.GetRegistry(), w.guard));
}

TEST_CASE(Ai_GuardPatrolsChasesSearchesAndReturns)
{
    World w;
    w.Figure({12.0f, 0.0f, 16.0f}); // far behind
    const Entity route = w.scene.CreateEntity("Route");
    const std::vector<glm::vec3> points{{0.0f, 0.0f, -4.0f}, {-4.0f, 0.0f, -4.0f}, {-4.0f, 0.0f, 0.0f}};
    for (const glm::vec3& p : points)
        w.scene.EditTransform(w.scene.CreateEntity("Point", route)).position = p;
    w.Guard(MakeBehaviorTree(BehaviorPreset::Guard), {},
            {.patrolRoute = w.scene.GetRegistry().Get<Uuid>(route).value, .sightRange = 12.0f, .memory = 20.0f});
    w.Start();

    // The patrol comes by every point, at its own speed.
    std::set<std::size_t> visited;
    const auto            visit = [&] {
        for (std::size_t i = 0; i < points.size(); ++i)
            if (glm::distance(w.At(w.guard), points[i]) < 0.8f)
                visited.insert(i);
        return visited.size() == points.size();
    };
    CHECK(w.Until(20.0f, visit));
    CHECK(w.Info().action == "Patrol" && w.scene.GetRegistry().Get<NavAgent>(w.guard).maxSpeed == 1.8f);

    // It sees the figure: runs after it and hits.
    const glm::vec3 forward = w.Info().forward;
    w.Place(w.figure, w.At(w.guard) + forward * 6.0f + glm::vec3(0.0f, 0.1f, 0.0f));
    CHECK(w.Until(3.0f, [&] { return w.Info().action == "Chase the target"; }));
    CHECK(w.scene.GetRegistry().Get<NavAgent>(w.guard).maxSpeed == 4.5f);
    CHECK(w.Until(5.0f, [&] { return w.Count(AiEvent::Kind::Damage) == 1; }));
    CHECK(w.Distance() < 2.1f);
    CHECK(w.events.back().entity == w.figure || w.Count(AiEvent::Kind::Damage) == 1);

    // Gone: it goes to the last known place, looks around, forgets and patrols again.
    w.Place(w.figure, {15.0f, 0.0f, 18.0f});
    w.Settings().sightRange = 6.0f;
    CHECK(w.Until(4.0f, [&] { return w.Info().action == "Look around"; }));
    CHECK(w.Info().knows && !w.Info().sees);
    CHECK(w.Until(12.0f, [&] { return w.Info().action == "Patrol"; }));
    CHECK(!w.Info().knows);
    visited.clear();
    CHECK(w.Until(25.0f, visit));

    // A noise: it goes there.
    w.ai.MakeNoise({6.0f, 0.0f, 5.0f}, 30.0f);
    CHECK(w.Until(12.0f, [&] { return glm::distance(w.At(w.guard), glm::vec3(6.0f, 0.0f, 5.0f)) < 1.0f; }));
    CHECK(w.Until(10.0f, [&] { return w.Info().action == "Patrol"; }));

    // Its component goes while it walks: the agent stops and has its own speed again.
    w.scene.GetRegistry().Remove<AiController>(w.guard);
    w.Run(0.2f);
    CHECK(w.scene.GetRegistry().Get<NavAgent>(w.guard).maxSpeed == NavAgent{}.maxSpeed);
    CHECK(w.nav.MoveStatus(w.guard) == NavMoveStatus::Idle);
}

TEST_CASE(Ai_FlowBoxesWrappersAndValues)
{
    // Runs a tree and reads a number it counts up through blueprint events.
    const auto run = [](const BehaviorTree& tree, float seconds) {
        World w;
        w.Guard(tree);
        w.Start();
        w.Run(seconds);
        std::string names;
        for (const AiEvent& e : w.events)
            if (e.kind == AiEvent::Kind::RunEvent)
                names += e.name;
        return names;
    };
    const auto event = [](const char* name, float seconds = 0.0f) {
        return Box(Type::RunEvent, {{"event", std::string(name)}, {"seconds", seconds}});
    };
    const auto fails = [] { return Box(Type::Invert, {}, {Box(Type::Stop)}); };

    CHECK(run(Tree({fails(), event("a", 100.0f), event("b")}), 1.0f) == "a");
    CHECK(run(Tree({event("a"), fails(), event("b")}, {}, Type::Sequence), 0.25f).starts_with("aa")); // b is never reached
    CHECK(run(Tree({Box(Type::Repeat, {{"times", 3.0f}}, {event("a")}), event("b", 100.0f)}, {}, Type::Sequence), 2.0f) == "aaab");
    CHECK(run(Tree({Box(Type::Cooldown, {{"seconds", 1.0f}}, {event("a")}), Box(Type::Wait, {{"seconds", 0.2f}})}), 2.5f) == "aaa");
    CHECK(run(Tree({Box(Type::TimeLimit, {{"seconds", 0.5f}}, {event("a", 100.0f)}), event("b", 100.0f)}), 1.5f) == "ab");
    CHECK(run(Tree({Box(Type::Succeed, {}, {fails()}), event("b", 100.0f)}, {}, Type::Sequence), 0.5f) == "b");
    CHECK(run(Tree({Box(Type::Wait, {{"seconds", 1.0f}}), event("a", 0.5f)}, {}, Type::Parallel), 0.95f) == "aa");
    const std::string random = run(Tree({event("a", 0.1f), event("b", 0.1f)}, {}, Type::Random), 8.0f);
    CHECK(random.find('a') != std::string::npos && random.find('b') != std::string::npos);
    BehaviorTree off            = Tree({event("a", 100.0f), event("b", 100.0f)});
    off.root.children[0].enabled = false;
    CHECK(run(off, 0.5f) == "b");

    // A more important branch takes over as soon as its question is true, and gives back.
    World w;
    const auto is = [](const char* name, const char* with) {
        return Box(Type::Value, {{"value", std::string(name)}, {"with", std::string(with)}});
    };
    BehaviorTree tree = Tree({Box(Type::Sequence, {}, {is("Angry", "true"), Box(Type::MoveTo, {{"place", std::string("value")}, {"value", std::string("Post")}, {"speed", 2.0f}}),
                                                       Box(Type::SetValue, {{"value", std::string("Angry")}, {"to", std::string("false")}})}),
                              Box(Type::Wander, {{"radius", 3.0f}, {"speed", 1.0f}})},
                             {{"Angry", false}, {"Post", glm::vec3(8.0f, 0.0f, 8.0f)}, {"Ammo", 3.0f}});
    CHECK(ValidateBehaviorTree(tree).empty());
    w.Guard(tree);
    CHECK(w.ai.SetValue(w.guard, "Ammo", 7.0f)); // before its first update
    w.Start();
    w.Run(1.0f);
    CHECK(w.Info().action == "Walk around" && w.ai.Value(w.guard, "Ammo") == AiValue(7.0f));
    CHECK(!w.ai.SetValue(w.guard, "Ammo", std::string("many")) && !w.ai.SetValue(w.guard, "Nothing", 1.0f));
    CHECK(w.ai.SetValue(w.guard, "Angry", true));
    w.Run(0.3f);
    CHECK(w.Info().action == "Go to a place" && w.nav.MoveStatus(w.guard) == NavMoveStatus::Moving);
    CHECK(w.scene.GetRegistry().Get<NavAgent>(w.guard).maxSpeed == 2.0f);
    CHECK(w.Until(10.0f, [&] { return w.ai.Value(w.guard, "Angry") == AiValue(false); }));
    CHECK(glm::distance(w.At(w.guard), glm::vec3(8.0f, 0.0f, 8.0f)) < 1.0f);

    // An edit while it runs starts the tree again and keeps the values.
    tree.root.children.pop_back();
    tree.root.children.push_back(Box(Type::Wait, {{"seconds", 50.0f}}));
    tree.root.children.back().id = 90;
    w.ai.Provide(w.Settings().behavior, std::make_shared<const BehaviorTree>(tree));
    w.Run(0.3f);
    CHECK(w.Info().action == "Wait" && w.ai.Value(w.guard, "Ammo") == AiValue(7.0f));
    CHECK(w.scene.GetRegistry().Get<NavAgent>(w.guard).maxSpeed == NavAgent{}.maxSpeed);

    // Without a Nav Agent it says so instead of walking.
    w.scene.GetRegistry().Remove<NavAgent>(w.guard);
    CHECK(w.ai.SetValue(w.guard, "Angry", true));
    w.Run(0.3f);
    CHECK(w.Info().problem.find("Nav Agent") != std::string::npos);
}

// A branch that starts with a question, below other boxes than the root: the pause of a cooldown only
// after something was done, and no jumping back into a chase that cannot work.
TEST_CASE(Ai_CooldownAndRetryOfQuestionBranches)
{
    const auto fight = [] {
        return Box(Type::Sequence, {}, {Box(Type::HeardNoise), Box(Type::RunEvent, {{"event", std::string("a")}}), Box(Type::Forget)});
    };
    World w;
    w.Guard(Tree({Box(Type::Cooldown, {{"seconds", 2.0f}}, {fight()}), Box(Type::Wait, {{"seconds", 0.2f}})}));
    w.Start();
    w.Run(1.0f); // nothing heard: no pause starts
    const auto noise = [&] {
        w.ai.MakeNoise({3.0f, 0.0f, 0.0f}, 20.0f);
        w.Run(0.5f);
        return w.Count(AiEvent::Kind::RunEvent);
    };
    CHECK(noise() == 1);
    CHECK(noise() == 1); // now it has a pause
    w.Run(2.0f);
    CHECK(w.Count(AiEvent::Kind::RunEvent) == 2); // it still remembered that noise

    // An action that cannot work (a place nobody set): directly below the root, below another flow box, in wrappers.
    const auto go = [] {
        return Box(Type::Sequence, {}, {Box(Type::HeardNoise), Box(Type::RunEvent, {{"event", std::string("try")}}),
                                        Box(Type::Wait, {{"seconds", 0.05f}}),
                                        Box(Type::MoveTo, {{"place", std::string("value")}, {"value", std::string("nowhere")}})});
    };
    for (const int kind : {0, 1, 2, 3}) {
        World t;
        BehaviorNode branch = kind == 0   ? go()
                              : kind == 1 ? Box(Type::Selector, {}, {go()})
                              : kind == 2 ? Box(Type::TimeLimit, {}, {go()})
                                          : Box(Type::Selector, {}, {Box(Type::Cooldown, {{"seconds", 0.0f}}, {go()})});
        t.Guard(Tree({std::move(branch), Box(Type::Wait, {{"seconds", 100.0f}})}));
        t.Start();
        t.ai.MakeNoise({3.0f, 0.0f, 0.0f}, 20.0f);
        t.Run(2.95f);
        const std::size_t tries = t.Count(AiEvent::Kind::RunEvent);
        CHECK(tries >= 2 && tries <= 4);
        CHECK(t.Info().action == "Wait");
    }
}

TEST_CASE(Ai_FleesAndTurnsOnTheSpot)
{
    World w;
    w.Figure({0.0f, 0.0f, -5.0f});
    w.Guard(MakeBehaviorTree(BehaviorPreset::Timid));
    w.Start();
    CHECK(w.Until(12.0f, [&] { return w.Distance() > 11.0f; }));

    // Turning: a character with CharacterRotation::Movement, one the AI turns itself, and no character at all.
    for (const int kind : {0, 1, 2}) {
        World t;
        t.Guard(Tree({Box(Type::Sequence, {}, {Box(Type::HeardNoise), Box(Type::Face, {{"place", std::string("noise")}}), Box(Type::Wait, {{"seconds", 50.0f}})}),
                      Box(Type::Wait, {{"seconds", 0.1f}})}));
        if (kind == 1)
            t.scene.GetRegistry().Get<CharacterController>(t.guard).rotation = CharacterRotation::None;
        if (kind == 2)
            t.scene.GetRegistry().Remove<CharacterController>(t.guard);
        t.Start();
        t.Run(0.3f);
        t.ai.MakeNoise({6.0f, 0.0f, 0.0f}, 20.0f);
        t.Run(1.5f);
        CHECK(t.Info().forward.x > 0.95f);
        CHECK(glm::length(t.At(t.guard)) < 0.3f);
    }
}

TEST_CASE(Ai_BlueprintNodesAndEvents)
{
    using namespace BlueprintTest;
    Runner   r;
    AiSystem ai(&r.bus);
    r.scripts.SetAiSystem(&ai);
    Graph      g;
    const auto print = [&](const char* event, const char* pin, const char* prefix) {
        const auto e = g.Node(event), p = g.Node("Debug.Print"), join = g.Node("String.Append");
        g.Set(join, "A", std::string(prefix));
        g.Link(e, pin, join, "B");
        g.Link(e, "Out", p, "In");
        g.Link(join, "Result", p, "Text");
    };
    print("Event.Damage", "Amount", "ouch ");
    print("Event.AiSpotted", "Sense", "saw by ");
    const auto custom = g.Node("Event.Custom", "Shout"), shout = g.Node("Debug.Print");
    g.Set(shout, "Text", std::string("shouted"));
    g.Link(custom, "Out", shout, "In");
    const auto begin = g.Node("Event.BeginPlay"), set = g.Node("AI.SetNumber", "Ammo"), hurt = g.Node("AI.ApplyDamage"), get = g.Node("AI.GetNumber", "Ammo"),
               noise = g.Node("AI.MakeNoise"), tick = g.Node("Event.Tick"), show = g.Node("Debug.Print");
    g.Set(set, "Value", 4.0f);
    g.Set(hurt, "Amount", 25.0f);
    g.Link(begin, "Out", set, "In");
    g.Link(set, "Then", hurt, "In");
    g.Link(hurt, "Then", noise, "In");
    g.Link(tick, "Out", show, "In");
    g.Link(get, "Value", show, "Text");
    CHECK(g.Valid());
    const Entity e = r.Add("Guard", "guard.ugraph", g.g);
    r.scene.GetRegistry().Emplace<AiController>(e, AiController{.behavior = "bp.ubt", .noticeTime = 0.0f});
    ai.Provide("bp.ubt", std::make_shared<const BehaviorTree>(Tree({Box(Type::RunEvent, {{"event", std::string("Shout")}, {"seconds", 100.0f}})}, {{"Ammo", 1.0f}})));
    const Entity figure = r.scene.CreateEntity("Figure");
    r.scene.EditTransform(figure).position = {0.0f, 0.0f, -4.0f};
    r.scene.GetRegistry().Emplace<AiTarget>(figure);
    r.scripts.Begin(r.scene);
    for (int i = 0; i < 6; ++i) {
        r.scripts.Update(r.scene, 0.1f);
        ai.Update(r.scene, 0.1f);
    }
    CHECK(r.Printed("saw by Sight") && r.Printed("shouted"));
    CHECK(std::ranges::any_of(r.scripts.Messages(), [](const ScriptMessage& m) { return m.text.starts_with("ouch 25"); }));
    CHECK(ai.Value(e, "Ammo") == AiValue(4.0f) && r.scripts.Stats().errors == 0);
    r.scripts.End(r.scene);
}

// The usual On Damage: destroy itself, or the whole figure from the part that was hit.
TEST_CASE(Ai_DamageThatDestroysTheVictim)
{
    using namespace BlueprintTest;
    for (const bool parent : {false, true}) {
        Runner   r;
        AiSystem ai(&r.bus);
        r.scripts.SetAiSystem(&ai);
        Graph      g;
        const auto hit = g.Node("Event.Damage"), destroy = g.Node("Entity.Destroy");
        g.Link(hit, "Out", destroy, "In");
        if (parent) {
            const auto above = g.Node("Entity.GetParent");
            g.Link(above, "Parent", destroy, "Target");
        }
        CHECK(g.Valid());
        const Entity body = r.Add("Body", "destroy_victim.ugraph", g.g);
        const Entity top  = r.scene.CreateEntity("Top");
        r.scene.SetParent(body, top);
        r.scripts.Begin(r.scene);
        ai.ApplyDamage(r.scene, body, 5.0f);
        for (int i = 0; i < 3; ++i) {
            r.scripts.Update(r.scene, 0.1f);
            ai.Update(r.scene, 0.1f);
        }
        CHECK(!r.scene.GetRegistry().Valid(body) && r.scene.GetRegistry().Valid(top) == !parent);
        r.scripts.End(r.scene);
    }
}

TEST_CASE(Ai_HealthDeathFallAndRemoval)
{
    World w;
    w.Figure({0.0f, 0.0f, 5.0f});
    w.Guard(MakeBehaviorTree(BehaviorPreset::Guard));
    Registry& r = w.scene.GetRegistry();
    r.Emplace<Health>(w.guard, Health{.removeAfter = 1.0f, .fallOver = true});
    const Entity hand = w.scene.CreateEntity("Hand", w.guard);
    w.Start();
    w.Run(0.3f);

    // A hit on a part costs its owner; nonsense costs nothing.
    w.ai.ApplyDamage(w.scene, hand, 40.0f, w.figure);
    CHECK(r.Get<Health>(w.guard).current == 60.0f && w.Count(AiEvent::Kind::Damage) == 1);
    w.ai.ApplyDamage(w.scene, w.guard, std::nanf(""), w.figure);
    w.ai.ApplyDamage(w.scene, w.guard, -5.0f, w.figure);
    CHECK(r.Get<Health>(w.guard).current == 60.0f);
    CHECK(AiSystem::Heal(r, hand, 30.0f) && r.Get<Health>(w.guard).current == 90.0f);
    CHECK(AiSystem::Heal(r, w.guard, 1e9f) && r.Get<Health>(w.guard).current == 100.0f);
    CHECK(!AiSystem::Heal(r, w.guard, std::nanf("")) && !AiSystem::Heal(r, w.figure, 5.0f) && AiSystem::Alive(r, w.figure));

    // Dead: told once, no AI, a body that falls away from who hit it; more hits do not count.
    w.ai.ApplyDamage(w.scene, w.guard, 1000.0f, w.figure);
    const std::size_t hits = w.Count(AiEvent::Kind::Damage);
    w.ai.ApplyDamage(w.scene, w.guard, 10.0f, w.figure);
    CHECK(!AiSystem::Alive(r, w.guard) && !AiSystem::Alive(r, hand) && w.Count(AiEvent::Kind::Damage) == hits);
    w.Run(0.1f);
    CHECK(w.Count(AiEvent::Kind::Died) == 1 && !w.ai.Inspect(w.guard) && !AiSystem::Heal(r, w.guard, 10.0f));
    CHECK(!r.Has<CharacterController>(w.guard) && !r.Has<NavAgent>(w.guard) && r.Has<RigidBody>(w.guard));
    const auto died = std::ranges::find(w.events, AiEvent::Kind::Died, &AiEvent::kind);
    CHECK(died != w.events.end() && died->entity == w.guard && died->other == w.figure);
    w.Run(0.7f);
    const glm::vec3 up(r.Get<WorldTransform>(w.guard).matrix[1]);
    CHECK(up.y < 0.9f && up.z < -0.2f); // the figure stands at +Z
    w.Run(0.5f);
    CHECK(!r.Valid(w.guard) && !r.Valid(hand) && w.Count(AiEvent::Kind::Died) == 1);
}

TEST_CASE(Ai_ComesBackAfterItsDeath)
{
    World w;
    w.Figure({0.0f, 0.0f, -6.0f});
    w.Guard(MakeBehaviorTree(BehaviorPreset::Guard), {3.0f, 0.0f, 0.0f});
    Registry& r = w.scene.GetRegistry();
    r.Emplace<Health>(w.guard, Health{.respawnAfter = 1.0f, .removeAfter = 0.1f, .fallOver = true}); // (coming back goes first)
    w.Start();
    const float speed = r.Get<NavAgent>(w.guard).maxSpeed;
    w.ai.ApplyDamage(w.scene, w.guard, 1.0f, w.figure); // turns to the figure and runs there
    CHECK(w.Until(5.0f, [&] { return glm::distance(w.At(w.guard), glm::vec3(3.0f, 0.0f, 0.0f)) > 2.0f; }));
    CHECK(r.Get<NavAgent>(w.guard).maxSpeed != speed); // the Chase box walks at its own

    w.ai.ApplyDamage(w.scene, w.guard, 1000.0f, w.figure);
    w.Place(w.figure, {-15.0f, 0.0f, 18.0f});
    w.Run(0.9f);
    CHECK(r.Has<RigidBody>(w.guard) && w.Count(AiEvent::Kind::Respawned) == 0);
    w.Run(0.3f);
    CHECK(w.Count(AiEvent::Kind::Respawned) == 1 && r.Get<Health>(w.guard).current == 100.0f);
    CHECK(r.Has<CharacterController>(w.guard) && r.Has<NavAgent>(w.guard) && !r.Has<RigidBody>(w.guard) && !r.Has<Collider>(w.guard));
    CHECK(glm::distance(w.At(w.guard), glm::vec3(3.0f, 0.0f, 0.0f)) < 0.7f && r.Get<WorldTransform>(w.guard).matrix[1].y > 0.99f);
    CHECK(r.Get<NavAgent>(w.guard).maxSpeed == speed || w.Info().action == "Patrol");
    w.Run(0.5f);
    CHECK(w.ai.Inspect(w.guard).has_value() && w.Count(AiEvent::Kind::Died) == 1);

    // By a script, where it lies; and a new game knows nothing of the old one.
    w.Place(w.guard, {-4.0f, 0.0f, 4.0f});
    w.Run(0.1f);
    w.ai.ApplyDamage(w.scene, w.guard, 1000.0f);
    w.Run(0.2f);
    CHECK(w.Count(AiEvent::Kind::Died) == 2);
    r.Get<Health>(w.guard).current = 50.0f;
    w.Run(0.1f);
    CHECK(w.Count(AiEvent::Kind::Respawned) == 2 && r.Get<Health>(w.guard).current == 50.0f && r.Has<CharacterController>(w.guard));
    CHECK(glm::distance(w.At(w.guard), glm::vec3(-4.0f, 0.0f, 4.0f)) < 1.0f);
}

// The ready-made guard against the ready-made figure: it wins when the figure stands still, and loses to its attack.
TEST_CASE(Ai_GuardAndFigureFight)
{
    for (const bool fights : {false, true}) {
        World     w;
        Registry& r = w.scene.GetRegistry();
        w.figure    = w.Character("Player", {0.0f, 0.0f, -6.0f});
        w.scene.EditTransform(w.figure).rotation = glm::angleAxis(glm::pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f)); // faces the guard
        r.Emplace<PlayerController>(w.figure, PlayerController{.attackDamage = kFigureAttack});
        r.Emplace<Health>(w.figure, Health{.max = 50.0f, .current = 50.0f, .respawnAfter = 2.0f});
        w.Guard(MakeBehaviorTree(BehaviorPreset::Guard));
        r.Emplace<Health>(w.guard, Health{.removeAfter = 1.0f, .fallOver = true});
        w.Start();
        PlayerControl control;
        control.Begin(w.scene, w.physics);
        const auto run = [&](float seconds, const auto& done) {
            for (float t = 0.0f; t < seconds; t += World::kFrame) {
                (void)control.Update(w.scene, w.physics, {.move = {0.0f, 1.0f}, .attack = fights}, World::kFrame, &w.ai);
                w.Run(World::kFrame);
                if (done())
                    return true;
            }
            return false;
        };
        if (fights) {
            CHECK(run(20.0f, [&] { return !r.Valid(w.guard); }));
            CHECK(r.Get<Health>(w.figure).current > 0.0f && w.Count(AiEvent::Kind::Died) == 1);
            continue;
        }
        CHECK(run(20.0f, [&] { return !AiSystem::Alive(r, w.figure); }));
        CHECK(run(0.5f, [&] { return w.Count(AiEvent::Kind::Died) == 1; }));
        // Dead it does not walk, nobody is after it, and the guard does not hit it again.
        (void)run(0.2f, [] { return false; }); // the guard's next step
        const glm::vec3   at   = w.At(w.figure);
        const std::size_t hits = w.Count(AiEvent::Kind::Damage);
        CHECK(!run(1.0f, [&] { return w.Info().knows || w.Count(AiEvent::Kind::Damage) != hits; }));
        CHECK(glm::distance(at, w.At(w.figure)) < 0.5f && r.Has<CharacterController>(w.figure));
        CHECK(run(2.0f, [&] { return w.Count(AiEvent::Kind::Respawned) == 1; }));
        CHECK(r.Get<Health>(w.figure).current == 50.0f && glm::distance(w.At(w.figure), glm::vec3(0.0f, 0.0f, -6.0f)) < 0.3f);

        // The bar goes with the figure's Health and with the figure.
        const auto screens = [&] {
            int count = 0;
            r.ViewOf<UiCanvas>().Each([&](Entity, const UiCanvas&) { ++count; });
            return count;
        };
        CHECK(screens() == 1);
        r.Get<PlayerController>(w.figure).showHealth = false;
        (void)run(0.05f, [] { return false; });
        CHECK(screens() == 0);
        r.Get<PlayerController>(w.figure).showHealth = true;
        (void)run(0.05f, [] { return false; });
        CHECK(screens() == 1);
        control.Leave(w.scene, w.physics);
        CHECK(screens() == 0);
    }
}

TEST_CASE(Ai_StrikesHitWhatIsInFront)
{
    World w;
    w.Figure({0.0f, 0.0f, 0.0f});
    Registry&    r     = w.scene.GetRegistry();
    const auto   thing = [&](const char* name, const glm::vec3& position) {
        const Entity e = w.scene.CreateEntity(name);
        w.scene.EditTransform(e).position = position;
        r.Emplace<Health>(e);
        return e;
    };
    const Entity close = thing("Near", {0.0f, 0.5f, -1.5f}), behind = thing("Behind", {0.0f, 0.5f, 1.0f});
    const Entity farther = thing("Farther", {0.3f, 0.5f, -1.9f});
    const Entity mate = w.Character("Mate", {0.7f, 0.0f, -0.7f});
    r.Emplace<AiTarget>(mate); // team "Player", as the figure
    w.Start();
    const glm::vec3 ahead{0.0f, 0.0f, -1.0f};
    const auto      strike = [&](const glm::vec3& direction, float reach = 2.0f, float damage = 25.0f) {
        return w.ai.Strike(w.scene, w.figure, direction, reach, damage);
    };
    CHECK(strike(ahead) == close && r.Get<Health>(close).current == 75.0f && r.Get<Health>(farther).current == 100.0f);
    CHECK(strike(-ahead) == behind && strike({1.0f, 0.0f, 0.0f}) == NullEntity);
    CHECK(strike(ahead, 1.2f) == NullEntity); // too far; the one in front is of its team
    CHECK(strike({0.0f, 1.0f, 0.0f}) == NullEntity && strike(ahead, std::nanf("")) == NullEntity && strike(ahead, 2.0f, 0.0f) == NullEntity &&
          strike({std::nanf(""), 0.0f, 1.0f}) == NullEntity);
    r.Get<Health>(close).current = 0.0f; // the dead are out of the way
    CHECK(strike(ahead) == farther);
    const Entity wall = w.Solid("Wall", {0.0f, 1.0f, -1.3f}, {2.0f, 1.0f, 0.05f});
    w.Run(0.1f);
    CHECK(strike(ahead) == NullEntity);
    w.Place(wall, {0.0f, -30.0f, 0.0f});
    w.Run(0.1f);
    w.Place(farther, {0.0f, 8.0f, -1.0f}); // high above
    w.Run(0.1f);
    CHECK(strike(ahead) == NullEntity);
    r.Emplace<Health>(w.figure, Health{.current = 0.0f});
    CHECK(strike(-ahead) == NullEntity);
}

TEST_CASE(Ai_HealthInBlueprintsTreesAndFiles)
{
    {
        using namespace BlueprintTest;
        Runner   r;
        AiSystem ai(&r.bus);
        r.scripts.SetAiSystem(&ai);
        Graph      g;
        const auto say = [&](const char* event, const char* text) {
            const auto e = g.Node(event), p = g.Node("Debug.Print");
            g.Set(p, "Text", std::string(text));
            g.Link(e, "Out", p, "In");
            return p;
        };
        const auto died = say("Event.Died", "died"), back = g.Node("AI.SetHealth");
        g.Set(back, "Current", 30.0f);
        g.Link(died, "Then", back, "In");
        const auto again = say("Event.Respawned", "again"), heal = g.Node("AI.Heal"), get = g.Node("AI.GetHealth"), show = g.Node("Debug.Print");
        g.Set(heal, "Amount", 15.0f);
        g.Link(again, "Then", heal, "In");
        g.Link(heal, "Then", show, "In");
        g.Link(get, "Percent", show, "Text");
        CHECK(g.Valid());
        const Entity e = r.Add("Crate", "health.ugraph", g.g);
        r.scene.GetRegistry().Emplace<Health>(e, Health{.max = 50.0f, .current = 50.0f});
        r.scripts.Begin(r.scene);
        ai.Update(r.scene, 0.1f);
        ai.ApplyDamage(r.scene, e, 60.0f);
        for (int i = 0; i < 4; ++i) {
            r.scripts.Update(r.scene, 0.1f);
            ai.Update(r.scene, 0.1f);
        }
        CHECK(r.Printed("died") && r.Printed("again") && r.scripts.Stats().errors == 0);
        CHECK(std::ranges::any_of(r.scripts.Messages(), [](const ScriptMessage& m) { return m.text.starts_with("90"); }));
        CHECK(r.scene.GetRegistry().Get<Health>(e).current == 45.0f);
        r.scripts.End(r.scene);
    }
    { // The box "Is its health low?"
        World w;
        w.Guard(Tree({Box(Type::Sequence, {}, {Box(Type::HealthBelow, {{"percent", 50.0f}}), Box(Type::LookAround, {{"seconds", 100.0f}})}),
                      Box(Type::Wait, {{"seconds", 1000.0f}})}));
        w.Start();
        w.Run(0.3f);
        CHECK(w.Info().action == "Wait"); // without Health never
        w.scene.GetRegistry().Emplace<Health>(w.guard, Health{.max = 20.0f, .current = 10.0f});
        w.Run(0.3f);
        CHECK(w.Info().action == "Wait");
        w.scene.GetRegistry().Get<Health>(w.guard).current = 9.0f;
        w.Run(0.3f);
        CHECK(w.Info().action == "Look around");
    }
    Scene        scene;
    const Entity e = scene.CreateEntity("Crate");
    const Health health{.max = 40.0f, .current = 12.0f, .respawnAfter = 2.5f, .removeAfter = 1.5f, .fallOver = true};
    scene.GetRegistry().Emplace<Health>(e, health);
    const std::string text   = SnapshotEntities(scene, std::span(&e, 1));
    auto              copies = RestoreEntities(scene, text, RestoreMode::Duplicate);
    CHECK(copies.size() == 1 && scene.GetRegistry().Get<Health>(copies.at(0)) == health);
    std::string damaged = text; // more than the maximum, a negative time
    for (const auto& [field, value] : {std::pair{"\"current\":", "1e30"}, std::pair{"\"respawnAfter\":", "-3"}}) {
        const auto at = damaged.find(field);
        CHECK(at != std::string::npos);
        if (at != std::string::npos)
            damaged.insert(at + std::string_view(field).size(), std::string(value) + ",\"unused\":");
    }
    copies = RestoreEntities(scene, damaged, RestoreMode::Duplicate);
    CHECK(copies.size() == 1 && scene.GetRegistry().Get<Health>(copies.at(0)).current == 40.0f && scene.GetRegistry().Get<Health>(copies.at(0)).respawnAfter == 0.0f);
    damaged = text; // no maximum at all: would be dead at once
    damaged.insert(damaged.find("\"max\":") + 6, "0,\"unused\":");
    copies = RestoreEntities(scene, damaged, RestoreMode::Duplicate);
    CHECK(copies.size() == 1 && scene.GetRegistry().Get<Health>(copies.at(0)).max == 1.0f && scene.GetRegistry().Get<Health>(copies.at(0)).current == 1.0f);
}

TEST_CASE(Ai_ComponentsInScenesPrefabsAndPaths)
{
    const fs::path  dir = fs::temp_directory_path() / "ungine_tests" / "ai";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Levels", ec);
    const fs::path tree = dir / "AI" / "Guard.ubt";
    CHECK(SaveBehaviorTree(tree, MakeBehaviorTree(BehaviorPreset::Guard)) && IsBehaviorTreeFile(tree));

    // Changed between two games (nothing updates in edit mode): the next one starts with the new version.
    {
        World w;
        w.Guard(kIdle);
        w.Settings().behavior = PathToUtf8(tree.lexically_normal());
        w.Start();
        w.Run(0.3f);
        CHECK(w.Info().action == "Patrol");
        w.ai.Reset();
        CHECK(SaveBehaviorTree(tree, kIdle));
        fs::last_write_time(tree, fs::last_write_time(tree) + std::chrono::seconds(5));
        w.Run(0.3f);
        CHECK(w.Info().action == "Patrol"); // (Reset came before the change)
        w.ai.Reset();
        w.Run(0.2f);
        CHECK(w.Info().action == "Wait");
        CHECK(SaveBehaviorTree(tree, MakeBehaviorTree(BehaviorPreset::Guard)));
    }

    Scene        scene;
    const Entity route = scene.CreateEntity("Route"), guard = scene.CreateEntity("Guard");
    AiController ai{.behavior = PathToUtf8(tree.lexically_normal()), .team = "Blue", .patrolRoute = scene.GetRegistry().Get<Uuid>(route).value,
                    .sightRange = 9.0f, .noticeTime = 0.25f, .hearing = 2.0f, .feelsTouch = false, .alarmRadius = 0.0f};
    scene.GetRegistry().Emplace<AiController>(guard, ai);
    scene.GetRegistry().Emplace<AiTarget>(guard, AiTarget{.team = "Red", .visibility = 0.5f, .height = 1.0f, .stepNoise = 3.0f});
    const fs::path file = dir / "Levels" / "Main.scene.json";
    SaveSceneFile(file, scene, nullptr);
    std::ifstream     in(file);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    CHECK(text.find("../AI/Guard.ubt") != std::string::npos);

    // Loaded twice into one scene: the second route has a new UUID, the second guard follows it.
    Scene loaded;
    for (int i = 0; i < 2; ++i)
        (void)LoadSceneFile(file, loaded, nullptr);
    std::set<std::uint64_t> routes;
    std::size_t             guards = 0;
    loaded.GetRegistry().ViewOf<AiController>().Each([&](Entity e, const AiController& c) {
        ++guards;
        AiController expected = ai, actual = c;
        CHECK(fs::equivalent(PathFromUtf8(actual.behavior), tree, ec));
        CHECK(loaded.FindByUuid(actual.patrolRoute) != NullEntity && routes.insert(actual.patrolRoute).second);
        expected.behavior = actual.behavior = {};
        expected.patrolRoute = actual.patrolRoute = 0;
        CHECK(actual == expected);
        CHECK(loaded.GetRegistry().Get<AiTarget>(e) == scene.GetRegistry().Get<AiTarget>(guard));
    });
    CHECK(guards == 2);
}
