// Lifecycle audits: randomized sequences of scene, prefab and script operations that must keep the
// scene consistent (hierarchy, UUIDs, transforms) and never touch destroyed entities. Run under
// ASan/UBSan to catch use-after-free; the checks catch logical corruption.
#include "Test.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Scene/Components.h"
#include "Engine/Script/ScriptGraph.h"
#include "Engine/Script/ScriptSystem.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Engine;
namespace fs = std::filesystem;

namespace {

std::vector<Entity> AliveEntities(const Scene& scene)
{
    std::vector<Entity> alive;
    scene.GetRegistry().ViewOf<Hierarchy>().Each([&](Entity e, const Hierarchy&) { alive.push_back(e); });
    std::ranges::sort(alive, {}, [](Entity e) { return static_cast<std::uint64_t>(e); });
    return alive;
}

// Hierarchy links are symmetric and point at live entities, UUIDs are unique and found again,
// world transforms match a full recompute. Returns the number of problems (printed).
int CheckSceneInvariants(Scene& scene, const char* where)
{
    int             problems = 0;
    const Registry& r        = scene.GetRegistry();
    const auto      report   = [&](const std::string& what) {
        if (problems++ < 5)
            std::printf("    [%s] %s\n", where, what.c_str());
    };
    std::unordered_set<std::uint64_t> uuids;
    for (const Entity e : AliveEntities(scene)) {
        const Hierarchy& h = r.Get<Hierarchy>(e);
        if (!r.Has<Uuid>(e) || !r.Has<Transform>(e) || !r.Has<WorldTransform>(e) || !r.Has<Name>(e))
            report("entity without its base components");
        if (const Uuid* id = r.TryGet<Uuid>(e)) {
            if (id->value == 0 || !uuids.insert(id->value).second)
                report(std::format("uuid {} zero or duplicated", id->value));
            if (scene.FindByUuid(id->value) != e)
                report(std::format("FindByUuid({}) does not find its entity", id->value));
        }
        if (h.parent != NullEntity) {
            if (!r.Valid(h.parent))
                report("parent is not alive");
            else if (std::ranges::count(r.Get<Hierarchy>(h.parent).children, e) != 1)
                report("parent does not list the child exactly once");
            if (scene.IsAncestor(e, h.parent))
                report("cycle");
        }
        std::unordered_set<std::uint64_t> seen;
        for (const Entity c : h.children) {
            if (!r.Valid(c))
                report("child is not alive");
            else if (r.Get<Hierarchy>(c).parent != e)
                report("child names another parent");
            if (!seen.insert(static_cast<std::uint64_t>(c)).second)
                report("child listed twice");
        }
    }
    scene.UpdateTransforms();
    if (const std::size_t stale = scene.CountStaleTransforms(); stale != 0)
        report(std::format("{} stale world transforms", stale));
    return problems;
}

Entity Pick(std::mt19937& rng, const std::vector<Entity>& entities)
{
    if (entities.empty())
        return NullEntity;
    return entities[std::uniform_int_distribution<std::size_t>(0, entities.size() - 1)(rng)];
}

} // namespace

