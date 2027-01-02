// Editor operations that change the scene (all undoable) and scene files.
#include "Editor/UiTheme.h"
#include "Editor/Editor.h"
#include "Editor/AnimGraphEditor.h"
#include "Editor/BehaviorEditor.h"
#include "Engine/Ai/AiSystem.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Editor/FileDialog.h"
#include "Editor/History.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Core/SelfUpdate.h"
#include "Engine/Core/Window.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Script/ScriptSystem.h"
#include "Editor/ScriptGraphEditor.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Core/GameOptions.h"
#include "Engine/Scene/LevelStreaming.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"

#include <imgui.h>

#include <algorithm>
#include <exception>
#include <format>
#include <memory>

namespace Engine {

namespace fs = std::filesystem;

std::uint64_t Editor::UuidOf(Entity entity) const
{
    return m_Ctx.scene.GetRegistry().Get<Uuid>(entity).value;
}

void Editor::PushCommand(EditCommand command)
{
    if (m_PlayState == PlayState::Edit) // play-mode changes are discarded by Stop
        m_History->Push(std::move(command));
}

// --- Settings undo -----------------------------------------------------------------------------

Editor::ViewState Editor::CaptureView() const
{
    ViewState v;
    v.lights     = m_ShowLightIcons;
    v.bvh        = m_ShowBvh;
    v.colliders  = m_ShowColliders;
    v.audio      = m_ShowAudio;
    v.particles  = m_ShowParticles;
    v.volumes    = m_ShowVolumes;
    v.navMesh    = m_ShowNavMesh;
    v.ai         = m_ShowAi;
    v.bones      = m_ShowBones;
    v.gameCamera = m_GameCamera;
    v.bvhDepth   = m_BvhDepth;
    v.debugView  = static_cast<std::uint32_t>(m_Ctx.sceneRenderer.post.debugView);
    return v;
}

void Editor::ApplyView(const ViewState& v)
{
    m_ShowLightIcons = v.lights;
    m_ShowBvh        = v.bvh;
    m_ShowColliders  = v.colliders;
    m_ShowAudio      = v.audio;
    m_ShowParticles  = v.particles;
    m_ShowVolumes    = v.volumes;
    m_ShowNavMesh    = v.navMesh;
    m_ShowAi         = v.ai;
    m_ShowBones      = v.bones;
    m_GameCamera     = v.gameCamera;
    m_BvhDepth       = v.bvhDepth;
    m_Ctx.sceneRenderer.post.debugView = static_cast<DebugView>(v.debugView);
    m_ViewBaseline   = v;
}

Editor::CameraFields Editor::CaptureCameraFields() const
{
    return {m_Ctx.camera.fovY, m_Ctx.camera.nearPlane, m_Ctx.camera.moveSpeed};
}

Editor::CameraPose Editor::CaptureCameraPose() const
{
    return {m_Ctx.camera.position, m_Ctx.camera.yaw, m_Ctx.camera.pitch, m_Ctx.camera.viewHeight};
}

void Editor::ResetSettingsBaselines()
{
    m_RendererBaseline = RendererSettingsText(m_Ctx.sceneRenderer);
    m_PhysicsBaseline  = m_Ctx.physics ? PhysicsSettingsText(m_Ctx.physics->settings) : std::string();
    m_ProjectBaseline  = m_Ctx.project ? std::make_shared<ProjectSettings>(m_Ctx.project->settings) : nullptr;
    m_ViewBaseline     = CaptureView();
}

void Editor::TrackSettings()
{
    if (m_PlayState != PlayState::Edit || !m_ViewBaseline) { // play-mode changes are no steps
        ResetSettingsBaselines();
        return;
    }
    if (ImGui::IsAnyItemActive())
        return; // a drag / text edit in progress: one step when it ends

    if (std::string now = RendererSettingsText(m_Ctx.sceneRenderer); now != m_RendererBaseline) {
        const auto apply = [this](const std::string& text) {
            ApplyRendererSettingsText(m_Ctx.sceneRenderer, text);
            m_RendererBaseline = RendererSettingsText(m_Ctx.sceneRenderer);
        };
        PushCommand({"Renderer settings", [apply, before = m_RendererBaseline] { apply(before); }, [apply, now] { apply(now); }});
        m_RendererBaseline = std::move(now);
    }
    if (m_Ctx.physics)
        if (std::string now = PhysicsSettingsText(m_Ctx.physics->settings); now != m_PhysicsBaseline) {
            const auto apply = [this](const std::string& text) {
                if (!m_Ctx.physics)
                    return;
                ApplyPhysicsSettingsText(m_Ctx.physics->settings, text);
                m_PhysicsBaseline = PhysicsSettingsText(m_Ctx.physics->settings);
            };
            PushCommand({"Physics settings", [apply, before = m_PhysicsBaseline] { apply(before); }, [apply, now] { apply(now); }});
            m_PhysicsBaseline = std::move(now);
        }
    if (m_Ctx.project && m_ProjectBaseline && !(m_Ctx.project->settings == *m_ProjectBaseline)) {
        const auto apply = [this](const ProjectSettings& settings) {
            if (!m_Ctx.project)
                return;
            m_Ctx.project->settings = settings;
            if (m_Ctx.audio)
                m_Ctx.audio->Apply(settings.audio);
            if (m_Ctx.navigation) {
                NavSettings next = settings.navigation;
                SanitizeNavSettings(next);
                if (!(next == m_Ctx.navigation->Settings()))
                    m_Ctx.navigation->SetSettings(next);
            }
            m_ProjectDirty    = true; // saved with File > Save all
            m_ProjectBaseline = std::make_shared<ProjectSettings>(settings);
        };
        PushCommand({"Project settings", [apply, before = *m_ProjectBaseline] { apply(before); },
                     [apply, now = m_Ctx.project->settings] { apply(now); }, false});
        m_ProjectBaseline = std::make_shared<ProjectSettings>(m_Ctx.project->settings);
    }
    if (const ViewState now = CaptureView(); !(now == *m_ViewBaseline)) {
        PushCommand({"Viewport view", [this, before = *m_ViewBaseline] { ApplyView(before); }, [this, now] { ApplyView(now); }, false});
        m_ViewBaseline = now;
    }
}

void Editor::PushCameraJump(std::string label, const CameraPose& before)
{
    const auto apply = [this](const CameraPose& pose) {
        m_Ctx.camera.position = pose.position;
        m_Ctx.camera.yaw      = pose.yaw;
        m_Ctx.camera.pitch    = pose.pitch;
        m_Ctx.camera.viewHeight = pose.viewHeight;
    };
    PushCommand({std::move(label), [apply, before] { apply(before); }, [apply, after = CaptureCameraPose()] { apply(after); }, false});
}

void Editor::TrackCameraFieldEdit(const CameraFields& before)
{
    if (ImGui::IsItemActivated())
        m_CameraEditBefore = before; // the values when the widget was grabbed
    if (!ImGui::IsItemDeactivatedAfterEdit())
        return;
    const CameraFields start = m_CameraEditBefore.value_or(before);
    m_CameraEditBefore.reset();
    const CameraFields after = CaptureCameraFields();
    if (after == start)
        return;
    const auto apply = [this](const CameraFields& f) {
        m_Ctx.camera.fovY      = f.fovY;
        m_Ctx.camera.nearPlane = f.nearPlane;
        m_Ctx.camera.moveSpeed = f.moveSpeed;
    };
    PushCommand({"Camera settings", [apply, start] { apply(start); }, [apply, after] { apply(after); }, false});
}

bool Editor::RunHistory(bool (History::*step)())
{
    try {
        return (*m_History.*step)();
    } catch (const std::exception& e) { // the command stays in the history, the scene as it was (RestoreEntities)
        m_Status = std::string("Undo / redo failed: ") + e.what();
        ENGINE_ERROR("{}", m_Status);
        return false;
    }
}

bool Editor::Undo()
{
    if (m_PlayState != PlayState::Edit)
        return false;
    m_GizmoEdit.reset();
    m_InspectorEdit.reset();
    FlushTerrainEdit(); // an edit still open is the step to undo
    EndTileStroke();
    const bool done = RunHistory(&History::Undo);
    ValidateSelection();
    m_Ctx.scene.UpdateTransforms();
    return done;
}

bool Editor::Redo()
{
    if (m_PlayState != PlayState::Edit)
        return false;
    m_GizmoEdit.reset();
    m_InspectorEdit.reset();
    FlushTerrainEdit();
    EndTileStroke();
    const bool done = RunHistory(&History::Redo);
    ValidateSelection();
    m_Ctx.scene.UpdateTransforms();
    return done;
}

// Component edits: `before` was captured when the edit started, the current state is the result.
void Editor::PushStateChange(std::string label, std::vector<StateEdit> before)
{
    std::vector<StateEdit> after;
    bool                   changed = false;
    for (const StateEdit& b : before) {
        const Entity e = m_Ctx.scene.FindByUuid(b.uuid);
        if (e == NullEntity)
            continue;
        after.push_back({b.uuid, SnapshotEntityState(m_Ctx.scene, e)});
        changed |= after.back().before != b.before;
    }
    if (!changed)
        return;
    const auto apply = [scene = &m_Ctx.scene](const std::vector<StateEdit>& states) {
        for (const StateEdit& s : states)
            if (const Entity e = scene->FindByUuid(s.uuid); e != NullEntity)
                ApplyEntityState(*scene, e, s.before);
    };
    PushCommand({std::move(label), [apply, before] { apply(before); }, [apply, after] { apply(after); }});
}

// Entities that were just created: undo destroys them, redo restores the snapshot (same UUIDs).
void Editor::PushCreated(std::string label, std::span<const Entity> roots)
{
    std::vector<std::uint64_t> uuids;
    for (Entity e : roots)
        uuids.push_back(UuidOf(e));
    const std::string snapshot = SnapshotEntities(m_Ctx.scene, roots);
    Scene*            scene    = &m_Ctx.scene;
    PushCommand({std::move(label), [this, uuids] { DestroyByUuids(uuids); },
                 [scene, snapshot] { (void)RestoreEntities(*scene, snapshot, RestoreMode::Original); }});
}

void Editor::DestroyByUuids(std::span<const std::uint64_t> uuids)
{
    for (std::uint64_t uuid : uuids)
        if (const Entity e = m_Ctx.scene.FindByUuid(uuid); e != NullEntity)
            m_Ctx.scene.DestroyEntity(e);
    ValidateSelection();
}

Entity Editor::CreateEntity(std::string name, Entity parent)
{
    const Entity e = m_Ctx.scene.CreateEntity(std::move(name), parent);
    const Entity roots[] = {e};
    PushCreated("Create entity", roots);
    return e;
}

Entity Editor::CreateLight(LightType type, Entity parent)
{
    // Scaled like the fly camera (its speed follows the scene size in the Sandbox).
    const float scale = std::max(m_Ctx.camera.moveSpeed, 0.1f);
    const Light light{.type = type, .intensity = 4.0f * scale * scale, .range = 4.0f * scale};
    const Entity e = m_Ctx.scene.CreateEntity(type == LightType::Spot ? "Spot Light" : "Point Light", parent);
    Transform&   t = m_Ctx.scene.EditTransform(e);
    if (parent == NullEntity) // a little in front of the surface in view (BVH raycast)
        t.position = PlacementPoint(2.0f * scale) - m_Ctx.camera.Forward() * (0.5f * scale);
    if (type == LightType::Spot)
        t.rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)); // pointing down
    m_Ctx.scene.GetRegistry().Emplace<Light>(e, light);
    const Entity roots[] = {e};
    PushCreated(type == LightType::Spot ? "Create spot light" : "Create point light", roots);
    return e;
}

