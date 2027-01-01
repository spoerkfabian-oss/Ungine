// Editor panels: Hierarchy, Inspector, Renderer settings, Stats, Assets.
#include "Editor/Editor.h"
#include "Editor/UiTheme.h"
#include "Editor/MaterialEditor.h"
#include "Engine/Material/MaterialGraph.h"
#include "Editor/AnimGraphEditor.h"
#include "Engine/Ai/AiSystem.h"
#include "Engine/Ai/BehaviorTree.h"
#include "ViewportProjector.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Editor/ScriptGraphEditor.h"
#include "Editor/FileDialog.h"
#include "Editor/History.h"
#include "Editor/ImGuiLayer.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Physics/PhysicsMaterial.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Physics/Ragdoll.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/LevelStreaming.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Sprites/Sprite.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptSystem.h"

#include <imgui.h>
#include <imgui_internal.h> // ActiveIdWindow (inspector edit sessions)
#include <imgui_stdlib.h>   // InputText(std::string*)

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <numeric>
#include <system_error>
#include <utility>

namespace Engine {

namespace {

constexpr const char* kEntityPayload = "ENGINE_ENTITY";

const void* EntityId(Entity e)
{
    return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(static_cast<std::uint64_t>(e)));
}

const char* ToString(AssetState state)
{
    switch (state) {
    case AssetState::Loading:   return "Loading";
    case AssetState::Uploading: return "Uploading";
    case AssetState::Ready:     return "Ready";
    case AssetState::Failed:    return "Failed";
    default:                    return "Invalid";
    }
}

ImVec4 StateColor(AssetState state)
{
    switch (state) {
    case AssetState::Ready:  return {0.35f, 0.85f, 0.35f, 1.0f};
    case AssetState::Failed: return {0.95f, 0.30f, 0.25f, 1.0f};
    default:                 return {0.95f, 0.80f, 0.25f, 1.0f};
    }
}

// Label column on the left, widget filling the rest (inside a 2-column table).
bool PropertyRow(const char* label)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::PushID(label);
    return true;
}

bool BeginProperties(const char* id)
{
    if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_BordersInnerV))
        return false;
    ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, 0.4f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.6f);
    return true;
}

