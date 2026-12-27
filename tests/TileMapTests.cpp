// Tile maps: the grid and its tools, files, collision, navigation, nodes (CPU part; drawing and painting in
// the editor are covered by the GPU tests).
#include "BlueprintTestUtil.h"
#include "Test.h"

#include "Engine/Core/ThreadPool.h"
#include "Engine/ECS/Registry.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Frustum.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Sprites/TileMap.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <cmath>
#include <limits>
#include <thread>

using namespace Engine;

namespace {
bool Near(float a, float b, float tolerance = 1e-3f) { return std::abs(a - b) < tolerance; }
const glm::quat kOnTheGround = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));

TileStamp One(std::uint16_t tile) { return {.width = 1, .tiles = {tile}}; }
} // namespace

TEST_CASE(TileGrid_CellsAndChunks)
{
    TileGrid grid;
    CHECK(grid.Get({5, 5}) == 0 && !grid.Bounds() && grid.Empty());
    CHECK(!grid.Set({5, 5}, 0) && grid.Empty()); // nothing to take away
    CHECK(grid.Set({5, 5}, 3) && !grid.Set({5, 5}, 3) && grid.Get({5, 5}) == 3);
    const std::uint64_t revision = grid.Revision();
    CHECK(grid.Set({-1, -17}, 65535) && grid.Get({-1, -17}) == 65535 && grid.Revision() != revision);
    CHECK(grid.Get({0, -17}) == 0 && grid.Get({-1, -16}) == 0 && grid.Get({15, -1}) == 0); // the cells around
    CHECK(grid.Chunks().size() == 2 && grid.Chunks()[0].at == glm::ivec2(-1, -2) && grid.Chunks()[1].at == glm::ivec2(0, 0));
    CHECK(grid.Bounds() == TileRect({-1, -17}, {5, 5}) && grid.Count() == 2);

    // Equal by content; an emptied chunk goes.
    TileGrid other;
    CHECK(other.Set({-1, -17}, 65535) && other.Set({5, 5}, 3) && other == grid);
    CHECK(grid.Set({5, 5}, 0) && grid.Chunks().size() == 1 && !(other == grid));

    // The limits.
    CHECK(grid.Set({kMaxTileCell, -kMaxTileCell - 1}, 1) && grid.Get({kMaxTileCell, -kMaxTileCell - 1}) == 1);
    CHECK(!grid.Set({kMaxTileCell + 1, 0}, 1) && grid.Get({kMaxTileCell + 1, 0}) == 0);
    CHECK(!grid.Set({std::numeric_limits<int>::min(), std::numeric_limits<int>::max()}, 1));
}

TEST_CASE(TileGrid_Tools)
{
    TileGrid        grid;
    const TileStamp pattern{.width = 2, .tiles = {1, 2, 3, 4}}; // lower row 1 2, upper row 3 4
    CHECK(PaintTiles(grid, {-1, 0}, pattern));
    CHECK(grid.Get({-1, 0}) == 1 && grid.Get({0, 0}) == 2 && grid.Get({-1, 1}) == 3 && grid.Get({0, 1}) == 4 && grid.Count() == 4);
    CHECK(!PaintTiles(grid, {-1, 0}, pattern));
    CHECK(FillTiles(grid, {{10, 10}, {14, 12}}, pattern));
    CHECK(grid.Get({14, 12}) == 1 && grid.Get({13, 11}) == 4 && grid.Count() == 19);

    // Fill: the connected area of one tile; diagonal neighbors do not count; not beyond what is painted.
    grid.Clear();
    CHECK(FillTiles(grid, {{0, 0}, {9, 9}}, One(1)) && FillTiles(grid, {{3, 3}, {6, 6}}, One(2)) && grid.Set({7, 7}, 2));
    CHECK(FloodTiles(grid, {4, 4}, One(5)));
    CHECK(grid.Get({3, 3}) == 5 && grid.Get({6, 6}) == 5 && grid.Get({7, 7}) == 2 && grid.Get({2, 2}) == 1);
    CHECK(FloodTiles(grid, {4, 4}, One(0)) && grid.Get({4, 4}) == 0 && FloodTiles(grid, {5, 5}, One(6)) && grid.Get({3, 6}) == 6);
    CHECK(!FloodTiles(grid, {20, 20}, One(7)) && grid.Count() == 100);

    // A quick stroke has no gaps.
    int        cells = 0;
    glm::ivec2 last(0, 0);
    bool       connected = true;
    TileLine({0, 0}, {-7, 3}, [&](glm::ivec2 c) {
        connected &= glm::abs(c - last).x <= 1 && glm::abs(c - last).y <= 1;
        last = c;
        ++cells;
    });
    CHECK(connected && last == glm::ivec2(-7, 3) && cells == 8);
}