TEST_CASE(Lifecycle_SceneHierarchyFuzz)
{
    // Create / reparent (cycles refused) / destroy subtrees / edit transforms / snapshot + restore
    // (original and duplicate) / clear, in random order.
    std::mt19937 rng(1234);
    Scene        scene;
    int          problems = 0;
    std::string  snapshot;
    std::vector<std::uint64_t> snapshotUuids;
    for (int step = 0; step < 4000 && problems == 0; ++step) {
        const std::vector<Entity> alive = AliveEntities(scene);
        const int                 op    = std::uniform_int_distribution<int>(0, 99)(rng);
        if (op < 30 || alive.size() < 4) {
            const Entity parent = op % 2 == 0 ? Pick(rng, alive) : NullEntity;
            const Entity e      = scene.CreateEntity(std::format("E{}", step), parent);
            scene.EditTransform(e).position = glm::vec3(static_cast<float>(step % 7), 1.0f, 0.0f);
        } else if (op < 50) {
            const Entity child = Pick(rng, alive), parent = op % 5 == 0 ? NullEntity : Pick(rng, alive);
            const bool   cycle = parent != NullEntity && (parent == child || scene.IsAncestor(child, parent));
            const bool   ok    = scene.SetParent(child, parent, std::uniform_int_distribution<std::size_t>(0, 3)(rng));
            if (ok == cycle) {
                std::printf("    SetParent returned %d for a %s\n", ok, cycle ? "cycle" : "valid parent");
                ++problems;
            }
        } else if (op < 65) {
            scene.DestroyEntity(Pick(rng, alive));
        } else if (op < 80) {
            const Entity e = Pick(rng, alive);
            scene.EditTransform(e).rotation = glm::angleAxis(0.1f * static_cast<float>(step), glm::vec3(0.0f, 1.0f, 0.0f));
            scene.EditTransform(e).scale    = glm::vec3(1.0f + 0.01f * static_cast<float>(step % 10));
        } else if (op < 88) {
            // Snapshot some roots (with their subtrees).
            std::vector<Entity> roots;
            for (const Entity e : alive)
                if (scene.GetRegistry().Get<Hierarchy>(e).parent == NullEntity && roots.size() < 3)
                    roots.push_back(e);
            snapshot = SnapshotEntities(scene, roots);
            snapshotUuids.clear();
            for (const Entity e : roots)
                snapshotUuids.push_back(scene.GetRegistry().Get<Uuid>(e).value);
        } else if (op < 94 && !snapshot.empty()) {
            // Undo-like: the snapshotted roots are destroyed, then restored with the same UUIDs.
            for (const std::uint64_t uuid : snapshotUuids)
                scene.DestroyEntity(scene.FindByUuid(uuid));
            const auto restored = RestoreEntities(scene, snapshot, RestoreMode::Original);
            if (restored.size() != snapshotUuids.size()) {
                std::printf("    restored %zu of %zu roots\n", restored.size(), snapshotUuids.size());
                ++problems;
            }
        } else if (op < 98 && !snapshot.empty()) {
            (void)RestoreEntities(scene, snapshot, RestoreMode::Duplicate);
        } else {
            scene.Clear();
            snapshot.clear();
        }
        if (step % 50 == 0 || op >= 80)
            problems += CheckSceneInvariants(scene, std::format("step {}", step).c_str());
        (void)scene.TakeChanges();
    }
    problems += CheckSceneInvariants(scene, "end");
    CHECK(problems == 0);
}