bool DragFloatRow(const char* label, float* v, float speed, float min, float max, const char* fmt = "%.3f")
{
    PropertyRow(label);
    const bool changed = ImGui::DragFloat("##v", v, speed, min, max, fmt, ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    return changed;
}

bool SliderFloatRow(const char* label, float* v, float min, float max, const char* fmt = "%.3f",
                    ImGuiSliderFlags flags = ImGuiSliderFlags_None)
{
    PropertyRow(label);
    const bool changed = ImGui::SliderFloat("##v", v, min, max, fmt, flags | ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    return changed;
}

bool SliderUintRow(const char* label, std::uint32_t* v, std::uint32_t min, std::uint32_t max)
{
    PropertyRow(label);
    int        value   = static_cast<int>(*v);
    const bool changed = ImGui::SliderInt("##v", &value, static_cast<int>(min), static_cast<int>(max), "%d",
                                          ImGuiSliderFlags_AlwaysClamp);
    if (changed)
        *v = static_cast<std::uint32_t>(value);
    ImGui::PopID();
    return changed;
}

bool CheckboxRow(const char* label, bool* v)
{
    PropertyRow(label);
    const bool changed = ImGui::Checkbox("##v", v);
    ImGui::PopID();
    return changed;
}

template <class E>
bool EnumComboRow(const char* label, E* value)
{
    PropertyRow(label);
    bool changed = false;
    if (ImGui::BeginCombo("##v", ToString(*value))) {
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(E::Count); ++i) {
            const E    option   = static_cast<E>(i);
            const bool selected = option == *value;
            if (ImGui::Selectable(ToString(option), selected)) {
                *value  = option;
                changed = true;
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

template <class E, std::size_t N>
bool ComboRow(const char* label, E* value, const char* const (&names)[N])
{
    PropertyRow(label);
    int        index   = static_cast<int>(*value);
    const bool changed = ImGui::Combo("##v", &index, names, static_cast<int>(N));
    if (changed)
        *value = static_cast<E>(index);
    ImGui::PopID();
    return changed;
}

constexpr const char* kBodyTypeNames[]      = {"Static", "Kinematic", "Dynamic"};
constexpr const char* kAttenuationNames[]   = {"Inverse", "Linear", "Exponential"};

// Buses a sound can play on (Master is the sum).
bool BusComboRow(const char* label, AudioBus* bus)
{
    PropertyRow(label);
    bool changed = false;
    if (ImGui::BeginCombo("##v", ToString(*bus))) {
        for (AudioBus option : {AudioBus::World, AudioBus::Music, AudioBus::Ui, AudioBus::Ambient})
            if (ImGui::Selectable(ToString(option), option == *bus)) {
                *bus    = option;
                changed = true;
            }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

bool ReverbRows(ReverbParams* r)
{
    bool changed = false;
    changed |= SliderFloatRow("Room size", &r->roomSize, 0.0f, 1.0f);
    changed |= SliderFloatRow("Damping", &r->damping, 0.0f, 1.0f);
    changed |= SliderFloatRow("Wet", &r->wet, 0.0f, 1.0f);
    changed |= SliderFloatRow("Width", &r->width, 0.0f, 1.0f);
    return changed;
}
constexpr const char* kColliderShapeNames[] = {"Box", "Sphere", "Capsule", "Mesh"};
constexpr const char* kCharacterRotationNames[] = {"None", "Movement", "Camera", "Script"};
constexpr const char* kJointTypeNames[]     = {"Fixed", "Hinge", "Slider", "Ball", "Distance", "Cone", "Swing-twist", "6DOF"};
constexpr const char* kJointMotorNames[]    = {"Off", "Velocity", "Position"};
constexpr const char* kJointAxisNames[]     = {"Free", "Limited", "Locked"};
constexpr const char* kSixDofAxisLabels[]   = {"Move X", "Move Y", "Move Z", "Twist X", "Swing Y", "Swing Z"};

// Rotation as Euler degrees (XYZ); true when edited.
bool RotationRow(const char* label, glm::quat* q)
{
    PropertyRow(label);
    glm::vec3  euler   = glm::degrees(glm::eulerAngles(glm::normalize(*q)));
    const bool changed = ImGui::DragFloat3("##v", &euler.x, 0.5f, -360.0f, 360.0f, "%.1f");
    if (changed)
        *q = glm::normalize(glm::quat(glm::radians(euler)));
    ImGui::PopID();
    return changed;
}

// Angle in degrees bound to radians.
bool AngleRow(const char* label, float* radians, float minDegrees, float maxDegrees)
{
    PropertyRow(label);
    const bool changed = ImGui::SliderAngle("##v", radians, minDegrees, maxDegrees);
    ImGui::PopID();
    return changed;
}
constexpr const char* kActivityNames[]      = {"-", "static", "kinematic", "active", "sleeping", "character"};

bool Vec3Row(const char* label, glm::vec3* v, float speed, float resetValue, const char* fmt = "%.3f")
{
    PropertyRow(label);
    bool        changed = false;
    const float button  = ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - button - ImGui::GetStyle().ItemInnerSpacing.x);
    changed |= ImGui::DragFloat3("##v", &v->x, speed, 0.0f, 0.0f, fmt, ImGuiSliderFlags_ColorMarkers);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (Ui::IconButton(Ui::Icon::Reset, "reset", nullptr)) {
        *v      = glm::vec3(resetValue);
        changed = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Reset");
    ImGui::PopID();
    return changed;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Hierarchy
// ---------------------------------------------------------------------------------------------

void Editor::DrawHierarchy()
{
    if (!ImGui::Begin("Hierarchy", &m_ShowHierarchy)) {
        ImGui::End();
        return;
    }
    Registry& registry = m_Ctx.scene.GetRegistry();

    if (ImGui::Button(UNGINE_ICON_TEXT(Ui::Icon::Add, "Add").c_str()))
        ImGui::OpenPopup("add");
    if (ImGui::BeginPopup("add")) {
        if (ImGui::MenuItem("Entity"))
            Select(CreateEntity("Entity", NullEntity));
        if (ImGui::MenuItem("Cube"))
            Select(CreatePrimitiveEntity(PrimitiveShape::Box));
        if (ImGui::MenuItem("Plane"))
            Select(CreatePrimitiveEntity(PrimitiveShape::Plane));
        if (ImGui::MenuItem("Sphere"))
            Select(CreatePrimitiveEntity(PrimitiveShape::Sphere));
        if (ImGui::MenuItem("Capsule"))
            Select(CreatePrimitiveEntity(PrimitiveShape::Capsule));
        ImGui::Separator();
        if (ImGui::MenuItem("Sprite (picture)"))
            CreateSpriteEntity({}, PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("A flat picture for 2D and 2.5D games; or drag an image file into the viewport");
        if (ImGui::MenuItem("Tile Map (2D level)"))
            CreateTileMapEntity();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("A level painted from the tiles of one image. Lies on the ground in the view from above, stands in the others");
        ImGui::Separator();
        if (ImGui::MenuItem("Player Character"))
            Select(CreatePlayerEntity());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("A figure that Play and the finished game control with WASD, mouse and gamepad");
        if (ImGui::MenuItem("Guard (AI)"))
            if (const Entity guard = CreateGuardEntity(); guard != NullEntity)
                Select(guard);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("An enemy that walks a route, chases the player when it sees them, searches and goes back");
        if (ImGui::MenuItem("Point Light"))
            Select(CreateLight(LightType::Point, NullEntity));
        if (ImGui::MenuItem("Spot Light"))
            Select(CreateLight(LightType::Spot, NullEntity));
        ImGui::Separator();
        if (ImGui::MenuItem("Audio Source"))
            CreateAudioEntity({}, PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f));
        if (ImGui::MenuItem("Particle System"))
            CreateParticleEntity({}, PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f));
        if (ImGui::MenuItem("Reverb Zone")) {
            const Entity e = m_Ctx.scene.CreateEntity("Reverb Zone");
            m_Ctx.scene.EditTransform(e).position = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
            registry.Emplace<ReverbZone>(e);
            const Entity roots[] = {e};
            PushCreated("Create reverb zone", roots);
            Select(e);
        }
        if (ImGui::MenuItem("Decal")) { // projecting downwards onto the surface in front of the camera
            const Entity e = m_Ctx.scene.CreateEntity("Decal");
            Transform&   t = m_Ctx.scene.EditTransform(e);
            t.position     = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
            t.rotation     = glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            registry.Emplace<Decal>(e);
            const Entity roots[] = {e};
            PushCreated("Create decal", roots);
            Select(e);
        }
        if (ImGui::MenuItem("Terrain")) { // a new terrain file, centered under the camera
            const glm::vec3 at = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
            (void)CreateTerrain(glm::vec3(at.x, 0.0f, at.z));
        }
        if (ImGui::MenuItem("Fog Volume")) {
            const Entity e = m_Ctx.scene.CreateEntity("Fog Volume");
            m_Ctx.scene.EditTransform(e).position = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
            registry.Emplace<FogVolume>(e);
            const Entity roots[] = {e};
            PushCreated("Create fog volume", roots);
            Select(e);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Streaming Volume")) {
            const Entity e = m_Ctx.scene.CreateEntity("Streaming Volume");
            m_Ctx.scene.EditTransform(e).position = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
            registry.Emplace<LevelStreamingVolume>(e);
            const Entity roots[] = {e};
            PushCreated("Create streaming volume", roots);
            Select(e);
        }
        ImGui::Separator();
        const auto navEntity = [&](const char* name, auto component) {
            const Entity created = m_Ctx.scene.CreateEntity(name);
            m_Ctx.scene.EditTransform(created).position = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
            registry.Emplace<decltype(component)>(created, component);
            const Entity createdRoots[] = {created};
            PushCreated(std::string("Create ") + name, createdRoots);
            Select(created);
        };
        if (ImGui::MenuItem("Nav Mesh Bounds"))
            navEntity("Nav Mesh Bounds", NavMeshBounds{});
        if (ImGui::MenuItem("Nav Area"))
            navEntity("Nav Area", NavArea{});
        if (ImGui::MenuItem("Nav Link"))
            navEntity("Nav Link", NavLink{});
        if (ImGui::MenuItem("Nav Obstacle"))
            navEntity("Nav Obstacle", NavObstacle{});
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%zu entities", registry.AliveCount());
    ImGui::Separator();

    std::vector<Entity> roots;
    registry.ViewOf<Hierarchy>().Each([&](Entity e, Hierarchy& h) {
        if (h.parent == NullEntity)
            roots.push_back(e);
    });
    std::ranges::sort(roots, {}, [](Entity e) { return EntityIndex(e); }); // stable order across frames

    ImGui::BeginChild("tree");
    for (Entity e : roots)
        DrawHierarchyNode(e);

    // Empty space: click clears the selection, dropping an entity makes it a root.
    ImGui::Dummy(ImGui::GetContentRegionAvail());
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
        Select(NullEntity);
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kEntityPayload)) {
            m_ReparentChild   = *static_cast<const Entity*>(payload->Data);
            m_ReparentTo      = NullEntity;
            m_ReparentPending = true;
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::EndChild();
    ImGui::End();
}

void Editor::DrawHierarchyNode(Entity entity)
{
    Registry& registry = m_Ctx.scene.GetRegistry();
    // Copies: creating entities from the context menu may reallocate the pools.
    const std::vector<Entity> children = registry.Get<Hierarchy>(entity).children;
    const std::string         name     = registry.Get<Name>(entity).value;

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick |
                               ImGuiTreeNodeFlags_SpanAvailWidth;
    if (children.empty())
        flags |= ImGuiTreeNodeFlags_Leaf;
    if (IsSelected(entity))
        flags |= ImGuiTreeNodeFlags_Selected;
    const Entity prefabRoot  = PrefabInstanceRoot(m_Ctx.scene, entity);
    const bool   constructed = registry.Has<ConstructionOwned>(entity);
    const bool   streamed    = IsStreamed(entity);
    const bool   tinted = constructed || streamed || prefabRoot != NullEntity || registry.Has<MeshRenderer>(entity) || registry.Has<Light>(entity);
    if (constructed) // made by a construction script: rebuilt, not saved
        ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(ImVec4(0.55f, 0.55f, 0.55f, 1.0f)));
    else if (streamed) // part of a streamed sub-level: read-only, not saved
        ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(ImVec4(0.4f, 0.8f, 0.75f, 1.0f)));
    else if (prefabRoot != NullEntity) // prefab instances: root bright blue, members lighter
        ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(prefabRoot == entity ? ImVec4(0.35f, 0.65f, 1.0f, 1.0f) : ImVec4(0.6f, 0.78f, 1.0f, 1.0f)));
    else if (tinted)
        ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(registry.Has<Light>(entity) ? ImVec4(1.0f, 0.85f, 0.4f, 1.0f)
                                                                        : ImVec4(0.65f, 0.85f, 1.0f, 1.0f)));
    const char* icon = registry.Has<Light>(entity)            ? Ui::Icon::Light
                       : registry.Has<CameraComponent>(entity) ? Ui::Icon::Camera
                       : registry.Has<Terrain>(entity)        ? Ui::Icon::Terrain
                       : registry.Has<ParticleSystem>(entity) ? Ui::Icon::Particles
                       : registry.Has<AudioSource>(entity)    ? Ui::Icon::Sound
                       : prefabRoot == entity                 ? Ui::Icon::Prefab
                       : registry.Has<MeshRenderer>(entity)   ? Ui::Icon::Model
                                                              : Ui::Icon::Entity;
    const bool open = ImGui::TreeNodeEx(EntityId(entity), flags, "%s  %s", icon, name.empty() ? "(unnamed)" : name.c_str());
    if (tinted)
        ImGui::PopStyleColor();

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
        SelectFromClick(entity, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift);

    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(kEntityPayload, &entity, sizeof(entity));
        ImGui::Text("%s", name.c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kEntityPayload)) {
            m_ReparentChild   = *static_cast<const Entity*>(payload->Data);
            m_ReparentTo      = entity;
            m_ReparentPending = true;
        }
        ImGui::EndDragDropTarget();
    }

    if (ImGui::BeginPopupContextItem()) {
        if (!IsSelected(entity))
            Select(entity);
        const bool editable = !streamed; // streamed levels are read-only: edited in their own file
        if (ImGui::MenuItem("Create child", nullptr, false, editable))
            Select(CreateEntity("Entity", entity));
        if (ImGui::MenuItem("Create point light", nullptr, false, editable))
            Select(CreateLight(LightType::Point, entity));
        if (ImGui::MenuItem("Create spot light", nullptr, false, editable))
            Select(CreateLight(LightType::Spot, entity));
        ImGui::Separator();
        if (ImGui::MenuItem("Focus", Keys::Label(Keys::Command::Focus)))
            FocusSelected();
        if (ImGui::MenuItem("Duplicate", Keys::Label(Keys::Command::Duplicate), false, editable))
            m_PendingDuplicate = true;
        if (ImGui::MenuItem("Delete", Keys::Label(Keys::Command::Delete), false, editable))
            m_PendingDelete = m_Selection; // after the tree was drawn
        if (streamed && ImGui::MenuItem("Open level"))
            RequestSceneChange([this, file = PathFromUtf8(StreamedLevelOf(entity))] { OpenScene(file); });
        ImGui::Separator();
        if (ImGui::MenuItem(prefabRoot == entity ? "Create prefab variant..." : "Create prefab...", nullptr, false,
                            editable && m_PlayState == PlayState::Edit)) {
            m_PrefabTarget  = entity;
            m_DialogPurpose = DialogPurpose::CreatePrefab;
            std::error_code ec;
            const std::filesystem::path dir = ContentRoot() / "Prefabs";
            std::filesystem::create_directories(dir, ec);
            m_FileDialog->Open("Create prefab", FileDialog::Mode::Save, dir, {std::string(kPrefabExtension)},
                               name + std::string(kPrefabExtension));
        }
        if (prefabRoot != NullEntity) {
            const bool edit = editable && m_PlayState == PlayState::Edit;
            if (prefabRoot != entity && ImGui::MenuItem("Select prefab root"))
                Select(prefabRoot);
            const std::vector<PrefabLevel> levels = PrefabLevels(m_Ctx.scene, entity);
            if (levels.size() <= 1) {
                if (ImGui::MenuItem("Apply to prefab", nullptr, false, edit))
                    m_PendingPrefabOp = PendingPrefabOp{PrefabOp::Apply, UuidOf(entity), {}};
            } else if (ImGui::BeginMenu("Apply to", edit)) {
                DrawPrefabApplyLevels(entity, levels);
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem(prefabRoot == entity ? "Revert instance" : "Revert entity", nullptr, false, edit))
                m_PendingPrefabOp = PendingPrefabOp{PrefabOp::Revert, UuidOf(entity), {}};
            if (ImGui::MenuItem("Unlink prefab", nullptr, false, edit))
                m_PendingPrefabOp = PendingPrefabOp{PrefabOp::Unlink, UuidOf(entity), {}};
        }
        ImGui::EndPopup();
    }

    if (open) {
        for (Entity child : children)
            if (registry.Valid(child))
                DrawHierarchyNode(child);
        ImGui::TreePop();
    }
}

// ---------------------------------------------------------------------------------------------
// Inspector
// ---------------------------------------------------------------------------------------------

void Editor::DrawInspector()
{
    if (!ImGui::Begin("Inspector", &m_ShowInspector)) {
        ImGui::End();
        return;
    }
    Registry& registry = m_Ctx.scene.GetRegistry();
    const Entity e     = Selected();
    if (e == NullEntity) {
        if (m_InspectorEdit) // the edited entity was deselected mid-edit
            PushStateChange("Edit properties", std::exchange(m_InspectorEdit, std::nullopt).value());
        ImGui::TextDisabled("Nothing selected");
        ImGui::End();
        return;
    }
    if (const std::string level = StreamedLevelOf(e); !level.empty()) { // read-only: edited in its own file
        if (m_InspectorEdit)
            PushStateChange("Edit properties", std::exchange(m_InspectorEdit, std::nullopt).value());
        ImGui::TextUnformatted(registry.Get<Name>(e).value.c_str());
        ImGui::TextDisabled("Part of the streamed level");
        ImGui::TextWrapped("%s", LevelStreamer::DisplayPath(PathFromUtf8(level)).c_str());
        ImGui::TextDisabled("Streamed levels are read-only here and not saved with this scene.");
        if (ImGui::Button("Open level"))
            RequestSceneChange([this, file = PathFromUtf8(level)] { OpenScene(file); });
        ImGui::End();
        return;
    }
    // Undo: the state before any widget of this frame touched it (see the end of this function).
    std::string    frameState = SnapshotEntityStateWithoutTiles(m_Ctx.scene, e);
    const TileGrid frameTiles = registry.Has<TileMap>(e) ? registry.Get<TileMap>(e).tiles : TileGrid{};

    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##name", &registry.Get<Name>(e).value);
    if (m_Selection.size() > 1)
        ImGui::TextDisabled("%zu selected - edits apply to all (values of the last one shown)", m_Selection.size());
    if (PrefabInstanceRoot(m_Ctx.scene, e) != NullEntity)
        DrawPrefabHeader(e);

    if (Ui::Section("Transform") && BeginProperties("transform")) {
        // Edited as a copy: writing back only on change keeps the entity (and its shadow caches) clean.
        const Transform original = m_Ctx.scene.GetTransform(e);
        Transform       t        = original;

        Vec3Row("Position", &t.position, 0.01f, 0.0f);

        // Refresh the Euler angles only when the rotation was changed elsewhere (gizmo, other entity).
        if (m_EulerEntity != e || m_EulerSource != t.rotation) {
            m_EulerEntity  = e;
            m_EulerDegrees = glm::degrees(glm::eulerAngles(t.rotation)) + glm::vec3(0.0f); // no "-0.0"
        }
        if (Vec3Row("Rotation", &m_EulerDegrees, 0.2f, 0.0f, "%.1f\xC2\xB0"))
            t.rotation = glm::normalize(glm::quat(glm::radians(m_EulerDegrees)));
        m_EulerSource = t.rotation;

        Vec3Row("Scale", &t.scale, 0.01f, 1.0f);
        if (t != original)
            m_Ctx.scene.SetTransform(e, t);

        if (Ui::MoreRow("Transform")) {
            const glm::vec3 world = registry.Get<WorldTransform>(e).matrix[3];
            PropertyRow("World pos");
            ImGui::TextDisabled("%.3f  %.3f  %.3f", world.x, world.y, world.z);
            ImGui::PopID();
            PropertyRow("Entity");
            ImGui::TextDisabled("%u (gen %u)", EntityIndex(e), EntityGeneration(e));
            ImGui::PopID();
            PropertyRow("UUID");
            ImGui::TextDisabled("%016llx", static_cast<unsigned long long>(registry.Get<Uuid>(e).value));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (MeshRenderer* mesh = registry.TryGet<MeshRenderer>(e);
        mesh && Ui::Section("Mesh Renderer") &&
        BeginProperties("mesh")) {
        if (const Model* model = m_Ctx.assets.Get(mesh->model)) {
            PropertyRow("Asset");
            ImGui::TextUnformatted(model->name.c_str());
            ImGui::PopID();
            if (mesh->meshIndex < model->meshes.size()) {
                const Mesh& m = model->meshes[mesh->meshIndex];
                PropertyRow("Mesh");
                ImGui::Text("%u: %s", mesh->meshIndex, m.name.empty() ? "(unnamed)" : m.name.c_str());
                ImGui::PopID();
                // Morph targets: a slider each (the component is added on the first change).
                for (std::uint32_t t = 0; t < m.morph.TargetCount(); ++t) {
                    const MorphWeights* current = registry.TryGet<MorphWeights>(e);
                    float value = current && t < current->weights.size() ? current->weights[t] : m.morph.defaultWeights[t];
                    PropertyRow(m.morph.targetNames[t].c_str());
                    if (ImGui::SliderFloat("##morph", &value, 0.0f, 1.0f)) {
                        if (!registry.Has<MorphWeights>(e))
                            registry.Emplace<MorphWeights>(e, MorphWeights{.weights = m.morph.defaultWeights});
                        std::vector<float>& weights = registry.Get<MorphWeights>(e).weights;
                        if (weights.size() < m.morph.TargetCount())
                            weights.resize(m.morph.TargetCount(), 0.0f);
                        weights[t] = value;
                    }
                    ImGui::PopID();
                }
            }
        }
        if (const AssetState state = m_Ctx.assets.State(mesh->model); Ui::MoreRow("Mesh Renderer") || state != AssetState::Ready) {
            PropertyRow("Model");
            ImGui::TextColored(Ui::Readable(StateColor(state)), "#%u  %s", mesh->model.index, ToString(state));
            ImGui::PopID();
            if (const Model* model = m_Ctx.assets.Get(mesh->model); model && mesh->meshIndex < model->meshes.size()) {
                const Mesh&   m         = model->meshes[mesh->meshIndex];
                std::uint64_t triangles = 0;
                for (const Submesh& s : m.submeshes)
                    triangles += s.indexCount / 3;
                PropertyRow("Submeshes");
                ImGui::Text("%zu  (%llu tris)", m.submeshes.size(), static_cast<unsigned long long>(triangles));
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
        DrawMaterialSlots(e);
        if (ImGui::Button("Remove component"))
            registry.Remove<MeshRenderer>(e);
    }

    if (ModelInstance* instance = registry.TryGet<ModelInstance>(e);
        instance && registry.Has<Animator>(e) && Ui::Section("Animator")) {
        Animator& animator = registry.Get<Animator>(e);
        if (const Model* model = m_Ctx.assets.Get(instance->model); model && !model->animations.empty()) {
            const std::string& current = model->animations[std::min<std::size_t>(animator.clipIndex, model->animations.size() - 1)].name;
            if (ImGui::BeginCombo("Clip", current.empty() ? "(unnamed)" : current.c_str())) {
                for (std::size_t i = 0; i < model->animations.size(); ++i) {
                    const AnimationClip& clip = model->animations[i];
                    const std::string label = clip.name.empty() ? "Clip " + std::to_string(i) : clip.name;
                    const bool selected = animator.clipIndex == i;
                    if (ImGui::Selectable(label.c_str(), selected)) {
                        animator.clipIndex = static_cast<std::uint32_t>(i);
                        animator.timeSeconds = 0.0f;
                        animator.playing = true;
                    }
                    if (selected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            const AnimationClip& clip = model->animations[std::min<std::size_t>(animator.clipIndex, model->animations.size() - 1)];
            ImGui::Checkbox("Playing", &animator.playing);
            ImGui::SameLine();
            ImGui::Checkbox("Loop", &animator.looping);
            ImGui::DragFloat("Speed", &animator.speed, 0.01f, 0.0f, 5.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SliderFloat("Time", &animator.timeSeconds, 0.0f, std::max(clip.duration, 0.001f), "%.3f s");
            ImGui::SeparatorText("Blend");
            const bool blendValid = animator.blendClipIndex < model->animations.size();
            const char* blendPreview = blendValid ? model->animations[animator.blendClipIndex].name.c_str() : "(none)";
            if (ImGui::BeginCombo("Second clip", blendPreview)) {
                if (ImGui::Selectable("(none)", !blendValid)) {
                    animator.blendClipIndex = ~std::uint32_t{0};
                    animator.blendWeight = 0.0f;
                    animator.sampledBlendClip = ~std::uint32_t{0};
                }
                for (std::size_t i = 0; i < model->animations.size(); ++i) {
                    const AnimationClip& candidate = model->animations[i];
                    const std::string label = candidate.name.empty() ? "Clip " + std::to_string(i) : candidate.name;
                    const bool selected = animator.blendClipIndex == i;
                    if (ImGui::Selectable(label.c_str(), selected)) {
                        animator.blendClipIndex = static_cast<std::uint32_t>(i);
                        animator.sampledBlendClip = ~std::uint32_t{0};
                        animator.blendTimeSeconds = 0.0f;
                    }
                    if (selected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::SliderFloat("Blend weight", &animator.blendWeight, 0.0f, 1.0f, "%.2f");
            ImGui::Checkbox("Apply root motion", &animator.applyRootMotion);
            if (!model->nodes.empty()) {
                animator.rootMotionNode = std::min<std::uint32_t>(animator.rootMotionNode,
                    static_cast<std::uint32_t>(model->nodes.size() - 1));
                const ModelNode& rootNode = model->nodes[animator.rootMotionNode];
                if (ImGui::BeginCombo("Root node", rootNode.name.empty() ? "(unnamed)" : rootNode.name.c_str())) {
                    for (std::size_t i = 0; i < model->nodes.size(); ++i) {
                        const ModelNode& candidate = model->nodes[i];
                        const std::string label = candidate.name.empty() ? "Node " + std::to_string(i) : candidate.name;
                        const bool selected = animator.rootMotionNode == i;
                        if (ImGui::Selectable(label.c_str(), selected))
                            animator.rootMotionNode = static_cast<std::uint32_t>(i);
                        if (selected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
            }
            if (ImGui::Button("Restart")) {
                animator.timeSeconds = 0.0f;
                animator.playing = true;
            }
        } else {
            ImGui::TextDisabled("Animation data is not ready");
        }
    }

    if (UiCanvas* canvas = registry.TryGet<UiCanvas>(e);
        canvas && Ui::Section("UI Canvas") && BeginProperties("ui-canvas")) {
        PropertyRow("Design size");
        ImGui::DragFloat2("##v", &canvas->designSize.x, 1.0f, 1.0f, 16384.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopID();
        PropertyRow("Sort order");
        ImGui::DragInt("##v", &canvas->sortOrder, 1.0f, -100000, 100000);
        ImGui::PopID();
        CheckboxRow("Scale with viewport", &canvas->scaleWithViewport);
        CheckboxRow("Visible", &canvas->visible);
        ImGui::EndTable();
        if (ImGui::Button("Remove canvas"))
            registry.Remove<UiCanvas>(e);
    }

    if (UiWidget* widget = registry.TryGet<UiWidget>(e);
        widget && Ui::Section("UI Widget") && BeginProperties("ui-widget")) {
        static constexpr const char* kUiWidgetNames[] = {"Text", "Image", "Panel", "Button", "Checkbox", "Slider", "Progress bar"};
        ComboRow("Type", &widget->type, kUiWidgetNames);
        const auto vec2Row = [](const char* label, glm::vec2& value, float speed, float minimum, float maximum) {
            PropertyRow(label);
            ImGui::DragFloat2("##v", &value.x, speed, minimum, maximum, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::PopID();
        };
        vec2Row("Anchor min", widget->anchorMin, 0.005f, 0.0f, 1.0f);
        vec2Row("Anchor max", widget->anchorMax, 0.005f, 0.0f, 1.0f);
        vec2Row("Offset min", widget->offsetMin, 1.0f, -16384.0f, 16384.0f);
        vec2Row("Offset max", widget->offsetMax, 1.0f, -16384.0f, 16384.0f);
        vec2Row("Pivot", widget->pivot, 0.005f, 0.0f, 1.0f);
        PropertyRow("Color");
        ImGui::ColorEdit4("##color", &widget->color.x, ImGuiColorEditFlags_NoInputs);
        ImGui::PopID();
        if (widget->type == UiWidgetType::Panel || widget->type == UiWidgetType::Button ||
            widget->type == UiWidgetType::Checkbox || widget->type == UiWidgetType::Slider ||
            widget->type == UiWidgetType::ProgressBar || widget->type == UiWidgetType::Image) {
            PropertyRow("Background");
            ImGui::ColorEdit4("##background", &widget->background.x, ImGuiColorEditFlags_NoInputs);
            ImGui::PopID();
        }
        if (widget->type != UiWidgetType::Image) {
            PropertyRow("Text");
            ImGui::InputText("##text", &widget->text);
            ImGui::PopID();
        } else {
            PropertyRow("Image path");
            ImGui::InputText("##image", &widget->image);
            ImGui::PopID();
        }
        DragFloatRow("Font size", &widget->fontSize, 0.5f, 4.0f, 256.0f);
        if (widget->type == UiWidgetType::Checkbox)
            CheckboxRow("Checked", &widget->checked);
        if (widget->type == UiWidgetType::Slider || widget->type == UiWidgetType::ProgressBar) {
            DragFloatRow("Minimum", &widget->minimum, 0.01f, -1e6f, 1e6f);
            DragFloatRow("Maximum", &widget->maximum, 0.01f, -1e6f, 1e6f);
            widget->maximum = std::max(widget->maximum, widget->minimum + 0.001f);
            DragFloatRow("Value", &widget->value, 0.01f, widget->minimum, widget->maximum);
        }
        CheckboxRow("Visible", &widget->visible);
        CheckboxRow("Enabled", &widget->enabled);
        CheckboxRow("Interactable", &widget->interactable);
        ImGui::EndTable();
        if (ImGui::Button("Remove UI widget"))
            registry.Remove<UiWidget>(e);
    }

    if (Light* light = registry.TryGet<Light>(e);
        light && Ui::Section("Light") && BeginProperties("light")) {
        PropertyRow("Type");
        int type = static_cast<int>(light->type);
        if (ImGui::Combo("##v", &type, "Point\0Spot\0"))
            light->type = static_cast<LightType>(type);
        ImGui::PopID();
        PropertyRow("Color");
        ImGui::ColorEdit3("##v", &light->color.x, ImGuiColorEditFlags_Float);
        ImGui::PopID();
        PropertyRow("Intensity");
        ImGui::DragFloat("##v", &light->intensity, 0.01f, 0.0f, 1e6f, "%.4g cd",
                         ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopID();
        PropertyRow("Range");
        char rangeFormat[48];
        std::snprintf(rangeFormat, sizeof(rangeFormat), light->range > 0.0f ? "%%.3f" : "auto (%.3f)",
                      EffectiveRange(*light));
        ImGui::DragFloat("##v", &light->range, 0.01f, 0.0f, 1e5f, rangeFormat, ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("0 = derived from the intensity (illuminance cutoff %.3f)", kLightCutoffIlluminance);
        ImGui::PopID();
        CheckboxRow("Cast shadows", &light->castShadows);
        if (light->type == LightType::Spot) {
            PropertyRow("Outer cone");
            ImGui::SliderAngle("##v", &light->outerConeAngle, 1.0f, 90.0f);
            ImGui::PopID();
            PropertyRow("Inner cone");
            ImGui::SliderAngle("##v", &light->innerConeAngle, 0.0f, glm::degrees(light->outerConeAngle));
            ImGui::PopID();
            light->innerConeAngle = std::min(light->innerConeAngle, light->outerConeAngle);
        }
        if (Ui::MoreRow("Light")) {
            DragFloatRow("Source radius", &light->sourceRadius, 0.005f, 0.0f, 10.0f, "%.3f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Size of the emitter: > 0 gives contact-hardening soft shadows (PCSS)");
        }
        ImGui::EndTable();
        if (ImGui::Button("Remove light"))
            registry.Remove<Light>(e);
    }

    if (RigidBody* body = registry.TryGet<RigidBody>(e);
        body && Ui::Section("Rigid Body") && BeginProperties("body")) {
        ComboRow("Type", &body->type, kBodyTypeNames);
        if (body->type == BodyType::Dynamic) {
            DragFloatRow("Mass", &body->mass, 0.05f, 0.001f, 1e6f, "%.3f kg");
            DragFloatRow("Gravity factor", &body->gravityFactor, 0.01f, -10.0f, 10.0f);
        }
        const bool more = Ui::MoreRow("Rigid Body");
        if (more && body->type == BodyType::Dynamic) {
            DragFloatRow("Linear damping", &body->linearDamping, 0.005f, 0.0f, 10.0f);
            DragFloatRow("Angular damping", &body->angularDamping, 0.005f, 0.0f, 10.0f);
            CheckboxRow("Allow sleeping", &body->allowSleeping);
            CheckboxRow("Continuous (CCD)", &body->continuous);
            CheckboxRow("Stay in the plane (2D side)", &body->keepInPlane);
        }
        if (more && m_Ctx.physics) {
            PropertyRow("State");
            const BodyActivity activity = m_Ctx.physics->Activity(e);
            ImGui::TextDisabled("%s", kActivityNames[static_cast<std::size_t>(activity)]);
            ImGui::PopID();
            if (activity == BodyActivity::Active || activity == BodyActivity::Sleeping) {
                const glm::vec3 v = m_Ctx.physics->LinearVelocity(e);
                PropertyRow("Velocity");
                ImGui::TextDisabled("%.2f  %.2f  %.2f", v.x, v.y, v.z);
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
        if (!registry.Has<Collider>(e))
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.6f, 0.3f, 1.0f)), "Needs a Collider");
        if (ImGui::Button("Remove rigid body"))
            registry.Remove<RigidBody>(e);
    }

    if (Collider* collider = registry.TryGet<Collider>(e);
        collider && Ui::Section("Collider") && BeginProperties("collider")) {
        ComboRow("Shape", &collider->shape, kColliderShapeNames);
        switch (collider->shape) {
        case ColliderShape::Box: Vec3Row("Half extents", &collider->halfExtents, 0.005f, 0.5f); break;
        case ColliderShape::Sphere: DragFloatRow("Radius", &collider->radius, 0.005f, 0.001f, 1e4f); break;
        case ColliderShape::Capsule:
            DragFloatRow("Radius", &collider->radius, 0.005f, 0.001f, 1e4f);
            DragFloatRow("Half height", &collider->halfHeight, 0.005f, 0.0f, 1e4f);
            break;
        case ColliderShape::Mesh:
            PropertyRow("Triangles");
            ImGui::TextDisabled(registry.Has<MeshRenderer>(e) ? "from the Mesh Renderer" : "needs a Mesh Renderer");
            ImGui::PopID();
            break;
        }
        if (collider->shape != ColliderShape::Mesh) {
            Vec3Row("Center", &collider->center, 0.005f, 0.0f);
            RotationRow("Rotation", &collider->rotation);
        }
        // Physics material: replaces friction / restitution, names the surface.
        const auto materialRow = [&](const char* label, std::string& path, std::optional<std::string> slot) {
            PropertyRow(label);
            const std::string shown = path.empty() ? std::string("(none)") : PathToUtf8(PathFromUtf8(path).filename());
            ImGui::SetNextItemWidth(Ui::Px(-56.0f));
            ImGui::InputText("##material", const_cast<char*>(shown.c_str()), shown.size() + 1, ImGuiInputTextFlags_ReadOnly);
            if (ImGui::IsItemHovered() && !path.empty())
                ImGui::SetTooltip("%s", path.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("...")) {
                m_MaterialTarget = e;
                m_MaterialSlot   = slot;
                m_DialogPurpose  = DialogPurpose::AssignPhysicsMaterial;
                m_FileDialog->Open("Choose physics material", FileDialog::Mode::Open,
                                   path.empty() ? ContentRoot() : PathFromUtf8(path).parent_path(),
                                   {std::string(kPhysicsMaterialExtension)});
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
                path.clear();
            ImGui::PopID();
        };
        materialRow("Material", collider->material, std::nullopt);
        if (collider->material.empty()) {
            DragFloatRow("Friction", &collider->friction, 0.005f, 0.0f, 10.0f);
            DragFloatRow("Restitution", &collider->restitution, 0.005f, 0.0f, 1.0f);
        }
        if (collider->shape == ColliderShape::Mesh) // per glTF material of the mesh
            if (const auto* renderer = registry.TryGet<MeshRenderer>(e))
                if (const Model* model = m_Ctx.assets.Get(renderer->model)) {
                    std::vector<std::string> names;
                    if (renderer->meshIndex < model->meshes.size())
                        for (const Submesh& sm : model->meshes[renderer->meshIndex].submeshes)
                            if (sm.material < model->previewMaterials.size() &&
                                std::ranges::find(names, model->previewMaterials[sm.material].name) == names.end())
                                names.push_back(model->previewMaterials[sm.material].name);
                    for (const std::string& name : names) {
                        std::string path = collider->meshMaterials.contains(name) ? collider->meshMaterials.at(name) : std::string();
                        const std::string before = path;
                        ImGui::PushID(name.c_str());
                        materialRow(("  " + (name.empty() ? std::string("(unnamed)") : name)).c_str(), path, name);
                        ImGui::PopID();
                        if (path != before) {
                            if (path.empty())
                                collider->meshMaterials.erase(name);
                            else
                                collider->meshMaterials[name] = path;
                        }
                    }
                }
        CheckboxRow("Trigger", &collider->trigger);
        std::uint32_t layer = collider->layer;
        if (Ui::MoreRow("Collider") && SliderUintRow("Layer", &layer, 0, kPhysicsLayers - 1))
            collider->layer = static_cast<std::uint8_t>(layer);
        ImGui::EndTable();
        if (collider->shape == ColliderShape::Mesh && registry.Has<RigidBody>(e) &&
            registry.Get<RigidBody>(e).type == BodyType::Dynamic)
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.6f, 0.3f, 1.0f)), "Mesh colliders are static or kinematic");
        const std::optional<std::pair<glm::vec3, glm::vec3>> bounds = MeshBounds(e);
        if (bounds && collider->shape != ColliderShape::Mesh) {
            if (ImGui::Button("Fit to mesh")) {
                const Collider fitted = FitCollider(collider->shape, bounds->first, bounds->second);
                collider->halfExtents = fitted.halfExtents;
                collider->radius      = fitted.radius;
                collider->halfHeight  = fitted.halfHeight;
                collider->center      = fitted.center;
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Remove collider"))
            registry.Remove<Collider>(e);
    }

    if (CharacterController* character = registry.TryGet<CharacterController>(e);
        character && Ui::Section("Character Controller") &&
        BeginProperties("character")) {
        DragFloatRow("Radius", &character->radius, 0.005f, 0.01f, 10.0f);
        DragFloatRow("Height", &character->height, 0.005f, 0.05f, 20.0f);
        PropertyRow("Max slope");
        ImGui::SliderAngle("##v", &character->maxSlope, 0.0f, 89.0f);
        ImGui::PopID();
        DragFloatRow("Jump speed", &character->jumpSpeed, 0.05f, 0.0f, 100.0f, "%.2f m/s");
        const bool more = Ui::MoreRow("Character Controller");
        if (more) {
            DragFloatRow("Step height", &character->stepHeight, 0.005f, 0.0f, 5.0f);
            ComboRow("Rotation", &character->rotation, kCharacterRotationNames);
            if (character->rotation != CharacterRotation::None)
                DragFloatRow("Turn speed", &character->turnSpeed, 1.0f, 0.0f, 10000.0f, "%.0f deg/s");
            DragFloatRow("Crouch height", &character->crouchHeight, 0.005f, 0.05f, character->height);
            DragFloatRow("Mass", &character->mass, 0.5f, 0.001f, 1e5f, "%.1f kg");
            DragFloatRow("Push strength", &character->pushStrength, 1.0f, 0.0f, 1e6f, "%.0f N");
            CheckboxRow("Slide on steep slopes", &character->slideOnSteepSlopes);
            CheckboxRow("Moving platforms", &character->movingPlatforms);
            CheckboxRow("Stay in the plane (2D side)", &character->keepInPlane);
        }
        if (more && m_Ctx.physics) {
            if (const std::optional<CharacterState> state = m_Ctx.physics->GetCharacterState(e)) {
                static constexpr const char* kGround[] = {"on ground", "on steep ground", "not supported", "in air"};
                PropertyRow("State");
                ImGui::TextDisabled("%s%s, v %.2f m/s", kGround[static_cast<int>(state->ground)], state->crouching ? ", crouching" : "",
                                    glm::length(state->velocity));
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
        if (ImGui::Button("Remove character controller"))
            registry.Remove<CharacterController>(e);
    }

    if (PlayerController* player = registry.TryGet<PlayerController>(e);
        player && Ui::Section("Player Controller") && BeginProperties("player")) {
        DragFloatRow("Walk speed", &player->walkSpeed, 0.05f, 0.0f, 100.0f, "%.2f m/s");
        DragFloatRow("Sprint speed", &player->sprintSpeed, 0.05f, 0.0f, 100.0f, "%.2f m/s");
        static constexpr const char* kViews[] = {"3D", "From the side", "From above", "Isometric"};
        int                          view     = static_cast<int>(player->view);
        PropertyRow("View");
        if (ImGui::Combo("##v", &view, kViews, 4))
            player->view = static_cast<PlayerView>(view);
        ImGui::PopID();
        const bool fixed = player->view != PlayerView::ThreeD;
        if (fixed) {
            DragFloatRow("Visible height", &player->viewHeight, 0.05f, 0.1f, 10000.0f, "%.1f m");
            bool perspective = !player->parallel;
            if (CheckboxRow("Perspective (2.5D)", &perspective))
                player->parallel = !perspective;
            DragFloatRow("Camera follows in", &player->followTime, 0.005f, 0.0f, 10.0f, player->followTime > 0.0f ? "%.2f s" : "at once");
        } else {
            DragFloatRow("Eye height", &player->eyeHeight, 0.01f, 0.0f, 20.0f, "%.2f m");
            DragFloatRow("Camera distance", &player->cameraDistance, 0.05f, 0.0f, 100.0f,
                         player->cameraDistance > 0.0f ? "%.2f m" : "first person");
            DragFloatRow("Mouse sensitivity", &player->mouseSensitivity, 0.002f, 0.0f, 10.0f, "%.3f deg/px");
        }
        if (!fixed || !player->parallel) {
            PropertyRow("Field of view");
            ImGui::SliderAngle("##v", &player->fovY, 20.0f, 120.0f);
            ImGui::PopID();
        }
        DragFloatRow("Attack takes", &player->attackDamage, 0.5f, 0.0f, 1e6f, player->attackDamage > 0.0f ? "%.0f health" : "no attack");
        if (player->attackDamage > 0.0f)
            DragFloatRow("Attack reach", &player->attackReach, 0.01f, 0.0f, 100.0f, "%.2f m");
        if (registry.Has<Health>(e))
            CheckboxRow("Show health", &player->showHealth);
        ImGui::EndTable();
        if (!registry.Has<CharacterController>(e))
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.75f, 0.35f, 1.0f)), "Needs a Character Controller on the same entity.");
        else
            ImGui::TextDisabled(player->view == PlayerView::Side ? "A / D, Space or W, Shift, S (crouch) or gamepad."
                                : fixed                          ? "WASD, Space, Shift, C (crouch) or gamepad."
                                                                 : "WASD, mouse, Space, Shift, C (crouch) or gamepad.");
        if (ImGui::Button("Remove player controller"))
            registry.Remove<PlayerController>(e);
    }

    if (Joint* joint = registry.TryGet<Joint>(e);
        joint && Ui::Section("Joint") && BeginProperties("joint")) {
        // Bodies by UUID: B = connected body (none: the world), A = this entity unless set.
        const auto bodyRow = [&](const char* label, std::uint64_t& uuid, const char* none) {
            PropertyRow(label);
            const Entity      target  = uuid ? m_Ctx.scene.FindByUuid(uuid) : NullEntity;
            const std::string preview = !uuid ? std::string(none) : target != NullEntity ? registry.Get<Name>(target).value : "(missing)";
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##body", preview.c_str(), ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable(none, uuid == 0))
                    uuid = 0;
                int shown = 0;
                registry.ViewOf<RigidBody>().Each([&](Entity other, RigidBody&) {
                    if (other == e || ++shown > 2000)
                        return;
                    const std::uint64_t id = UuidOf(other);
                    ImGui::PushID(static_cast<int>(EntityIndex(other)));
                    if (ImGui::Selectable(registry.Get<Name>(other).value.c_str(), id == uuid))
                        uuid = id;
                    ImGui::PopID();
                });
                ImGui::EndCombo();
            }
            ImGui::PopID();
        };
        ComboRow("Type", &joint->type, kJointTypeNames);
        bodyRow("Connected body", joint->connectedBody, "(world)");
        bodyRow("Body", joint->ownerBody, "(this entity)");
        Vec3Row("Anchor", &joint->anchor, 0.005f, 0.0f);
        RotationRow("Anchor rotation", &joint->anchorRotation);
        const auto motorRows = [&](bool angular) {
            ComboRow("Motor", &joint->motor.mode, kJointMotorNames);
            if (joint->motor.mode == JointMotorMode::Off)
                return;
            if (angular) {
                float degrees = glm::degrees(joint->motor.target);
                if (DragFloatRow(joint->motor.mode == JointMotorMode::Velocity ? "Target speed" : "Target angle", &degrees, 0.5f,
                                 -100000.0f, 100000.0f, joint->motor.mode == JointMotorMode::Velocity ? "%.1f deg/s" : "%.1f deg"))
                    joint->motor.target = glm::radians(degrees);
            } else {
                DragFloatRow(joint->motor.mode == JointMotorMode::Velocity ? "Target speed" : "Target position", &joint->motor.target,
                             0.005f, -1e5f, 1e5f, joint->motor.mode == JointMotorMode::Velocity ? "%.3f m/s" : "%.3f m");
            }
            DragFloatRow("Max force", &joint->motor.maxForce, 1.0f, 0.0f, 1e8f, angular ? "%.0f N*m" : "%.0f N");
            if (joint->motor.mode == JointMotorMode::Position) {
                DragFloatRow("Frequency", &joint->motor.frequency, 0.05f, 0.01f, 100.0f, "%.2f Hz");
                DragFloatRow("Damping", &joint->motor.damping, 0.01f, 0.0f, 10.0f);
            }
        };
        const auto softLimitRows = [&] {
            DragFloatRow("Limit spring", &joint->limitSpring, 0.05f, 0.0f, 100.0f, "%.2f Hz");
            if (joint->limitSpring > 0.0f)
                DragFloatRow("Limit damping", &joint->limitDamping, 0.01f, 0.0f, 10.0f);
        };
        switch (joint->type) {
        case JointType::Hinge:
            CheckboxRow("Limits", &joint->limits);
            if (joint->limits) {
                AngleRow("Min angle", &joint->minLimit, -180.0f, 0.0f);
                AngleRow("Max angle", &joint->maxLimit, 0.0f, 180.0f);
                softLimitRows();
            }
            DragFloatRow("Friction", &joint->friction, 0.05f, 0.0f, 1e6f, "%.2f N*m");
            motorRows(true);
            break;
        case JointType::Slider:
            CheckboxRow("Limits", &joint->limits);
            if (joint->limits) {
                DragFloatRow("Min position", &joint->minLimit, 0.005f, -1e4f, 0.0f, "%.3f m");
                DragFloatRow("Max position", &joint->maxLimit, 0.005f, 0.0f, 1e4f, "%.3f m");
                softLimitRows();
            }
            DragFloatRow("Friction", &joint->friction, 0.05f, 0.0f, 1e6f, "%.2f N");
            motorRows(false);
            break;
        case JointType::Distance:
            CheckboxRow("Limits", &joint->limits);
            if (joint->limits) {
                DragFloatRow("Min distance", &joint->minLimit, 0.005f, 0.0f, 1e4f, "%.3f m");
                DragFloatRow("Max distance", &joint->maxLimit, 0.005f, 0.0f, 1e4f, "%.3f m");
            } else {
                PropertyRow("Distance");
                ImGui::TextDisabled("kept as when created");
                ImGui::PopID();
            }
            softLimitRows();
            break;
        case JointType::Cone: AngleRow("Cone angle", &joint->coneAngle, 0.0f, 180.0f); break;
        case JointType::SwingTwist:
            AngleRow("Swing (normal)", &joint->coneAngle, 0.0f, 180.0f);
            AngleRow("Swing (plane)", &joint->planeAngle, 0.0f, 180.0f);
            AngleRow("Min twist", &joint->minLimit, -180.0f, 0.0f);
            AngleRow("Max twist", &joint->maxLimit, 0.0f, 180.0f);
            DragFloatRow("Friction", &joint->friction, 0.05f, 0.0f, 1e6f, "%.2f N*m");
            motorRows(true);
            break;
        case JointType::SixDof:
            for (std::size_t i = 0; i < 6; ++i) {
                ImGui::PushID(static_cast<int>(i));
                ComboRow(kSixDofAxisLabels[i], &joint->axes[i], kJointAxisNames);
                if (joint->axes[i] == JointAxisMode::Limited) {
                    if (i < 3) {
                        DragFloatRow("  min", &joint->axisMin[i], 0.005f, -1e4f, 1e4f, "%.3f m");
                        DragFloatRow("  max", &joint->axisMax[i], 0.005f, -1e4f, 1e4f, "%.3f m");
                    } else {
                        AngleRow("  min", &joint->axisMin[i], -180.0f, 0.0f);
                        AngleRow("  max", &joint->axisMax[i], 0.0f, 180.0f);
                    }
                }
                ImGui::PopID();
            }
            softLimitRows();
            DragFloatRow("Friction", &joint->friction, 0.05f, 0.0f, 1e6f);
            break;
        case JointType::Fixed:
        case JointType::Ball: break;
        }
        DragFloatRow("Break force", &joint->breakForce, 10.0f, 0.0f, 1e9f, joint->breakForce > 0.0f ? "%.0f N" : "unbreakable");
        DragFloatRow("Break torque", &joint->breakTorque, 10.0f, 0.0f, 1e9f, joint->breakTorque > 0.0f ? "%.0f N*m" : "unbreakable");
        CheckboxRow("Collide connected", &joint->collideConnected);
        CheckboxRow("Enabled", &joint->enabled);
        if (m_Ctx.physics) {
            const JointState state = m_Ctx.physics->GetJointState(e);
            PropertyRow("State");
            if (!state.active)
                ImGui::TextDisabled(joint->enabled ? "waiting for its bodies" : "disabled");
            else if (joint->type == JointType::Hinge)
                ImGui::TextDisabled("%.1f deg, %.0f N", glm::degrees(state.angle), glm::length(state.force));
            else if (joint->type == JointType::Slider || joint->type == JointType::Distance)
                ImGui::TextDisabled("%.3f m, %.0f N", state.position, glm::length(state.force));
            else
                ImGui::TextDisabled("%.0f N, %.0f N*m", glm::length(state.force), glm::length(state.torque));
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (!registry.Has<RigidBody>(e) && joint->ownerBody == 0)
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.6f, 0.3f, 1.0f)), "Needs a Rigid Body (or a Body set above)");
        if (ImGui::Button("Remove joint"))
            registry.Remove<Joint>(e);
    }

    if (Ragdoll* ragdoll = registry.TryGet<Ragdoll>(e);
        ragdoll && Ui::Section("Ragdoll") && BeginProperties("ragdoll")) {
        CheckboxRow("Simulate", &ragdoll->simulate);
        DragFloatRow("Mass", &ragdoll->mass, 0.5f, 0.01f, 1e5f, "%.1f kg");
        PropertyRow("Bones");
        ImGui::TextDisabled("%zu", RagdollBones(m_Ctx.scene, e).size());
        ImGui::PopID();
        ImGui::EndTable();
        ImGui::TextDisabled("Simulating: the bones fall, the animation pauses.");
        if (const auto* instance = registry.TryGet<ModelInstance>(e))
            if (const Model* model = m_Ctx.assets.Get(instance->model); model && ImGui::Button("Rebuild"))
                CreateRagdoll(m_Ctx.scene, e, *model, {.mass = ragdoll->mass});
        ImGui::SameLine();
        if (ImGui::Button("Remove ragdoll"))
            RemoveRagdoll(m_Ctx.scene, e);
    }

    if (CameraComponent* cam = registry.TryGet<CameraComponent>(e);
        cam && Ui::Section("Camera") && BeginProperties("camera component")) {
        CheckboxRow("Without perspective (2D)", &cam->parallel);
        if (cam->parallel) {
            DragFloatRow("Visible height", &cam->viewHeight, 0.05f, 0.01f, 100000.0f, "%.2f m");
        } else {
            PropertyRow("Field of view");
            ImGui::SliderAngle("##v", &cam->fovY, 10.0f, 150.0f);
            ImGui::PopID();
        }
        CheckboxRow("Primary", &cam->primary);
        if (Ui::MoreRow("Camera"))
            DragFloatRow("Near plane", &cam->nearPlane, 0.001f, 0.001f, 10.0f);
        ImGui::EndTable();
        ImGui::TextDisabled("The player renders through the first primary camera.");
        if (ImGui::Button("Remove camera"))
            registry.Remove<CameraComponent>(e);
    }

    if (ScriptComponent* script = registry.TryGet<ScriptComponent>(e);
        script && Ui::Section("Script (Blueprint)")) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##graph", "path/to/script.ugraph", &script->graph);
        std::error_code             ec;
        const std::filesystem::path dir = !script->graph.empty() ? std::filesystem::path(script->graph).parent_path()
                                          : !m_ScenePath.empty() ? m_ScenePath.parent_path()
                                                                 : std::filesystem::current_path(ec);
        if (ImGui::Button("Edit") && !script->graph.empty()) {
            if (m_Graphs->Open(script->graph)) {
                m_ShowBlueprint = true;
                m_Graphs->Focus();
            } else {
                m_Status = "Cannot open script (see log)";
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) {
            m_ScriptTarget  = e;
            m_DialogPurpose = DialogPurpose::AssignScript;
            m_FileDialog->Open("Choose script", FileDialog::Mode::Open, dir, {".ugraph"});
        }
        ImGui::SameLine();
        if (ImGui::Button("New...")) {
            m_ScriptTarget  = e;
            m_DialogPurpose = DialogPurpose::NewScript;
            m_FileDialog->Open("New script", FileDialog::Mode::Save, dir, {".ugraph"}, registry.Get<Name>(e).value + ".ugraph");
        }
        if (m_Ctx.scripts && m_Ctx.scripts->Running() && !script->graph.empty())
            if (const ScriptDebugInfo* info = m_Ctx.scripts->Debug(script->graph)) {
                const auto errors = std::ranges::count_if(info->diagnostics, [](const ScriptDiagnostic& d) { return d.error; });
                if (errors)
                    ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.4f, 0.4f, 1.0f)), "%d error(s) - see the Blueprint window", static_cast<int>(errors));
                else
                    ImGui::TextColored(Ui::Readable(ImVec4(0.4f, 1.0f, 0.4f, 1.0f)), "Running");
            }
        DrawScriptVariables(*script);
        if (ImGui::Button("Remove script"))
            registry.Remove<ScriptComponent>(e);
    }

    if (Tags* tags = registry.TryGet<Tags>(e); tags && Ui::Section("Tags")) {
        std::optional<std::size_t> remove;
        for (std::size_t i = 0; i < tags->values.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (i && ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize(tags->values[i].c_str()).x + 40.0f)
                ImGui::SameLine();
            if (ImGui::SmallButton((tags->values[i] + "  x").c_str()))
                remove = i;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Remove tag");
            ImGui::PopID();
        }
        if (remove)
            tags->values.erase(tags->values.begin() + static_cast<std::ptrdiff_t>(*remove));
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputTextWithHint("##newtag", "add a tag (Enter)", &m_NewTag, ImGuiInputTextFlags_EnterReturnsTrue)) {
            if (!m_NewTag.empty() && !tags->Has(m_NewTag))
                tags->values.push_back(m_NewTag);
            m_NewTag.clear();
            ImGui::SetKeyboardFocusHere(-1);
        }
        if (ImGui::Button("Remove tags"))
            registry.Remove<Tags>(e);
    }

    if (AudioSource* audio = registry.TryGet<AudioSource>(e);
        audio && Ui::Section("Audio Source")) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##sound", "path/to/sound.wav", &audio->sound);
        const std::filesystem::path dir = !audio->sound.empty() ? PathFromUtf8(audio->sound).parent_path()
                                                                : ContentRoot();
        if (ImGui::Button("Browse...##sound")) {
            m_SoundTarget   = e;
            m_DialogPurpose = DialogPurpose::AssignSound;
            m_FileDialog->Open("Choose sound or cue", FileDialog::Mode::Open, dir, {".wav", ".ogg", ".mp3", ".flac", ".ucue"});
        }
        if (m_Ctx.audio) {
            ImGui::SameLine();
            if (m_Ctx.audio->Previewing()) {
                if (ImGui::Button("Stop preview"))
                    m_Ctx.audio->StopPreview();
            } else if (ImGui::Button("Preview") && !audio->sound.empty()) {
                m_Ctx.audio->Preview(audio->sound);
            }
        }
        if (BeginProperties("audio")) {
            BusComboRow("Bus", &audio->bus);
            DragFloatRow("Volume", &audio->volume, 0.01f, 0.0f, 4.0f);
            DragFloatRow("Pitch", &audio->pitch, 0.01f, 0.01f, 16.0f);
            CheckboxRow("Loop", &audio->loop);
            CheckboxRow("Play on start", &audio->playOnStart);
            CheckboxRow("3D (spatial)", &audio->spatial);
            if (audio->spatial) {
                ComboRow("Attenuation", &audio->attenuation, kAttenuationNames);
                DragFloatRow("Min distance", &audio->minDistance, 0.01f, 0.01f, 1e4f);
                DragFloatRow("Max distance", &audio->maxDistance, 0.1f, audio->minDistance, 1e5f);
                CheckboxRow("Occlusion", &audio->occlusion);
            }
            if (Ui::MoreRow("Audio Source")) {
                CheckboxRow("Stream", &audio->stream);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Always stream from the file (music); longer than %.0f s streams anyway",
                                      kSoundStreamThresholdSeconds);
                DragFloatRow("Fade in", &audio->fadeIn, 0.01f, 0.0f, 60.0f, "%.2f s");
                if (audio->spatial) {
                    DragFloatRow("Rolloff", &audio->rolloff, 0.01f, 0.0f, 10.0f);
                    DragFloatRow("Doppler", &audio->doppler, 0.01f, 0.0f, 10.0f);
                }
                if (IsSoundCueFile(PathFromUtf8(audio->sound))) {
                    PropertyRow("Priority");
                    ImGui::TextDisabled("from the cue");
                    ImGui::PopID();
                } else {
                    std::uint32_t priority = audio->priority;
                    if (SliderUintRow("Priority", &priority, 0, 255))
                        audio->priority = static_cast<std::uint8_t>(priority);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("When voices run out, lower priorities make room first");
                }
                if (m_Ctx.audio && m_Ctx.audio->Running()) {
                    PropertyRow("State");
                    ImGui::Text("%s, occlusion %.2f", m_Ctx.audio->IsPlaying(e) ? "playing" : "stopped", m_Ctx.audio->Occlusion(e));
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
        if (m_Ctx.audio && m_Ctx.audio->Running()) {
            if (ImGui::Button("Play"))
                m_Ctx.audio->Play(e);
            ImGui::SameLine();
            if (ImGui::Button("Stop"))
                m_Ctx.audio->Stop(e, 0.1f);
            ImGui::SameLine();
        }
        if (ImGui::Button("Remove audio source"))
            registry.Remove<AudioSource>(e);
    }

    if (ParticleSystem* particles = registry.TryGet<ParticleSystem>(e);
        particles && Ui::Section("Particle System")) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##effect", "path/to/effect.uparticle", &particles->effect);
        if (ImGui::Button("Browse...##effect")) {
            m_EffectTarget  = e;
            m_DialogPurpose = DialogPurpose::AssignEffect;
            m_FileDialog->Open("Choose particle effect", FileDialog::Mode::Open,
                               particles->effect.empty() ? ContentRoot() : PathFromUtf8(particles->effect).parent_path(),
                               {std::string(kParticleEffectExtension)});
        }
        if (!particles->effect.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Edit##effect"))
                OpenAsset(PathFromUtf8(particles->effect));
        }
        if (BeginProperties("particles")) {
            CheckboxRow("Auto play", &particles->autoPlay);
            DragFloatRow("Speed", &particles->speed, 0.01f, 0.0f, 10.0f, "%.2fx");
            DragFloatRow("Spawn scale", &particles->spawnScale, 0.01f, 0.0f, 100.0f);
            DragFloatRow("Size scale", &particles->sizeScale, 0.01f, 0.0f, 100.0f);
            PropertyRow("Tint");
            ImGui::ColorEdit4("##tint", &particles->tint.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
            ImGui::PopID();
            const bool more = Ui::MoreRow("Particle System");
            if (more) {
                DragFloatRow("Velocity scale", &particles->velocityScale, 0.01f, 0.0f, 100.0f);
                DragFloatRow("Lifetime scale", &particles->lifetimeScale, 0.01f, 0.0f, 100.0f);
                std::uint32_t seed = particles->seed;
                if (SliderUintRow("Seed (0 = random)", &seed, 0, 100000))
                    particles->seed = seed;
            }
            if (more && m_Ctx.particles) {
                PropertyRow("State");
                ImGui::Text("%s, %u particles", m_Ctx.particles->IsActive(e) ? "active" : "stopped", m_Ctx.particles->ParticleCount(e));
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (m_Ctx.particles) {
            if (ImGui::Button("Restart"))
                m_Ctx.particles->Play(e);
            ImGui::SameLine();
            if (ImGui::Button("Stop##particles"))
                m_Ctx.particles->Stop(e);
            ImGui::SameLine();
        }
        if (ImGui::Button("Remove particle system"))
            registry.Remove<ParticleSystem>(e);
    }

    if (Decal* decal = registry.TryGet<Decal>(e); decal && Ui::Section("Decal")) {
        // Texture paths: typed, or dropped from the content browser (absolute in memory).
        const auto isImage = [](const std::filesystem::path& file) {
            std::string ext = PathToUtf8(file.extension());
            std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".ktx2";
        };
        const auto texture = [&](const char* label, std::string& path) {
            PropertyRow(label);
            ImGui::InputTextWithHint("##v", "(none)", &path);
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("UNGINE_CONTENT")) {
                    const std::filesystem::path file = PathFromUtf8(static_cast<const char*>(payload->Data));
                    if (isImage(file))
                        path = PathToUtf8(file.lexically_normal());
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::PopID();
        };
        if (BeginProperties("decal")) {
            Vec3Row("Half extents", &decal->halfExtents, 0.005f, 0.5f);
            texture("Albedo", decal->albedo);
            texture("Normal", decal->normal);
            texture("Mask (G rough, B metal)", decal->mask);
            texture("Emissive", decal->emissive);
            PropertyRow("Color");
            ImGui::ColorEdit4("##v", &decal->color.x, ImGuiColorEditFlags_Float);
            ImGui::PopID();
            PropertyRow("Emissive color");
            ImGui::ColorEdit3("##v", &decal->emissiveColor.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
            ImGui::PopID();
            SliderFloatRow("Roughness", &decal->roughness, 0.0f, 1.0f, "%.2f");
            SliderFloatRow("Metallic", &decal->metallic, 0.0f, 1.0f, "%.2f");
            if (Ui::MoreRow("Decal")) {
                SliderFloatRow("Material opacity", &decal->materialOpacity, 0.0f, 1.0f, "%.2f");
                SliderFloatRow("Normal strength", &decal->normalStrength, 0.0f, 4.0f, "%.2f");
                SliderFloatRow("Angle fade", &decal->angleFade, 0.0f, 89.0f, "%.0f\xC2\xB0");
                SliderFloatRow("Edge fade", &decal->edgeFade, 0.0f, 1.0f, "%.2f");
                PropertyRow("Sort order");
                ImGui::InputInt("##v", &decal->sortOrder);
                ImGui::PopID();
                DragFloatRow("Lifetime (0 = forever)", &decal->lifetime, 0.1f, 0.0f, 100000.0f, "%.1f s");
                DragFloatRow("Fade out", &decal->fadeOut, 0.05f, 0.0f, 100.0f, "%.2f s");
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Projects along -Z of the entity onto opaque surfaces inside the box.");
        if (ImGui::Button("Remove decal"))
            registry.Remove<Decal>(e);
    }

    if (FogVolume* fog = registry.TryGet<FogVolume>(e); fog && Ui::Section("Fog Volume")) {
        if (BeginProperties("fogvolume")) {
            Vec3Row("Half extents", &fog->halfExtents, 0.01f, 5.0f);
            SliderFloatRow("Density", &fog->density, 0.0f, 10.0f, "%.3f /m", ImGuiSliderFlags_Logarithmic);
            PropertyRow("Albedo");
            ImGui::ColorEdit3("##v", &fog->albedo.x, ImGuiColorEditFlags_Float);
            ImGui::PopID();
            PropertyRow("Emissive");
            ImGui::ColorEdit3("##v", &fog->emissive.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
            ImGui::PopID();
            DragFloatRow("Edge fade", &fog->edgeFade, 0.01f, 0.0f, 1000.0f, "%.2f");
            ImGui::EndTable();
        }
        if (!m_Ctx.sceneRenderer.fog.enabled || !m_Ctx.sceneRenderer.fog.volumetric)
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.8f, 0.3f, 1.0f)), "Needs fog + volumetric enabled (Renderer panel)");
        if (ImGui::Button("Remove fog volume"))
            registry.Remove<FogVolume>(e);
    }

    if (AnimationController* controller = registry.TryGet<AnimationController>(e);
        controller && Ui::Section("Animation Controller")) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##animgraph", "path/to/graph.uanim", &controller->graph);
        if (ImGui::Button("Browse...##animgraph")) {
            m_AnimGraphTarget = e;
            m_DialogPurpose   = DialogPurpose::AssignAnimGraph;
            m_FileDialog->Open("Choose animation graph", FileDialog::Mode::Open,
                               controller->graph.empty() ? ContentRoot() : PathFromUtf8(controller->graph).parent_path(), {".uanim"});
        }
        if (!controller->graph.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Edit##animgraph"))
                OpenAsset(PathFromUtf8(controller->graph));
        }
        if (!registry.Has<ModelInstance>(e))
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.8f, 0.3f, 1.0f)), "Needs a model instance root (the entity a model was placed as)");
        if (BeginProperties("animcontroller")) {
            CheckboxRow("Enabled", &controller->enabled);
            DragFloatRow("Speed", &controller->speed, 0.01f, 0.0f, 10.0f, "%.2fx");
            CheckboxRow("Apply root motion", &controller->applyRootMotion);
            CheckboxRow("IK", &controller->ik);
            ImGui::EndTable();
        }
        // While playing: the running state machine; parameters can be changed live.
        if (m_Ctx.animation && m_PlayState != PlayState::Edit) {
            if (const auto info = m_Ctx.animation->Inspect(e)) {
                for (std::size_t i = 0; i < info->layers.size(); ++i) {
                    const AnimLayerStatus& l = info->layers[i];
                    ImGui::Text("Layer %zu: %s  %.2f%s%s", i, l.state.c_str(), l.normalizedTime,
                                l.transition >= 0.0f ? "  <- " : "", l.transition >= 0.0f ? l.fromState.c_str() : "");
                }
                for (const auto& [parameter, value] : info->parameters) {
                    float v = value;
                    ImGui::PushID(parameter.name.c_str());
                    if (parameter.type == AnimParamType::Trigger) {
                        if (ImGui::SmallButton(parameter.name.c_str()))
                            m_Ctx.animation->SetTrigger(e, parameter.name);
                    } else if (parameter.type == AnimParamType::Bool) {
                        bool b = v != 0.0f;
                        if (ImGui::Checkbox(parameter.name.c_str(), &b))
                            m_Ctx.animation->SetBool(e, parameter.name, b);
                    } else if (ImGui::DragFloat(parameter.name.c_str(), &v, 0.02f))
                        m_Ctx.animation->SetFloat(e, parameter.name, v);
                    ImGui::PopID();
                }
                // IK goals: the viewport gizmo drags a goal's target (runtime only).
                if (const auto graph = m_Ctx.animation->Graph(controller->graph); graph && !graph->ik.empty()) {
                    ImGui::TextDisabled("IK targets (gizmo):");
                    for (const AnimIk& goal : graph->ik) {
                        ImGui::PushID(goal.name.c_str());
                        const bool active = m_GizmoTarget == GizmoTarget::IkGoal && m_IkGizmoGoal == goal.name;
                        if (ImGui::SmallButton(active ? "Done" : "Drag"))
                            SetGizmoTarget(active ? GizmoTarget::Transform : GizmoTarget::IkGoal, goal.name);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Release")) {
                            m_Ctx.animation->ClearIkTarget(e, goal.name);
                            if (active)
                                SetGizmoTarget(GizmoTarget::Transform);
                        }
                        ImGui::SameLine();
                        ImGui::TextUnformatted(goal.name.c_str());
                        ImGui::PopID();
                    }
                }
            } else
                ImGui::TextDisabled("Not running (model loading, graph missing or broken)");
        }
        if (ImGui::Button("Remove animation controller"))
            registry.Remove<AnimationController>(e);
    }

    if (registry.Has<AudioListener>(e) && Ui::Section("Audio Listener")) {
        ImGui::TextDisabled("The scene is heard from here (else from the primary camera).");
        if (ImGui::Button("Remove listener"))
            registry.Remove<AudioListener>(e);
    }

    if (ReverbZone* zone = registry.TryGet<ReverbZone>(e);
        zone && Ui::Section("Reverb Zone") && BeginProperties("reverb")) {
        Vec3Row("Half extents", &zone->halfExtents, 0.01f, 5.0f);
        zone->halfExtents = glm::max(zone->halfExtents, glm::vec3(0.0f));
        DragFloatRow("Blend distance", &zone->blendDistance, 0.01f, 0.0f, 100.0f);
        ReverbRows(&zone->reverb);
        ImGui::EndTable();
        ImGui::TextDisabled("World-bus sounds get this room while the listener is inside.");
        if (ImGui::Button("Remove reverb zone"))
            registry.Remove<ReverbZone>(e);
    }

    if (LevelStreamingVolume* volume = registry.TryGet<LevelStreamingVolume>(e);
        volume && Ui::Section("Level Streaming Volume")) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##level", "path/to/level.scene.json", &volume->level);
        if (ImGui::Button("Browse...##level")) {
            m_LevelTarget   = e;
            m_DialogPurpose = DialogPurpose::AssignLevel;
            m_FileDialog->Open("Choose level", FileDialog::Mode::Open,
                               !volume->level.empty() ? PathFromUtf8(volume->level).parent_path() : ContentRoot(), {".json"});
        }
        if (m_Ctx.streaming && !volume->level.empty()) {
            ImGui::SameLine();
            const LevelState state = m_Ctx.streaming->State(PathFromUtf8(volume->level));
            if (state == LevelState::Unloaded || state == LevelState::Failed) {
                if (ImGui::Button("Preview"))
                    m_Ctx.streaming->Load(PathFromUtf8(volume->level));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Load the level additively (read-only, not saved)");
            } else if (ImGui::Button("Unload preview")) {
                m_Ctx.streaming->Unload(PathFromUtf8(volume->level));
            }
        }
        if (BeginProperties("streaming")) {
            Vec3Row("Half extents", &volume->halfExtents, 0.01f, 10.0f);
            volume->halfExtents = glm::max(volume->halfExtents, glm::vec3(0.0f));
            DragFloatRow("Load margin", &volume->loadMargin, 0.05f, 0.0f, 1e4f);
            DragFloatRow("Unload margin", &volume->unloadMargin, 0.05f, 0.0f, 1e4f);
            if (m_Ctx.streaming && !volume->level.empty()) {
                PropertyRow("State");
                ImGui::TextUnformatted(LevelStateName(m_Ctx.streaming->State(PathFromUtf8(volume->level))));
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Loads the level while a streaming source (else the camera) is inside.");
        if (ImGui::Button("Remove streaming volume"))
            registry.Remove<LevelStreamingVolume>(e);
    }

    if (registry.Has<StreamingSource>(e) && Ui::Section("Streaming Source")) {
        ImGui::TextDisabled("Streaming volumes load around this entity (else around the camera).");
        if (ImGui::Button("Remove streaming source"))
            registry.Remove<StreamingSource>(e);
    }

    DrawNavigationInspector(e);
    DrawAiInspector(e);
    DrawSpriteInspector(e);
    DrawTileMapInspector(e);
    DrawTerrainInspector(e);

    ImGui::Separator();
    if (ImGui::Button("Add component"))
        ImGui::OpenPopup("add component");
    if (ImGui::BeginPopup("add component")) {
        if (ImGui::MenuItem("Point Light", nullptr, false, !registry.Has<Light>(e)))
            registry.Emplace<Light>(e, Light{.type = LightType::Point});
        if (ImGui::MenuItem("Spot Light", nullptr, false, !registry.Has<Light>(e)))
            registry.Emplace<Light>(e, Light{.type = LightType::Spot});
        ImGui::Separator();
        // Physics: a body with a collider fitted to the mesh (box), or just one of them.
        const auto fitted = [&](ColliderShape shape) {
            const auto bounds = MeshBounds(e);
            return bounds ? FitCollider(shape, bounds->first, bounds->second) : Collider{.shape = shape};
        };
        // Also turns a static body (a new cube, sphere, ...) into one that falls and rolls.
        const RigidBody* body     = registry.TryGet<RigidBody>(e);
        const Collider*  shape    = registry.TryGet<Collider>(e);
        const bool       anchored = body && body->type == BodyType::Static;
        if (ImGui::MenuItem("Dynamic body", nullptr, false, anchored || (!body && !shape))) {
            const bool keepShape = shape && shape->shape != ColliderShape::Mesh; // dynamic bodies cannot use a mesh
            registry.EmplaceOrReplace<RigidBody>(e, RigidBody{});
            if (!keepShape)
                registry.EmplaceOrReplace<Collider>(e, fitted(ColliderShape::Box));
        }
        if (ImGui::MenuItem("Static body (mesh)", nullptr, false,
                            !registry.Has<RigidBody>(e) && !registry.Has<Collider>(e) && registry.Has<MeshRenderer>(e))) {
            registry.Emplace<RigidBody>(e, RigidBody{.type = BodyType::Static});
            registry.Emplace<Collider>(e, Collider{.shape = ColliderShape::Mesh});
        }
        if (ImGui::MenuItem("Rigid Body", nullptr, false, !registry.Has<RigidBody>(e)))
            registry.Emplace<RigidBody>(e);
        if (ImGui::BeginMenu("Collider", !registry.Has<Collider>(e))) {
            for (std::size_t i = 0; i < std::size(kColliderShapeNames); ++i)
                if (ImGui::MenuItem(kColliderShapeNames[i]))
                    registry.Emplace<Collider>(e, fitted(static_cast<ColliderShape>(i)));
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Character Controller", nullptr, false, !registry.Has<CharacterController>(e)))
            registry.Emplace<CharacterController>(e);
        if (ImGui::MenuItem("Player Controller", nullptr, false, !registry.Has<PlayerController>(e))) {
            registry.Emplace<PlayerController>(e);
            if (!registry.Has<CharacterController>(e))
                registry.Emplace<CharacterController>(e);
        }
        if (ImGui::MenuItem("Joint", nullptr, false, !registry.Has<Joint>(e)))
            registry.Emplace<Joint>(e);
        {
            const auto*  instance = registry.TryGet<ModelInstance>(e);
            const Model* model    = instance ? m_Ctx.assets.Get(instance->model) : nullptr;
            if (ImGui::MenuItem("Ragdoll (from skeleton)", nullptr, false, model && !model->skins.empty() && !registry.Has<Ragdoll>(e)))
                CreateRagdoll(m_Ctx.scene, e, *model);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Script (Blueprint)", nullptr, false, !registry.Has<ScriptComponent>(e)))
            registry.Emplace<ScriptComponent>(e);
        if (ImGui::MenuItem("Camera", nullptr, false, !registry.Has<CameraComponent>(e)))
            registry.Emplace<CameraComponent>(e);
        if (ImGui::MenuItem("UI Canvas", nullptr, false, !registry.Has<UiCanvas>(e)))
            registry.Emplace<UiCanvas>(e);
        if (ImGui::BeginMenu("UI Widget", !registry.Has<UiWidget>(e))) {
            if (ImGui::MenuItem("Text"))
                registry.Emplace<UiWidget>(e, UiWidget{.type = UiWidgetType::Text});
            if (ImGui::MenuItem("Image"))
                registry.Emplace<UiWidget>(e, UiWidget{.type = UiWidgetType::Image});
            if (ImGui::MenuItem("Panel"))
                registry.Emplace<UiWidget>(e, UiWidget{.type = UiWidgetType::Panel});
            if (ImGui::MenuItem("Button"))
                registry.Emplace<UiWidget>(e, UiWidget{.type = UiWidgetType::Button});
            if (ImGui::MenuItem("Checkbox"))
                registry.Emplace<UiWidget>(e, UiWidget{.type = UiWidgetType::Checkbox});
            if (ImGui::MenuItem("Slider"))
                registry.Emplace<UiWidget>(e, UiWidget{.type = UiWidgetType::Slider});
            if (ImGui::MenuItem("Progress bar"))
                registry.Emplace<UiWidget>(e, UiWidget{.type = UiWidgetType::ProgressBar});
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Tags", nullptr, false, !registry.Has<Tags>(e)))
            registry.Emplace<Tags>(e);
        ImGui::Separator();
        if (ImGui::MenuItem("Audio Source", nullptr, false, !registry.Has<AudioSource>(e)))
            registry.Emplace<AudioSource>(e);
        if (ImGui::MenuItem("Audio Listener", nullptr, false, !registry.Has<AudioListener>(e)))
            registry.Emplace<AudioListener>(e);
        if (ImGui::MenuItem("Reverb Zone", nullptr, false, !registry.Has<ReverbZone>(e)))
            registry.Emplace<ReverbZone>(e);
        ImGui::Separator();
        if (ImGui::MenuItem("Particle System", nullptr, false, !registry.Has<ParticleSystem>(e)))
            registry.Emplace<ParticleSystem>(e);
        if (ImGui::MenuItem("Animation Controller", nullptr, false, !registry.Has<AnimationController>(e) && registry.Has<ModelInstance>(e)))
            registry.Emplace<AnimationController>(e);
        if (ImGui::MenuItem("Sprite", nullptr, false, !registry.Has<Sprite>(e)))
            registry.Emplace<Sprite>(e);
        if (ImGui::MenuItem("Sprite Animator", nullptr, false, !registry.Has<SpriteAnimator>(e) && registry.Has<Sprite>(e)))
            registry.Emplace<SpriteAnimator>(e, SpriteAnimator{.clips = {SpriteClip{}}});
        if (ImGui::MenuItem("Tile Map", nullptr, false, !registry.Has<TileMap>(e)))
            registry.Emplace<TileMap>(e);
        if (ImGui::MenuItem("Decal", nullptr, false, !registry.Has<Decal>(e)))
            registry.Emplace<Decal>(e);
        if (ImGui::MenuItem("Fog Volume", nullptr, false, !registry.Has<FogVolume>(e)))
            registry.Emplace<FogVolume>(e);
        if (ImGui::MenuItem("Terrain", nullptr, false, !registry.Has<Terrain>(e)))
            registry.Emplace<Terrain>(e);
        ImGui::Separator();
        if (ImGui::MenuItem("Level Streaming Volume", nullptr, false, !registry.Has<LevelStreamingVolume>(e)))
            registry.Emplace<LevelStreamingVolume>(e);
        if (ImGui::MenuItem("Streaming Source", nullptr, false, !registry.Has<StreamingSource>(e)))
            registry.Emplace<StreamingSource>(e);
        ImGui::Separator();
        if (ImGui::MenuItem("AI Controller", nullptr, false, !registry.Has<AiController>(e)))
            registry.Emplace<AiController>(e);
        if (ImGui::MenuItem("AI Target", nullptr, false, !registry.Has<AiTarget>(e)))
            registry.Emplace<AiTarget>(e);
        if (ImGui::MenuItem("Health", nullptr, false, !registry.Has<Health>(e)))
            registry.Emplace<Health>(e);
        if (ImGui::MenuItem("Nav Agent", nullptr, false, !registry.Has<NavAgent>(e)))
            registry.Emplace<NavAgent>(e);
        if (ImGui::MenuItem("Nav Mesh Bounds", nullptr, false, !registry.Has<NavMeshBounds>(e)))
            registry.Emplace<NavMeshBounds>(e);
        if (ImGui::MenuItem("Nav Area", nullptr, false, !registry.Has<NavArea>(e)))
            registry.Emplace<NavArea>(e);
        if (ImGui::MenuItem("Nav Link", nullptr, false, !registry.Has<NavLink>(e)))
            registry.Emplace<NavLink>(e);
        if (ImGui::MenuItem("Nav Obstacle", nullptr, false, !registry.Has<NavObstacle>(e)))
            registry.Emplace<NavObstacle>(e);
        ImGui::EndPopup();
    }

    // One undo step per edit: instant widgets (checkbox, combo, buttons) push right away, drags and
    // text fields when they are released. Detected by comparing the entity's state.
    // Multi-selection: the same change (changed fields, added / removed components) goes to the
    // other selected entities.
    const std::uint64_t    uuid    = registry.Get<Uuid>(e).value;
    const bool             editing = ImGui::IsAnyItemActive() && GImGui->ActiveIdWindow == ImGui::GetCurrentWindow();
    std::string            after   = SnapshotEntityStateWithoutTiles(m_Ctx.scene, e);
    const TileMap*         map     = registry.TryGet<TileMap>(e);
    const bool             changed = after != frameState || (map && map->tiles.Revision() != frameTiles.Revision());
    std::vector<StateEdit> others;
    if (changed) {
        if (!frameTiles.Empty())
            frameState = AddTilesToState(frameState, frameTiles);
        if (map)
            after = SnapshotEntityState(m_Ctx.scene, e);
        m_Ctx.scene.MarkChanged(e); // light / mesh edits: bounds and shadow caches
        for (Entity other : m_Selection) {
            if (other == e || IsStreamed(other)) // streamed levels are read-only
                continue;
            std::string before = SnapshotEntityState(m_Ctx.scene, other);
            if (ApplyEntityStateDiff(m_Ctx.scene, other, frameState, after))
                others.push_back({UuidOf(other), std::move(before)});
        }
    }
    const auto addOthers = [&](std::vector<StateEdit>& edit) { // first change of each entity only
        for (StateEdit& o : others)
            if (std::ranges::none_of(edit, [&](const StateEdit& x) { return x.uuid == o.uuid; }))
                edit.push_back(std::move(o));
    };
    if (m_InspectorEdit && m_InspectorEdit->front().uuid != uuid) // the primary changed mid-edit
        PushStateChange("Edit properties", std::exchange(m_InspectorEdit, std::nullopt).value());
    if (m_InspectorEdit) {
        addOthers(*m_InspectorEdit);
        if (!editing) // released: one step for the whole drag / typing session
            PushStateChange("Edit properties", std::exchange(m_InspectorEdit, std::nullopt).value());
    } else if (changed) {
        std::vector<StateEdit> edit{StateEdit{uuid, frameState}};
        addOthers(edit);
        if (editing)
            m_InspectorEdit = std::move(edit);
        else
            PushStateChange("Edit properties", std::move(edit));
    }
    ImGui::End();
}

std::optional<std::pair<glm::vec3, glm::vec3>> Editor::MeshBounds(Entity entity) const
{
    const MeshRenderer* mesh  = m_Ctx.scene.GetRegistry().TryGet<MeshRenderer>(entity);
    const Model*        model = mesh ? m_Ctx.assets.Get(mesh->model) : nullptr;
    if (!model || mesh->meshIndex >= model->meshes.size() || model->meshes[mesh->meshIndex].submeshes.empty())
        return std::nullopt;
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (const Submesh& sm : model->meshes[mesh->meshIndex].submeshes) {
        lo = glm::min(lo, sm.boundsMin);
        hi = glm::max(hi, sm.boundsMax);
    }
    return std::pair{lo, hi};
}

void Editor::DrawPrefabHeader(Entity entity)
{
    const Registry& registry = m_Ctx.scene.GetRegistry();
    const Entity    root     = PrefabInstanceRoot(m_Ctx.scene, entity);
    const auto&     instance = registry.Get<PrefabInstance>(root);
    const bool      edit     = m_PlayState == PlayState::Edit;
    const Ui::DarkArea dark; // a blue card
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.12f, 0.2f, 0.32f, 1.0f));
    ImGui::BeginChild("prefab", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);
    ImGui::TextColored(Ui::Readable(ImVec4(0.45f, 0.72f, 1.0f, 1.0f)), "Prefab %s", PathToUtf8(PathFromUtf8(instance.prefab).filename()).c_str());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", instance.prefab.c_str());
    if (const std::string base = PrefabBase(PathFromUtf8(instance.prefab)); !base.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("(variant of %s)", PathToUtf8(PathFromUtf8(base).filename()).c_str());
    }
    // Nested prefabs this entity comes from (outermost first).
    const std::vector<PrefabLevel> levels = PrefabLevels(m_Ctx.scene, entity);
    if (levels.size() > 1) {
        ImGui::TextDisabled("From:");
        for (std::size_t i = 0; i < levels.size(); ++i) {
            ImGui::SameLine();
            ImGui::TextUnformatted(i == 0 ? "" : ">");
            ImGui::SameLine();
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::SmallButton(PathToUtf8(PathFromUtf8(levels[i].file).filename()).c_str()) && levels[i].root != NullEntity)
                Select(levels[i].root);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\nClick: select this level's instance root", levels[i].file.c_str());
            ImGui::PopID();
        }
    }
    if (!instance.built && instance.unresolved)
        ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.5f, 0.4f, 1.0f)), "The prefab file is missing: the instance keeps its saved data");
    if (root != entity) {
        ImGui::SameLine();
        ImGui::TextDisabled("member of '%s'", registry.Get<Name>(root).value.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Select root"))
            Select(root);
    }
    // Overridden values of this entity (each can go back to the prefab's).
    const std::vector<std::string> keys = PrefabOverriddenKeys(m_Ctx.scene, &m_Ctx.assets, entity);
    if (!keys.empty()) {
        ImGui::TextDisabled("Overrides:");
        for (const std::string& key : keys) {
            ImGui::SameLine();
            ImGui::PushID(key.c_str());
            ImGui::BeginDisabled(!edit);
            if (ImGui::SmallButton((key + "  x").c_str()))
                m_PendingPrefabOp = PendingPrefabOp{PrefabOp::Revert, UuidOf(entity), key};
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Revert '%s' to the prefab", key.c_str());
            ImGui::PopID();
        }
    }
    if (levels.size() > 1) { // apply into one of the nested prefabs
        ImGui::BeginDisabled(!edit);
        if (ImGui::Button("Apply to..."))
            ImGui::OpenPopup("applyLevels");
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Writes this entity's nested instance into the chosen prefab; every instance depending on it updates");
        if (ImGui::BeginPopup("applyLevels")) {
            DrawPrefabApplyLevels(entity, levels);
            ImGui::EndPopup();
        }
        if (root == entity)
            ImGui::SameLine();
    }
    if (root == entity) {
        const std::size_t changes = PrefabOverrides(m_Ctx.scene, &m_Ctx.assets, root).size();
        ImGui::BeginDisabled(!edit);
        if (ImGui::Button("Apply to prefab"))
            m_PendingPrefabOp = PendingPrefabOp{PrefabOp::Apply, UuidOf(entity), {}};
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Writes this instance into the prefab file; the other instances update (their overrides stay)");
        ImGui::SameLine();
        if (ImGui::Button("Revert all"))
            m_PendingPrefabOp = PendingPrefabOp{PrefabOp::Revert, UuidOf(entity), {}};
        ImGui::SameLine();
        if (ImGui::Button("Unlink"))
            m_PendingPrefabOp = PendingPrefabOp{PrefabOp::Unlink, UuidOf(entity), {}};
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled(changes ? "%zu changed entit%s" : "matches the prefab", changes, changes == 1 ? "y" : "ies");
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void Editor::DrawPrefabApplyLevels(Entity entity, const std::vector<PrefabLevel>& levels)
{
    for (std::size_t i = 0; i < levels.size(); ++i) {
        const std::string name  = PathToUtf8(PathFromUtf8(levels[i].file).filename());
        const std::string label = i == 0 ? name + "  (the whole instance)" : name;
        if (ImGui::MenuItem(label.c_str(), nullptr, false, levels[i].root != NullEntity))
            m_PendingPrefabOp = PendingPrefabOp{PrefabOp::Apply, UuidOf(entity), {}, i};
        if (i > 0 && ImGui::IsItemHovered())
            ImGui::SetTooltip("Component values of the nested instance only (added / removed entities apply to %s)",
                              PathToUtf8(PathFromUtf8(levels[0].file).filename()).c_str());
    }
}

const ScriptGraph* Editor::GraphFor(const std::string& file)
{
    if (file.empty())
        return nullptr;
    if (const ScriptGraph* open = m_Graphs->Find(PathFromUtf8(file)))
        return open; // unsaved edits count
    std::error_code ec;
    const auto      mtime = std::filesystem::last_write_time(PathFromUtf8(file), ec);
    if (ec)
        return nullptr;
    auto it = m_GraphCache.find(file);
    if (it == m_GraphCache.end() || it->second.first != mtime) {
        try {
            ScriptGraph graph = LoadScriptGraph(PathFromUtf8(file));
            // Parent classes (open graphs stand in for their files): inherited variables count too.
            (void)ResolveScriptParent(graph, PathFromUtf8(file), [&](const std::filesystem::path& f) -> std::optional<ScriptGraph> {
                if (const ScriptGraph* open = m_Graphs->Find(f))
                    return *open;
                return std::nullopt;
            });
            m_GraphCache[file] = {mtime, std::move(graph)};
        } catch (const std::exception&) {
            m_GraphCache.erase(file);
            return nullptr;
        }
        it = m_GraphCache.find(file);
    }
    return &it->second.second;
}

void Editor::DrawScriptVariables(ScriptComponent& script)
{
    const ScriptGraph* graph = GraphFor(script.graph);
    if (!graph)
        return;
    // Own variables, then inherited ones with the nearest class default.
    std::vector<ScriptVariable> variables = graph->variables;
    for (const ScriptGraph* base = graph->inherited.get(); base; base = base->inherited.get())
        for (const ScriptVariable& v : base->variables) {
            if (std::ranges::any_of(variables, [&](const ScriptVariable& x) { return x.name == v.name; }))
                continue;
            ScriptVariable inherited = v;
            for (const ScriptGraph* cls = graph; cls != base; cls = cls->inherited.get())
                if (const auto d = cls->defaults.find(v.name); d != cls->defaults.end()) {
                    inherited.value = Convert(d->second, v.type);
                    break;
                }
            variables.push_back(std::move(inherited));
        }
    bool any = false;
    for (const ScriptVariable& v : variables)
        any |= v.exposed;
    if (!any) {
        ImGui::TextDisabled("No instance editable variables (tick the box next to a variable in the Blueprint)");
        return;
    }
    if (!BeginProperties("scriptvars"))
        return;
    std::optional<std::string> reset;
    for (const ScriptVariable& v : variables) {
        if (!v.exposed)
            continue;
        const auto overridden = script.variables.find(v.name);
        PropertyRow(v.name.c_str());
        if (overridden == script.variables.end())
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.6f); // the graph's default
        const float width = overridden != script.variables.end() ? -28.0f : -FLT_MIN;
        if (v.type == PinType::Entity) { // pick an entity of the scene (stored by UUID)
            const std::uint64_t current = overridden != script.variables.end() ? overridden->second.entityUuid : 0;
            const Entity        target  = current ? m_Ctx.scene.FindByUuid(current) : NullEntity;
            const std::string   preview = !current ? "(self / none)"
                                          : target != NullEntity ? m_Ctx.scene.GetRegistry().Get<Name>(target).value
                                                                 : "(missing)";
            ImGui::SetNextItemWidth(width);
            if (ImGui::BeginCombo("##entity", preview.c_str(), ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable("(self / none)", current == 0))
                    reset = v.name;
                int shown = 0;
                m_Ctx.scene.GetRegistry().ViewOf<Name>().Each([&](Entity other, Name& name) {
                    if (++shown > 2000)
                        return;
                    const std::uint64_t uuid = UuidOf(other);
                    ImGui::PushID(static_cast<int>(EntityIndex(other)));
                    if (ImGui::Selectable(name.value.c_str(), uuid == current))
                        script.variables[v.name] = ScriptVariableOverride{.value = NullEntity, .entityUuid = uuid};
                    ImGui::PopID();
                });
                ImGui::EndCombo();
            }
        } else {
            ScriptValue value = overridden != script.variables.end() ? Convert(overridden->second.value, v.type) : v.value;
            if (ScriptGraphEditor::EditValue("##value", value, v.type, width))
                script.variables[v.name] = ScriptVariableOverride{.value = std::move(value), .entityUuid = 0};
        }
        if (overridden == script.variables.end()) {
            ImGui::PopStyleVar();
        } else {
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
                reset = v.name;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Back to the graph's value");
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
    if (reset)
        script.variables.erase(*reset);
}

// ---------------------------------------------------------------------------------------------
// Renderer settings
// ---------------------------------------------------------------------------------------------

void Editor::DrawRendererSettings()
{
    if (!ImGui::Begin("Renderer", &m_ShowRenderer)) {
        ImGui::End();
        return;
    }
    SceneRenderer& sr = m_Ctx.sceneRenderer;

    if (Ui::Header("Lighting", ImGuiTreeNodeFlags_DefaultOpen) && BeginProperties("lighting")) {
        SkySettings& sky = sr.lighting.sky;
        // sunDirection is where the light travels; the UI edits where the sun is.
        const glm::vec3 toSun     = -glm::normalize(sky.sunDirection);
        float           elevation = std::asin(std::clamp(toSun.y, -1.0f, 1.0f));
        float           azimuth   = std::atan2(toSun.x, toSun.z);
        PropertyRow("Sun azimuth");
        bool sunChanged = ImGui::SliderAngle("##v", &azimuth, -180.0f, 180.0f);
        ImGui::PopID();
        PropertyRow("Sun elevation");
        sunChanged |= ImGui::SliderAngle("##v", &elevation, -10.0f, 89.0f); // zenith: azimuth undefined
        ImGui::PopID();
        if (sunChanged) {
            const glm::vec3 dir{std::cos(elevation) * std::sin(azimuth), std::sin(elevation),
                                std::cos(elevation) * std::cos(azimuth)};
            sky.sunDirection = -dir;
        }
        PropertyRow("Sun color");
        ImGui::ColorEdit3("##v", &sky.sunColor.x, ImGuiColorEditFlags_Float);
        ImGui::PopID();
        DragFloatRow("Sun intensity", &sky.sunIntensity, 0.02f, 0.0f, 100.0f);
        DragFloatRow("Sky intensity", &sky.skyIntensity, 0.01f, 0.0f, 20.0f);
        DragFloatRow("IBL intensity", &sr.lighting.iblIntensity, 0.01f, 0.0f, 10.0f);
        CheckboxRow("Plain background (2D)", &sr.lighting.plainBackground);
        if (sr.lighting.plainBackground) {
            PropertyRow("Background color");
            ImGui::ColorEdit3("##v", &sr.lighting.background.x, ImGuiColorEditFlags_Float);
            ImGui::PopID();
        }
        ImGui::EndTable();
        ImGui::TextDisabled("Sun/sky changes regenerate the IBL maps.");
    }

    // Not part of the scene: how this editor draws it (kept in the layout file, see Editor::Editor).
    if (Ui::Header("Performance (this editor)", ImGuiTreeNodeFlags_DefaultOpen) && BeginProperties("performance")) {
        bool changed = false;
        PropertyRow("Quality");
        if (ImGui::BeginCombo("##v", ToString(sr.quality))) {
            for (std::uint32_t i = 0; i < kGraphicsQualityCount; ++i) {
                const auto level = static_cast<GraphicsQuality>(i);
                if (ImGui::Selectable(ToString(level), level == sr.quality)) {
                    sr.quality = level;
                    changed    = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Low suits integrated GPUs. Lowers the settings below while drawing; the scene keeps them.");
        ImGui::PopID();
        static constexpr std::array<const char*, kGraphicsTopicCount> kTopics{"Shadows", "Ambient occlusion", "Reflections", "Light fog", "Smooth edges (TAA)", "Distant detail"};
        for (std::size_t i = 0; i < kGraphicsTopicCount; ++i) {
            const auto        topic = static_cast<GraphicsTopic>(i);
            const bool        onOff = !HasLevel(topic, DetailLevel::Low);
            const DetailLevel now   = sr.details[topic];
            const auto        text  = [&](DetailLevel level) -> const char* {
                switch (level) {
                case DetailLevel::Off: return "Off";
                case DetailLevel::Low: return "Low";
                case DetailLevel::Medium: return "Medium";
                case DetailLevel::High: return onOff ? "On" : "High";
                default: return "Auto";
                }
            };
            const auto label = [&](DetailLevel level) {
                return level == DetailLevel::Auto ? std::format("Auto ({})", text(LevelOf(topic, sr.quality))) : std::string(text(level));
            };
            PropertyRow(kTopics[i]);
            if (ImGui::BeginCombo("##v", label(now).c_str())) {
                for (const DetailLevel level : {DetailLevel::Auto, DetailLevel::Off, DetailLevel::Low, DetailLevel::Medium, DetailLevel::High})
                    if (HasLevel(topic, level) && ImGui::Selectable(label(level).c_str(), level == now)) {
                        sr.details[topic] = level;
                        changed           = true;
                    }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Auto follows the quality above. High is what the scene itself asks for.");
            ImGui::PopID();
        }
        DynamicResolutionSettings& d = sr.dynamicResolution;
        ImGui::BeginDisabled(!sr.taa.enabled || sr.details[GraphicsTopic::AntiAliasing] == DetailLevel::Off);
        changed |= CheckboxRow("Dynamic resolution", &d.enabled);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Draws the scene a little coarser while the GPU cannot keep the target frame rate (needs TAA).\n"
                              "On from the start for graphics built into the processor.");
        ImGui::BeginDisabled(!d.enabled);
        SliderFloatRow("Target FPS", &d.targetFps, 20.0f, 240.0f, "%.0f");
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        SliderFloatRow("Lowest scale", &d.minScale, 0.5f, 1.0f, "%.2f");
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        PropertyRow("This frame");
        ImGui::Text("%u x %u, %u sun cascades drawn", sr.Stats().renderWidth, sr.Stats().renderHeight, sr.Stats().cascadesDrawn);
        ImGui::PopID();
        ImGui::EndTable();
        if (changed)
            ImGui::MarkIniSettingsDirty();
    }

    if (Ui::Header("Post processing", ImGuiTreeNodeFlags_DefaultOpen) && BeginProperties("post")) {
        PostSettings& post = sr.post;
        EnumComboRow("Tonemapper", &post.tonemapper);
        CheckboxRow("Auto exposure", &post.autoExposure);
        SliderFloatRow(post.autoExposure ? "Compensation" : "Exposure", &post.exposure, 0.01f, 16.0f, "%.3f",
                       ImGuiSliderFlags_Logarithmic);
        if (post.autoExposure) {
            SliderFloatRow("Key", &post.exposureKey, 0.02f, 1.0f);
            SliderFloatRow("Adaptation", &post.adaptationSpeed, 0.1f, 10.0f, "%.2f /s");
            SliderFloatRow("Min log2 lum", &post.minLogLuminance, -16.0f, 0.0f, "%.1f");
            SliderFloatRow("Max log2 lum", &post.maxLogLuminance, 0.0f, 16.0f, "%.1f");
        }
        CheckboxRow("Bloom", &post.bloom);
        if (post.bloom) {
            SliderFloatRow("Bloom strength", &post.bloomStrength, 0.0f, 0.5f);
            SliderFloatRow("Bloom radius", &post.bloomRadius, 0.0005f, 0.02f, "%.4f");
        }
        EnumComboRow("Debug view", &post.debugView);
        ImGui::EndTable();
    }

    if (Ui::Header("Culling (GPU-driven)") && BeginProperties("culling")) {
        CullingSettings& c = m_Ctx.sceneRenderer.culling;
        CheckboxRow("GPU-driven", &c.gpuDriven);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Compute culling + indirect multi-draws (off: CPU BVH culling, one draw per submesh)");
        ImGui::BeginDisabled(!c.gpuDriven);
        CheckboxRow("Occlusion (Hi-Z)", &c.occlusion);
        CheckboxRow("Shadow occlusion", &c.shadowHiZ);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Skip casters hidden from the sun behind other casters (scenes with %u or more draws)",
                              c.shadowHiZMinDraws);
        CheckboxRow("Mesh clusters", &c.clusters);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Cull large meshes in clusters of up to 128 triangles (camera and sun shadows)");
        CheckboxRow("Freeze culling", &c.freeze);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Keep culling with the current camera and Hi-Z; move away to see what was culled");
        SliderUintRow("Hi-Z debug level", &c.hizDebugLevel, 0, 12);
        ImGui::EndDisabled();
        CheckboxRow("Mesh LODs", &c.lod);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Coarsest level whose simplification error stays below the pixel threshold (both paths, "
                              "shadows follow the camera)");
        ImGui::BeginDisabled(!c.lod);
        SliderFloatRow("LOD pixel error", &c.lodPixelError, 0.25f, 32.0f, "%.2f px", ImGuiSliderFlags_Logarithmic);
        ImGui::EndDisabled();
        PropertyRow("Force LOD");
        ImGui::SliderInt("##v", &c.forceLod, -1, static_cast<int>(kMaxLods) - 1, c.forceLod < 0 ? "auto" : "LOD %d",
                         ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopID();
        ImGui::EndTable();
    }

    if (Ui::Header("Lights (clustered)") && BeginProperties("lights")) {
        CheckboxRow("Enabled", &sr.lights.enabled);
        DragFloatRow("Cluster far", &sr.lights.clusterFar, 1.0f, 1.0f, 100000.0f, "%.0f");
        PropertyRow("Visible");
        ImGui::Text("%u / %u (max %u)", sr.Stats().lights, sr.Stats().lightsTotal, kMaxVisibleLights);
        ImGui::PopID();
        ImGui::EndTable();
        ImGui::TextDisabled("Grid %ux%ux%u, %u lights per cluster. Debug view: Light clusters.", kClusterGridX,
                            kClusterGridY, kClusterGridZ, kClusterMaxLights);
    }

    if (Ui::Header("Local light shadows") && BeginProperties("localShadows")) {
        LocalShadowSettings& s = sr.localShadows;
        CheckboxRow("Enabled", &s.enabled);
        const auto powerOfTwoCombo = [](const char* label, std::uint32_t* value, std::initializer_list<std::uint32_t> options) {
            PropertyRow(label);
            char current[16];
            std::snprintf(current, sizeof(current), "%u", *value);
            if (ImGui::BeginCombo("##v", current)) {
                for (std::uint32_t option : options) {
                    char text[16];
                    std::snprintf(text, sizeof(text), "%u", option);
                    if (ImGui::Selectable(text, option == *value))
                        *value = option;
                }
                ImGui::EndCombo();
            }
            ImGui::PopID();
        };
        powerOfTwoCombo("Atlas size", &s.atlasSize, {1024, 2048, 4096, 8192});
        SliderUintRow("Max lights", &s.maxLights, 0, 64);
        powerOfTwoCombo("Max tile", &s.maxTileSize, {128, 256, 512, 1024, 2048});
        powerOfTwoCombo("Min tile", &s.minTileSize, {32, 64, 128, 256});
        SliderFloatRow("Depth bias", &s.depthBias, 0.0f, 10.0f, "%.2f");
        SliderFloatRow("Slope bias", &s.slopeBias, 0.0f, 10.0f, "%.2f");
        SliderFloatRow("Normal bias", &s.normalBias, 0.0f, 5.0f, "%.2f");
        SliderFloatRow("Filter radius", &s.filterRadius, 0.0f, 5.0f, "%.2f");
        SliderFloatRow("Max softness", &s.maxSoftness, 0.0f, 32.0f, "%.1f");
        PropertyRow("This frame");
        ImGui::Text("%u lights, %u tiles, %u draws", sr.Stats().shadowedLights, sr.Stats().shadowTiles,
                    sr.Stats().localShadowDraws);
        ImGui::PopID();
        ImGui::EndTable();
        ImGui::TextDisabled("Point light = 6 tiles. Debug view: Shadow atlas.");
    }

    if (Ui::Header("Sun shadows") && BeginProperties("shadows")) {
        ShadowSettings& s = sr.shadows;
        CheckboxRow("Enabled", &s.enabled);
        SliderUintRow("Cascades", &s.cascadeCount, 1, kMaxCascades);
        PropertyRow("Resolution");
        static constexpr std::uint32_t kResolutions[] = {512, 1024, 2048, 4096};
        char                           current[16];
        std::snprintf(current, sizeof(current), "%u", s.resolution);
        if (ImGui::BeginCombo("##v", current)) {
            for (std::uint32_t r : kResolutions) {
                char label[16];
                std::snprintf(label, sizeof(label), "%u", r);
                if (ImGui::Selectable(label, r == s.resolution))
                    s.resolution = r;
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
        DragFloatRow("Max distance", &s.maxDistance, 0.1f, 1.0f, 1000.0f, "%.1f");
        SliderFloatRow("Split lambda", &s.splitLambda, 0.0f, 1.0f, "%.2f");
        SliderFloatRow("Depth bias", &s.depthBias, 0.0f, 10.0f, "%.2f");
        SliderFloatRow("Slope bias", &s.slopeBias, 0.0f, 10.0f, "%.2f");
        SliderFloatRow("Normal bias", &s.normalBias, 0.0f, 5.0f, "%.2f");
        SliderFloatRow("Filter radius", &s.filterRadius, 0.0f, 5.0f, "%.2f");
        SliderFloatRow("Cascade blend", &s.cascadeBlend, 0.0f, 0.5f, "%.2f");
        SliderFloatRow("Sun angle", &s.sunAngle, 0.0f, 5.0f, "%.2f deg");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Angular diameter of the sun (real: 0.53): > 0 gives contact-hardening soft shadows");
        SliderFloatRow("Max softness", &s.maxSoftness, 0.0f, 32.0f, "%.1f");
        CheckboxRow("Cache far cascades", &s.cacheFar);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Draw the far half of the cascades only when the camera leaves them or something in them changes");
        CheckboxRow("Debug cascades", &s.debugCascades);
        ImGui::EndTable();
    }

    if (Ui::Header("Ambient occlusion") && BeginProperties("ao")) {
        AoSettings& ao = sr.ao;
        CheckboxRow("Enabled", &ao.enabled);
        SliderFloatRow("Radius", &ao.radius, 0.05f, 5.0f, "%.2f");
        SliderFloatRow("Falloff", &ao.falloff, 0.0f, 1.0f, "%.2f");
        SliderFloatRow("Power", &ao.power, 0.1f, 4.0f, "%.2f");
        SliderUintRow("Slices", &ao.sliceCount, 1, 4);
        SliderUintRow("Steps per side", &ao.stepsPerSide, 1, 8);
        SliderFloatRow("Sharpness", &ao.sharpness, 0.0f, 100.0f, "%.1f");
        CheckboxRow("Temporal", &ao.temporal);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("With TAA: accumulate over frames, half the slices per frame (at least 2)");
        ImGui::EndTable();
    }

    const bool expandRendering = std::exchange(m_ExpandRendering, false);
    const auto openRendering   = [&] {
        if (expandRendering)
            ImGui::SetNextItemOpen(true);
    };
    openRendering();
    if (Ui::Header("Anti-aliasing (TAA)") && BeginProperties("taa")) {
        CheckboxRow("Enabled", &sr.taa.enabled);
        ImGui::BeginDisabled(!sr.taa.enabled);
        SliderFloatRow("History weight", &sr.taa.feedback, 0.5f, 0.98f, "%.2f");
        SliderFloatRow("Sharpness", &sr.taa.sharpness, 0.0f, 1.0f, "%.2f");
        SliderFloatRow("Render scale", &sr.taa.renderScale, 0.5f, 1.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Scene resolution relative to the viewport; TAA reconstructs full resolution");
        ImGui::EndDisabled();
        ImGui::EndTable();
        ImGui::TextDisabled("Debug view: Motion vectors.");
    }

    openRendering();
    if (Ui::Header("Reflections (SSR)") && BeginProperties("ssr")) {
        SsrSettings& r = sr.ssr;
        CheckboxRow("Enabled", &r.enabled);
        ImGui::BeginDisabled(!r.enabled);
        SliderFloatRow("Intensity", &r.intensity, 0.0f, 2.0f, "%.2f");
        SliderFloatRow("Max roughness", &r.maxRoughness, 0.05f, 1.0f, "%.2f");
        SliderFloatRow("Thickness", &r.thickness, 0.01f, 2.0f, "%.2f m");
        DragFloatRow("Max distance", &r.maxDistance, 0.5f, 0.5f, 1000.0f, "%.1f m");
        SliderUintRow("Max steps", &r.maxSteps, 8, 256);
        SliderFloatRow("History weight", &r.feedback, 0.0f, 0.98f, "%.2f");
        ImGui::EndDisabled();
        ImGui::EndTable();
        ImGui::TextDisabled("Rays use last frame's image; the IBL stays the fallback. Debug view: Reflections.");
    }

    openRendering();
    if (Ui::Header("Decals") && BeginProperties("decals")) {
        CheckboxRow("Enabled", &sr.decals.enabled);
        PropertyRow("Visible");
        ImGui::Text("%u (max %u, %u per cluster)", sr.Stats().decals, kMaxVisibleDecals, kClusterMaxDecals);
        ImGui::PopID();
        ImGui::EndTable();
    }

    openRendering();
    if (Ui::Header("Fog") && BeginProperties("fog")) {
        FogSettings& f = sr.fog;
        CheckboxRow("Enabled", &f.enabled);
        ImGui::BeginDisabled(!f.enabled);
        PropertyRow("Albedo");
        ImGui::ColorEdit3("##v", &f.albedo.x, ImGuiColorEditFlags_Float);
        ImGui::PopID();
        SliderFloatRow("Density", &f.density, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_Logarithmic);
        DragFloatRow("Base height", &f.baseHeight, 0.1f, -10000.0f, 10000.0f, "%.1f m");
        SliderFloatRow("Height falloff", &f.heightFalloff, 0.0f, 2.0f, "%.3f /m");
        DragFloatRow("Start distance", &f.startDistance, 0.1f, 0.0f, 10000.0f, "%.1f m");
        SliderFloatRow("Max opacity", &f.maxOpacity, 0.0f, 1.0f, "%.2f");
        SliderFloatRow("Anisotropy", &f.anisotropy, -0.9f, 0.9f, "%.2f");
        SliderFloatRow("Sun", &f.sunScale, 0.0f, 10.0f, "%.2f");
        SliderFloatRow("Ambient", &f.ambientScale, 0.0f, 10.0f, "%.2f");
        CheckboxRow("Volumetric", &f.volumetric);
        ImGui::BeginDisabled(!f.volumetric);
        SliderFloatRow("Lights", &f.lightScale, 0.0f, 10.0f, "%.2f");
        DragFloatRow("Grid distance", &f.volumetricDistance, 0.5f, 1.0f, 1000.0f, "%.0f m");
        SliderFloatRow("History weight", &f.temporalFeedback, 0.0f, 0.98f, "%.2f");
        PropertyRow("This frame");
        const glm::uvec3 grid = sr.Stats().fogGrid;
        ImGui::Text("%ux%ux%u froxels, %u volumes", grid.x, grid.y, grid.z, sr.Stats().fogVolumes);
        ImGui::PopID();
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::EndTable();
        ImGui::TextDisabled("Height fog everywhere; the volumetric grid adds shadowed light shafts and Fog Volumes.");
    }

    DrawAudioSettings();

    if (m_Ctx.physics && Ui::Header("Physics") && BeginProperties("physics")) {
        PhysicsSettings& ps = m_Ctx.physics->settings;
        Vec3Row("Gravity", &ps.gravity, 0.05f, 0.0f);
        PropertyRow("Collision steps");
        ImGui::SliderInt("##v", &ps.collisionSteps, 1, 8);
        ImGui::PopID();
        DragFloatRow("Air control", &ps.airControl, 0.01f, 0.0f, 20.0f, "%.2f /s");
        CheckboxRow("Interpolate", &ps.interpolate);
        CheckboxRow("Persist events", &ps.persistEvents); // Collision Stay every step
        CheckboxRow("Show colliders", &m_ShowColliders);
        ImGui::EndTable();

        // Lower triangle of the symmetric layer matrix: row a, column b <= a.
        if (ImGui::TreeNode("Layer collision")) {
            static int shownLayers = 4;
            ImGui::SetNextItemWidth(Ui::Px(120.0f));
            ImGui::SliderInt("Layers shown", &shownLayers, 1, static_cast<int>(kPhysicsLayers));
            const int n = std::clamp(shownLayers, 1, static_cast<int>(kPhysicsLayers));
            if (ImGui::BeginTable("layers", n + 1, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollX)) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                for (int b = 0; b < n; ++b) {
                    ImGui::TableSetColumnIndex(b + 1);
                    ImGui::Text("%d", b);
                }
                for (int a = 0; a < n; ++a) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%d", a);
                    for (int b = 0; b <= a; ++b) {
                        ImGui::TableSetColumnIndex(b + 1);
                        ImGui::PushID(a * static_cast<int>(kPhysicsLayers) + b);
                        bool collide = ps.LayersCollide(static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b));
                        if (ImGui::Checkbox("##c", &collide))
                            ps.SetLayerCollision(static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b), collide);
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }
            ImGui::TreePop();
        }
    }

    if (Ui::Header("Camera") && BeginProperties("camera")) {
        FlyCamera&         cam    = m_Ctx.camera;
        const CameraFields before = CaptureCameraFields(); // each edit: one undo step of the editor view
        PropertyRow("Field of view");
        ImGui::SliderAngle("##v", &cam.fovY, 20.0f, 120.0f);
        TrackCameraFieldEdit(before);
        ImGui::PopID();
        DragFloatRow("Near plane", &cam.nearPlane, 0.001f, 0.001f, 10.0f);
        TrackCameraFieldEdit(before);
        DragFloatRow("Move speed", &cam.moveSpeed, 0.05f, 0.1f, 100.0f, "%.2f m/s");
        TrackCameraFieldEdit(before);
        ImGui::EndTable();
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------------------------
// Frame diagnostics
// ---------------------------------------------------------------------------------------------

void Editor::DrawStats()
{
    if (!ImGui::Begin("Stats", &m_ShowStats)) {
        ImGui::End();
        return;
    }
    const VulkanContext& ctx = m_Ctx.renderer.GetContext();
    ImGui::Text("%s", ctx.DeviceName().c_str());
    const std::uint32_t validationErrors = VulkanContext::ValidationErrorCount();
    if (validationErrors > 0) {
        ImGui::SameLine();
        ImGui::TextColored(Ui::Readable(ImVec4(0.95f, 0.3f, 0.25f, 1.0f)), "  %u validation errors", validationErrors);
    }

    // CPU frame time (ring buffer, oldest first via the offset).
    const auto  samples = static_cast<float>(std::ranges::count_if(m_FrameTimes, [](float ms) { return ms > 0.0f; }));
    const float average = std::accumulate(m_FrameTimes.begin(), m_FrameTimes.end(), 0.0f) / std::max(samples, 1.0f);
    const float peak    = *std::ranges::max_element(m_FrameTimes);
    char        overlay[64];
    std::snprintf(overlay, sizeof(overlay), "%.2f ms avg (%.0f FPS), %.2f ms max", average,
                  average > 0.0f ? 1000.0f / average : 0.0f, peak);
    ImGui::PlotLines("##frametimes", m_FrameTimes.data(), static_cast<int>(kHistory), static_cast<int>(m_FrameTimeHead),
                     overlay, 0.0f, std::max(peak * 1.2f, 1.0f), ImVec2(-FLT_MIN, 70.0f));

    if (ImGui::BeginTable("columns", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableNextRow();

        // GPU timings.
        ImGui::TableSetColumnIndex(0);
        ImGui::SeparatorText("GPU (ms)");
        const GpuProfiler& profiler = m_Ctx.renderer.Profiler();
        if (!profiler.Supported()) {
            ImGui::TextDisabled("Timestamps not supported");
        } else {
            const auto   timings = profiler.Results();
            const double frameMs = timings.empty() ? 0.0 : timings.front().milliseconds;
            if (ImGui::BeginTable("gpu", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
                for (const GpuTiming& t : timings) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Indent(static_cast<float>(t.depth) * 10.0f + 0.001f);
                    ImGui::TextUnformatted(t.name);
                    ImGui::Unindent(static_cast<float>(t.depth) * 10.0f + 0.001f);
                    ImGui::TableSetColumnIndex(1);
                    char label[32];
                    std::snprintf(label, sizeof(label), "%.3f", t.milliseconds);
                    const float fraction = frameMs > 0.0 ? static_cast<float>(t.milliseconds / frameMs) : 0.0f;
                    ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), ImVec2(-FLT_MIN, 0.0f), label);
                }
                ImGui::EndTable();
            }
        }

        // Scene + memory.
        ImGui::TableSetColumnIndex(1);
        ImGui::SeparatorText("Scene");
        const SceneRenderStats& stats = m_Ctx.sceneRenderer.Stats();
        ImGui::Text("Draw calls     %u%s", stats.drawCalls, stats.gpuDriven ? " (indirect multi-draws)" : "");
        ImGui::Text("Culled         %u", stats.culled);
        ImGui::Text("Shadow draws   %u (%u hidden)", stats.shadowDraws, stats.shadowOccluded + stats.shadowHidden);
        ImGui::Text("Mesh clusters  %u of %u drawn", stats.meshClustersDrawn, stats.meshClusters);
        ImGui::Text("Triangles      %llu", static_cast<unsigned long long>(stats.triangles));
        ImGui::Text("Lights         %u / %u", stats.lights, stats.lightsTotal);
        ImGui::Text("Shadowed       %u (%u tiles, %u re-rendered, %u draws)", stats.shadowedLights, stats.shadowTiles,
                    stats.shadowTilesRendered, stats.localShadowDraws);
        ImGui::Text("Entities       %zu", m_Ctx.scene.GetRegistry().AliveCount());
        ImGui::Text("Exposure       %.3f", stats.exposure);
        if (m_Ctx.sceneRenderer.post.autoExposure)
            ImGui::Text("Avg luminance  %.4f", stats.averageLuminance);

        ImGui::SeparatorText(stats.gpuDriven ? "GPU-driven culling (2 frames old)" : "GPU scene");
        ImGui::Text("Instances      %u  (%u draws, %u batches)", stats.instances, stats.draws, stats.batches);
        if (stats.gpuDriven) {
            ImGui::Text("Camera         %u tested: %u frustum, %u occluded", stats.gpuTested, stats.gpuFrustumCulled,
                        stats.gpuOccluded);
            ImGui::Text("Drawn          %u early + %u late", stats.gpuEarly, stats.gpuLate);
            ImGui::Text("Commands       %u  (all views)", stats.gpuCommands);
        }
        ImGui::Text("LOD > 0        %u camera draws", stats.lodDraws);
        ImGui::Text("Geometry pool  %.1f / %.1f M vertices, %.1f / %.1f M indices",
                    static_cast<double>(stats.geometryVertices) * 1e-6, static_cast<double>(stats.geometryVertexCapacity) * 1e-6,
                    static_cast<double>(stats.geometryIndices) * 1e-6, static_cast<double>(stats.geometryIndexCapacity) * 1e-6);

        ImGui::SeparatorText("CPU (ms)");
        const TransformUpdateStats& xf      = m_Ctx.scene.FrameTransformUpdate();
        const SpatialIndex&         spatial = m_Ctx.sceneRenderer.Spatial();
        ImGui::Text("Transforms     %.3f  (%u subtrees, %u matrices)", xf.milliseconds, xf.dirtyRoots, xf.updated);
        ImGui::Text("BVH sync       %.3f  (%u changed, %u re-inserted, %u pending)", stats.cpuSpatialMs,
                    spatial.LastSync().changed, spatial.LastSync().reinserted, spatial.LastSync().pending);
        ImGui::Text("GPU scene      %.3f  (instance updates)", stats.cpuGpuSceneMs);
        ImGui::Text("Culling        %.3f  (%u CPU draws)", stats.cpuCullingMs, stats.drawItems);

        ImGui::SeparatorText("BVH");
        ImGui::Text("Meshes         %zu  (height %d, %zu nodes)", spatial.MeshCount(), spatial.MeshTree().Height(),
                    spatial.MeshTree().NodeCount());
        ImGui::Text("Lights         %zu  (height %d)", spatial.LightCount(), spatial.LightTree().Height());
        ImGui::Checkbox("Show in viewport", &m_ShowBvh);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(Ui::Px(100.0f));
        ImGui::SliderInt("max depth", &m_BvhDepth, 0, 32);

        if (m_Ctx.physics) {
            const PhysicsStats& ps = m_Ctx.physics->Stats();
            ImGui::SeparatorText("Physics");
            ImGui::Text("Bodies         %u  (%u active), %u characters", ps.bodies, ps.activeBodies, ps.characters);
            ImGui::Text("Contacts       %u pairs", ps.contactPairs);
            ImGui::Text("Joints         %u active, %u waiting", ps.joints, ps.pendingJoints);
            ImGui::Text("Sync / step    %.3f / %.3f ms  (+%u -%u, %u meshes pending)", ps.syncMs, ps.stepMs, ps.created,
                        ps.removed, ps.pendingMeshes);
        }
        if (m_Ctx.scripts) {
            const ScriptStats& ss = m_Ctx.scripts->Stats();
            ImGui::SeparatorText("Scripts");
            ImGui::Text("Instances      %u  (%s)", ss.instances, m_Ctx.scripts->Running() ? "running" : "stopped");
            ImGui::Text("Last frame     %u events, %u nodes, %u waiting", ss.eventsFired, ss.nodesExecuted, ss.waiting);
            ImGui::Text("Errors         %u", ss.errors);
        }
        if (m_Ctx.audio) {
            const AudioSystemStats& as = m_Ctx.audio->Stats();
            const AudioStats&       es = m_Ctx.audio->Engine().Stats();
            ImGui::SeparatorText("Audio");
            ImGui::Text("Voices         %u  (%u streamed, %u dropped, %u stolen)", es.voices, es.streamed, es.dropped, es.stolen);
            ImGui::Text("Sources        %u  (%u playing, %u loading)", as.sources, as.playing, as.waiting);
            ImGui::Text("One-shots      %u", as.oneShots);
            ImGui::Text("Occlusion      %u rays, %u occluded", as.rays, as.occluded);
            ImGui::Text("Reverb         %u zone(s), wet %.2f, room %.2f", as.zones, as.reverb.wet, as.reverb.roomSize);
            ImGui::Text("Cues           %u, snapshots %u active", as.cues, as.snapshots);
        }
        if (m_Ctx.particles) {
            const ParticleWorldStats& ps = m_Ctx.particles->Stats();
            const SceneRenderStats&   rs = m_Ctx.sceneRenderer.Stats();
            ImGui::SeparatorText("Particles");
            ImGui::Text("Effects        %u playing (%u one-shots), %u emitters", ps.instances, ps.oneShots, ps.emitters);
            ImGui::Text("Particles      %u  (+%u / -%u last frame)", ps.particles, ps.spawned, ps.died);
            ImGui::Text("Simulation     %.2f ms, %u collision rays", ps.simulateMs, ps.collisionRays);
            ImGui::Text("Drawn          %u in %u batches, %u draw calls (%u on the GPU)", rs.particlesDrawn, rs.particleBatches,
                        rs.particleDrawCalls, rs.gpuParticles);
        }
        if (m_Ctx.animation) {
            const AnimationStats& an = m_Ctx.animation->Stats();
            ImGui::SeparatorText("Animation");
            ImGui::Text("Graphs         %u instance(s), %u file(s)", an.instances, an.graphs);
            ImGui::Text("Last update    %.2f ms, %u IK goal(s), %u notify(s)", an.updateMs, an.ikSolved, an.notifies);
        }
        if (m_Ctx.navigation) {
            const NavStats& ns = m_Ctx.navigation->Stats();
            ImGui::SeparatorText("Navigation");
            ImGui::Text("Navmesh        %u tile(s), %u polygon(s), %u profile(s)", ns.tiles, ns.polygons, ns.profiles);
            ImGui::Text("Sources        %u colliders, %u areas, %u links, %u obstacles", ns.sources, ns.areas, ns.links, ns.obstacles);
            ImGui::Text("Building       %u tile(s) pending, %llu built", ns.pendingTiles, static_cast<unsigned long long>(ns.tilesBuilt));
            ImGui::Text("Agents         %u, update %.2f ms", ns.agents, ns.updateMs);
        }

        if (m_Ctx.ai) {
            const AiStats& ai = m_Ctx.ai->Stats();
            ImGui::SeparatorText("AI");
            ImGui::Text("Thinking       %u with %u behavior(s)", ai.agents, ai.trees);
            ImGui::Text("Last update    %.2f ms, %u step(s), %u sight ray(s)", ai.updateMs, ai.ticks, ai.rays);
        }

        ImGui::SeparatorText("Memory");
        const VkPhysicalDeviceMemoryProperties* memory = nullptr;
        vmaGetMemoryProperties(ctx.Allocator(), &memory);
        std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
        vmaGetHeapBudgets(ctx.Allocator(), budgets.data());
        for (std::uint32_t i = 0; i < memory->memoryHeapCount; ++i) {
            const bool   deviceLocal = (memory->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
            const double usage       = static_cast<double>(budgets[i].usage) / (1024.0 * 1024.0);
            const double budget      = static_cast<double>(budgets[i].budget) / (1024.0 * 1024.0);
            const double allocated   = static_cast<double>(budgets[i].statistics.allocationBytes) / (1024.0 * 1024.0);
            char         label[96];
            std::snprintf(label, sizeof(label), "%.0f / %.0f MB", usage, budget);
            ImGui::Text("Heap %u %s", i, deviceLocal ? "(device)" : "(host)");
            ImGui::ProgressBar(budget > 0.0 ? static_cast<float>(usage / budget) : 0.0f, ImVec2(-FLT_MIN, 0.0f), label);
            ImGui::TextDisabled("  engine: %.1f MB in %u allocations", allocated, budgets[i].statistics.allocationCount);
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------------------------
// Assets
// ---------------------------------------------------------------------------------------------

namespace {
std::string Bytes(std::uint64_t bytes)
{
    char text[32];
    if (bytes >= (1ull << 20))
        std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / (1 << 20));
    else
        std::snprintf(text, sizeof(text), "%.1f KB", static_cast<double>(bytes) / (1 << 10));
    return text;
}

// State plus "reloading" and the error of a failed reload (the old content stays in use).
void StateCell(AssetState state, bool reloading, const std::string& error)
{
    ImGui::TextColored(Ui::Readable(StateColor(state)), "%s%s", ToString(state), reloading ? " ..." : "");
    if (!error.empty() && state == AssetState::Ready) {
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::TextColored(Ui::Readable(StateColor(AssetState::Failed)), "(!)");
    }
    if (ImGui::IsItemHovered() && (!error.empty() || reloading))
        ImGui::SetTooltip("%s%s%s", reloading ? "Reloading - the current content stays in use\n" : "",
                          state == AssetState::Ready && !error.empty() ? "Last reload failed:\n" : "", error.c_str());
}
} // namespace

void Editor::DrawAssets()
{
    if (!ImGui::Begin("Assets", &m_ShowAssets)) {
        ImGui::End();
        ReleaseTexturePreviews(false);
        return;
    }

    const ImGuiStyle& style   = ImGui::GetStyle();
    const float       buttons = ImGui::CalcTextSize("LoadBrowse...").x + style.FramePadding.x * 4.0f + style.ItemSpacing.x;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - buttons - style.ItemSpacing.x);
    const bool submit = ImGui::InputTextWithHint("##path", "path/to/model.glb", &m_LoadPath,
                                                 ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("Load") || submit) && !m_LoadPath.empty())
        m_Ctx.modelRefs.push_back(m_Ctx.assets.LoadModel(std::filesystem::path(std::u8string(m_LoadPath.begin(), m_LoadPath.end()))));
    ImGui::SameLine();
    if (ImGui::Button("Browse...")) {
        m_DialogPurpose = DialogPurpose::LoadModel;
        std::error_code             ec;
        const std::filesystem::path current(std::u8string(m_LoadPath.begin(), m_LoadPath.end()));
        m_FileDialog->Open("Load model", FileDialog::Mode::Open,
                           std::filesystem::is_directory(current.parent_path(), ec) ? current.parent_path()
                                                                                    : std::filesystem::current_path(),
                           {".glb", ".gltf"});
    }

    // Hot reload of assets and shaders, import settings, upload queue.
    bool hotReload = m_Ctx.assets.HotReload();
    if (ImGui::Checkbox("Hot reload", &hotReload)) {
        m_Ctx.assets.SetHotReload(hotReload);
        m_Ctx.renderer.SetShaderHotReload(hotReload);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Watch model, texture and shader sources: changed files are reloaded / recompiled live");
    if (const ShaderHotReload* shaders = m_Ctx.renderer.ShaderReloader(); shaders && m_Ctx.renderer.ShaderHotReloadEnabled()) {
        ImGui::SameLine();
        ImGui::TextDisabled("shaders: %zu watched, %u recompiled", shaders->WatchedShaders(), shaders->Recompiled());
        if (!shaders->LastError().empty()) {
            ImGui::SameLine();
            ImGui::TextColored(Ui::Readable(StateColor(AssetState::Failed)), "compile error");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", shaders->LastError().c_str());
        }
    }
    const UploadStats upload = m_Ctx.renderer.GetUploader().Stats();
    ImGui::TextDisabled("Textures: %s  |  staging ring %s / %s, %u queued, %u in flight, %u direct  |  %u jobs",
                        m_Ctx.assets.CookSettings().compress ? "BC7 / BC5" : "RGBA8", Bytes(upload.ringUsed).c_str(),
                        Bytes(upload.ringCapacity).c_str(), upload.queuedBatches, upload.inFlightBatches,
                        static_cast<unsigned>(upload.dedicatedStaging), m_Ctx.assets.JobsInFlight());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Staging ring: recorded uploads not yet consumed by the transfer queue.\n"
                          "Queued: batches held back by the per-frame upload budget.\n"
                          "Direct: uploads larger than half the ring (own staging buffer).");

    ModelHandle toRelease;
    if (ImGui::BeginTabBar("assetTabs")) {
        if (ImGui::BeginTabItem("Models")) {
            DrawModelAssets(toRelease);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Textures")) {
            DrawTextureAssets();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Sounds")) {
            DrawSoundAssets();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
    ReleaseTexturePreviews(false);

    if (toRelease) { // entities that still use it render nothing
        m_Ctx.modelRefs.erase(std::ranges::find(m_Ctx.modelRefs, toRelease));
        m_Ctx.assets.Release(toRelease);
    }
}

void Editor::DrawSoundAssets()
{
    const std::vector<SoundInfo> sounds = m_Ctx.assets.Sounds();
    if (sounds.empty()) {
        ImGui::TextDisabled("No sounds loaded (audio sources load theirs when play starts, previews at once).");
        return;
    }
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("sounds", 6, flags))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Sound", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Refs", ImGuiTableColumnFlags_WidthStretch, 0.5f);
    ImGui::TableSetupColumn("Format", ImGuiTableColumnFlags_WidthStretch, 1.6f);
    ImGui::TableSetupColumn("Memory", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableHeadersRow();
    for (const SoundInfo& info : sounds) {
        ImGui::TableNextRow();
        ImGui::PushID(static_cast<int>(info.handle.index));
        ImGui::TableNextColumn();
        const std::string name = PathToUtf8(PathFromUtf8(info.path).filename());
        ImGui::TextUnformatted(name.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", info.path.c_str());
        ImGui::TableNextColumn();
        StateCell(info.state, info.reloading, info.error);
        ImGui::TableNextColumn();
        ImGui::Text("%u", info.refCount);
        ImGui::TableNextColumn();
        if (info.sampleRate)
            ImGui::Text("%u Hz %s, %.1f s", info.sampleRate, info.channels == 1 ? "mono" : info.channels == 2 ? "stereo" : "multi",
                        info.duration);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(info.streamed ? "streamed" : Bytes(info.memoryBytes).c_str());
        ImGui::TableNextColumn();
        if (m_Ctx.audio && ImGui::SmallButton("Play"))
            m_Ctx.audio->Preview(PathFromUtf8(info.path));
        ImGui::SameLine();
        if (ImGui::SmallButton(info.state == AssetState::Failed ? "Retry" : "Reload"))
            m_Ctx.assets.Reload(info.handle);
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void Editor::DrawAudioSettings()
{
    const bool expand = std::exchange(m_ExpandAudioMixer, false);
    const auto open   = [&] {
        if (expand)
            ImGui::SetNextItemOpen(true);
    };
    open();
    if (!m_Ctx.audio || !Ui::Header("Audio"))
        return;
    AudioSettings settings = m_Ctx.audio->Settings();
    bool          changed  = false;
    if (BeginProperties("audio")) {
        for (std::size_t i = 0; i < kAudioBusCount; ++i) {
            PropertyRow(ToString(static_cast<AudioBus>(i)));
            ImGui::PushID(static_cast<int>(i));
            changed |= ImGui::Checkbox("##mute", &settings.muted[i]);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Muted");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::SliderFloat("##v", &settings.volume[i], 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::PopID();
            ImGui::PopID();
        }
        changed |= CheckboxRow("Occlusion", &settings.occlusion);
        changed |= SliderFloatRow("Occlusion strength", &settings.occlusionStrength, 0.0f, 1.0f);
        changed |= SliderUintRow("Rays per frame", &settings.occlusionRays, 1, 256);
        changed |= SliderUintRow("Rays per source", &settings.occlusionRaysPerSource, 1, 16);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("1: the straight path; more: rays from points around the source (partial occlusion at edges)");
        changed |= SliderFloatRow("Ray spread", &settings.occlusionSpread, 0.0f, 3.0f, "%.2f m");
        ImGui::EndTable();
    }
    open();
    if (ImGui::TreeNode("Voice limits")) {
        if (BeginProperties("limits")) {
            for (std::size_t i = 1; i < kAudioBusCount; ++i)
                changed |= SliderUintRow(ToString(static_cast<AudioBus>(i)), &settings.voiceLimit[i], 0, 256);
            int mode = settings.voiceLimitMode == VoiceLimitMode::Reject ? 1 : 0;
            PropertyRow("When full");
            if (ImGui::Combo("##mode", &mode, "Steal\0Reject\0")) {
                settings.voiceLimitMode = mode == 1 ? VoiceLimitMode::Reject : VoiceLimitMode::Steal;
                changed                 = true;
            }
            ImGui::PopID();
            ImGui::EndTable();
        }
        ImGui::TextDisabled("0 = only the engine limit. Steal: equal or lower priority makes room.");
        ImGui::TreePop();
    }
    open();
    if (ImGui::TreeNode("Snapshots")) {
        std::optional<std::size_t> remove;
        for (std::size_t s = 0; s < settings.snapshots.size(); ++s) {
            AudioSnapshot& snap = settings.snapshots[s];
            ImGui::PushID(static_cast<int>(s));
            open();
            const bool expanded = ImGui::TreeNode("##snap", "%s", snap.name.empty() ? "(unnamed)" : snap.name.c_str());
            ImGui::SameLine();
            const float weight = m_Ctx.audio->SnapshotWeight(snap.name);
            if (ImGui::SmallButton(weight > 0.0f ? "Deactivate" : "Activate")) {
                if (weight > 0.0f)
                    m_Ctx.audio->DeactivateSnapshot(snap.name);
                else
                    m_Ctx.audio->ActivateSnapshot(snap.name);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
                remove = s;
            if (expanded) {
                changed |= ImGui::InputText("Name", &snap.name);
                changed |= ImGui::DragFloat("Fade", &snap.fadeSeconds, 0.01f, 0.0f, 30.0f, "%.2f s");
                for (std::size_t b = 0; b < kAudioBusCount; ++b)
                    changed |= ImGui::SliderFloat(ToString(static_cast<AudioBus>(b)), &snap.volume[b], 0.0f, 2.0f, "%.2f");
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (remove) {
            settings.snapshots.erase(settings.snapshots.begin() + static_cast<std::ptrdiff_t>(*remove));
            changed = true;
        }
        if (ImGui::Button("+ Add snapshot")) {
            settings.snapshots.push_back({.name = "Snapshot" + std::to_string(settings.snapshots.size() + 1)});
            changed = true;
        }
        ImGui::TextDisabled("Blueprints: Activate / Deactivate Audio Snapshot");
        ImGui::TreePop();
    }
    open();
    if (ImGui::TreeNode("Ducking")) {
        std::optional<std::size_t> remove;
        for (std::size_t d = 0; d < settings.ducking.size(); ++d) {
            DuckingRule& rule = settings.ducking[d];
            ImGui::PushID(static_cast<int>(d));
            ImGui::SeparatorText((std::string(ToString(rule.source)) + " ducks " + ToString(rule.target)).c_str());
            int source = static_cast<int>(rule.source), target = static_cast<int>(rule.target);
            const char* buses = "Master\0World\0Music\0UI\0Ambient\0";
            if (ImGui::Combo("Source", &source, buses)) {
                rule.source = static_cast<AudioBus>(source);
                changed     = true;
            }
            if (ImGui::Combo("Target", &target, buses)) {
                rule.target = static_cast<AudioBus>(target);
                changed     = true;
            }
            changed |= ImGui::SliderFloat("Depth", &rule.depth, 0.0f, 1.0f, "%.2f");
            changed |= ImGui::DragFloat("Threshold", &rule.threshold, 0.001f, 0.0f, 1.0f, "%.3f RMS");
            changed |= ImGui::DragFloat("Attack", &rule.attack, 0.005f, 0.0f, 5.0f, "%.3f s");
            changed |= ImGui::DragFloat("Release", &rule.release, 0.01f, 0.0f, 10.0f, "%.2f s");
            ImGui::TextDisabled("now: target gain %.2f, source level %.3f", m_Ctx.audio->Engine().BusDuckGain(rule.target),
                                m_Ctx.audio->Engine().BusLevel(rule.source));
            if (ImGui::SmallButton("Remove rule"))
                remove = d;
            ImGui::PopID();
        }
        if (remove) {
            settings.ducking.erase(settings.ducking.begin() + static_cast<std::ptrdiff_t>(*remove));
            changed = true;
        }
        if (ImGui::Button("+ Add ducking rule")) {
            settings.ducking.push_back({});
            changed = true;
        }
        ImGui::TreePop();
    }
    if (changed) {
        m_Ctx.audio->Apply(settings);
        if (m_Ctx.project) {
            m_Ctx.project->settings.audio = settings;
            m_ProjectDirty                = true;
        }
    }
    const AudioEngine& engine = m_Ctx.audio->Engine();
    ImGui::TextDisabled("%s, %u Hz, %u ch", engine.HasDevice() ? engine.DeviceName().c_str() : "no output device (offline)",
                        engine.SampleRate(), engine.Channels());
    if (m_Ctx.project)
        ImGui::TextDisabled(m_ProjectDirty ? "Saved with the project (File > Save all)" : "Stored in the project file");
}

void Editor::DrawModelAssets(ModelHandle& toRelease)
{
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("models", 6, flags))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Model", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, Ui::Px(90.0f));
    ImGui::TableSetupColumn("Refs", ImGuiTableColumnFlags_WidthFixed, Ui::Px(35.0f));
    ImGui::TableSetupColumn("Triangles", ImGuiTableColumnFlags_WidthFixed, Ui::Px(120.0f));
    ImGui::TableSetupColumn("Memory", ImGuiTableColumnFlags_WidthFixed, Ui::Px(80.0f));
    ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, Ui::Px(190.0f));
    ImGui::TableHeadersRow();

    std::uint64_t gpuTotal = 0;
    for (const ModelInfo& info : m_Ctx.assets.Models()) {
        ImGui::PushID(static_cast<int>(info.handle.index));
        ImGui::TableNextRow();
        gpuTotal += info.gpuBytes;

        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(info.path.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s\nrevision %u, %u texture(s)", info.path.c_str(), info.revision, info.textures);

        ImGui::TableSetColumnIndex(1);
        StateCell(info.state, info.reloading, info.error);

        ImGui::TableSetColumnIndex(2);
        ImGui::Text("%u", info.refCount);

        ImGui::TableSetColumnIndex(3);
        if (info.state == AssetState::Ready)
            ImGui::Text("%u (+%u LODs)", info.triangles, info.lodLevels);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("LOD 0 triangles; simplified levels generated over all submeshes");

        ImGui::TableSetColumnIndex(4);
        if (info.state == AssetState::Ready) {
            ImGui::TextUnformatted(Bytes(info.gpuBytes).c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("GPU (geometry pool): %s\nCPU (collision copy, meshes): %s",
                                  Bytes(info.gpuBytes).c_str(), Bytes(info.cpuBytes).c_str());
        }

        ImGui::TableSetColumnIndex(5);
        if (const Model* model = m_Ctx.assets.Get(info.handle)) {
            if (ImGui::SmallButton("Instantiate")) {
                const Entity roots[] = {InstantiateModel(m_Ctx.scene, info.handle, *model)};
                PushCreated("Instantiate " + model->name, roots);
                Select(roots[0]);
            }
            ImGui::SameLine();
        }
        if (info.reloadable && (info.state == AssetState::Ready || info.state == AssetState::Failed)) {
            ImGui::BeginDisabled(info.reloading);
            if (ImGui::SmallButton(info.state == AssetState::Failed ? "Retry" : "Reload"))
                (void)m_Ctx.assets.Reload(info.handle);
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (std::ranges::find(m_Ctx.modelRefs, info.handle) != m_Ctx.modelRefs.end()) {
            if (ImGui::SmallButton("Release"))
                toRelease = info.handle;
        } else {
            ImGui::TextDisabled("app");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Loaded by the application; only models loaded here can be released here");
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
    ImGui::TextDisabled("Geometry: %s GPU", Bytes(gpuTotal).c_str());
}

void Editor::DrawTextureAssets()
{
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    const float footer = ImGui::GetTextLineHeightWithSpacing();
    if (!ImGui::BeginTable("textures", 8, flags, ImVec2(0.0f, -footer)))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, Ui::Px(34.0f));
    ImGui::TableSetupColumn("Texture", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, Ui::Px(50.0f));
    ImGui::TableSetupColumn("Format", ImGuiTableColumnFlags_WidthFixed, Ui::Px(205.0f));
    ImGui::TableSetupColumn("Memory", ImGuiTableColumnFlags_WidthFixed, Ui::Px(65.0f));
    ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, Ui::Px(90.0f));
    ImGui::TableSetupColumn("Refs", ImGuiTableColumnFlags_WidthFixed, Ui::Px(35.0f));
    ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, Ui::Px(60.0f));
    ImGui::TableHeadersRow();

    std::uint64_t gpuTotal = 0;
    std::uint32_t cached   = 0, count = 0;
    for (const TextureInfo& info : m_Ctx.assets.Textures()) {
        ImGui::PushID(static_cast<int>(info.handle.index));
        ImGui::TableNextRow(ImGuiTableRowFlags_None, 34.0f);
        gpuTotal += info.gpuBytes;
        cached += info.cacheHit ? 1u : 0u;
        ++count;

        ImGui::TableSetColumnIndex(0);
        if (const std::uint64_t preview = TexturePreview(info.handle)) {
            ImGui::Image(ImTextureRef(preview), Ui::Px(ImVec2(32.0f, 32.0f)));
            if (ImGui::BeginItemTooltip()) {
                const float scale = 256.0f / static_cast<float>(std::max({info.width, info.height, 1u}));
                ImGui::Image(ImTextureRef(preview), ImVec2(static_cast<float>(info.width) * scale,
                                                           static_cast<float>(info.height) * scale));
                ImGui::EndTooltip();
            }
        }

        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(info.path.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s\n%s, table entry %u, revision %u", info.path.c_str(),
                              info.embedded ? "embedded in its model (reloads with it)" : "file", info.tableEntry,
                              info.revision);

        ImGui::TableSetColumnIndex(2);
        ImGui::TextUnformatted(ToString(info.kind));

        ImGui::TableSetColumnIndex(3);
        if (info.state == AssetState::Ready) {
            ImGui::Text("%s %ux%u, %u mips", FormatName(info.format), info.width, info.height, info.mipLevels);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", info.cacheHit ? "Cooked data from the texture cache"
                                                      : "Cooked now (written to the texture cache)");
        }

        ImGui::TableSetColumnIndex(4);
        if (info.state == AssetState::Ready)
            ImGui::Text("%s%s", Bytes(info.gpuBytes).c_str(), info.cacheHit ? "" : "*");

        ImGui::TableSetColumnIndex(5);
        StateCell(info.state, info.reloading, info.error);

        ImGui::TableSetColumnIndex(6);
        ImGui::Text("%u", info.refCount);

        ImGui::TableSetColumnIndex(7);
        if (!info.embedded && (info.state == AssetState::Ready || info.state == AssetState::Failed)) {
            ImGui::BeginDisabled(info.reloading);
            if (ImGui::SmallButton(info.state == AssetState::Failed ? "Retry" : "Reload"))
                (void)m_Ctx.assets.Reload(info.handle);
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
    ImGui::TextDisabled("%u textures, %s GPU, %u from the cache (* = cooked this session)", count,
                        Bytes(gpuTotal).c_str(), cached);
}

std::uint64_t Editor::TexturePreview(TextureHandle handle)
{
    const Texture* texture = m_Ctx.assets.Get(handle);
    if (!texture)
        return 0;
    Preview&            preview  = m_TexturePreviews[handle];
    const std::uint32_t revision = m_Ctx.assets.Revision(handle);
    if (preview.texture && preview.revision != revision) { // reloaded: the old image goes away
        m_ImGui->RemoveTexture(preview.texture);
        preview.texture = 0;
    }
    if (!preview.texture) {
        preview.texture  = m_ImGui->AddTexture(texture->image.View(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        preview.revision = revision;
    }
    preview.used = true;
    return preview.texture;
}

void Editor::ReleaseTexturePreviews(bool all)
{
    // Unused this frame, or showing a released / replaced image: freed after the frames in flight.
    std::erase_if(m_TexturePreviews, [&](auto& entry) {
        Preview&   p     = entry.second;
        const bool stale = all || !p.used || m_Ctx.assets.Revision(entry.first) != p.revision;
        p.used           = false;
        if (stale && p.texture)
            m_ImGui->RemoveTexture(p.texture);
        return stale;
    });
}

void Editor::DrawSpriteInspector(Entity e)
{
    Registry& registry = m_Ctx.scene.GetRegistry();
    Sprite*   sprite   = registry.TryGet<Sprite>(e);
    if (sprite && Ui::Section("Sprite")) {
        bool removed = false;
        if (BeginProperties("sprite")) {
            PropertyRow("Image");
            ImGui::InputTextWithHint("##v", "drag an image file here", &sprite->image);
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("UNGINE_CONTENT")) {
                    const std::filesystem::path file = PathFromUtf8(static_cast<const char*>(payload->Data));
                    std::string                 ext  = PathToUtf8(file.extension());
                    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".ktx2")
                        sprite->image = PathToUtf8(file.lexically_normal());
                    else
                        m_Status = "A sprite shows .png, .jpg or .ktx2 images";
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::PopID();
            PropertyRow("Pictures (columns, rows)");
            int cells[2] = {sprite->columns, sprite->rows};
            if (ImGui::DragInt2("##v", cells, 0.05f, 1, kMaxSpriteCells, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                sprite->columns = cells[0];
                sprite->rows    = cells[1];
                sprite->frame   = std::min(sprite->frame, cells[0] * cells[1] - 1);
            }
            ImGui::PopID();
            if (sprite->columns * sprite->rows > 1) {
                PropertyRow("Picture");
                ImGui::SliderInt("##v", &sprite->frame, 0, sprite->columns * sprite->rows - 1, "%d", ImGuiSliderFlags_AlwaysClamp);
                ImGui::PopID();
            }
            DragFloatRow("Pixels per meter", &sprite->pixelsPerMeter, 0.5f, 0.01f, 100000.0f, "%.1f");
            PropertyRow("Color");
            ImGui::ColorEdit4("##v", &sprite->color.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaPreviewHalf);
            ImGui::PopID();
            PropertyRow("In front (order)");
            ImGui::InputInt("##v", &sprite->order);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Higher numbers are drawn over lower ones, whatever their distance");
            ImGui::PopID();
            static constexpr const char* kFacings[] = {"As placed", "To the viewer", "To the viewer, upright"};
            int                          facing     = static_cast<int>(sprite->facing);
            PropertyRow("Turned");
            if (ImGui::Combo("##v", &facing, kFacings, 3))
                sprite->facing = static_cast<SpriteFacing>(facing);
            ImGui::PopID();
            CheckboxRow("Flip left / right", &sprite->flipX);
            CheckboxRow("Flip upside down", &sprite->flipY);
            CheckboxRow("Light falls on it", &sprite->lit);
            bool pixels = !sprite->smooth;
            if (CheckboxRow("Pixel art (hard pixels)", &pixels))
                sprite->smooth = !pixels;
            PropertyRow("Pivot");
            ImGui::DragFloat2("##v", &sprite->pivot.x, 0.01f, -100.0f, 100.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The point of the picture at the entity's position:\n0.5, 0.5 middle; 0.5, 0 middle of the lower edge");
            ImGui::PopID();
            PropertyRow("Repeat");
            ImGui::DragFloat2("##v", &sprite->repeat.x, 0.05f, 0.01f, 10000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::PopID();
            PropertyRow("Moves with the camera");
            ImGui::DragFloat2("##v", &sprite->parallax.x, 0.005f, -10.0f, 10.0f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Backgrounds, seen while playing: 0 stands still, 1 is always in view,\n0.5 goes half the way and looks far away");
            ImGui::PopID();
            ImGui::EndTable();
        }
        if (!registry.Has<SpriteAnimator>(e)) {
            if (ImGui::Button("Animate"))
                registry.Emplace<SpriteAnimator>(e, SpriteAnimator{.clips = {SpriteClip{.count = std::max(sprite->columns * sprite->rows, 1)}}});
            ImGui::SameLine();
        }
        removed = ImGui::Button("Remove sprite");
        if (removed) {
            registry.Remove<Sprite>(e);
            sprite = nullptr;
        }
    }

    if (SpriteAnimator* animator = registry.TryGet<SpriteAnimator>(e);
        animator && Ui::Section("Sprite Animator")) {
        if (BeginProperties("spriteanimator")) {
            CheckboxRow("By movement", &animator->automatic);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Plays Idle, Walk, Run, Jump, Fall or Crouch by what the character does and turns it\n"
                                  "where it goes. Seen from above also \"Walk Up\" and \"Walk Down\" (or Idle Up, ...).");
            if (!animator->automatic) {
                PropertyRow("Plays");
                if (ImGui::BeginCombo("##v", animator->clip.c_str())) {
                    for (const SpriteClip& clip : animator->clips)
                        if (ImGui::Selectable((clip.name + "##clip").c_str(), clip.name == animator->clip))
                            (void)PlaySpriteClip(*animator, clip.name, true);
                    ImGui::EndCombo();
                }
                ImGui::PopID();
            }
            DragFloatRow("Speed", &animator->speed, 0.01f, 0.0f, 100.0f, "%.2f x");
            ImGui::EndTable();
        }
        int erase = -1;
        if (ImGui::BeginTable("clips", 6, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn("Name", 0, 3.0f);
            ImGui::TableSetupColumn("From", 0, 1.2f);
            ImGui::TableSetupColumn("Count", 0, 1.2f);
            ImGui::TableSetupColumn("Per s", 0, 1.2f);
            ImGui::TableSetupColumn("Loop", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableHeadersRow();
            const int pictures = sprite ? std::max(sprite->columns * sprite->rows, 1) : kMaxSpriteCells * kMaxSpriteCells;
            for (int i = 0; i < static_cast<int>(animator->clips.size()); ++i) {
                SpriteClip& clip = animator->clips[static_cast<std::size_t>(i)];
                ImGui::PushID(i);
                const auto cell = [] {
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-FLT_MIN);
                };
                cell();
                const std::string before = clip.name;
                if (ImGui::InputText("##name", &clip.name) && animator->clip == before)
                    animator->clip = clip.name;
                cell();
                ImGui::DragInt("##first", &clip.first, 0.05f, 0, pictures - 1, "%d", ImGuiSliderFlags_AlwaysClamp);
                cell();
                ImGui::DragInt("##count", &clip.count, 0.05f, 1, pictures, "%d", ImGuiSliderFlags_AlwaysClamp);
                cell();
                ImGui::DragFloat("##fps", &clip.fps, 0.1f, 0.0f, 1000.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::TableNextColumn();
                ImGui::Checkbox("##loop", &clip.loop);
                ImGui::TableNextColumn();
                if (ImGui::SmallButton("x"))
                    erase = i;
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (erase >= 0)
            animator->clips.erase(animator->clips.begin() + erase);
        if (ImGui::Button("+ Animation")) {
            static constexpr const char* kNames[] = {"Idle", "Walk", "Run", "Jump", "Fall", "Crouch"};
            SpriteClip                   clip{.name = "Animation"};
            for (const char* name : kNames)
                if (!FindSpriteClip(*animator, name)) {
                    clip.name = name;
                    break;
                }
            if (!animator->clips.empty()) // goes on where the last one ends
                clip.first = animator->clips.back().first + animator->clips.back().count;
            animator->clips.push_back(std::move(clip));
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove sprite animator"))
            registry.Remove<SpriteAnimator>(e);
        if (!registry.Has<Sprite>(e))
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.8f, 0.3f, 1.0f)), "Needs a Sprite on the same entity.");
    }
}

void Editor::DrawAiInspector(Entity e)
{
    Registry&  registry = m_Ctx.scene.GetRegistry();
    const auto textRow  = [](const char* label, std::string* value, const char* hint) {
        PropertyRow(label);
        ImGui::InputTextWithHint("##v", hint, value);
        ImGui::PopID();
    };
    const auto warn = [](const char* text) { ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.8f, 0.3f, 1.0f)), "%s", text); };
    if (AiController* ai = registry.TryGet<AiController>(e); ai && Ui::Section("AI Controller")) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##behavior", "path/to/behavior.ubt", &ai->behavior);
        if (ImGui::Button("Browse...##behavior")) {
            m_BehaviorTarget = e;
            m_DialogPurpose  = DialogPurpose::AssignBehavior;
            m_FileDialog->Open("Choose behavior", FileDialog::Mode::Open,
                               ai->behavior.empty() ? ContentRoot() : PathFromUtf8(ai->behavior).parent_path(), {".ubt"});
        }
        if (!ai->behavior.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Edit##behavior"))
                OpenAsset(PathFromUtf8(ai->behavior));
        }
        if (!registry.Has<NavAgent>(e)) {
            warn("It cannot walk without a Nav Agent.");
            ImGui::SameLine();
            if (ImGui::SmallButton("Add"))
                registry.Emplace<NavAgent>(e);
        }
        bool newRoute = false;
        if (BeginProperties("ai")) {
            CheckboxRow("Enabled", &ai->enabled);
            textRow("Team", &ai->team, "nobody");
            // Everything with children can be a route.
            PropertyRow("Patrol route");
            const Entity      route   = ai->patrolRoute ? m_Ctx.scene.FindByUuid(ai->patrolRoute) : NullEntity;
            const std::string preview = !ai->patrolRoute ? std::string("(none)") : route != NullEntity ? registry.Get<Name>(route).value : "(missing)";
            if (ImGui::BeginCombo("##route", preview.c_str(), ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable("(none)", ai->patrolRoute == 0))
                    ai->patrolRoute = 0;
                newRoute  = ImGui::Selectable("+ New route here");
                int shown = 0;
                registry.ViewOf<Hierarchy>().Each([&](Entity other, Hierarchy& h) {
                    if (other == e || h.children.empty() || shown >= 500)
                        return;
                    ++shown;
                    ImGui::PushID(static_cast<int>(EntityIndex(other)));
                    if (ImGui::Selectable(registry.Get<Name>(other).value.c_str(), other == route))
                        ai->patrolRoute = UuidOf(other);
                    ImGui::PopID();
                });
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("An entity whose children are the points, in their order");
            ImGui::PopID();
            DragFloatRow("Sight range", &ai->sightRange, 0.1f, 0.0f, 1000.0f, ai->sightRange > 0.0f ? "%.1f m" : "blind");
            DragFloatRow("Sight angle", &ai->sightAngle, 1.0f, 1.0f, 360.0f, "%.0f deg");
            DragFloatRow("Eye height", &ai->eyeHeight, 0.01f, 0.0f, 100.0f, "%.2f m");
            DragFloatRow("Notices within", &ai->noticeTime, 0.01f, 0.0f, 60.0f, "%.2f s");
            SliderFloatRow("Darkness hides", &ai->lightEffect, 0.0f, 1.0f, "%.2f");
            SliderFloatRow("Crouching hides", &ai->crouchEffect, 0.0f, 1.0f, "%.2f");
            DragFloatRow("Hearing", &ai->hearing, 0.01f, 0.0f, 100.0f, ai->hearing > 0.0f ? "%.2fx" : "deaf");
            CheckboxRow("Feels touch", &ai->feelsTouch);
            CheckboxRow("Feels damage", &ai->feelsDamage);
            DragFloatRow("Remembers for", &ai->memory, 0.1f, 0.0f, 3600.0f, "%.1f s");
            DragFloatRow("Alarms its team", &ai->alarmRadius, 0.1f, 0.0f, 1000.0f, ai->alarmRadius > 0.0f ? "within %.1f m" : "no");
            ImGui::EndTable();
        }
        if (newRoute) {
            const std::uint64_t uuid = UuidOf(CreatePatrolRoute(glm::vec3(registry.Get<WorldTransform>(e).matrix[3])));
            registry.Get<AiController>(e).patrolRoute = uuid;
        }
        if (m_Ctx.ai && m_PlayState != PlayState::Edit) {
            if (const auto info = m_Ctx.ai->Inspect(e)) {
                ImGui::SeparatorText("Right now");
                ImGui::TextUnformatted(info->action.c_str());
                ImGui::ProgressBar(info->awareness, ImVec2(-FLT_MIN, 0.0f), info->sees ? "sees it" : info->knows ? "remembers it" : "notices");
                if (!info->problem.empty())
                    warn(info->problem.c_str());
            }
        }
        if (ImGui::Button("Remove AI controller"))
            registry.Remove<AiController>(e);
    }
    if (AiTarget* target = registry.TryGet<AiTarget>(e); target && Ui::Section("AI Target")) {
        if (BeginProperties("aitarget")) {
            textRow("Team", &target->team, "nobody minds it");
            SliderFloatRow("Visibility", &target->visibility, 0.0f, 1.0f, "%.2f");
            DragFloatRow("Height", &target->height, 0.01f, 0.0f, 100.0f, "%.2f m");
            DragFloatRow("Step noise", &target->stepNoise, 0.01f, 0.0f, 100.0f, "%.2f");
            ImGui::EndTable();
        }
        ImGui::TextDisabled("What enemies notice. The player character is a target without it.");
        if (ImGui::Button("Remove AI target"))
            registry.Remove<AiTarget>(e);
    }
    if (Health* health = registry.TryGet<Health>(e); health && Ui::Section("Health")) {
        if (BeginProperties("health")) {
            if (DragFloatRow("Maximum", &health->max, 1.0f, 1.0f, 1e6f, "%.0f"))
                health->current = std::min(health->current, health->max);
            DragFloatRow("Now", &health->current, 1.0f, 0.0f, health->max, health->current > 0.0f ? "%.0f" : "dead");
            DragFloatRow("Lives again after", &health->respawnAfter, 0.1f, 0.0f, 3600.0f, health->respawnAfter > 0.0f ? "%.1f s" : "never");
            if (!(health->respawnAfter > 0.0f))
                DragFloatRow("Disappears after", &health->removeAfter, 0.1f, 0.0f, 3600.0f, health->removeAfter > 0.0f ? "%.1f s" : "never");
            if (!registry.Has<PlayerController>(e) && registry.Has<CharacterController>(e))
                CheckboxRow("Falls over", &health->fallOver);
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Attacks and Apply Damage take from it. At 0: On Death in its Blueprint.");
        if (ImGui::Button("Remove health"))
            registry.Remove<Health>(e);
    }
}

void Editor::DrawAiOverlay(float x, float y, float width, float height)
{
    Registry&               registry = m_Ctx.scene.GetRegistry();
    const CameraData        camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    const glm::vec3 up(0.0f, 1.0f, 0.0f), lift(0.0f, 0.05f, 0.0f);
    registry.ViewOf<AiController, WorldTransform>().Each([&](Entity e, AiController& ai, WorldTransform& world) {
        const bool selected = IsSelected(e);
        const auto info     = m_Ctx.ai && m_PlayState != PlayState::Edit ? m_Ctx.ai->Inspect(e) : std::nullopt;
        if (!selected && !info)
            return;
        const glm::vec3 feet(world.matrix[3]);
        const glm::vec3 eye     = info ? info->eye : feet + up * ai.eyeHeight;
        glm::vec3       forward = info ? info->forward : -glm::vec3(world.matrix[2]);
        forward.y               = 0.0f;
        forward                 = glm::length(forward) > 1e-4f ? glm::normalize(forward) : glm::vec3(0.0f, 0.0f, -1.0f);
        const ImU32 color       = info && info->sees ? IM_COL32(255, 80, 60, 230) : info && (info->knows || info->heard) ? IM_COL32(255, 170, 50, 230)
                                                                                                                        : IM_COL32(120, 220, 120, 200);
        if (selected && ai.sightRange > 0.0f && std::isfinite(ai.sightRange)) { // its sight, at eye height
            const float     half  = glm::radians(std::clamp(0.5f * ai.sightAngle, 0.0f, 180.0f));
            const glm::vec3 right = glm::cross(forward, up);
            const auto      at    = [&](float angle) { return eye + (forward * std::cos(angle) + right * std::sin(angle)) * ai.sightRange; };
            constexpr int   kArc  = 24;
            for (int i = 0; i < kArc; ++i)
                projector.Line(list, at(half * (2.0f * static_cast<float>(i) / kArc - 1.0f)), at(half * (2.0f * static_cast<float>(i + 1) / kArc - 1.0f)), color);
            if (half < glm::pi<float>()) {
                projector.Line(list, eye, at(-half), color);
                projector.Line(list, eye, at(half), color);
            }
        }
        if (selected && ai.patrolRoute) {
            const Entity route = m_Ctx.scene.FindByUuid(ai.patrolRoute);
            if (const Hierarchy* h = route != NullEntity ? registry.TryGet<Hierarchy>(route) : nullptr; h && !h->children.empty()) {
                glm::vec3 prev(registry.Get<WorldTransform>(h->children.back()).matrix[3]);
                for (std::size_t i = 0; i < h->children.size(); ++i) {
                    const glm::vec3 point(registry.Get<WorldTransform>(h->children[i]).matrix[3]);
                    projector.Line(list, prev + lift, point + lift, IM_COL32(120, 200, 255, 200));
                    if (ImVec2 p; projector.Project(point + lift, p)) {
                        list->AddCircleFilled(p, Ui::Px(4.0f), IM_COL32(120, 200, 255, 255));
                        list->AddText(ImVec2(p.x + Ui::Px(6.0f), p.y - Ui::Px(8.0f)), IM_COL32(200, 230, 255, 255), std::to_string(i + 1).c_str());
                    }
                    prev = point;
                }
            }
        }
        if (!info)
            return;
        // Over its head: how much it noticed, and what it does.
        if (ImVec2 p; projector.Project(eye + up * 0.45f, p)) {
            const float half = Ui::Px(22.0f), thick = Ui::Px(5.0f);
            list->AddRectFilled(ImVec2(p.x - half, p.y - thick), ImVec2(p.x + half, p.y), IM_COL32(0, 0, 0, 150), 2.0f);
            list->AddRectFilled(ImVec2(p.x - half, p.y - thick), ImVec2(p.x - half + 2.0f * half * std::clamp(info->awareness, 0.0f, 1.0f), p.y), color, 2.0f);
            const ImVec2 size = ImGui::CalcTextSize(info->action.c_str());
            list->AddText(ImVec2(p.x - 0.5f * size.x, p.y - thick - size.y), IM_COL32(255, 255, 255, 220), info->action.c_str());
        }
        if (info->knows) {
            projector.Circle(list, info->lastKnown + lift, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), 0.4f, color);
            projector.Line(list, eye, info->lastKnown + up, color);
        } else if (info->heard) {
            projector.Circle(list, info->noise + lift, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), 0.4f, color);
        }
    });
    list->PopClipRect();
}

void Editor::DrawNavigationInspector(Entity e)
{
    Registry&         registry = m_Ctx.scene.GetRegistry();
    const NavSettings fallback{};
    const NavSettings& settings = m_Ctx.navigation ? m_Ctx.navigation->Settings()
                                  : m_Ctx.project  ? m_Ctx.project->settings.navigation
                                                   : fallback;
    // Combo of names (plus extras such as "Blocked"); unknown values stay and show in red.
    const auto nameCombo = [](const char* label, std::string* value, const std::vector<std::string>& names) {
        PropertyRow(label);
        const bool known = std::ranges::find(names, *value) != names.end();
        if (!known)
            ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(ImVec4(1.0f, 0.45f, 0.35f, 1.0f)));
        if (ImGui::BeginCombo("##v", value->c_str())) {
            if (!known)
                ImGui::PopStyleColor();
            for (const std::string& name : names)
                if (ImGui::Selectable(name.c_str(), name == *value))
                    *value = name;
            ImGui::EndCombo();
        } else if (!known) {
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    };
    const auto maskRow = [](const char* label, std::uint32_t* mask, const std::vector<std::string>& names) {
        PropertyRow(label);
        std::string preview;
        for (std::size_t i = 0; i < names.size(); ++i)
            if (*mask & (1u << i))
                preview += (preview.empty() ? "" : ", ") + names[i];
        if (ImGui::BeginCombo("##v", preview.empty() ? "(none)" : preview.c_str())) {
            for (std::size_t i = 0; i < names.size(); ++i) {
                bool on = (*mask & (1u << i)) != 0;
                if (ImGui::Checkbox(names[i].c_str(), &on))
                    *mask = on ? (*mask | (1u << i)) : (*mask & ~(1u << i));
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
    };
    std::vector<std::string> areaNames, profileNames;
    for (const NavAreaType& a : settings.areas)
        areaNames.push_back(a.name);
    for (const NavAgentProfile& p : settings.profiles)
        profileNames.push_back(p.name);

    if (NavAgent* agent = registry.TryGet<NavAgent>(e); agent && Ui::Section("Nav Agent")) {
        if (BeginProperties("navagent")) {
            nameCombo("Profile", &agent->profile, profileNames);
            DragFloatRow("Max speed", &agent->maxSpeed, 0.05f, 0.0f, 100.0f, "%.2f m/s");
            DragFloatRow("Acceleration", &agent->acceleration, 0.1f, 0.0f, 1000.0f, "%.1f m/s2");
            DragFloatRow("Stopping distance", &agent->stoppingDistance, 0.01f, 0.0f, 100.0f, "%.2f m");
            DragFloatRow("Separation", &agent->separationWeight, 0.05f, 0.0f, 20.0f);
            static constexpr const char* kAvoidance[] = {"Off", "Low", "Medium", "High"};
            ComboRow("Avoidance", &agent->avoidance, kAvoidance);
            CheckboxRow("Face movement", &agent->faceMovement);
            CheckboxRow("Drive character", &agent->driveCharacter);
            maskRow("Walkable areas", &agent->areaMask, areaNames);
            if (m_Ctx.navigation && m_PlayState != PlayState::Edit) {
                static constexpr const char* kStatus[] = {"Idle", "Moving", "Arrived", "Failed"};
                PropertyRow("State");
                const glm::vec3 v = m_Ctx.navigation->AgentVelocity(e);
                ImGui::Text("%s, %.2f m/s%s", kStatus[static_cast<int>(m_Ctx.navigation->MoveStatus(e))], glm::length(v),
                            m_Ctx.navigation->HasAgent(e) ? "" : " (not on the navmesh)");
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Moved by AI Move To; with a Character Controller through the physics.");
        if (ImGui::Button("Remove nav agent"))
            registry.Remove<NavAgent>(e);
    }
    if (NavMeshBounds* bounds = registry.TryGet<NavMeshBounds>(e);
        bounds && Ui::Section("Nav Mesh Bounds")) {
        if (BeginProperties("navbounds")) {
            Vec3Row("Half extents", &bounds->halfExtents, 0.05f, 20.0f);
            bounds->halfExtents = glm::max(bounds->halfExtents, glm::vec3(0.0f));
            ImGui::EndTable();
        }
        ImGui::TextDisabled("The navmesh is built from static colliders inside these boxes.");
        if (m_Ctx.navigation && ImGui::Button("Bake navigation"))
            BakeNavigation();
        if (ImGui::Button("Remove nav mesh bounds"))
            registry.Remove<NavMeshBounds>(e);
    }
    if (NavArea* area = registry.TryGet<NavArea>(e); area && Ui::Section("Nav Area")) {
        if (BeginProperties("navarea")) {
            std::vector<std::string> names = areaNames;
            names.emplace_back(kNavAreaBlocked);
            nameCombo("Area", &area->area, names);
            Vec3Row("Half extents", &area->halfExtents, 0.05f, 1.0f);
            area->halfExtents = glm::max(area->halfExtents, glm::vec3(0.0f));
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Marks the walkable surface inside the box (costs: Project Settings).");
        if (ImGui::Button("Remove nav area"))
            registry.Remove<NavArea>(e);
    }
    if (NavLink* link = registry.TryGet<NavLink>(e); link && Ui::Section("Nav Link")) {
        if (BeginProperties("navlink")) {
            Vec3Row("Start", &link->start, 0.02f, 0.0f);
            Vec3Row("End", &link->end, 0.02f, 0.0f);
            DragFloatRow("Radius", &link->radius, 0.01f, 0.05f, 10.0f, "%.2f m");
            CheckboxRow("Both ways", &link->bidirectional);
            nameCombo("Area", &link->area, areaNames);
            maskRow("Profiles", &link->profiles, profileNames);
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Jump / ladder between two navmesh points (entity space, within one tile apart).");
        if (ImGui::Button("Remove nav link"))
            registry.Remove<NavLink>(e);
    }
    if (NavObstacle* obstacle = registry.TryGet<NavObstacle>(e);
        obstacle && Ui::Section("Nav Obstacle")) {
        if (BeginProperties("navobstacle")) {
            static constexpr const char* kShapes[] = {"Box", "Cylinder"};
            ComboRow("Shape", &obstacle->shape, kShapes);
            if (obstacle->shape == NavObstacleShape::Box) {
                Vec3Row("Half extents", &obstacle->halfExtents, 0.02f, 0.5f);
                obstacle->halfExtents = glm::max(obstacle->halfExtents, glm::vec3(0.0f));
            } else {
                DragFloatRow("Radius", &obstacle->radius, 0.01f, 0.0f, 100.0f, "%.2f m");
                DragFloatRow("Height", &obstacle->height, 0.01f, 0.0f, 100.0f, "%.2f m");
            }
            CheckboxRow("Enabled", &obstacle->enabled);
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Cut out of the navmesh while enabled; follows the entity (box: yaw only).");
        if (ImGui::Button("Remove nav obstacle"))
            registry.Remove<NavObstacle>(e);
    }
}


} // namespace Engine

namespace Engine {

// Mesh Renderer: one custom material slot per submesh (drop a .umat / .uminst, "x" back to the
// model's own) and the parameters of those materials, overridable per entity.
void Editor::DrawMaterialSlots(Entity e)
{
    Registry&           registry = m_Ctx.scene.GetRegistry();
    const MeshRenderer* mesh     = registry.TryGet<MeshRenderer>(e);
    const Model*        model    = mesh ? m_Ctx.assets.Get(mesh->model) : nullptr;
    if (!model || mesh->meshIndex >= model->meshes.size())
        return;
    const Mesh& m = model->meshes[mesh->meshIndex];
    ImGui::SeparatorText("Materials");
    const MaterialOverrides* current = registry.TryGet<MaterialOverrides>(e);
    for (std::size_t k = 0; k < m.submeshes.size(); ++k) {
        ImGui::PushID(static_cast<int>(k));
        const std::uint32_t gltf = m.submeshes[k].material;
        const std::string   name = gltf < model->previewMaterials.size() && !model->previewMaterials[gltf].name.empty()
                                       ? model->previewMaterials[gltf].name
                                       : "material " + std::to_string(gltf);
        const std::string path = current && k < current->materials.size() ? current->materials[k] : std::string{};
        ImGui::TextDisabled("%zu", k);
        ImGui::SameLine();
        const std::string label = path.empty() ? "(" + name + ")" : PathToUtf8(PathFromUtf8(path).filename());
        if (ImGui::Button((label + "##slot").c_str(), ImVec2(std::max(ImGui::GetContentRegionAvail().x - 60.0f, 60.0f), 0.0f)) &&
            !path.empty())
            OpenAsset(PathFromUtf8(path));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", path.empty() ? "The model's material - drop a .umat / .uminst here" : path.c_str());
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("UNGINE_CONTENT")) {
                const std::filesystem::path file = PathFromUtf8(static_cast<const char*>(payload->Data));
                if ((IsMaterialFile(file) || IsMaterialInstanceFile(file)) && !IsStreamed(e)) {
                    AssignMaterial(e, file, static_cast<int>(k));
                    current = registry.TryGet<MaterialOverrides>(e); // the component may have moved
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (!path.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("x") && !IsStreamed(e)) {
                AssignMaterial(e, {}, static_cast<int>(k));
                current = registry.TryGet<MaterialOverrides>(e);
            }
        }
        ImGui::PopID();
    }
    current = registry.TryGet<MaterialOverrides>(e);
    if (!current)
        return;
    // Parameters of the assigned materials (scalar / vector): per-entity values.
    std::vector<MaterialParameter> parameters;
    const std::vector<MaterialInfo> infos = m_Ctx.assets.Materials();
    for (const std::string& path : current->materials) {
        if (path.empty())
            continue;
        std::error_code ec;
        const std::filesystem::path wanted = std::filesystem::weakly_canonical(PathFromUtf8(path), ec);
        for (const MaterialInfo& info : infos)
            if (std::filesystem::weakly_canonical(PathFromUtf8(info.path), ec) == wanted)
                if (const MaterialAsset* asset = m_Ctx.assets.Get(info.handle))
                    for (const MaterialParameter& p : asset->parameters)
                        if ((p.type == MaterialParameterType::Scalar || p.type == MaterialParameterType::Vector) &&
                            std::none_of(parameters.begin(), parameters.end(), [&](const MaterialParameter& q) { return q.name == p.name; }))
                            parameters.push_back(p);
    }
    if (parameters.empty() && current->parameters.empty())
        return;
    ImGui::SeparatorText("Material parameters");
    MaterialOverrides edited = *current;
    bool              changed = false;
    for (const MaterialParameter& p : parameters) {
        ImGui::PushID(p.name.c_str());
        auto it = std::find_if(edited.parameters.begin(), edited.parameters.end(),
                               [&](const MaterialParameterOverride& o) { return o.name == p.name && o.submesh < 0; });
        bool on = it != edited.parameters.end();
        if (ImGui::Checkbox("##on", &on)) {
            if (on)
                edited.parameters.push_back({p.name, p.value, -1});
            else
                edited.parameters.erase(it);
            changed = true;
            ImGui::PopID();
            break;
        }
        ImGui::SameLine();
        if (!on) {
            ImGui::TextDisabled("%s", p.name.c_str());
        } else if (p.type == MaterialParameterType::Scalar) {
            changed |= ImGui::SliderFloat(p.name.c_str(), &it->value.x, p.range.x, p.range.y);
        } else {
            changed |= ImGui::ColorEdit4(p.name.c_str(), &it->value.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        }
        ImGui::PopID();
    }
    // Values set for names the materials do not have (blueprints, renamed parameters).
    for (const MaterialParameterOverride& o : edited.parameters)
        if (std::none_of(parameters.begin(), parameters.end(), [&](const MaterialParameter& p) { return p.name == o.name; }))
            ImGui::TextDisabled("%s (not in the materials%s)", o.name.c_str(), o.submesh >= 0 ? ", one submesh" : "");
    if (changed && !IsStreamed(e)) { // the inspector's snapshot comparison records the undo step
        registry.Get<MaterialOverrides>(e) = std::move(edited);
        m_Ctx.scene.MarkChanged(e);
    }
}

} // namespace Engine