TEST_CASE(TileGrid_MergeCoversExactly)
{
    TileGrid grid;
    // Reproducible noise over chunk borders, also negative cells.
    std::uint32_t random = 12345;
    for (int y = -20; y < 20; ++y)
        for (int x = -40; x < 40; ++x) {
            random = random * 1664525u + 1013904223u;
            (void)grid.Set({x, y}, static_cast<std::uint16_t>((random >> 16) % 4));
        }
    int  covered = 0;
    bool right   = true;
    for (const TileRect& r : MergeTiles(grid, [](std::uint16_t t) { return t >= 2; }))
        for (int y = r.min.y; y <= r.max.y; ++y)
            for (int x = r.min.x; x <= r.max.x; ++x, ++covered)
                right &= grid.Get({x, y}) >= 2;
    int wanted = 0;
    for (int y = -20; y < 20; ++y)
        for (int x = -40; x < 40; ++x)
            wanted += grid.Get({x, y}) >= 2 ? 1 : 0;
    CHECK(right && covered == wanted); // all cells, none twice

    // Level ground is one piece; a gap of a row or of a chunk row starts another one.
    grid.Clear();
    CHECK(FillTiles(grid, {{-100, -40}, {99, -1}}, One(1)) && FillTiles(grid, {{0, 1}, {3, 1}}, One(1)) && FillTiles(grid, {{0, 64}, {3, 64}}, One(1)));
    const auto all = MergeTiles(grid, [](std::uint16_t) { return true; });
    CHECK(all.size() == 3 && all[0] == TileRect({-100, -40}, {99, -1}));
}

TEST_CASE(TileMap_FilesKeepIt)
{
    Scene        scene;
    Registry&    r = scene.GetRegistry();
    const Entity e = scene.CreateEntity("Level");
    TileMap      map{.image = "tiles.png", .columns = 8, .rows = 4, .tileSize = 0.5f, .solid = {1, 2, 9}, .solidDepth = 2.0f, .ground = true,
                     .drawing = TileDrawing::Isometric, .order = -2, .color = {1.0f, 0.5f, 0.25f, 0.75f}, .lit = true, .smooth = true};
    CHECK(FillTiles(map.tiles, {{-30, -3}, {30, -1}}, TileStamp{.width = 3, .tiles = {1, 2, 9}}) && map.tiles.Set({200, 90}, 32));
    r.Emplace<TileMap>(e, map);
    const Entity roots[] = {e};
    const auto   copies  = RestoreEntities(scene, SnapshotEntities(scene, roots), RestoreMode::Duplicate);
    CHECK(copies.size() == 1);
    if (!copies.empty())
        CHECK(r.Get<TileMap>(copies.front()) == map);

    // Text of a chunk: runs, and what is not one.
    TileChunk chunk;
    chunk.tiles[1] = chunk.tiles[2] = 7;
    chunk.tiles[255] = 12;
    CHECK(TileGrid::ToText(chunk) == "0 2x7 252x0 12");
    TileGrid grid;
    CHECK(grid.AddFromText({3, -1}, "0 2x7 252x0 12") && grid.Get({49, -16}) == 7 && grid.Get({63, -1}) == 12);
    for (const char* text : {"", "255x1", "257x1", "x", "256x", "256x70000", "-1 255x0", "0x1 256x1", "256x1 1", "4294967296x1", "255x1,1", "256x1x"})
        CHECK(!grid.AddFromText({0, 0}, text));
    CHECK(!grid.AddFromText({5000, 0}, "256x1") && grid.Count() == 3);

    // Broken files: usable values, sorted solid tiles.
    map            = {};
    map.columns    = -5;
    map.tileSize   = std::numeric_limits<float>::quiet_NaN();
    map.solidDepth = -1.0f;
    map.solid      = {5, 0, 3, 5};
    map.color.r    = std::numeric_limits<float>::infinity();
    SanitizeTileMap(map);
    CHECK(map.columns == 1 && map.tileSize == 1.0f && map.solidDepth > 0.0f && map.color.r == 1.0f);
    CHECK((map.solid == std::vector<std::uint16_t>{3, 5}) && TileSolid(map, 3) && !TileSolid(map, 4) && !TileSolid(map, 0));
}