TEST_CASE(Lifecycle_PrefabInstancesFuzz)
{
    // Prefab instances under random edits: members destroyed / re-parented / renamed, overrides
    // reverted, instances duplicated, unlinked and destroyed; the prefab file rewritten.
    const fs::path dir = fs::temp_directory_path() / std::format("ungine_lifecycle_prefab_{}", std::random_device{}());
    fs::create_directories(dir);
    const fs::path file = dir / "Thing.uprefab";

    Scene scene;
    {
        const Entity root  = scene.CreateEntity("Thing");
        const Entity arm   = scene.CreateEntity("Arm", root);
        const Entity hand  = scene.CreateEntity("Hand", arm);
        scene.GetRegistry().Emplace<Tags>(hand, Tags{.values = {"grab"}});
        scene.EditTransform(arm).position = {1.0f, 0.0f, 0.0f};
        CreatePrefab(file, scene, nullptr, root);
        scene.DestroyEntity(root);
    }
    std::vector<ModelHandle> models; // none (no assets), required by the API
    std::mt19937             rng(99);
    int                      problems = 0;
    // Instantiate / duplicate copy whole subtrees and Apply adds an instance's extra children to
    // the prefab (so every instance grows): unbounded, the scene grows exponentially within a few
    // hundred steps (how fast depends on prefab file mtimes, i.e. timing). Past the cap the scene is
    // cleared instead, and only small instances are applied.
    constexpr std::size_t kMaxEntities  = 300;
    constexpr std::size_t kMaxApplied   = 24;
    const auto            subtreeSize   = [&](Entity root) {
        std::size_t         count = 0;
        std::vector<Entity> stack{root};
        while (!stack.empty()) {
            const Entity e = stack.back();
            stack.pop_back();
            ++count;
            for (const Entity child : scene.GetRegistry().Get<Hierarchy>(e).children)
                stack.push_back(child);
        }
        return count;
    };
    for (int step = 0; step < 1500 && problems == 0; ++step) {
        const std::vector<Entity> alive = AliveEntities(scene);
        std::vector<Entity>       roots;
        for (const Entity e : alive)
            if (scene.GetRegistry().Has<PrefabInstance>(e))
                roots.push_back(e);
        int op = std::uniform_int_distribution<int>(0, 99)(rng);
        if (alive.size() > kMaxEntities)
            op = 99; // clear
        try {
            if (op < 20 || roots.empty()) {
                const Entity parent = op % 3 == 0 ? Pick(rng, alive) : NullEntity;
                (void)InstantiatePrefab(scene, nullptr, file, parent, Transform{.position = {0.0f, static_cast<float>(step % 5), 0.0f}}, models);
            } else if (op < 35) {
                const Entity e = Pick(rng, alive);
                scene.GetRegistry().Get<Name>(e).value = std::format("Renamed{}", step);
                scene.EditTransform(e).position.x += 0.5f;
            } else if (op < 45) {
                scene.DestroyEntity(Pick(rng, alive)); // a member, a root or anything else
            } else if (op < 55) {
                const Entity child = Pick(rng, alive), parent = Pick(rng, alive);
                (void)scene.SetParent(child, parent);
            } else if (op < 65) {
                // Reverting the whole instance rebuilds it: re-parented members come back under it.
                const Entity root = Pick(rng, roots);
                RevertPrefabOverrides(scene, nullptr, root, {}, models);
                const std::uint64_t               uuid = scene.GetRegistry().Get<Uuid>(root).value;
                std::unordered_set<std::uint64_t> sources;
                scene.GetRegistry().ViewOf<PrefabLink>().Each([&](Entity e, const PrefabLink& link) {
                    if (link.instance != uuid)
                        return;
                    if (e != root && !scene.IsAncestor(root, e) && problems++ < 5)
                        std::printf("    step %d: reverted member outside its instance\n", step);
                    if (!sources.insert(link.source).second && problems++ < 5)
                        std::printf("    step %d: two members for one prefab entity\n", step);
                });
            } else if (op < 72) {
                const Entity e = Pick(rng, alive);
                if (const Entity root = PrefabInstanceRoot(scene, e); root != NullEntity)
                    RevertPrefabOverrides(scene, nullptr, e, {}, models);
            } else if (op < 80) {
                const Entity root = Pick(rng, roots);
                const std::string snapshot = SnapshotEntities(scene, std::span<const Entity>(&root, 1));
                (void)RestoreEntities(scene, snapshot, RestoreMode::Duplicate);
            } else if (op < 85) {
                UnlinkPrefabInstance(scene, Pick(rng, roots));
            } else if (op < 90) {
                // The prefab file changes (another instance applied): every instance rebuilds.
                if (const Entity root = Pick(rng, roots); subtreeSize(root) <= kMaxApplied)
                    ApplyPrefabInstance(scene, nullptr, root, models);
            } else if (op < 95) {
                (void)RefreshPrefabInstances(scene, nullptr, models);
            } else {
                scene.Clear();
            }
        } catch (const std::exception& e) {
            std::printf("    step %d (op %d): %s\n", step, op, e.what());
            ++problems;
        }
        problems += CheckSceneInvariants(scene, std::format("prefab step {} op {}", step, op).c_str());
    }
    CHECK(problems == 0);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

namespace {
// Graph helper: nodes by type, defaults by pin name, links that must connect.
struct GraphBuilder {
    ScriptGraph graph;
    int         failures = 0;

    std::uint32_t Node(const char* type, std::string param = {}) { return graph.AddNode(type, {}, std::move(param)); }
    void          Set(std::uint32_t node, const char* pin, ScriptValue value) { graph.FindNode(node)->defaults[pin] = std::move(value); }
    void          Link(std::uint32_t from, const char* fromPin, std::uint32_t to, const char* toPin)
    {
        if (const std::string error = graph.Connect(from, fromPin, to, toPin); !error.empty()) {
            std::printf("    connect %s -> %s: %s\n", fromPin, toPin, error.c_str());
            ++failures;
        }
    }
};
} // namespace

TEST_CASE(Lifecycle_ScriptsDestroyAndSpawnWhileRunning)
{
    // Every actor: a looping timer calls "Hit" on another actor (which destroys itself inside the
    // call), spawns entities, waits on Delays; EndPlay calls into other actors. Meanwhile the test
    // destroys, re-parents and adds actors from outside and restarts play. Nothing may run on a
    // destroyed entity, crash or leave a broken scene.
    GraphBuilder b;
    const auto   begin = b.Node("Event.BeginPlay");
    const auto   timer = b.Node("Timer.Set");
    b.Set(timer, "Event", std::string("Pulse"));
    b.Set(timer, "Time", 0.05f);
    b.Set(timer, "Looping", true);
    const auto delay = b.Node("Flow.Delay");
    b.Set(delay, "Duration", 0.2f);
    const auto spawnLate = b.Node("Entity.SpawnEmpty");
    b.Set(spawnLate, "Name", std::string("Late"));
    b.Link(begin, "Out", timer, "In");
    b.Link(timer, "Then", delay, "In");
    b.Link(delay, "Completed", spawnLate, "In");

    const auto pulse  = b.Node("Event.Custom", "Pulse");
    const auto other  = b.Node("Entity.FindByName");
    b.Set(other, "Name", std::string("Actor"));
    const auto call = b.Node("Script.CallEvent");
    b.Set(call, "Event", std::string("Hit"));
    const auto spawn = b.Node("Entity.SpawnEmpty");
    b.Set(spawn, "Name", std::string("Spawn"));
    const auto findSpawn = b.Node("Entity.FindByName");
    b.Set(findSpawn, "Name", std::string("Spawn"));
    const auto killSpawn = b.Node("Entity.Destroy");
    b.Link(pulse, "Out", call, "In");
    b.Link(other, "Entity", call, "Target");
    b.Link(call, "Then", spawn, "In");
    b.Link(spawn, "Then", killSpawn, "In");
    b.Link(findSpawn, "Entity", killSpawn, "Target");

    const auto hit     = b.Node("Event.Custom", "Hit");
    const auto suicide = b.Node("Entity.Destroy"); // Target unconnected: self
    b.Link(hit, "Out", suicide, "In");

    const auto end      = b.Node("Event.EndPlay");
    const auto endOther = b.Node("Entity.FindByName");
    b.Set(endOther, "Name", std::string("Actor"));
    const auto endCall = b.Node("Script.CallEvent");
    b.Set(endCall, "Event", std::string("Hit"));
    b.Link(end, "Out", endCall, "In");
    b.Link(endOther, "Entity", endCall, "Target");
    CHECK(b.failures == 0);

    EventBus     bus;
    Scene        scene;
    ScriptSystem scripts(bus);
    scripts.Provide("actor.ugraph", b.graph);
    const auto addActor = [&](Entity parent) {
        const Entity e = scene.CreateEntity("Actor", parent);
        scene.GetRegistry().Emplace<ScriptComponent>(e, ScriptComponent{"actor.ugraph"});
        return e;
    };
    for (int i = 0; i < 12; ++i)
        addActor(NullEntity);
    scripts.Begin(scene);

    std::mt19937 rng(7);
    int          problems = 0;
    for (int frame = 0; frame < 1200 && problems == 0; ++frame) {
        scripts.Update(scene, 1.0f / 60.0f);
        // After an update, running instances belong to live entities.
        if (scripts.Stats().instances > AliveEntities(scene).size() && problems++ < 5)
            std::printf("    frame %d: %u instances for %zu entities\n", frame, scripts.Stats().instances,
                        AliveEntities(scene).size());
        const std::vector<Entity> alive = AliveEntities(scene);
        const int                 op    = std::uniform_int_distribution<int>(0, 99)(rng);
        if (op < 15)
            addActor(op % 2 ? Pick(rng, alive) : NullEntity); // started on the next update
        else if (op < 25)
            scene.DestroyEntity(Pick(rng, alive));
        else if (op < 32)
            (void)scene.SetParent(Pick(rng, alive), Pick(rng, alive));
        else if (op < 33) {
            scripts.End(scene); // EndPlay calls into actors that are being ended
            scripts.Begin(scene);
        } else if (op < 34) {
            scripts.End(scene);
            scene.Clear();
            for (int i = 0; i < 8; ++i)
                addActor(NullEntity);
            scripts.Begin(scene);
        }
        if (frame % 20 == 0)
            problems += CheckSceneInvariants(scene, std::format("frame {}", frame).c_str());
    }
    scripts.End(scene);
    problems += CheckSceneInvariants(scene, "end");
    CHECK(problems == 0);
    CHECK(scripts.Stats().instances == 0);
}

// A broken snapshot or scene file leaves nothing behind; a hierarchy written in any order is kept.
TEST_CASE(Lifecycle_FailedRestoreAndLoadChangeNothing)
{
    Scene             scene;
    const Entity      a = scene.CreateEntity("A");
    const Entity      b = scene.CreateEntity("B", a);
    const Entity      roots[] = {a};
    const std::string good = SnapshotEntities(scene, roots);
    std::string       bad  = good;
    const std::string link = std::format("\"parent\":{}", scene.GetRegistry().Get<Uuid>(a).value);
    CHECK(bad.find(link) != std::string::npos);
    bad.replace(bad.find(link), link.size(), "\"parent\":12345"); // B below an entity that is not in the snapshot
    scene.DestroyEntity(a);
    CHECK(!scene.GetRegistry().Valid(b));
    bool thrown = false;
    try {
        (void)RestoreEntities(scene, bad, RestoreMode::Original);
    } catch (const std::exception&) {
        thrown = true;
    }
    CHECK(thrown && AliveEntities(scene).empty());
    CHECK(RestoreEntities(scene, good, RestoreMode::Original).size() == 1 && AliveEntities(scene).size() == 2);
    scene.Clear();

    const fs::path dir = fs::temp_directory_path() / std::format("ungine_restore_{}", std::random_device{}());
    fs::create_directories(dir);
    const auto load = [&](const char* text) {
        CHECK(WriteFileAtomic(dir / "Test.scene.json", std::string_view(text)));
        (void)LoadSceneFile(dir / "Test.scene.json", scene, nullptr);
    };
    // The child before its parent, a parent that is missing, entities without a UUID.
    load(R"({"version":1,"entities":[{"uuid":2,"parent":1,"name":"Child"},{"uuid":1,"parent":0,"name":"Parent"},
                   {"uuid":3,"parent":99,"name":"Lost"},{"parent":0,"name":"No id"},{"uuid":4,"parent":0,"name":"Root"}]})");
    const auto& r = scene.GetRegistry();
    CHECK(AliveEntities(scene).size() == 5);
    CHECK(r.Get<Hierarchy>(scene.FindByUuid(2)).parent == scene.FindByUuid(1));
    CHECK(r.Get<Hierarchy>(scene.FindByUuid(3)).parent == NullEntity && r.Get<Hierarchy>(scene.FindByUuid(4)).parent == NullEntity);
    CHECK(CheckSceneInvariants(scene, "file in any order") == 0);
    scene.Clear();
    std::error_code ec;
    fs::remove_all(dir, ec);

    // No place below a parent without extent: nothing changes (it was NaN or kept a wrong local transform).
    const Entity flat = scene.CreateEntity("Flat"), child = scene.CreateEntity("Child");
    scene.EditTransform(flat).scale     = {1.0f, 0.0f, 1.0f};
    scene.EditTransform(child).position = {1.0f, 2.0f, 3.0f};
    scene.UpdateTransforms();
    CHECK(!scene.SetParentKeepWorld(child, flat) && r.Get<Hierarchy>(child).parent == NullEntity);
    CHECK(r.Get<Transform>(child).position == glm::vec3(1.0f, 2.0f, 3.0f));
    scene.EditTransform(flat).scale = {1.0f, 2.0f, 1.0f};
    scene.UpdateTransforms();
    CHECK(scene.SetParentKeepWorld(child, flat) && std::abs(r.Get<Transform>(child).position.y - 1.0f) < 1e-5f);
}