Entity Editor::CreatePrimitiveEntity(PrimitiveShape shape)
{
    const float       scale  = std::max(m_Ctx.camera.moveSpeed, 0.1f);
    const ModelHandle handle = m_Ctx.assets.CreatePrimitive({.shape = shape, .size = scale});
    m_Ctx.modelRefs.push_back(handle); // renders once the (async) upload is done
    static constexpr const char* kNames[] = {"Plane", "Cube", "Sphere", "Capsule"};
    const char*                  name     = kNames[static_cast<std::size_t>(shape)];
    const Entity                 e        = m_Ctx.scene.CreateEntity(name);
    const float lift = shape == PrimitiveShape::Capsule ? scale : 0.5f * scale; // rest on the surface
    m_Ctx.scene.EditTransform(e).position = PlacementPoint(3.0f * scale) + glm::vec3(0.0f, lift, 0.0f);
    Registry& registry = m_Ctx.scene.GetRegistry();
    registry.Emplace<MeshRenderer>(e, MeshRenderer{.model = handle, .meshIndex = 0});
    // Solid at once: figures stand on it and things land on it.
    Collider collider;
    collider.halfExtents = glm::vec3(0.5f * scale);
    collider.radius = collider.halfHeight = 0.5f * scale;
    collider.shape = shape == PrimitiveShape::Sphere    ? ColliderShape::Sphere
                     : shape == PrimitiveShape::Capsule ? ColliderShape::Capsule
                                                        : ColliderShape::Box;
    if (shape == PrimitiveShape::Plane) { // a slab below the surface
        collider.halfExtents.y = 0.05f * scale;
        collider.center.y      = -collider.halfExtents.y;
    }
    registry.Emplace<RigidBody>(e, RigidBody{.type = BodyType::Static});
    registry.Emplace<Collider>(e, std::move(collider));
    const Entity roots[] = {e};
    PushCreated(std::string("Create ") + name, roots);
    return e;
}

void Editor::AddFigureBody(Entity entity, const glm::vec4& body, const glm::vec4& visor)
{
    Registry&  registry  = m_Ctx.scene.GetRegistry();
    const auto character = registry.Get<CharacterController>(entity); // (a copy: entities are created below)
    const auto part      = [&](const char* name, const PrimitiveDesc& desc, const glm::vec3& position, const glm::vec3& scale) {
        const ModelHandle handle = m_Ctx.assets.CreatePrimitive(desc);
        m_Ctx.modelRefs.push_back(handle);
        const Entity e = m_Ctx.scene.CreateEntity(name, entity);
        Transform&   t = m_Ctx.scene.EditTransform(e);
        t.position     = position;
        t.scale        = scale;
        registry.Emplace<MeshRenderer>(e, MeshRenderer{.model = handle, .meshIndex = 0});
    };
    const float width = 2.0f * character.radius;
    part("Body", {.shape = PrimitiveShape::Capsule, .size = width, .baseColor = body},
         {0.0f, 0.5f * character.height, 0.0f}, {1.0f, character.height / (2.0f * width), 1.0f});
    part("Visor", {.shape = PrimitiveShape::Box, .size = 1.0f, .baseColor = visor, .roughness = 0.25f},
         {0.0f, 0.82f * character.height, -0.8f * character.radius}, {0.36f, 0.13f, 0.2f}); // shows where it faces
}

Entity Editor::CreatePlayerEntity()
{
    Registry&  registry = m_Ctx.scene.GetRegistry();
    const bool another  = PlayerControl::Find(m_Ctx.scene) != NullEntity;
    // Feet on the surface in view; behind it, a body to look at (made of primitives, replace it freely).
    const Entity player = m_Ctx.scene.CreateEntity("Player");
    m_Ctx.scene.EditTransform(player).position = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
    registry.Emplace<CharacterController>(player, CharacterController{.rotation = CharacterRotation::Movement});
    registry.Emplace<PlayerController>(player, PlayerController{.cameraDistance = 4.0f, .attackDamage = kFigureAttack});
    registry.Emplace<Health>(player, Health{.respawnAfter = 3.0f});
    AddFigureBody(player, {0.85f, 0.87f, 0.9f, 1.0f}, {0.05f, 0.35f, 0.9f, 1.0f});
    const Entity roots[] = {player};
    PushCreated("Create player character", roots);
    m_Status = another ? "The scene has more than one player character: Play controls only one of them" : Keys::WithKey("Play", Keys::Command::Play) + " controls the player character";
    return player;
}