TEST_CASE(TileMap_CellsInTheWorld)
{
    TileMap map{.tileSize = 2.0f};
    CHECK(TileCellAt(map, {-0.1f, 3.9f, 7.0f}) == glm::ivec2(-1, 1) && TileCenter(map, {-1, 1}) == glm::vec3(-1.0f, 3.0f, 0.0f));
    CHECK(map.tiles.Get(TileCellAt(map, glm::vec3(std::numeric_limits<float>::quiet_NaN()))) == 0);
    CHECK(map.tiles.Get(TileCellAt(map, glm::vec3(1e30f, -1e30f, 0.0f))) == 0);

    // Lying on the ground: x stays, up in the map is away from the viewer (-Z).
    const glm::mat4 world = glm::translate(glm::mat4(1.0f), {10.0f, 1.0f, 0.0f}) * glm::mat4_cast(kOnTheGround);
    const auto      hit   = RaycastTileMap(map, world, {{13.0f, 11.0f, -5.0f}, {0.0f, -1.0f, 0.0f}});
    CHECK(hit && hit->cell == glm::ivec2(1, 2) && Near(hit->distance, 10.0f) && Near(hit->position.y, 1.0f));
    CHECK(!RaycastTileMap(map, world, {{13.0f, 11.0f, -5.0f}, {1.0f, 0.0f, 0.0f}}));
    CHECK(!RaycastTileMap(map, world, {{13.0f, 11.0f, -5.0f}, {0.0f, 1.0f, 0.0f}}));

    CHECK(!TileMapBounds(map, world) && FillTiles(map.tiles, {{-1, 0}, {2, 4}}, One(1)));
    const auto bounds = TileMapBounds(map, world);
    CHECK(bounds && Near(bounds->min.x, 8.0f) && Near(bounds->max.x, 16.0f) && Near(bounds->min.z, -10.0f) && Near(bounds->max.z, 0.0f));
}