TEST_CASE(Lifecycle_PrefabMemberMovedOutSurvivesSave)
{
    // A member dragged out of its instance becomes an ordinary entity; reverting the instance
    // brings the prefab entity back, and both must survive saving even after the detached one is
    // moved back below the instance (it used to be skipped as a "member").
    const fs::path dir = fs::temp_directory_path() / std::format("ungine_lifecycle_detach_{}", std::random_device{}());
    fs::create_directories(dir);
    std::vector<ModelHandle> models;
    Scene                    scene;
    Registry&                r = scene.GetRegistry();
    {
        const Entity root = scene.CreateEntity("Thing");
        scene.CreateEntity("Arm", root);
        CreatePrefab(dir / "Thing.uprefab", scene, nullptr, root);
        scene.DestroyEntity(root);
    }
    const Entity instance = InstantiatePrefab(scene, nullptr, dir / "Thing.uprefab", NullEntity, Transform{}, models);
    const auto   named    = [&](const char* name) {
        std::vector<Entity> found;
        r.ViewOf<Name>().Each([&](Entity e, const Name& n) {
            if (n.value == name)
                found.push_back(e);
        });
        return found;
    };
    CHECK(named("Arm").size() == 1);
    if (named("Arm").size() != 1)
        return;
    const Entity detached = named("Arm").front();
    CHECK(scene.SetParent(detached, NullEntity));
    CHECK(PrefabInstanceRoot(scene, detached) == NullEntity);
    RevertPrefabOverrides(scene, nullptr, instance, {}, models); // the instance gets its Arm back
    CHECK(named("Arm").size() == 2);
    CHECK(!r.Has<PrefabLink>(detached)); // an ordinary entity now
    CHECK(scene.SetParent(detached, instance)); // back below the instance, still not a member

    SaveSceneFile(dir / "Level.scene.json", scene, nullptr);
    Scene loaded;
    (void)LoadSceneFile(dir / "Level.scene.json", loaded, static_cast<AssetManager*>(nullptr));
    std::size_t arms = 0;
    loaded.GetRegistry().ViewOf<Name>().Each([&](Entity, const Name& n) {
        if (n.value == "Arm")
            ++arms;
    });
    CHECK(arms == 2);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(Lifecycle_DestroyedEntityGetsNoMoreEvents)
{
    // X and Y each destroy the other on Tick: whichever ticks first wins, the other must not tick
    // (or fire anything else) in the same update.
    EventBus     bus;
    Scene        scene;
    ScriptSystem scripts(bus);
    for (const auto& [self, other] : {std::pair{"X", "Y"}, std::pair{"Y", "X"}}) {
        GraphBuilder b;
        const auto   tick  = b.Node("Event.Tick");
        const auto   print = b.Node("Debug.Print");
        b.Set(print, "Text", std::string("tick"));
        b.Set(print, "Duration", 100.0f);
        const auto find = b.Node("Entity.FindByName");
        b.Set(find, "Name", std::string(other));
        const auto destroy = b.Node("Entity.Destroy");
        b.Link(tick, "Out", print, "In");
        b.Link(print, "Then", destroy, "In");
        b.Link(find, "Entity", destroy, "Target");
        CHECK(b.failures == 0);
        const std::string file = std::string(self) + ".ugraph";
        scripts.Provide(file, b.graph);
        const Entity e = scene.CreateEntity(self);
        scene.GetRegistry().Emplace<ScriptComponent>(e, ScriptComponent{file});
    }
    scripts.Begin(scene);
    scripts.Update(scene, 1.0f / 60.0f);
    const auto messages = scripts.Messages();
    CHECK(std::ranges::count_if(messages, [](const ScriptMessage& m) { return m.text == "tick"; }) == 1);
    CHECK(std::ranges::none_of(messages, [](const ScriptMessage& m) { return m.error; }));
    CHECK(scripts.Stats().instances == 1);
    scripts.End(scene);
}

TEST_CASE(Lifecycle_ApplyWithForeignMemberKeepsPrefabUuidsUnique)
{
    // The entity a prefab was created from keeps its UUID as prefab UUID. Moved below another
    // instance (whose own member has that prefab UUID as source) and applied, it must not write the
    // same prefab UUID twice (the prefab file became unreadable).
    const fs::path dir = fs::temp_directory_path() / std::format("ungine_lifecycle_apply_{}", std::random_device{}());
    fs::create_directories(dir);
    std::vector<ModelHandle> models;
    Scene                    scene;
    const Entity             original = scene.CreateEntity("Thing");
    const Entity             arm      = scene.CreateEntity("Arm", original);
    CreatePrefab(dir / "Thing.uprefab", scene, nullptr, original);
    const Entity second = InstantiatePrefab(scene, nullptr, dir / "Thing.uprefab", NullEntity, Transform{}, models);
    CHECK(scene.SetParent(arm, second)); // after the second instance's own Arm
    bool applied = true;
    try {
        ApplyPrefabInstance(scene, nullptr, second, models);
        (void)InstantiatePrefab(scene, nullptr, dir / "Thing.uprefab", NullEntity, Transform{}, models);
    } catch (const std::exception& e) {
        std::printf("    %s\n", e.what());
        applied = false;
    }
    CHECK(applied);
    // Arms below each instance root: the applied one and a new instance have both prefab arms.
    const auto arms = [&](Entity root) {
        std::size_t count = 0;
        for (const Entity child : scene.GetRegistry().Get<Hierarchy>(root).children)
            count += scene.GetRegistry().Get<Name>(child).value == "Arm" ? 1 : 0;
        return count;
    };
    std::vector<Entity> roots;
    scene.GetRegistry().ViewOf<PrefabInstance>().Each([&](Entity e, const PrefabInstance&) { roots.push_back(e); });
    std::printf("    instances %zu, arms original %zu second %zu\n", roots.size(), arms(original), arms(second));
    CHECK(roots.size() == 3 && arms(second) == 2);
    for (const Entity root : roots)
        if (root != original && root != second)
            CHECK(arms(root) == 2);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Destroy Entity gives the scripts of the entity and everything below it exactly one End Play, in which they can still
// read the scene; a script that destroys itself goes on to the end of its chain and hears nothing afterwards.
TEST_CASE(Lifecycle_DestroyRunsEndPlayOnce)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_destroy_endplay";
    fs::create_directories(dir);
    const auto     say = [](ScriptGraph& g, const char* text) {
        const auto n = g.AddNode("Debug.Print", {});
        g.FindNode(n)->defaults["Text"]     = std::string(text);
        g.FindNode(n)->defaults["Duration"] = 100.0f;
        return n;
    };
    ScriptGraph child; // its End Play destroys its own entity again: harmless
    {
        const auto end = child.AddNode("Event.EndPlay", {}), print = say(child, "child ended"), again = child.AddNode("Entity.Destroy", {});
        CHECK(child.Connect(end, "Out", print, "In").empty() && child.Connect(print, "Then", again, "In").empty());
    }
    ScriptGraph parent; // destroys itself (Target not connected)
    {
        const auto begin = parent.AddNode("Event.Tick", {}), destroy = parent.AddNode("Entity.Destroy", {});
        const auto after = say(parent, "after destroy"), end = parent.AddNode("Event.EndPlay", {}), print = say(parent, "parent ended");
        CHECK(parent.Connect(begin, "Out", destroy, "In").empty() && parent.Connect(destroy, "Then", after, "In").empty());
        CHECK(parent.Connect(end, "Out", print, "In").empty());
    }
    EventBus     bus;
    Scene        scene;
    ScriptSystem scripts(bus);
    scripts.Provide(dir / "Parent.ugraph", parent);
    scripts.Provide(dir / "Child.ugraph", child);
    Registry&    r = scene.GetRegistry();
    const Entity a = scene.CreateEntity("A"), b = scene.CreateEntity("B", a), c = scene.CreateEntity("C", b);
    const Entity stays = scene.CreateEntity("Stays");
    r.Emplace<ScriptComponent>(a, ScriptComponent{PathToUtf8(dir / "Parent.ugraph")});
    r.Emplace<ScriptComponent>(c, ScriptComponent{PathToUtf8(dir / "Child.ugraph")});
    r.Emplace<ScriptComponent>(stays, ScriptComponent{PathToUtf8(dir / "Child.ugraph")});
    scripts.Begin(scene);
    const auto printed = [&](std::string_view text) {
        return std::ranges::count_if(scripts.Messages(), [&](const ScriptMessage& m) { return m.text == text; });
    };
    for (int i = 0; i < 3; ++i)
        scripts.Update(scene, 1.0f / 60.0f);
    CHECK(!r.Valid(a) && !r.Valid(b) && !r.Valid(c) && r.Valid(stays));
    CHECK(printed("parent ended") == 1);
    CHECK(printed("child ended") == 1);
    CHECK(printed("after destroy") == 1);
    CHECK(scripts.Stats().instances == 1);
    CHECK(std::ranges::none_of(scripts.Messages(), [](const ScriptMessage& m) { return m.error; }));
    scripts.End(scene);
    CHECK(printed("child ended") == 2); // the one that stayed, when play ends
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Numbers a float cannot hold and rotations without length leave the field as it is; a UUID a prefab member had that another
// entity has now gives the member a new one, and references inside the instance follow it.
TEST_CASE(Lifecycle_DamagedNumbersAndTakenUuids)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_damaged_numbers";
    fs::create_directories(dir);
    Scene     scene;
    Registry& r = scene.GetRegistry();
    {
        std::ofstream(dir / "A.scene.json") << R"({"version":1,"camera":{"fovY":1e39,"yaw":1e39},"entities":[
            {"uuid":1,"name":"Lamp","transform":{"position":[1,2,3],"rotation":[0,0,0,0],"scale":[1,1,1]},"light":{"type":"point","intensity":1e39,"range":7}},
            {"uuid":2,"name":"Turned","transform":{"position":[0,0,0],"rotation":[0,3e30,0,3e30],"scale":[1,1,1]}}]})";
        (void)LoadSceneFile(dir / "A.scene.json", scene, nullptr);
        const Entity lamp = scene.FindByUuid(1), turned = scene.FindByUuid(2);
        CHECK(lamp != NullEntity && turned != NullEntity);
        if (lamp != NullEntity && turned != NullEntity) {
            const Light* light = r.TryGet<Light>(lamp);
            CHECK(light && std::isfinite(light->intensity) && light->range == 7.0f);
            CHECK(r.Get<Transform>(lamp).rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            CHECK(std::abs(glm::length(r.Get<Transform>(turned).rotation) - 1.0f) < 1e-5f);
        }
    }
    scene.Clear();
    {
        const Entity root = scene.CreateEntity("Root"), target = scene.CreateEntity("Target", root, 777);
        ScriptComponent script{PathToUtf8(dir / "None.ugraph")};
        script.variables["Target"] = {NullEntity, 777};
        r.Emplace<ScriptComponent>(root, script);
        (void)target;
        CreatePrefab(dir / "P.uprefab", scene, nullptr, root);
        SaveSceneFile(dir / "B.scene.json", scene, nullptr);
        std::string       text = Vfs::ReadText(dir / "B.scene.json").value_or("");
        const std::size_t at   = text.find('[', text.find("\"entities\""));
        CHECK(at != std::string::npos);
        text.insert(at + 1, R"({"uuid":777,"name":"Stranger"},)");
        std::ofstream(dir / "B.scene.json", std::ios::trunc | std::ios::binary) << text;
        scene.Clear();
        (void)LoadSceneFile(dir / "B.scene.json", scene, nullptr);
        Entity instance = NullEntity;
        r.ViewOf<PrefabInstance>().Each([&](Entity e, const PrefabInstance&) { instance = e; });
        CHECK(instance != NullEntity && r.Get<Name>(scene.FindByUuid(777)).value == "Stranger");
        if (instance != NullEntity) {
            const std::uint64_t reference = r.Get<ScriptComponent>(instance).variables.at("Target").entityUuid;
            const Entity        member    = scene.FindByUuid(reference);
            CHECK(reference != 777 && member != NullEntity && r.Get<Hierarchy>(member).parent == instance);
        }
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}