Entity Editor::CreatePatrolRoute(const glm::vec3& around, bool undoStep)
{
    const Entity route = m_Ctx.scene.CreateEntity("Patrol Route");
    m_Ctx.scene.EditTransform(route).position = around;
    static constexpr glm::vec3 kPoints[] = {{-3.0f, 0.0f, -3.0f}, {3.0f, 0.0f, -3.0f}, {3.0f, 0.0f, 3.0f}, {-3.0f, 0.0f, 3.0f}};
    for (std::size_t i = 0; i < std::size(kPoints); ++i)
        m_Ctx.scene.EditTransform(m_Ctx.scene.CreateEntity(std::format("Point {}", i + 1), route)).position = kPoints[i];
    if (undoStep) {
        const Entity roots[] = {route};
        PushCreated("Create patrol route", roots);
    }
    return route;
}

Entity Editor::CreateGuardEntity()
{
    // All guards share one behavior file; what is there already stays as it is.
    const fs::path  file = ContentRoot() / "AI" / "Guard.ubt";
    std::error_code ec;
    if (!fs::exists(file, ec)) {
        fs::create_directories(file.parent_path(), ec);
        std::string error;
        if (!SaveBehaviorTree(file, MakeBehaviorTree(BehaviorPreset::Guard), &error)) {
            m_Status = error;
            return NullEntity;
        }
        RefreshContent();
    }
    Registry&       registry = m_Ctx.scene.GetRegistry();
    const glm::vec3 place    = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
    bool            ground   = false;
    registry.ViewOf<NavMeshBounds>().Each([&](Entity, NavMeshBounds&) { ground = true; });
    std::vector<Entity> created;
    if (!ground) {
        const Entity bounds = m_Ctx.scene.CreateEntity("Nav Mesh Bounds");
        m_Ctx.scene.EditTransform(bounds).position = place;
        registry.Emplace<NavMeshBounds>(bounds, NavMeshBounds{.halfExtents = {30.0f, 5.0f, 30.0f}});
        created.push_back(bounds);
    }
    const Entity route = CreatePatrolRoute(place, false);
    const Entity guard = m_Ctx.scene.CreateEntity("Guard");
    m_Ctx.scene.EditTransform(guard).position = place;
    registry.Emplace<CharacterController>(guard, CharacterController{.rotation = CharacterRotation::Movement});
    registry.Emplace<NavAgent>(guard);
    registry.Emplace<AiController>(guard, AiController{.behavior    = PathToUtf8(fs::absolute(file, ec).lexically_normal()),
                                                       .patrolRoute = UuidOf(route)});
    registry.Emplace<Health>(guard, Health{.removeAfter = 4.0f, .fallOver = true});
    AddFigureBody(guard, {0.75f, 0.3f, 0.26f, 1.0f}, {0.95f, 0.75f, 0.1f, 1.0f});
    created.insert(created.end(), {route, guard});
    PushCreated("Create guard", created); // one undo step
    m_Status = ground ? "The guard walks between the points of its patrol route; " + Keys::WithKey("Play", Keys::Command::Play) + " starts it"
                      : "Guard, patrol route and walkable ground created; " + Keys::WithKey("Play", Keys::Command::Play) + " starts it";
    return guard;
}

void Editor::DuplicateSelection()
{
    std::vector<Entity> roots = SelectionRoots();
    std::erase_if(roots, [&](Entity e) { return IsStreamed(e); }); // streamed levels are read-only
    if (roots.empty())
        return;
    const std::vector<Entity> copies =
        RestoreEntities(m_Ctx.scene, SnapshotEntities(m_Ctx.scene, roots), RestoreMode::Duplicate);
    PushCreated(copies.size() == 1 ? "Duplicate" : std::format("Duplicate {} entities", copies.size()), copies);
    m_Selection = copies;
    m_Ctx.scene.UpdateTransforms();
}

void Editor::DeleteSelection()
{
    std::vector<Entity> roots = SelectionRoots();
    std::erase_if(roots, [&](Entity e) { return IsStreamed(e); }); // streamed levels are read-only
    if (!roots.empty())
        DeleteEntities(roots);
}

void Editor::DeleteEntities(std::span<const Entity> roots)
{
    std::vector<std::uint64_t> uuids;
    for (Entity e : roots)
        uuids.push_back(UuidOf(e));
    // Parents and sibling indices are recorded, so undo puts everything back in place.
    const std::string snapshot = SnapshotEntities(m_Ctx.scene, roots);
    DestroyByUuids(uuids);
    Scene* scene = &m_Ctx.scene;
    PushCommand({roots.size() == 1 ? "Delete" : std::format("Delete {} entities", roots.size()),
                 [scene, snapshot] { (void)RestoreEntities(*scene, snapshot, RestoreMode::Original); },
                 [this, uuids] { DestroyByUuids(uuids); }});
}

void Editor::Reparent(Entity child, Entity parent)
{
    Registry& registry = m_Ctx.scene.GetRegistry();
    if (!registry.Valid(child) || (parent != NullEntity && !registry.Valid(parent)) || child == parent ||
        IsStreamed(child) || (parent != NullEntity && IsStreamed(parent)) || // streamed levels are read-only
        (parent != NullEntity && m_Ctx.scene.IsAncestor(child, parent)) ||
        registry.Get<Hierarchy>(child).parent == parent)
        return;

    struct Place {
        std::uint64_t parent = 0;
        std::size_t   index  = 0;
        std::string   state;
    };
    const auto place = [&](Entity e) {
        const Entity p = registry.Get<Hierarchy>(e).parent;
        return Place{p == NullEntity ? 0 : UuidOf(p), m_Ctx.scene.SiblingIndex(e), SnapshotEntityState(m_Ctx.scene, e)};
    };
    const Place before = place(child);

    if (!m_Ctx.scene.SetParentKeepWorld(child, parent)) {
        m_Status = "Cannot move the entity there: the new parent's size is 0 in a direction";
        return;
    }
    const Place after = place(child);

    const std::uint64_t uuid  = UuidOf(child);
    Scene*              scene = &m_Ctx.scene;
    const auto          apply = [scene, uuid](const Place& p) {
        const Entity e = scene->FindByUuid(uuid);
        if (e == NullEntity)
            return;
        scene->SetParent(e, scene->FindByUuid(p.parent), p.index);
        ApplyEntityState(*scene, e, p.state);
    };
    PushCommand({"Reparent", [apply, before] { apply(before); }, [apply, after] { apply(after); }});
}

// --- Prefabs ------------------------------------------------------------------------------------

std::vector<Entity> Editor::OutermostRoots(const std::vector<std::uint64_t>& uuids) const
{
    std::vector<Entity> entities;
    for (std::uint64_t uuid : uuids)
        if (const Entity e = m_Ctx.scene.FindByUuid(uuid); e != NullEntity && std::ranges::find(entities, e) == entities.end())
            entities.push_back(e);
    std::vector<Entity> roots; // SnapshotEntities: none may lie below another
    for (Entity e : entities)
        if (std::ranges::none_of(entities, [&](Entity other) { return other != e && m_Ctx.scene.IsAncestor(other, e); }))
            roots.push_back(e);
    return roots;
}

bool Editor::SwapSubtrees(const std::vector<std::uint64_t>& roots, const std::string& snapshot)
{
    std::vector<Entity> present;
    for (const std::uint64_t uuid : roots)
        if (const Entity e = m_Ctx.scene.FindByUuid(uuid); e != NullEntity)
            present.push_back(e);
    const std::string current = SnapshotEntities(m_Ctx.scene, present);
    DestroyByUuids(roots);
    try {
        (void)RestoreEntities(m_Ctx.scene, snapshot, RestoreMode::Original);
    } catch (const std::exception& e) {
        m_Status = std::string("Cannot restore the entities: ") + e.what();
        ENGINE_ERROR("{}", m_Status);
        (void)RestoreEntities(m_Ctx.scene, current, RestoreMode::Original);
        ValidateSelection();
        return false;
    }
    ValidateSelection();
    return true;
}