TEST_CASE(TileMap_SolidTilesCarry)
{
    EventBus     events;
    ThreadPool   jobs{2};
    PhysicsWorld physics(jobs, events);
    Scene        scene;
    Registry&    r     = scene.GetRegistry();
    const Entity level = scene.CreateEntity("Level");
    TileMap&     map   = r.Emplace<TileMap>(level, TileMap{.solid = {1, 2}});
    CHECK(FillTiles(map.tiles, {{-10, -3}, {60, -1}}, TileStamp{.width = 2, .tiles = {1, 2}})); // ground
    CHECK(FillTiles(map.tiles, {{0, 0}, {60, 5}}, One(3)));                                    // decoration
    CHECK(FillTiles(map.tiles, {{50, 0}, {50, 5}}, One(1)));                                   // a wall

    const Entity figure = scene.CreateEntity("Figure");
    r.Emplace<CharacterController>(figure, CharacterController{.keepInPlane = true});
    scene.EditTransform(figure).position = {0.5f, 1.0f, 0.0f};
    const Entity ball = scene.CreateEntity("Ball");
    r.Emplace<RigidBody>(ball, RigidBody{.type = BodyType::Dynamic, .keepInPlane = true});
    r.Emplace<Collider>(ball, Collider{.shape = ColliderShape::Sphere, .radius = 0.4f});
    scene.EditTransform(ball).position = {-5.0f, 2.0f, 0.0f};
    const auto step = [&](int count, const glm::vec3& input) {
        for (int i = 0; i < count; ++i) {
            physics.SetCharacterInput(figure, input, false);
            physics.Step(scene, 1.0f / 60.0f);
            events.Flush();
        }
    };
    physics.Sync(scene);
    CHECK(physics.HasBody(level));
    step(90, {});
    CHECK(Near(scene.GetTransform(figure).position.y, 0.0f, 0.05f) && Near(scene.GetTransform(ball).position.y, 0.4f, 0.05f));

    // Along the ground over all seams without a bump, up to the wall.
    bool level_ = true;
    for (int i = 0; i < 800; ++i) {
        step(1, {5.0f, 0.0f, 0.0f});
        level_ &= std::abs(scene.GetTransform(figure).position.y) < 0.05f;
    }
    CHECK(level_ && scene.GetTransform(figure).position.x > 49.0f && scene.GetTransform(figure).position.x < 50.0f);
    const auto below = physics.Raycast({20.5f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f);
    CHECK(below && below->entity == level && Near(below->point.y, 0.0f));
    int boxes = 0;
    physics.ForEachCollider([&](const ColliderDebugShape& s) { boxes += s.entity == level ? 1 : 0; });
    CHECK(boxes == 2); // ground and wall

    // The ground below the sleeping ball goes: it wakes up and falls. The body stays the same.
    step(400, {});
    CHECK(physics.Activity(ball) == BodyActivity::Sleeping);
    CHECK(FillTiles(r.Get<TileMap>(level).tiles, {{-7, -3}, {-4, -1}}, One(0)));
    step(60, {});
    CHECK(scene.GetTransform(ball).position.y < -1.0f);

    // Nothing solid any more: no body.
    r.Get<TileMap>(level).solid.clear();
    step(1, {});
    CHECK(!physics.HasBody(level) && !physics.Raycast({20.5f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f));
    // Broken transforms are left out, not handed to Jolt.
    r.Get<TileMap>(level).solid = {1};
    scene.EditTransform(level).scale = glm::vec3(0.0f);
    step(1, {});
    CHECK(!physics.HasBody(level));
    scene.EditTransform(level).scale = glm::vec3(1.0f);
    step(1, {});
    CHECK(physics.HasBody(level));
    scene.DestroyEntity(level);
    step(1, {});
    CHECK(!physics.Raycast({20.5f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f));
}

TEST_CASE(TileMap_FromAboveWithNavigation)
{
    // A level on the ground: every tile carries, solid ones stand in the way - also of the navigation.
    Scene        scene;
    Registry&    r     = scene.GetRegistry();
    const Entity level = scene.CreateEntity("Level");
    scene.EditTransform(level).rotation = kOnTheGround;
    TileMap& map = r.Emplace<TileMap>(level, TileMap{.solid = {2}, .ground = true});
    CHECK(FillTiles(map.tiles, {{-8, -8}, {7, 7}}, One(1)) && FillTiles(map.tiles, {{0, -8}, {0, 4}}, One(2)));
    const Entity bounds = scene.CreateEntity("Bounds");
    r.Emplace<NavMeshBounds>(bounds, NavMeshBounds{.halfExtents = {10.0f, 4.0f, 10.0f}});

    NavigationWorld nav;
    nav.Build(scene);
    const NavPath around = nav.FindPath({-4.0f, 0.0f, 0.0f}, {5.0f, 0.0f, 0.0f});
    CHECK(around.status == NavPathStatus::Complete && around.Length() > 12.0f);
    for (const glm::vec3& p : around.points)
        CHECK(std::abs(p.y) < 0.3f);
    CHECK(FillTiles(r.Get<TileMap>(level).tiles, {{0, -2}, {0, 1}}, One(1))); // a door
    const auto start = std::chrono::steady_clock::now();
    while (nav.FindPath({-4.0f, 0.0f, 0.0f}, {5.0f, 0.0f, 0.0f}).Length() > 9.5f && std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
        nav.Update(scene, 1.0f / 60.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(Near(nav.FindPath({-4.0f, 0.0f, 0.0f}, {5.0f, 0.0f, 0.0f}).Length(), 9.0f, 0.3f));

    EventBus     events;
    ThreadPool   jobs{2};
    PhysicsWorld physics(jobs, events);
    physics.Sync(scene);
    const auto ground = physics.Raycast({-3.5f, 5.0f, 3.5f}, {0.0f, -1.0f, 0.0f}, 100.0f);
    const auto wall   = physics.Raycast({-3.5f, 0.5f, 5.5f}, {1.0f, 0.0f, 0.0f}, 100.0f);
    CHECK(ground && Near(ground->point.y, 0.0f) && wall && Near(wall->point.x, 0.0f, 0.01f));
}

TEST_CASE(TileMap_Nodes)
{
    BlueprintTest::Runner run;
    BlueprintTest::Graph  g; // on the map: takes away the tile there and says what it was; puts another one elsewhere
    const auto begin = g.Node("Event.BeginPlay");
    const auto get   = g.Node("TileMap.GetTile");
    const auto print = g.Node("Debug.Print");
    const auto erase = g.Node("TileMap.SetTile");
    const auto place = g.Node("TileMap.SetTile");
    g.Set(get, "Location", glm::vec3(12.5f, 1.2f, 0.0f));
    g.Set(erase, "Location", glm::vec3(12.5f, 1.2f, 0.0f));
    g.Set(erase, "Tile", std::int32_t{0});
    g.Set(place, "Location", glm::vec3(10.1f, -0.1f, 3.0f));
    g.Set(place, "Tile", std::int32_t{1000000}); // more than a cell holds
    g.Link(get, "Tile", print, "Text");
    g.Link(begin, "Out", print, "In");
    g.Link(print, "Then", erase, "In");
    g.Link(erase, "Then", place, "In");
    CHECK(g.Valid());
    const Entity level = run.Add("Level", "level.ugraph", g.g);
    run.scene.EditTransform(level).position = {10.0f, 0.0f, 0.0f};
    run.scene.UpdateTransforms();
    TileMap& map = run.scene.GetRegistry().Emplace<TileMap>(level, TileMap{.solid = {7}});
    CHECK(map.tiles.Set({2, 1}, 7));
    run.scripts.Begin(run.scene);
    run.Run(0.2f);
    const TileMap& after = run.scene.GetRegistry().Get<TileMap>(level);
    CHECK(run.Printed("7") && after.tiles.Get({2, 1}) == 0 && after.tiles.Get({0, -1}) == kMaxTileNumber && after.tiles.Count() == 2 - 1);
}