bool Editor::SwapPrefabText(const PrefabText& file, const std::string& from, const std::string& to)
{
    if (file.file.empty() || from == to)
        return true;
    const std::string name = PathToUtf8(file.file.filename());
    if (Vfs::ReadText(file.file) != from) { // never over work from elsewhere
        m_Status = "Cannot undo / redo: " + name + " was changed or removed meanwhile";
        return false;
    }
    std::string error;
    if (WritePrefabText(file.file, to, &error))
        return true;
    m_Status = "Cannot write " + name + ": " + error;
    ENGINE_ERROR("{}", m_Status);
    return false;
}

void Editor::PushSubtreesChange(std::string label, const std::vector<std::uint64_t>& uuids, std::string before, PrefabText file)
{
    std::vector<std::uint64_t> rootUuids;
    for (Entity e : OutermostRoots(uuids))
        rootUuids.push_back(UuidOf(e));
    std::string after = SnapshotEntities(m_Ctx.scene, OutermostRoots(uuids));
    // The entities and the prefab file they were written into go together.
    const auto swap = [this, rootUuids, file](const std::string& snapshot, const std::string& from, const std::string& to) {
        if (!SwapPrefabText(file, from, to))
            return false;
        if (SwapSubtrees(rootUuids, snapshot))
            return true;
        const std::string status = m_Status;
        (void)SwapPrefabText(file, to, from);
        m_Status = status;
        return false;
    };
    PushCommand({std::move(label), [swap, before = std::move(before), file] { return swap(before, file.after, file.before); },
                 [swap, after = std::move(after), file] { return swap(after, file.before, file.after); }});
}

bool Editor::CreatePrefabFrom(Entity root, const std::filesystem::path& file)
{
    if (!m_Ctx.scene.GetRegistry().Valid(root))
        return false;
    const std::vector<std::uint64_t> uuids{UuidOf(root)};
    std::string                      before = SnapshotEntities(m_Ctx.scene, OutermostRoots(uuids));
    const std::optional<std::string> replaced = Vfs::ReadText(file); // over an existing prefab: undo brings it back
    try {
        CreatePrefab(file, m_Ctx.scene, &m_Ctx.assets, root);
    } catch (const std::exception& e) {
        m_Status = e.what();
        ENGINE_ERROR("{}", m_Status);
        return false;
    }
    PrefabText text;
    if (replaced)
        text = {file, *replaced, Vfs::ReadText(file).value_or(std::string())};
    PushSubtreesChange("Create prefab", uuids, std::move(before), std::move(text));
    m_Status = "Prefab " + PathToUtf8(file.filename());
    RefreshContent();
    return true;
}

Entity Editor::PlacePrefab(const std::filesystem::path& file, const glm::vec3& position)
{
    Transform t;
    t.position = position;
    Entity e   = NullEntity;
    try {
        e = InstantiatePrefab(m_Ctx.scene, &m_Ctx.assets, file, NullEntity, t, m_Ctx.modelRefs);
    } catch (const std::exception& ex) {
        m_Status = ex.what();
        ENGINE_ERROR("{}", m_Status);
        return NullEntity;
    }
    const Entity roots[] = {e};
    PushCreated("Place " + PathToUtf8(file.stem()), roots);
    Select(e);
    m_Ctx.scene.UpdateTransforms();
    m_Status = "Placed " + PathToUtf8(file.filename());
    return e;
}

bool Editor::RunPrefabOp(PrefabOp op, Entity entity, const std::string& key, std::size_t level)
{
    const Entity root = PrefabInstanceRoot(m_Ctx.scene, entity);
    if (root == NullEntity)
        return false;
    Registry&                  registry = m_Ctx.scene.GetRegistry();
    std::vector<std::uint64_t> affected{UuidOf(root)};
    std::string                target; // Apply: the prefab written
    if (op == PrefabOp::Apply) { // every instance of that prefab or of one nesting it is rebuilt
        const std::vector<PrefabLevel> levels = PrefabLevels(m_Ctx.scene, entity);
        if (level >= levels.size())
            return false;
        target = levels[level].file;
        registry.ViewOf<PrefabInstance>().Each([&](Entity e, PrefabInstance& instance) {
            if (e == root)
                return;
            const std::string file = PathToUtf8(PathFromUtf8(instance.prefab).lexically_normal());
            if (file == target || [&] {
                const auto nested = PrefabNestedFiles(PathFromUtf8(instance.prefab));
                return std::ranges::find(nested, target) != nested.end();
            }())
                affected.push_back(UuidOf(e));
        });
    }
    std::string before = SnapshotEntities(m_Ctx.scene, OutermostRoots(affected));
    PrefabText  text; // Apply: the file is part of the step
    if (op == PrefabOp::Apply)
        text = {PathFromUtf8(target), Vfs::ReadText(PathFromUtf8(target)).value_or(std::string()), {}};
    const std::string label = op == PrefabOp::Apply ? "Apply to " + PathToUtf8(PathFromUtf8(target).filename())
                              : op == PrefabOp::Revert ? std::string("Revert to prefab")
                                                       : std::string("Unlink prefab");
    try {
        switch (op) {
        case PrefabOp::Apply: ApplyPrefabLevel(m_Ctx.scene, &m_Ctx.assets, entity, level, m_Ctx.modelRefs); break;
        case PrefabOp::Revert: RevertPrefabOverrides(m_Ctx.scene, &m_Ctx.assets, entity, key, m_Ctx.modelRefs); break;
        case PrefabOp::Unlink: UnlinkPrefabInstance(m_Ctx.scene, root); break;
        }
    } catch (const std::exception& e) {
        ENGINE_ERROR("{}", e.what());
        if (op == PrefabOp::Apply) { // perhaps half done: the file and the instances as they were
            std::vector<std::uint64_t> roots;
            for (const Entity r : OutermostRoots(affected))
                roots.push_back(UuidOf(r));
            if (!text.before.empty())
                (void)WritePrefabText(text.file, text.before);
            (void)SwapSubtrees(roots, before);
        }
        m_Status = e.what();
        return false;
    }
    if (op == PrefabOp::Apply)
        text.after = Vfs::ReadText(text.file).value_or(std::string());
    PushSubtreesChange(label, affected, std::move(before), std::move(text));
    ValidateSelection();
    m_Ctx.scene.UpdateTransforms();
    m_Status = label;
    if (op == PrefabOp::Apply)
        RefreshContent();
    return true;
}

void Editor::ApplyPendingEdits()
{
    if (const auto op = std::exchange(m_PendingPrefabOp, std::nullopt))
        if (const Entity e = m_Ctx.scene.FindByUuid(op->uuid); e != NullEntity)
            RunPrefabOp(op->op, e, op->key, op->level);
    if (!m_PendingDelete.empty()) {
        m_Selection = std::exchange(m_PendingDelete, {});
        ValidateSelection();
        DeleteSelection();
    }
    if (std::exchange(m_ReparentPending, false))
        Reparent(m_ReparentChild, m_ReparentTo);
    if (std::exchange(m_PendingDuplicate, false))
        DuplicateSelection();
}

// --- Scene files ------------------------------------------------------------------------------

void Editor::ReleaseModelRefs()
{
    for (ModelHandle h : m_Ctx.modelRefs)
        if (m_Ctx.assets.State(h) != AssetState::Invalid)
            m_Ctx.assets.Release(h);
    m_Ctx.modelRefs.clear();
    m_RelocationKeepAlive.clear();
}

void Editor::RequestSceneChange(std::function<void()> action)
{
    Stop(); // the play state is never saved: continue from the edit scene
    if (!HasUnsavedChanges()) {
        action();
        return;
    }
    m_PendingSceneChange = std::move(action);
    m_ConfirmDiscard     = true;
}

void Editor::NewScene()
{
    ++m_SceneNumber;
    DiscardTerrainEdits(); // asked before (RequestSceneChange); the files keep their saved state
    if (m_Ctx.streaming)
        m_Ctx.streaming->Reset(); // previews go with the scene
    m_Ctx.scene.Clear();
    if (m_Ctx.particles)
        m_Ctx.particles->Reset();
    m_Ctx.sceneRenderer.ResetHistory(); // camera cut: TAA / reflections / fog start over
    if (m_Ctx.animation)
        m_Ctx.animation->Reset();
    if (m_Ctx.ai)
        m_Ctx.ai->Reset();
    ReleaseModelRefs();
    m_History->Clear();
    m_Selection.clear();
    m_TileStroke.reset();
    m_GizmoEdit.reset();
    m_InspectorEdit.reset();
    m_ScenePath.clear();
    m_SavedText.clear();
    ApplyRendererSettingsText(m_Ctx.sceneRenderer, m_FreshRenderer); // sun, fog and gravity of the scene before do not stay
    if (m_Ctx.physics)
        ApplyPhysicsSettingsText(m_Ctx.physics->settings, m_FreshPhysics);
    LoadNavigation({});
    LoadBouncedLight({});
    ResetSettingsBaselines();
    m_Status = "New scene";
}

bool Editor::OpenScene(const std::filesystem::path& file)
{
    PROFILE_ZONE("Open scene");
    // Parse into a scratch scene first: a broken file must not destroy the current one. Its model
    // refs are held until the real load has taken its own (cache hits: nothing loads twice).
    std::vector<ModelHandle> probe;
    try {
        Scene scratch;
        probe = LoadSceneFile(file, scratch, m_Ctx.assets);
    } catch (const std::exception& e) {
        ENGINE_ERROR("Open scene failed: {}", e.what());
        m_Status = "Open failed (see log)";
        return false;
    }
    NewScene();
    bool loaded = true;
    try {
        const SceneFileOptions options{.renderer = &m_Ctx.sceneRenderer,
                                       .camera   = &m_Ctx.camera,
                                       .physics  = m_Ctx.physics ? &m_Ctx.physics->settings : nullptr};
        const auto             handles = LoadSceneFile(file, m_Ctx.scene, m_Ctx.assets, options);
        m_Ctx.modelRefs.insert(m_Ctx.modelRefs.end(), handles.begin(), handles.end());
    } catch (const std::exception& e) { // e.g. the file changed in between
        ENGINE_ERROR("Open scene failed: {}", e.what());
        m_Status = "Open failed (see log)";
        loaded   = false;
    }
    for (ModelHandle h : probe)
        m_Ctx.assets.Release(h);
    if (!loaded)
        return false;
    m_ScenePath = file;
    LoadNavigation(file); // its baked navmesh (tiles of later changes are rebuilt)
    LoadBouncedLight(file);
    ResetSettingsBaselines(); // the scene's renderer / physics settings and camera: no undo step
    m_Status    = "Opened " + PathToUtf8(file.filename());
    m_Ctx.scene.UpdateTransforms();
    try { // (not the file: an older one lacks settings that were added since)
        m_SavedText = SceneText(file);
    } catch (const std::exception& e) {
        ENGINE_WARN("Changes of the scene will not show: {}", e.what());
    }
    ENGINE_INFO("Opened scene '{}'", PathToUtf8(file));
    return true;
}

bool Editor::SaveScene(const std::filesystem::path& file)
{
    if (m_PlayState != PlayState::Edit) {
        m_Status = "Stop playing to save";
        return false;
    }
    try {
        std::string text = SceneText(file);
        if (std::string error; !WriteFileAtomic(file, text, &error))
            throw std::runtime_error(error);
        m_SavedText = std::move(text);
    } catch (const std::exception& e) {
        ENGINE_ERROR("Save scene failed: {}", e.what());
        m_Status = "Save failed (see log)";
        return false;
    }
    m_ScenePath       = file;
    m_ChangesRevision = ~std::uint64_t{0};
    if (!SaveTerrains())
        m_Status = "Terrain save failed (see log)";
    SaveNavigation(file); // baked next to the scene (with what the construction scripts built)
    SaveBouncedLight(file);
    m_History->MarkSaved();
    m_Status = "Saved " + PathToUtf8(file.filename());
    ENGINE_INFO("Saved scene '{}'", PathToUtf8(file));
    return true;
}

void Editor::DrawDialogs()
{
    if (const std::optional<std::filesystem::path> path = m_FileDialog->Draw()) {
        const DialogPurpose purposeOf = std::exchange(m_DialogPurpose, DialogPurpose::None);
        switch (purposeOf) {
        case DialogPurpose::NewScript:
            if (m_Graphs->New(*path)) {
                AssignScript(m_ScriptTarget, *path);
                m_ShowBlueprint = true;
                m_Graphs->Focus();
            }
            break;
        case DialogPurpose::AssignScript: AssignScript(m_ScriptTarget, *path); break;
        case DialogPurpose::AssignSound: AssignSound(m_SoundTarget, *path); break;
        case DialogPurpose::AssignEffect: AssignEffect(m_EffectTarget, *path); break;
        case DialogPurpose::AssignAnimGraph: (void)AssignAnimGraph(m_AnimGraphTarget, *path); break;
        case DialogPurpose::AssignBehavior: AssignBehavior(m_BehaviorTarget, *path); break;
        case DialogPurpose::ImportHeightmap:
        case DialogPurpose::ExportHeightmap:
        case DialogPurpose::ExportSplatmaps:
        case DialogPurpose::ExportTerrainObj:
        case DialogPurpose::TerrainAsset:
        case DialogPurpose::AssignTerrain:
            HandleTerrainDialog(static_cast<int>(purposeOf), *path);
            break;
        case DialogPurpose::AssignCueSound:
            if (m_ShowSoundCue && m_SoundCueVariant < m_SoundCue.state.variants.size()) {
                std::error_code ec;
                m_SoundCue.state.variants[m_SoundCueVariant].sound = PathToUtf8(std::filesystem::absolute(*path, ec).lexically_normal());
                m_SoundCue.Commit();
            }
            break;
        case DialogPurpose::AssignPhysicsMaterial: {
            Registry& r = m_Ctx.scene.GetRegistry();
            if (!r.Valid(m_MaterialTarget) || !r.Has<Collider>(m_MaterialTarget) || IsStreamed(m_MaterialTarget))
                break;
            std::error_code   ec;
            std::string       before   = SnapshotEntityState(m_Ctx.scene, m_MaterialTarget);
            const std::string material = PathToUtf8(std::filesystem::absolute(*path, ec).lexically_normal());
            Collider&         collider = r.Get<Collider>(m_MaterialTarget);
            if (m_MaterialSlot)
                collider.meshMaterials[*m_MaterialSlot] = material;
            else
                collider.material = material;
            PushStateChange("Assign physics material", {StateEdit{UuidOf(m_MaterialTarget), std::move(before)}});
            break;
        }
        case DialogPurpose::AssignLevel:
            if (m_Ctx.scene.GetRegistry().Valid(m_LevelTarget) && m_Ctx.scene.GetRegistry().Has<LevelStreamingVolume>(m_LevelTarget)) {
                const std::string before = SnapshotEntityState(m_Ctx.scene, m_LevelTarget);
                std::error_code   ec;
                m_Ctx.scene.GetRegistry().Get<LevelStreamingVolume>(m_LevelTarget).level =
                    PathToUtf8(std::filesystem::absolute(*path, ec).lexically_normal());
                PushStateChange("Assign level", {{UuidOf(m_LevelTarget), before}});
            }
            break;
        case DialogPurpose::PreviewLevel:
            if (m_Ctx.streaming)
                m_Ctx.streaming->Load(*path);
            break;
        case DialogPurpose::Package:
            if (m_Ctx.project)
                StartPackaging(*path / PathFromUtf8(m_Ctx.project->settings.name));
            break;
        case DialogPurpose::PackagePatch:
            if (m_Ctx.project)
                StartPackaging(*path, true);
            break;
        case DialogPurpose::PackageDlc:
            if (m_Ctx.project)
                StartPackaging(*path, false, m_PackageDlc);
            break;
        case DialogPurpose::CreatePrefab: {
            std::filesystem::path file = *path;
            if (file.extension() != kPrefabExtension)
                file += kPrefabExtension;
            CreatePrefabFrom(m_PrefabTarget, file);
            break;
        }
        case DialogPurpose::OpenScene: OpenScene(*path); break;
        case DialogPurpose::SaveScene: SaveScene(*path); break;
        case DialogPurpose::LoadModel: {
            const std::u8string u8 = path->u8string();
            m_LoadPath             = std::string(u8.begin(), u8.end());
            m_Ctx.modelRefs.push_back(m_Ctx.assets.LoadModel(*path));
            break;
        }
        case DialogPurpose::ImportContent: ImportContentFile(*path); break;
        case DialogPurpose::MoveContent: {
            if (!m_MoveTarget.empty()) {
                std::error_code ec;
                const fs::path root = fs::weakly_canonical(ContentRoot(), ec);
                if (ec) {
                    m_Status = "Cannot resolve the project's Content folder: " + ec.message();
                    m_MoveTarget.clear();
                    break;
                }
                const fs::path destination = fs::weakly_canonical(*path, ec);
                if (ec) {
                    m_Status = "Cannot resolve move destination: " + ec.message();
                    m_MoveTarget.clear();
                    break;
                }
                const fs::path relative = destination.lexically_relative(root);
                const bool insideContent = !ec && !relative.empty() && !relative.is_absolute() &&
                                           (relative == "." || *relative.begin() != "..");
                const bool isDirectory = fs::is_directory(m_MoveTarget, ec);
                if (ec) {
                    m_Status = "Cannot inspect move source: " + ec.message();
                    m_MoveTarget.clear();
                    break;
                }
                const fs::path nested = destination.lexically_relative(fs::absolute(m_MoveTarget, ec).lexically_normal());
                if (!insideContent || ec)
                    m_Status = "Move destination must be inside the project's Content folder";
                else if (isDirectory && !nested.empty() && !nested.is_absolute() && *nested.begin() != "..")
                    m_Status = "A folder cannot be moved into itself";
                else if (destination == m_MoveTarget.parent_path())
                    m_Status = "Item is already in that folder";
                else
                    (void)RelocateContentAsset(m_MoveTarget, destination / m_MoveTarget.filename());
                m_MoveTarget.clear();
            }
            break;
        }
        case DialogPurpose::None: break;
        }
    } else if (!m_FileDialog->IsOpen()) {
        if (m_DialogPurpose == DialogPurpose::MoveContent)
            m_MoveTarget.clear();
        m_DialogPurpose = DialogPurpose::None;
    }

    if (std::exchange(m_AskQuit, false))
        ImGui::OpenPopup("Quit?");
    if (ImGui::BeginPopupModal("Quit?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("There are unsaved changes (scene or blueprints).");
        if (m_ScenePath.empty() && HasUnsavedChanges())
            ImGui::TextDisabled("The untitled scene has no file: use Save scene as... to keep it.");
        const auto quit = [&] {
            m_QuitConfirmed = true;
            m_Ctx.window.RequestClose();
            ImGui::CloseCurrentPopup();
        };
        if (ImGui::Button("Save all and quit", Ui::Px(ImVec2(150.0f, 0.0f))) && SaveAll())
            quit();
        ImGui::SameLine();
        if (ImGui::Button("Quit without saving", Ui::Px(ImVec2(150.0f, 0.0f))))
            quit();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", Ui::Px(ImVec2(100.0f, 0.0f)))) {
            if (m_Ctx.updater)
                m_Ctx.updater->ClearInstallRequest(); // "Restart and update" asked to quit: they stay
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (std::exchange(m_ConfirmDiscard, false))
        ImGui::OpenPopup("Unsaved changes");
    if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("The scene has unsaved changes. Discard them?");
        if (ImGui::Button("Discard", Ui::Px(ImVec2(100.0f, 0.0f)))) {
            if (auto action = std::exchange(m_PendingSceneChange, nullptr))
                action();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", Ui::Px(ImVec2(100.0f, 0.0f)))) {
            m_PendingSceneChange = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Show changes", Ui::Px(ImVec2(120.0f, 0.0f)))) { // and keep the scene
            m_PendingSceneChange = nullptr;
            m_ShowChanges        = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

} // namespace Engine

namespace Engine {

// ---------------------------------------------------------------------------------------------
// Play mode
// ---------------------------------------------------------------------------------------------

void Editor::AssignScript(Entity entity, const std::filesystem::path& graph)
{
    if (!m_Ctx.scene.GetRegistry().Valid(entity) || IsStreamed(entity)) // streamed levels are read-only
        return;
    std::error_code ec;
    const std::u8string path = std::filesystem::absolute(graph, ec).lexically_normal().u8string();
    std::string         before = SnapshotEntityState(m_Ctx.scene, entity);
    m_Ctx.scene.GetRegistry().EmplaceOrReplace<ScriptComponent>(entity, ScriptComponent{std::string(path.begin(), path.end())});
    PushStateChange("Assign script", {StateEdit{UuidOf(entity), std::move(before)}});
}

void Editor::AssignSound(Entity entity, const std::filesystem::path& sound)
{
    Registry& r = m_Ctx.scene.GetRegistry();
    if (!r.Valid(entity) || IsStreamed(entity)) // streamed levels are read-only
        return;
    std::error_code ec;
    std::string     before = SnapshotEntityState(m_Ctx.scene, entity);
    AudioSource     source = r.Has<AudioSource>(entity) ? r.Get<AudioSource>(entity) : AudioSource{};
    source.sound           = PathToUtf8(std::filesystem::absolute(sound, ec).lexically_normal());
    r.EmplaceOrReplace<AudioSource>(entity, source);
    PushStateChange("Assign sound", {StateEdit{UuidOf(entity), std::move(before)}});
}

Entity Editor::CreateAudioEntity(const std::filesystem::path& sound, const glm::vec3& position)
{
    std::error_code ec;
    const Entity    e = m_Ctx.scene.CreateEntity(sound.empty() ? std::string("Audio Source") : PathToUtf8(sound.stem()));
    m_Ctx.scene.EditTransform(e).position = position;
    m_Ctx.scene.GetRegistry().Emplace<AudioSource>(
        e, AudioSource{.sound = sound.empty() ? std::string() : PathToUtf8(std::filesystem::absolute(sound, ec).lexically_normal())});
    const Entity roots[] = {e};
    PushCreated("Create audio source", roots);
    Select(e);
    return e;
}

void Editor::AssignEffect(Entity entity, const std::filesystem::path& effect)
{
    Registry& r = m_Ctx.scene.GetRegistry();
    if (!r.Valid(entity) || IsStreamed(entity))
        return;
    std::error_code ec;
    std::string     before = SnapshotEntityState(m_Ctx.scene, entity);
    ParticleSystem  system = r.Has<ParticleSystem>(entity) ? r.Get<ParticleSystem>(entity) : ParticleSystem{};
    system.effect          = PathToUtf8(std::filesystem::absolute(effect, ec).lexically_normal());
    r.EmplaceOrReplace<ParticleSystem>(entity, system);
    PushStateChange("Assign particle effect", {StateEdit{UuidOf(entity), std::move(before)}});
}

bool Editor::AssignAnimGraph(Entity entity, const std::filesystem::path& graph)
{
    Registry& r = m_Ctx.scene.GetRegistry();
    if (!r.Valid(entity) || IsStreamed(entity))
        return false;
    const Entity root = r.Has<ModelInstance>(entity) ? entity : FindModelInstanceRoot(r, entity);
    if (root == NullEntity || !r.Has<ModelInstance>(root))
        return false;
    std::error_code     ec;
    std::string         before     = SnapshotEntityState(m_Ctx.scene, root);
    AnimationController controller = r.Has<AnimationController>(root) ? r.Get<AnimationController>(root) : AnimationController{};
    controller.graph               = PathToUtf8(std::filesystem::absolute(graph, ec).lexically_normal());
    r.EmplaceOrReplace<AnimationController>(root, controller);
    PushStateChange("Assign animation graph", {StateEdit{UuidOf(root), std::move(before)}});
    return true;
}

void Editor::AssignBehavior(Entity entity, const std::filesystem::path& behavior)
{
    Registry& r = m_Ctx.scene.GetRegistry();
    if (!r.Valid(entity) || IsStreamed(entity))
        return;
    std::error_code ec;
    std::string     before     = SnapshotEntityState(m_Ctx.scene, entity);
    AiController    controller = r.Has<AiController>(entity) ? r.Get<AiController>(entity) : AiController{};
    controller.behavior        = PathToUtf8(std::filesystem::absolute(behavior, ec).lexically_normal());
    r.EmplaceOrReplace<AiController>(entity, controller);
    PushStateChange("Assign behavior", {StateEdit{UuidOf(entity), std::move(before)}});
}

bool Editor::AssignMaterial(Entity entity, const std::filesystem::path& material, int submesh)
{
    Registry& r = m_Ctx.scene.GetRegistry();
    if (!r.Valid(entity) || IsStreamed(entity))
        return false;
    std::error_code   ec;
    const std::string path = material.empty() ? std::string{} : PathToUtf8(std::filesystem::absolute(material, ec).lexically_normal());
    std::vector<StateEdit> edits;
    std::vector<Entity>    stack{entity};
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        if (const Hierarchy* h = r.TryGet<Hierarchy>(e))
            stack.insert(stack.end(), h->children.begin(), h->children.end());
        const MeshRenderer* mesh = r.TryGet<MeshRenderer>(e);
        if (!mesh || IsStreamed(e))
            continue;
        std::size_t count = 1;
        if (const Model* model = m_Ctx.assets.Get(mesh->model); model && mesh->meshIndex < model->meshes.size())
            count = model->meshes[mesh->meshIndex].submeshes.size();
        std::string       before    = SnapshotEntityState(m_Ctx.scene, e);
        MaterialOverrides overrides = r.Has<MaterialOverrides>(e) ? r.Get<MaterialOverrides>(e) : MaterialOverrides{};
        if (submesh < 0) {
            overrides.materials.assign(std::max(overrides.materials.size(), count), path);
        } else {
            overrides.materials.resize(std::max(overrides.materials.size(), static_cast<std::size_t>(submesh) + 1));
            overrides.materials[static_cast<std::size_t>(submesh)] = path;
        }
        while (!overrides.materials.empty() && overrides.materials.back().empty()) // trailing "model material" slots
            overrides.materials.pop_back();
        if (overrides.materials.empty() && overrides.parameters.empty())
            r.Remove<MaterialOverrides>(e);
        else
            r.EmplaceOrReplace<MaterialOverrides>(e, std::move(overrides));
        m_Ctx.scene.MarkChanged(e);
        edits.push_back({UuidOf(e), std::move(before)});
    }
    if (edits.empty())
        return false;
    PushStateChange(path.empty() ? "Reset material" : "Assign material", std::move(edits));
    return true;
}

Entity Editor::CreateParticleEntity(const std::filesystem::path& effect, const glm::vec3& position)
{
    std::error_code ec;
    const Entity    e = m_Ctx.scene.CreateEntity(effect.empty() ? std::string("Particle System") : PathToUtf8(effect.stem()));
    m_Ctx.scene.EditTransform(e).position = position;
    m_Ctx.scene.GetRegistry().Emplace<ParticleSystem>(
        e, ParticleSystem{.effect = effect.empty() ? std::string() : PathToUtf8(std::filesystem::absolute(effect, ec).lexically_normal())});
    const Entity roots[] = {e};
    PushCreated("Create particle system", roots);
    Select(e);
    return e;
}

void Editor::Play(PlayStart start)
{
    PROFILE_ZONE("Start playing");
    if (!m_Ctx.physics && !m_Ctx.scripts && !m_Ctx.audio)
        return;
    if (m_PlayState == PlayState::Paused) {
        m_PlayState = PlayState::Playing;
        if (m_Ctx.audio)
            m_Ctx.audio->SetPaused(false);
        return;
    }
    if (m_PlayState != PlayState::Edit)
        return;
    ReloadScriptRegistry(); // type / library files may have changed
    // Finish edits in progress so they land in the history before it is frozen.
    EndTileStroke();
    if (m_InspectorEdit)
        PushStateChange("Edit properties", std::exchange(m_InspectorEdit, std::nullopt).value());
    if (m_GizmoEdit)
        PushStateChange("Transform", std::exchange(m_GizmoEdit, std::nullopt).value());

    CaptureBackupScene(); // a game that crashes the editor does not cost the scene
    (void)BackUpNow();

    if (m_Ctx.streaming) // previews are not part of the level: play streams by volumes / requests
        m_Ctx.streaming->UnloadAll(m_Ctx.scene);
    std::vector<Entity> roots;
    m_Ctx.scene.GetRegistry().ViewOf<Hierarchy>().Each([&](Entity e, Hierarchy& h) {
        if (h.parent == NullEntity)
            roots.push_back(e);
    });
    std::reverse(roots.begin(), roots.end()); // views iterate backwards: keep creation order
    m_PlaySnapshot = SnapshotEntities(m_Ctx.scene, roots);
    if (m_Ctx.physics) {
        m_Ctx.physics->Reset(); // fresh bodies: no velocities or sleep state from editing
        m_Ctx.physics->Sync(m_Ctx.scene); // bodies exist for BeginPlay (impulses, raycasts)
    }
    m_PlayStart = start;
    BeginFigure(m_Ctx.camera);
    if (m_Ctx.audio) {
        m_Ctx.audio->StopPreview();
        m_Ctx.audio->Begin(m_Ctx.scene); // before BeginPlay: scripts may play sources right away
    }
    if (m_Ctx.particles)
        m_Ctx.particles->Reset(); // effects start over with the game
    m_Ctx.sceneRenderer.ResetHistory(); // camera cut: TAA / reflections / fog start over
    if (m_Ctx.animation)
        m_Ctx.animation->Reset(); // graphs start at their entry states
    if (m_Ctx.ai)
        m_Ctx.ai->Reset();
    if (m_Ctx.scripts) {
        m_Graphs->ProvideTo(*m_Ctx.scripts); // unsaved graph edits run too
        if (m_Ctx.project) {
            m_Ctx.scripts->SetSaveDirectory(m_Ctx.project->SavedDirectory() / "SaveGames");
            m_Ctx.scripts->SetSaveVersion(m_Ctx.project->settings.saveVersion);
            // Options nodes work on the same Settings.json as the development player; while
            // playing in the editor only the key bindings apply (window / graphics stay the editor's).
            m_PlayOptions = std::make_unique<GameOptions>(m_Ctx.project->settings, m_Ctx.project->SavedDirectory() / "Settings.json");
            m_PlayOptions->SetApply([this](const GameOptions& o) {
                m_PlayInput = o.Input();
                m_Ctx.scripts->SetInputMap(m_PlayInput);
            });
            m_PlayOptions->Changed();
            m_Ctx.scripts->SetGameOptions(m_PlayOptions.get());
        }
        m_Ctx.scripts->SetCurrentLevel(m_ScenePath.empty() ? std::string()
                                       : m_Ctx.project ? m_Ctx.project->Relative(m_ScenePath)
                                                       : PathToUtf8(m_ScenePath));
        m_Ctx.scripts->Begin(m_Ctx.scene);
        DropPlayFigureIfNotNeeded(); // BeginPlay may have made the game's own player
    }
    m_PlayState    = PlayState::Playing;
    m_StepRequested = false;
    m_Status        = m_FigureProblem.empty() ? "Playing" : "Playing - " + m_FigureProblem;
    if (start == PlayStart::Camera && m_FigureProblem.empty() && m_Player.Figure() == NullEntity)
        m_Status = "Playing - this scene has its own way to start, it began there";
}

bool Editor::PlayLevel(const std::filesystem::path& scene)
{
    if (m_PlayState == PlayState::Edit)
        return false;
    std::error_code ec;
    const std::filesystem::path file = std::filesystem::absolute(scene, ec).lexically_normal(); // cwd = project root
    std::vector<ModelHandle>    probe; // shared models stay loaded across the switch
    try {
        Scene scratch;
        probe = LoadSceneFile(file, scratch, m_Ctx.assets);
    } catch (const std::exception& e) {
        ENGINE_ERROR("Open Level '{}' failed: {}", PathToUtf8(scene), e.what());
        m_Status = "Open Level failed (see log)";
        return false;
    }
    if (m_Ctx.scripts)
        m_Ctx.scripts->End(m_Ctx.scene);
    if (m_Ctx.audio)
        m_Ctx.audio->End(m_Ctx.scene);
    m_Ctx.scene.Clear();
    if (m_Ctx.streaming)
        m_Ctx.streaming->Reset(); // streamed levels went with the scene
    if (m_Ctx.physics)
        m_Ctx.physics->Reset();
    if (m_Ctx.particles)
        m_Ctx.particles->Reset();
    m_Ctx.sceneRenderer.ResetHistory(); // camera cut: TAA / reflections / fog start over
    if (m_Ctx.animation)
        m_Ctx.animation->Reset();
    if (m_Ctx.ai)
        m_Ctx.ai->Reset();
    m_Selection.clear();
    m_TileStroke.reset();
    m_GizmoEdit.reset();
    m_InspectorEdit.reset();
    m_EulerEntity = NullEntity;
    bool      loaded = true;
    FlyCamera levelCamera; // only for where a temporary figure starts
    try { // the editor keeps its renderer / camera / physics settings
        const auto handles = LoadSceneFile(file, m_Ctx.scene, m_Ctx.assets, {.camera = &levelCamera});
        m_PlayModels.insert(m_PlayModels.end(), handles.begin(), handles.end());
    } catch (const std::exception& e) {
        ENGINE_ERROR("Open Level '{}' failed: {}", PathToUtf8(scene), e.what());
        loaded = false;
    }
    for (ModelHandle h : probe)
        m_Ctx.assets.Release(h);
    m_Ctx.scene.UpdateTransforms();
    if (m_Ctx.physics)
        m_Ctx.physics->Sync(m_Ctx.scene);
    if (m_Ctx.physics) {
        m_PlayStart = PlayStart::Scene;
        BeginFigure(levelCamera);
    }
    m_Ctx.sceneRenderer.SetBakedGi(LoadBakedGi(GiFileFor(file))); // until Stop
    if (m_Ctx.navigation) { // the level's navmesh until Stop
        LoadNavigation(file);
        m_NavOtherLevel = true;
    }
    if (m_Ctx.audio)
        m_Ctx.audio->Begin(m_Ctx.scene);
    if (m_Ctx.scripts) {
        m_Ctx.scripts->SetCurrentLevel(m_Ctx.project ? m_Ctx.project->Relative(file) : PathToUtf8(file));
        m_Ctx.scripts->Begin(m_Ctx.scene);
        DropPlayFigureIfNotNeeded();
    }
    m_Status = loaded ? "Playing " + PathToUtf8(file.filename()) : "Open Level failed (see log)";
    return loaded;
}

void Editor::Pause()
{
    if (m_PlayState == PlayState::Playing) {
        m_PlayState = PlayState::Paused;
        if (m_Ctx.audio)
            m_Ctx.audio->SetPaused(true);
    }
}

void Editor::StepOnce()
{
    if (m_PlayState == PlayState::Playing)
        Pause();
    if (m_PlayState == PlayState::Paused)
        m_StepRequested = true;
}

void Editor::Stop()
{
    PROFILE_ZONE("Stop playing");
    if (m_PlayState == PlayState::Edit)
        return;
    if (m_GizmoTarget == GizmoTarget::IkGoal) // IK targets were runtime state of the play session
        SetGizmoTarget(GizmoTarget::Transform);
    std::vector<std::uint64_t> selected;
    for (Entity e : m_Selection)
        if (m_Ctx.scene.GetRegistry().Valid(e))
            selected.push_back(UuidOf(e));

    if (m_Ctx.scripts) {
        m_Ctx.scripts->End(m_Ctx.scene); // EndPlay, spawned models released
        m_Ctx.scripts->SetGameOptions(nullptr);
    }
    if (m_Ctx.audio) {
        m_Ctx.audio->End(m_Ctx.scene);
        m_Ctx.audio->SetPaused(false);
    }
    m_Ctx.scene.Clear();
    if (m_Ctx.streaming)
        m_Ctx.streaming->Reset(); // streamed levels went with the scene
    (void)RestoreEntities(m_Ctx.scene, m_PlaySnapshot, RestoreMode::Original);
    m_Ctx.scene.UpdateTransforms();
    if (m_Ctx.physics)
        m_Ctx.physics->Reset();
    if (m_Ctx.particles)
        m_Ctx.particles->Reset(); // spawned one-shots go, the edit scene's effects restart
    m_Ctx.sceneRenderer.ResetHistory(); // camera cut: TAA / reflections / fog start over
    if (m_Ctx.animation)
        m_Ctx.animation->Reset(); // the restored bones show the edit pose
    if (m_Ctx.ai)
        m_Ctx.ai->Reset();
    m_Ctx.sceneRenderer.SetBakedGi(m_BakedGi);
    if (std::exchange(m_NavOtherLevel, false))
        LoadNavigation(m_ScenePath); // back to the edit scene's navmesh
    for (ModelHandle h : std::exchange(m_PlayModels, {}))
        m_Ctx.assets.Release(h);

    m_Selection.clear();
    for (std::uint64_t uuid : selected)
        if (const Entity e = m_Ctx.scene.FindByUuid(uuid); e != NullEntity)
            m_Selection.push_back(e);
    m_GizmoEdit.reset();
    m_InspectorEdit.reset();
    m_EulerEntity   = NullEntity;
    m_PlaySnapshot.clear();
    m_PlayState     = PlayState::Edit;
    m_Player.Reset(); // UpdateCamera gives the mouse back
    m_FigureActive = false;
    m_PlayFigure   = NullEntity;
    m_FigureProblem.clear();
    if (m_EditCamera) { // back to where the editor was looking from
        const FlyCamera before = *std::exchange(m_EditCamera, std::nullopt);
        m_Ctx.camera.position  = before.position;
        m_Ctx.camera.yaw       = before.yaw;
        m_Ctx.camera.pitch     = before.pitch;
        m_Ctx.camera.fovY      = before.fovY;
        m_Ctx.camera.nearPlane = before.nearPlane;
        m_Ctx.camera.viewHeight = before.viewHeight;
    }
    m_ConstructedRevision = ~std::uint64_t{0}; // constructed entities of the snapshot: rebuilt
    m_StepRequested = false;
    ResetSettingsBaselines();
    m_Status        = "Stopped";
}

void Editor::FixedUpdate(float dt)
{
    if (!m_Ctx.physics)
        return; // scripts tick per frame (Update)
    if (m_Ctx.scripts && m_Ctx.scripts->DebugPaused())
        return; // stopped at a breakpoint: the world waits too
    if (m_PlayState == PlayState::Playing || (m_PlayState == PlayState::Paused && m_StepRequested)) {
        m_Ctx.physics->Step(m_Ctx.scene, dt);
        m_StepRequested = false;
    }
}

} // namespace Engine
