#pragma once
#include "Editor/Keys.h"
#include "Editor/Look.h"
#include "Editor/AssetDocument.h"
#include "Editor/RotateGizmo.h"
#include "Engine/Core/InputMap.h"
#include "Engine/Core/WorkBackup.h"
#include "Engine/Assets/AssetHandle.h"
#include "Engine/Assets/Texture.h"
#include "Engine/ECS/Entity.h"
#include "Engine/Audio/SoundCue.h"
#include "Engine/Game/PlayerControl.h"
#include "Engine/Navigation/NavTypes.h"
#include "Engine/Physics/PhysicsMaterial.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/Vulkan/Image.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Frustum.h"
#include "Engine/Scene/SceneChanges.h"
#include "Engine/Terrain/TerrainBrush.h"
#include "Engine/Script/ScriptGraph.h"
#include "Engine/UI/UiSystem.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Engine {

class AssetManager;
struct PrefabLevel;
struct ProjectSettings;
class AudioSystem;
class FileDialog;
class FlyCamera;
class History;
class Input;
class LevelStreamer;
class ParticleEditor;
class AnimGraphEditor;
class MaterialEditor;
class AiSystem;
class AnimationSystem;
class BehaviorEditor;
class ParticleWorld;
class NavigationWorld;
class GameOptions;
struct CookReport;
class ImGuiLayer;
class LoadMonitor;
class LoadWindow;
class PhysicsWorld;
class Project;
class BookWindow;
class RemoteControl;
class Scene;
class SceneRenderer;
class ScriptGraphEditor;
class ScriptSystem;
class SelfUpdater;
class TerrainGeneration;
class TextOverlay;
class Window;
class WindowBar;
struct ScriptComponent;
enum class LightType : std::uint8_t;
enum class PrimitiveShape : std::uint8_t;
struct EditCommand;
struct TerrainGeneratorInput;

struct EditorContext {
    Window&        window;
    Renderer&      renderer;
    Scene&         scene;
    AssetManager&  assets;
    SceneRenderer& sceneRenderer;
    FlyCamera&     camera;
    // Models the editor acquired (scene files, asset browser, primitives). Owned by the
    // application so they outlive the editor (F1 toggle); released on New/Open scene.
    std::vector<ModelHandle>& modelRefs;
    // Optional: Play mode, collider overlay, physics inspector. The editor steps it only while playing.
    PhysicsWorld* physics = nullptr;
    // Optional: visual scripts run while playing (Begin on Play, Update per frame, End on Stop).
    ScriptSystem* scripts = nullptr;
    // Optional: scene audio while playing (Begin on Play, End on Stop), previews, audio settings.
    AudioSystem* audio = nullptr;
    // Optional: the open project (Content browser root, project settings, Build & Run, packaging).
    Project* project = nullptr;
    // Optional: level streaming. Edit mode: sub-levels previewed from the Levels panel (not saved,
    // read-only); play mode: streaming volumes and Load Stream Level as in the player. Its wiring
    // to `scripts` (SetLevelStreamer, unload hook) is the owner's: GameSystems does it.
    LevelStreamer* streaming = nullptr;
    // Optional: particle effects. Simulated every frame (edit mode too, like a live viewport),
    // restarted on Play / Stop; the particle effect window edits them live.
    ParticleWorld* particles = nullptr;
    // Optional: navigation. Edit mode: tiles follow the scene (auto rebuild), baked next to the scene
    // file when it is saved; play mode: crowd agents move. Settings come from the project.
    NavigationWorld* navigation = nullptr;
    // Optional: animation graphs (AnimationController). Run while playing (Reset on Play / Stop);
    // the animation graph window edits them live.
    AnimationSystem* animation = nullptr;
    // Optional: the AI (AiController). Runs while playing (Reset on Play / Stop); the behavior window
    // edits the trees live.
    AiSystem* ai = nullptr;
    // Optional: self-update (Help > Check for updates). Owned by main(), which installs after the exit.
    SelfUpdater* updater = nullptr;
    // Optional: what the program spends its time on (Application::GetLoad), for the Load window.
    LoadMonitor* load = nullptr;
    // ImGui layout file (empty: not saved).
    std::filesystem::path layoutFile = "editor.ini";
    // Optional: remote control for the command line and AI assistants (Edit > Remote control). The
    // user's configuration folder: the switch and what tells programs of this editor are stored there
    // (and the switch Edit > Timesaver monitoring, the appearance and the user's window layouts).
    std::filesystem::path remoteControl{};
    // Copies unsaved work into the project's Saved/Backup now and then, and offers what a crash left there.
    bool backup = false;
    // The menu row may be the window's title bar (WindowBar; the user can choose the system's).
    bool ownFrame = false;
};

enum class PlayState : std::uint8_t { Edit, Playing, Paused };
enum class PlayStart : std::uint8_t { Scene, Camera };

// ImGui editor: dockspace with Viewport (scene rendered into a texture, GPU picking, outline,
// transform gizmo), Hierarchy, Inspector, Renderer settings, Stats and Assets; undo/redo of
// scene edits, multi-selection, duplicate, scene files (JSON), physics Play / Pause / Stop.
// Main thread only; the ImGui dependency stays inside the Editor library.
// How the viewport looks at the scene; all but the first without perspective.
enum class EditorView : std::uint8_t { Perspective, Side, Above, Isometric };
enum class TileTool : std::uint8_t { Brush, Rectangle, Fill, Eraser, Pick };

class Editor {
public:
    explicit Editor(const EditorContext& context);
    ~Editor(); // GPU resources go through the deferred queue; model refs stay with the application

    Editor(const Editor&)            = delete;
    Editor& operator=(const Editor&) = delete;

    // Once per frame, before rendering: ImGui frame, panels, gizmo, hotkeys. dt in seconds.
    void Update(float dt);
    // Fixed-rate tick: steps the physics while playing (or once after StepOnce). In edit mode the
    // bodies only follow the scene (Sync in Update).
    void FixedUpdate(float dt);
    // Scene into the viewport texture, then the UI into the swapchain image. physicsAlpha: time
    // since the last fixed step / fixed step (PhysicsWorld::Interpolate while playing).
    void Render(const FrameContext& frame, float physicsAlpha = 1.0f);

    // Instead of Update and Render while the window is minimized: keeps answering remote control.
    void Idle();

    // Once per frame, before Update: moves the editor camera (viewport navigation) or, while playing,
    // the scene's Player Controller figure. Shows / hides the mouse cursor.
    void UpdateCamera(Input& input, float dt);
    // Play without a figure in the scene: walk through it with a temporary one, from the camera's
    // place (Show menu; saved in the layout file). Off unless the application asks for it.
    void SetPlayFigure(bool enabled) { m_ViewportOptions.figure = enabled; }
    [[nodiscard]] bool FigureActive() const { return m_FigureActive; } // the user controls a figure

    [[nodiscard]] bool ViewportHovered() const { return m_ViewportHovered; }
    [[nodiscard]] bool WantsKeyboard() const;   // a text field or widget is active: skip game hotkeys
    [[nodiscard]] float ViewportAspect() const; // width / height of the viewport panel

    // Selection: the last entry is the primary one (inspector, gizmo pivot).
    [[nodiscard]] Entity                  Selected() const; // primary, NullEntity if none
    [[nodiscard]] std::span<const Entity> Selection() const { return m_Selection; }
    void                                  Select(Entity entity); // single selection; NullEntity clears
    void                                  ToggleSelection(Entity entity);
    // Box selection (viewport drag): meshes whose world-bounds center and lights whose position
    // project into the rectangle (viewport pixels). additive: added to the selection.
    void SelectInRect(glm::vec2 min, glm::vec2 max, bool additive);

    // What the viewport gizmo moves besides the selection's transform (toolbar / inspector): a Nav
    // Link's start or end point (undoable, one step per drag) or, while playing, the target of an IK
    // goal of the selected Animation Controller (runtime only, like AnimationSystem::SetIkTarget;
    // Stop forgets it). Falls back to the transform while the selection has nothing to move.
    enum class GizmoTarget : std::uint8_t { Transform, LinkStart, LinkEnd, IkGoal };
    void SetGizmoTarget(GizmoTarget target, std::string_view ikGoal = {});
    [[nodiscard]] GizmoTarget CurrentGizmoTarget() const { return m_GizmoTarget; }
    // World position the target gizmo sits at; nullopt when it does not apply to the selection.
    [[nodiscard]] std::optional<glm::vec3> GizmoTargetPosition() const;
    // The same as a gizmo drag to `world` (tests, scripted tools). False: nothing to move.
    bool MoveGizmoTarget(const glm::vec3& world);

    // Bone overlay (toolbar "Bones"): the skeletons of selected model instances; a click on a joint
    // selects its node entity. DrawnBones: joints drawn in the last frame.
    void SetShowBones(bool show) { m_ShowBones = show; }
    [[nodiscard]] std::size_t DrawnBones() const { return m_DrawnBones; }

    // Edit operations (menu / hotkeys), all undoable.
    Entity CreatePrimitiveEntity(PrimitiveShape shape); // Add menu: with a static collider
    Entity CreatePlayerEntity();                        // Add > Player Character: a Player Controller with a body
    // Add > Guard: a figure with an AI that patrols a route, chases and searches (Content/AI/Guard.ubt);
    // walkable ground bounds when the scene has none. NullEntity: the behavior file cannot be written.
    Entity CreateGuardEntity();
    Entity CreatePatrolRoute(const glm::vec3& around, bool undoStep = true); // an entity with four points
    void DuplicateSelection(); // Ctrl+D
    void DeleteSelection();    // Del
    bool Undo();               // Ctrl+Z
    bool Redo();               // Ctrl+Y, Ctrl+Shift+Z
    [[nodiscard]] bool CanUndo() const;
    [[nodiscard]] bool CanRedo() const;
    [[nodiscard]] bool HasUnsavedChanges() const;
    [[nodiscard]] const std::string& UndoLabel() const; // "" if nothing to undo

    // Play mode: Play snapshots the scene and starts the simulation, Stop restores the snapshot
    // (selection kept by UUID). No undo history while playing; scene files are locked.
    [[nodiscard]] const std::vector<SceneChange>& ChangesSinceSaving(); // while playing: those before Play
    [[nodiscard]] PlayState GetPlayState() const { return m_PlayState; }
    // From Edit: snapshot + simulate; from Paused: resume. Camera: the scene's figure (or the editor's, if the scene has
    // none) starts on the ground below the editor camera and looks the same way.
    void                    Play(PlayStart start = PlayStart::Scene);
    void                    Pause();
    void                    Stop();     // back to the snapshot
    // UI automation (tests): input for the next frame, in places on the screen (as all of ImGui). Keys: "Enter", "Escape",
    // "Delete", "Tab", "Up", "Down", "Ctrl" (the modifier), "0".."9" and the letters "A".."Z". Double clicks may be slow
    // (several frames apart).
    void SimulateMouse(glm::vec2 position, int button = -1, bool down = false);
    void SimulateKey(std::string_view key, bool down);
    void SimulateText(std::string_view utf8);
    [[nodiscard]] std::string WindowTitle() const; // project and scene, * with unsaved changes
    void FocusViewport() { m_FocusViewport = 1; } // brings the viewport tab to front next frame
    void ExpandAudioMixer() { m_ExpandAudioMixer = true; } // opens the Renderer panel's Audio sections once (UI tests)
    void ExpandRenderingSections() { m_ExpandRendering = true; } // TAA / SSR / decals / fog sections once (UI tests)
    // The scene image of the viewport on the screen (x, y, width, height); without a size while hidden.
    [[nodiscard]] glm::vec4 ViewportRect() const;

    // Project: (re)loads the blueprint types / interfaces / libraries of the content directory
    // (ScriptRegistry); done at start and before play. Returns the problems found.
    std::vector<std::string> ReloadScriptRegistry();
    // Edit mode: runs the construction scripts again (after edits / Undo / Open automatically).
    void RunConstructionScripts();
    // While playing: replaces the play scene by a scene file (scripts' Open Level); Stop returns
    // to the edited scene. False if the file does not load (the current level stays).
    bool PlayLevel(const std::filesystem::path& scene);
    void                    StepOnce(); // paused: one fixed step

    // Blueprint (visual script) editor window.
    [[nodiscard]] ScriptGraphEditor& Blueprints() { return *m_Graphs; }
    // Particle effect window (.uparticle).
    [[nodiscard]] ParticleEditor& Particles() { return *m_ParticleEditor; }
    // Animation graph window (.uanim).
    [[nodiscard]] AnimGraphEditor& AnimGraphs() { return *m_AnimGraphEditor; }
    [[nodiscard]] BehaviorEditor&  Behaviors() { return *m_BehaviorEditor; }
    [[nodiscard]] MaterialEditor&  MaterialWindow() { return *m_MaterialEditor; }
    // The documents of the small asset windows (tests, scripted tools).
    [[nodiscard]] AssetDocument<PhysicsMaterialData>& PhysicsMaterialWindow() { return m_PhysicsMaterial; }
    [[nodiscard]] AssetDocument<SoundCue>&            SoundCueWindow() { return m_SoundCue; }
    [[nodiscard]] AssetDocument<BlueprintTypeDef, BlueprintTypeEqual>& BlueprintTypeWindow() { return m_BlueprintType; }

    // Project: Content browser root (the project's Content/, else the working directory), Build &
    // Run (saves, starts UnginePlayer with the project), packaging into a standalone game folder.
    [[nodiscard]] std::filesystem::path ContentRoot() const;
    bool BuildAndRun();
    bool PackageProject(const std::filesystem::path& outputDirectory); // blocking (StartPackaging + wait)
    // Background packaging (Build > Package project): a progress window shows the step and offers
    // Cancel; the report window opens when it ends. False if one is running or there is no project.
    // patch: Patch_<n>.upak against the game already packaged into outputDirectory (PackagePatch).
    // dlc: DLC_<name>.upak from Content/DLC/<name>/ instead (PackageDlc).
    bool StartPackaging(const std::filesystem::path& outputDirectory, bool patch = false, const std::string& dlc = {});
    [[nodiscard]] bool  PackagingBusy() const { return m_PackageWorker.joinable(); } // until its result is shown
    [[nodiscard]] float PackagingProgress() const { return m_PackageProgress.load(std::memory_order_relaxed); }
    void                CancelPackaging() { m_PackageCancel.store(true, std::memory_order_relaxed); }
    // Cook report of the last packaging (null before), shown in the "Package report" window.
    [[nodiscard]] const CookReport* PackageReport() const { return m_PackageReport.get(); }
    // Navigation: rebuilds every tile now and saves the baked file next to the scene (if saved).
    void BakeNavigation();
    // Test path of the Navigation window (between two points; the window shows length and corners).
    void SetNavigationTestPath(const glm::vec3& start, const glm::vec3& end);
    [[nodiscard]] const NavPath& NavigationTestPath() const { return m_NavPath; }
    bool SaveAll(); // scene (if it has a file) + open blueprints
    // Something would be lost by closing: scene, Blueprints, open asset windows, project settings.
    [[nodiscard]] bool AnythingUnsaved() const;

    // --- Automatic backup (Backup.cpp, EditorContext::backup) ---
    // Copies everything unsaved now. False: it could not be written (status line).
    bool BackUpNow();
    // Minutes between backups while something is unsaved; 0: off. Kept in the layout file.
    void              SetBackupMinutes(int minutes);
    [[nodiscard]] int BackupMinutes() const { return m_BackupMinutes; }
    // What a crashed editor left (asked about at the start): put it back, or throw it away.
    [[nodiscard]] bool BackupFound() const { return m_FoundBackup.has_value(); }
    bool               RestoreBackup();
    void               DiscardBackup();

    // Where the windows are (View > Window layout): ready-made ones, and own ones by name (for all projects of this user).
    enum class WindowLayout : std::uint8_t { Standard, TwoD, Blueprint, Landscape };
    void                                   SetLayout(WindowLayout layout);
    [[nodiscard]] std::vector<std::string> SavedLayouts() const;
    bool                                   SaveLayout(const std::string& name); // replaces the one with this name
    bool                                   LoadLayout(const std::string& name);
    bool                                   DeleteLayout(const std::string& name);
    void                                   ChangeLook(const Ui::Look& look); // + saved for this user

    [[nodiscard]] int CurrentTool() const { return static_cast<int>(m_GizmoOperation); } // 0 move, 1 rotate, 2 scale

    [[nodiscard]] BookWindow& LearningBook() { return *m_Book; }
    // As ShowWindow; the window's title.
    std::optional<std::string> OpenWindow(std::string_view name);
    bool CloseWindow(std::string_view name); // false: unknown
    [[nodiscard]] LoadWindow& LoadPanel() { return *m_Load; }

    // Edit > Keys: waits for the new key of a command (its window opens).
    void ChooseKey(Keys::Command command, std::size_t slot);

    // Brings a window to the front: "terrain", "content", "blueprint", "navigation", "levels", "renderer", "hierarchy",
    // "inspector", "stats", "assets", "project-settings" (`UngineEditor --window`). False: no such window.
    bool ShowWindow(std::string_view name);
    // Terrain: a new .uterrain (Content/Terrains, saved at once) placed as an entity, + undo.
    Entity CreateTerrain(const glm::vec3& position);
    Entity PlaceTerrain(const std::filesystem::path& file, const glm::vec3& position); // existing .uterrain, + undo
    // Brush of the Terrain window (tool off: the viewport selects as usual).
    [[nodiscard]] TerrainBrush& TerrainBrushSettings() { return m_TerrainBrush; }
    void SetTerrainToolEnabled(bool enabled) { m_TerrainToolOn = enabled; }
    [[nodiscard]] bool TerrainToolActive() const; // enabled, editing, a terrain selected
    // One brush stroke on the selected terrain through world points (as if dragged), one undo step.
    bool ApplyTerrainStroke(std::span<const glm::vec3> worldPoints, float secondsPerPoint = 0.1f);
    // Generates the selected terrain from its recipe (TerrainData::generator) in the background; the
    // result is one undo step. False: no terrain, no recipe or playing.
    bool               GenerateTerrainHeights();
    [[nodiscard]] bool TerrainGenerationBusy() const;
    // Writes every edited (dirty) terrain used by the scene; false if one failed.
    bool SaveTerrains();
    // Window close request: true if the application may quit now; with unsaved changes it asks
    // (Save all / Discard / Cancel) and closes the window itself once decided.
    bool ConfirmQuit();
    // Content browser actions (also double-click / drag & drop).
    void OpenAsset(const std::filesystem::path& file); // scene, blueprint or model (instantiated)
    // Animation Controller on the model instance the entity belongs to (added if missing), + undo.
    // False when the entity is not part of a model instance.
    bool AssignAnimGraph(Entity entity, const std::filesystem::path& graph);
    void AssignBehavior(Entity entity, const std::filesystem::path& behavior); // adds the AI Controller
    // A .umat / .uminst on the entity's meshes (submesh -1: every submesh; empty path: the model's
    // material again). Meshes below the entity (model roots) too. Undoable; false without a mesh.
    bool AssignMaterial(Entity entity, const std::filesystem::path& material, int submesh = -1);
    void DrawMaterialSlots(Entity entity); // inspector (Mesh Renderer)
    // Import (copied in the background into `directory`, which must be inside ContentRoot();
    // a .gltf brings its external files along): false if rejected, see Status().
    bool ImportContent(const std::filesystem::path& source, const std::filesystem::path& directory);
    [[nodiscard]] bool ContentImportBusy() const { return m_ImportWorker.joinable(); } // until its result is shown
    // Move / rename a file or folder below ContentRoot() (the target too). References follow: the
    // stored files (AssetPaths.h: scenes, prefabs, blueprints, glTF, materials, effects, ...), the
    // open scene, open documents (unsaved edits kept), the start scene and loading screen. One
    // undo step (Undo moves it back and reverts the repairs). Refused while playing. False: nothing
    // changed (see Status()).
    bool MoveContent(const std::filesystem::path& source, const std::filesystem::path& target)
    {
        return RelocateContentAsset(source, target);
    }
    // Rename in place (the content browser's Rename): a plain name, no separators, "." or "..".
    // A name differing only in case works on case-insensitive file systems too.
    bool RenameContent(const std::filesystem::path& item, const std::string& newName);
    // Delete a file or folder below ContentRoot() (a scene takes its baked navmesh along). With a
    // project it moves to Saved/Trash (kept for kTrashDays) and Undo restores it, the start scene
    // included; without a project it is deleted for good. Open documents of deleted files are
    // closed; one with unsaved changes refuses the delete. False: nothing changed (see Status()).
    bool DeleteContent(const std::filesystem::path& target);
    static constexpr int kTrashDays = 7;
    [[nodiscard]] const std::string& Status() const { return m_Status; } // last file operation
    void ShowRemoteControl(); // Edit > Remote control
    // Part of a streamed sub-level (preview or play): shown read-only, never saved.
    [[nodiscard]] bool IsStreamed(Entity entity) const;

    // Scene files. New/Open replace the scene and release the editor's model refs.
    void NewScene();
    bool OpenScene(const std::filesystem::path& file); // false: error (logged, scene unchanged)
    bool SaveScene(const std::filesystem::path& file);
    [[nodiscard]] const std::filesystem::path& ScenePath() const { return m_ScenePath; }

    // Prefabs (undoable; writing a prefab file is not undone). Errors go to the status line.
    bool   CreatePrefabFrom(Entity root, const std::filesystem::path& file); // the subtree becomes an instance
    Entity PlacePrefab(const std::filesystem::path& file, const glm::vec3& position);
    enum class PrefabOp { Apply, Revert, Unlink };
    // Apply / Unlink: the instance of `entity`; Revert: `key` of `entity` (empty: all of it, or the
    // whole instance for its root). Apply `level`: the prefab of PrefabLevels(entity)[level] (0 =
    // the instance's own, higher = the nested prefab the entity comes from).
    bool RunPrefabOp(PrefabOp op, Entity entity, const std::string& key = {}, std::size_t level = 0);
    // Frames the selection in the editor camera (F; an undo step of the editor view).
    void FocusSelected();
    void FrameSelection(); // the same without the undo step
    // The ray under the cursor in a viewport at x, y, and where something dropped there goes: the mesh, else the
    // ground, else (2D view from the side) the plane z = 0.
    [[nodiscard]] ViewRay   CursorRay(float x, float y, float width, float height) const;
    [[nodiscard]] CameraData ShownCamera(float aspect) const; // the viewport's: the editor's or the game's
    [[nodiscard]] glm::vec3 DropPoint(const ViewRay& ray, bool onMeshes) const;
    // 2D (SpriteTools.cpp).
    [[nodiscard]] std::optional<EditorView> CurrentView() const { return ViewOf(m_Ctx.camera); } // none: turned by hand
    [[nodiscard]] static std::optional<EditorView> ViewOf(const FlyCamera& camera); // nullopt: turned by hand
    void                                    SetView(EditorView view); // + undo
    Entity CreateSpriteEntity(const std::filesystem::path& image, const glm::vec3& position); // + undo, selected
    [[nodiscard]] std::optional<Entity> PickSprite(const ViewRay& ray) const;
    void DrawSpriteOverlay(float x, float y, float width, float height); // outlines of the selected ones
    // Tile maps (TileTools.cpp). The new one stands or lies as the view shows it; all + undo, selected.
    Entity CreateTileMapEntity(const std::filesystem::path& image = {});
    Entity AddTileLayer(); // an empty one with the settings of the selected one, drawn over it
    void   SetTileTool(std::optional<TileTool> tool) { m_TileTool = tool; } // none: the viewport selects as usual
    [[nodiscard]] TileStamp& TileBrush() { return m_TileBrush; }
    [[nodiscard]] bool       TileToolActive() const; // a tool chosen, editing, a tile map selected
    bool UseTileTool(glm::ivec2 from, glm::ivec2 to, bool erase = false); // as if dragged; one undo step, false: nothing changed

    // A new variant of the prefab `base` next to it ("<name>_Variant.uprefab"); empty on failure.
    std::filesystem::path CreatePrefabVariantOf(const std::filesystem::path& base);
    // A new blueprint inheriting from `parent` next to it ("<name>_Child.ugraph", no own event
    // nodes: the parent's run), opened in the Blueprint window; empty on failure.
    std::filesystem::path CreateChildBlueprint(const std::filesystem::path& parent);

private:
    friend class BookWindow;    // the steps of the learning book
    friend class RemoteControl; // runs the commands of other programs

    enum class GizmoOperation { Translate, Rotate, Scale };
    struct ViewportOptions { // [Viewport][Controls] in the layout file
        bool  hint     = true;  // the controls are written in the viewport
        bool  figure   = false; // SetPlayFigure
        float practice = 0.0f;  // seconds spent moving with the hint shown: it hides itself after a while
    };
    static void RegisterViewportSettings(ViewportOptions& options);
    struct StateEdit {
        std::uint64_t uuid = 0;
        std::string   before;
    };

    // Layout and panels
    void BuildLayout(unsigned int dockspace, WindowLayout layout); // an ImGuiID
    void DrawMenuBar();
    void DrawToolbar();   // save, undo, play controls
    void DrawStatusBar(); // last message, frame rate
    void SaveSceneOrAsk();
    void DrawViewport();
    void DrawLookMenu(); // in the viewport's toolbar
    [[nodiscard]] bool GizmoInUse() const;
    bool TurnWithGizmo(const glm::mat4& view, const glm::mat4& projection, const glm::vec4& rect, bool local, bool enabled, glm::mat4& matrix);
    void DrawGizmo(float x, float y, float width, float height);
    void DrawControlsHint(float x, float y, float width, float height);
    bool UpdateFigure(Input& input, float dt); // false: no figure is played
    // Play / Open Level, before the scripts begin: takes over the scene's figure or, if none is there
    // and one is needed, a temporary one below `from`.
    void BeginFigure(const FlyCamera& from);
    // The scene's own one (PlayStart::Camera); false: no ground. With streamed levels it waits at the camera for theirs.
    bool PlaceFigureBelow(const FlyCamera& from);
    void WaitForGround(float dt);
    void SpawnPlayFigure();
    void DropPlayFigureIfNotNeeded();
    [[nodiscard]] bool SceneMovesItself();     // blueprints control a character or a camera
    void FollowGameCamera();                   // the editor camera takes over the view of the primary camera
    [[nodiscard]] glm::vec3 NavigationPivot(bool selection) const; // selection center or what the view center shows
    // Light icons (click selects), range sphere / spot cone of the selected light. True: an icon was hit.
    bool DrawLightOverlay(float x, float y, float width, float height, bool clicked);
    void DrawBvhOverlay(float x, float y, float width, float height);
    void DrawColliderOverlay(float x, float y, float width, float height);
    void DrawJointOverlay(float x, float y, float width, float height); // frames, bodies, limits
    // Local bounds of the entity's MeshRenderer mesh (collider fitting); nullopt without a ready mesh.
    [[nodiscard]] std::optional<std::pair<glm::vec3, glm::vec3>> MeshBounds(Entity entity) const;
    // World bounds of the selection (meshes in the selected subtrees); nullopt if there are none.
    [[nodiscard]] std::optional<Aabb> SelectionBounds() const;
    // Where new objects go: the surface under the viewport center, else in front of the camera.
    [[nodiscard]] glm::vec3 PlacementPoint(float distance) const;
    void DrawHierarchy();
    void DrawHierarchyNode(Entity entity);
    void DrawInspector();
    void DrawRendererSettings();
    void DrawStats();
    void DrawAssets();
    void DrawModelAssets(ModelHandle& toRelease);
    void DrawTextureAssets();
    void DrawSoundAssets();
    void DrawAudioSettings(); // mixer + occlusion (saved with the project)
    // Audio source icons (click selects), distance spheres of selected sources, reverb zone boxes.
    bool DrawAudioOverlay(float x, float y, float width, float height, bool clicked);
    [[nodiscard]] std::uint64_t TexturePreview(TextureHandle handle); // ImTextureID, 0: none
    void ReleaseTexturePreviews(bool all); // all: shutdown; else those not shown this frame / outdated
    void DrawDialogs();
    void DrawPrefabHeader(Entity entity);         // inspector: prefab of the entity, overrides, actions
    void DrawPrefabApplyLevels(Entity entity, const std::vector<PrefabLevel>& levels); // menu items: Apply to each level
    void DrawScriptVariables(ScriptComponent& script); // inspector: exposed variables of the graph
    // The graph of a script file: the open editor document (unsaved edits) or the file (cached by mtime).
    [[nodiscard]] const ScriptGraph* GraphFor(const std::string& file);
    // Instance roots `uuids` (whole subtrees) were rebuilt: undo restores `before`.
    // A prefab file written by the step (empty path: none).
    struct PrefabText {
        std::filesystem::path file;
        std::string           before, after;
    };
    void PushSubtreesChange(std::string label, const std::vector<std::uint64_t>& uuids, std::string before, PrefabText file = {});
    bool SwapSubtrees(const std::vector<std::uint64_t>& roots, const std::string& snapshot); // false: the scene is as before
    bool SwapPrefabText(const PrefabText& file, const std::string& from, const std::string& to);
    bool RunHistory(bool (History::*step)());
    [[nodiscard]] std::vector<Entity> OutermostRoots(const std::vector<std::uint64_t>& uuids) const;
    void DrawLevels();             // streaming volumes and sub-levels (preview load / unload)
    void DrawNavigation();         // Navigation window: overlay, bake, auto rebuild, test path, stats
    void DrawNavigationInspector(Entity entity); // inspector sections of the Nav* components
    void DrawAiInspector(Entity entity);         // AI Controller, AI Target
    void DrawSpriteInspector(Entity entity);     // Sprite, Sprite Animator
    void DrawTileMapInspector(Entity entity);
    void DrawTilePalette(TileMap& map);
    static void SetTileSolid(TileMap& map, std::uint16_t tile, bool solid);
    [[nodiscard]] std::uint64_t PaletteTexture(const TileMap& map); // ImTextureID, 0: none (yet)
    void ReleasePalette();
    bool UpdateTilePainting(float x, float y, float width, float height, bool clicked); // true: the click is used
    void BeginTileStroke(glm::ivec2 cell, bool erase);
    void TileDab(glm::ivec2 cell);
    void EndTileStroke();
    void DrawAiOverlay(float x, float y, float width, float height); // sight, awareness, last known places, routes
    void AddFigureBody(Entity entity, const glm::vec4& body, const glm::vec4& visor); // primitives to look at
    void DrawNavigationOverlay(float x, float y, float width, float height); // navmesh, links, agents, test path
    void SaveNavigation(const std::filesystem::path& scene); // bakes next to a saved scene (none: removes the file)
    void LoadNavigation(const std::filesystem::path& scene); // fresh navmesh + the scene's baked file
    // Bounced light computed beforehand (Main.ugi next to Main.scene.json).
    void LoadBouncedLight(const std::filesystem::path& scene);
    void SaveBouncedLight(const std::filesystem::path& scene);
    void UpdateBouncedLight(); // takes a finished computation
    void DrawBouncedLightSettings();
    void UpdateNavigationTestPath();
    void DrawTerrainTools();       // Terrain window: brushes, layers, foliage, settings, import / export
    void DrawTerrainInspector(Entity entity);
    bool UpdateTerrainBrush(float x, float y, float width, float height, bool clicked); // true: the click was the brush's
    void BeginTerrainStroke(Entity terrain);
    void TerrainDab(const glm::vec3& world, float dt);
    void EndTerrainStroke();
    void CommitTerrainSettings(); // layer / foliage / size edits of the window -> one undo step
    void CommitTerrainEdit();     // the open edit (settings, generated heights) of m_TerrainEditPath -> an undo step
    void FlushTerrainEdit();      // the same at once: stops the generator (undo, a stroke, another terrain)
    void ResetTerrainEdit();      // forgets the open edit (data replaced: revert, scene change, moved files)
    void PushTerrainState(std::string label, const std::string& path, std::shared_ptr<TerrainData> before); // whole data
    struct TerrainGrid {          // undo of generated terrains; empty: dropped (memory budget)
        std::vector<std::uint16_t> heights;
        std::vector<std::uint8_t>  splat;
    };
    std::shared_ptr<TerrainGrid> CaptureTerrainGrid(const TerrainData& data);
    void DrawTerrainGenerator(TerrainData& data, const std::string& path);
    void DrawTerrainMap(const TerrainData& data, const std::string& path);
    void ReleaseTerrainMap();
    void MarkTerrainGenerated(const TerrainData& data); // its heights are up to date with its recipe
    void StartTerrainGeneration(const std::string& path, const TerrainData& data);
    void UpdateTerrainGeneration(const std::string& path, TerrainData& data); // takes results, live preview
    [[nodiscard]] bool TerrainLivePending(const std::string& path, const TerrainData& data) const;
    void RebaseTerrainSettings(const std::string& path); // undo / redo / strokes changed it: the new baseline
    void DiscardTerrainEdits();   // unsaved terrain edits go (scene change)
    void HandleTerrainDialog(int purpose, const std::filesystem::path& file); // import / export / layer paths / assign
    [[nodiscard]] std::string StreamedLevelOf(Entity entity) const; // level file of a streamed entity, else empty
    void DrawStreamingOverlay(float x, float y, float width, float height); // volume boxes
    void DrawContentBrowser();
    void SelectContentFile(const std::filesystem::path& file);
    void ReleaseContentPreview();
    void ImportContentFile(const std::filesystem::path& source);
    void UpdateContentImport();
    void UpdatePackaging();         // collects a finished background packaging
    void DrawPackagingProgress();
    bool RelocateContentAsset(const std::filesystem::path& source, const std::filesystem::path& target);
    // The move and every repair (Undo / Redo run it in either direction). sceneChanged: entities
    // of the open scene were repaired. False: nothing changed.
    bool PerformRelocation(const std::filesystem::path& source, const std::filesystem::path& target, bool& sceneChanged);
    void RelocateOpenDocuments(const std::filesystem::path& from, const std::filesystem::path& to, bool directory);
    // Closes the open documents of `target` (a file, or the files below a folder); false (nothing
    // closed) when one of them has unsaved changes.
    bool CloseDocumentsOf(const std::filesystem::path& target);
    void PurgeTrash(); // Saved/Trash entries older than kTrashDays
    void DrawProjectSettings();
    void DrawPackageReport();
    // The small asset windows; true: the window has the keyboard focus (Ctrl+Z / Y / S are its own).
    bool DrawBlueprintTypes();
    bool DrawPhysicsMaterial();
    bool DrawSoundCue();
    void WriteBlueprintType() const; // the file only; throws
    bool SaveBlueprintType();
    bool SavePhysicsMaterialWindow();
    bool SaveSoundCueWindow();
    void OpenTypeFile(const std::filesystem::path& file);
    void RefreshContent();
    void UpdatePendingInstances(); // models opened from the content browser: instantiate when ready
    void HandleHotkeys();
    void EnsureViewportTarget(std::uint32_t width, std::uint32_t height);
    void ApplyPendingEdits(); // deletes / reparents requested while the hierarchy was drawn
    void UpdateSelectionOverlay();

    // Selection helpers
    [[nodiscard]] bool                IsSelected(Entity entity) const;
    [[nodiscard]] std::vector<Entity> SelectionRoots() const; // selected, without selected ancestors and streamed entities
    void                              SelectFromClick(Entity entity, bool additive);
    void                              ValidateSelection();

    // Settings undo: renderer / physics settings (saved with the scene), project settings and the
    // editor view (viewport overlays, debug view, camera fields and jumps; not part of the scene).
    // Compared every frame after the panels; a change becomes one step once no widget is active.
    struct ViewState {
        bool          lights = true, bvh = false, colliders = true, audio = true, particles = true;
        bool          volumes = true, navMesh = true, ai = true, gameCamera = false, bones = false;
        int           bvhDepth  = 8;
        std::uint32_t debugView = 0;
        bool          operator==(const ViewState&) const = default;
    };
    struct CameraFields {
        float fovY = 0.0f, nearPlane = 0.0f, moveSpeed = 0.0f;
        bool  operator==(const CameraFields&) const = default;
    };
    struct CameraPose {
        glm::vec3 position{0.0f};
        float     yaw = 0.0f, pitch = 0.0f;
        float     viewHeight = 0.0f;
    };
    [[nodiscard]] ViewState    CaptureView() const;
    void                       ApplyView(const ViewState& view);
    [[nodiscard]] CameraFields CaptureCameraFields() const;
    [[nodiscard]] CameraPose   CaptureCameraPose() const;
    void                       TrackSettings();
    void                       ResetSettingsBaselines(); // the scene was loaded / replaced: no step
    void                       PushCameraJump(std::string label, const CameraPose& before);
    void                       TrackCameraFieldEdit(const CameraFields& before); // after each camera field widget
    std::string                      m_RendererBaseline, m_PhysicsBaseline;
    std::string                      m_FreshRenderer, m_FreshPhysics; // a scene without own settings has these, not those of the one before
    std::shared_ptr<ProjectSettings> m_ProjectBaseline;
    std::optional<ViewState>         m_ViewBaseline;
    std::optional<CameraFields>      m_CameraEditBefore;

    // Commands
    void   PushCommand(EditCommand command);
    void   PushStateChange(std::string label, std::vector<StateEdit> before); // after = current states
    void   PushCreated(std::string label, std::span<const Entity> roots);     // already created
    Entity CreateEntity(std::string name, Entity parent);                     // + undo
    Entity CreateLight(LightType type, Entity parent);                        // + undo
    void   Reparent(Entity child, Entity parent);                             // keeps the world transform, + undo
    void   AssignScript(Entity entity, const std::filesystem::path& graph);  // Script component, + undo
    void   AssignSound(Entity entity, const std::filesystem::path& sound);   // Audio Source (added if missing), + undo
    Entity CreateAudioEntity(const std::filesystem::path& sound, const glm::vec3& position); // + undo
    void   AssignEffect(Entity entity, const std::filesystem::path& effect); // Particle System (added if missing), + undo
    Entity CreateParticleEntity(const std::filesystem::path& effect, const glm::vec3& position); // + undo
    // Particle system icons (click selects), bounds of the selected one's particles.
    bool DrawParticleOverlay(float x, float y, float width, float height, bool clicked);
    bool DrawBoneOverlay(float x, float y, float width, float height, bool clicked);
    void   DestroyByUuids(std::span<const std::uint64_t> uuids);
    void   DeleteEntities(std::span<const Entity> roots); // + undo; none of them below another
    [[nodiscard]] std::uint64_t UuidOf(Entity entity) const;

    // Scene files
    void RequestSceneChange(std::function<void()> action); // asks first when there are unsaved changes
    void ReleaseModelRefs();

    EditorContext               m_Ctx;
    bool                        m_ShowLoad = false; // saved in the layout file, which m_ImGui still writes when it goes
    std::unique_ptr<ImGuiLayer> m_ImGui;
    std::unique_ptr<LoadWindow> m_Load;
    std::unique_ptr<TextOverlay> m_UiOverlay;
    UiSystem                     m_UiSystem;
    std::vector<UiEvent>         m_UiEvents; // runtime UI while playing: handed to the scripts in Update
    std::unique_ptr<History>    m_History;
    std::unique_ptr<FileDialog> m_FileDialog;
    std::unique_ptr<ScriptGraphEditor> m_Graphs;
    std::unique_ptr<TerrainGeneration> m_TerrainGeneration;
    std::unique_ptr<ParticleEditor>    m_ParticleEditor;
    std::unique_ptr<AnimGraphEditor>   m_AnimGraphEditor;
    std::unique_ptr<BehaviorEditor>    m_BehaviorEditor;
    std::unique_ptr<MaterialEditor>    m_MaterialEditor;

    bool                               m_AlwaysProfile = false; // Edit > Timesaver monitoring
    std::unique_ptr<BookWindow>        m_Book;
    std::unique_ptr<WindowBar>         m_WindowBar;
    std::unique_ptr<RemoteControl>     m_Remote; // null without EditorContext::remoteControl
    std::function<void(CapturedFrame)> m_ViewportCapture; // wanted picture of the next drawn viewport

    // Viewport render target (RGBA8 sRGB, sampled by ImGui).
    Image         m_ViewportImage;
    std::uint64_t m_ViewportTexture = 0; // ImTextureID
    struct Preview {
        std::uint64_t texture  = 0; // ImTextureID
        std::uint32_t revision = 0; // texture content it shows
        bool          used     = false; // drawn this frame
    };
    std::unordered_map<TextureHandle, Preview> m_TexturePreviews; // Assets panel thumbnails
    glm::vec4     m_ViewportRect{0.0f};
    bool          m_ViewportHovered = false;
    bool          m_ViewportVisible = false; // drawn this frame (else the scene render is skipped)
    int           m_FocusViewport   = 0; // frames until the viewport tab is brought to front
    bool          m_ExpandAudioMixer = false;
    bool          m_ExpandRendering  = false;
    bool          m_ViewportFocused = false;
    bool          m_PickAdditive    = false; // a pick request is pending: Ctrl was held
    // Left button pressed in the viewport: click (pick on release) or box selection (dragged).
    bool      m_ViewportPress = false;
    bool      m_BoxSelecting  = false;
    glm::vec2 m_PressPos{0.0f}; // viewport pixels

    std::vector<Entity> m_Selection;
    std::vector<Entity> m_PendingDelete;              // hierarchy context menu
    struct PendingPrefabOp {
        PrefabOp      op;
        std::uint64_t uuid = 0;
        std::string   key;
        std::size_t   level = 0;
    };
    std::optional<PendingPrefabOp> m_PendingPrefabOp; // after the panels (they read the entities)
    double                         m_PrefabPollTime = 0.0; // last RefreshPrefabInstances (ImGui time)
    std::string                    m_NewTag;               // inspector: tag being typed
    std::map<std::string, std::pair<std::filesystem::file_time_type, ScriptGraph>> m_GraphCache;
    bool m_DebugPauseAudio = false; // audio paused because the script debugger stopped
    bool                m_PendingDuplicate = false;   // hierarchy context menu
    Entity              m_ReparentChild = NullEntity; // drag & drop in the hierarchy
    Entity              m_ReparentTo    = NullEntity; // NullEntity: make it a root
    bool                m_ReparentPending = false;
    GizmoOperation      m_GizmoOperation  = GizmoOperation::Translate;
    bool                m_GizmoLocal      = true;
    bool                m_ShowLightIcons  = true;
    bool                m_ShowBvh         = false; // BVH nodes + selection bounds in the viewport
    int                 m_BvhDepth        = 8;
    bool                m_ShowColliders   = true;
    bool                m_EditJointAnchor = false; // the gizmo moves the selected joint's anchor
    bool                m_ShowAudio       = true; // audio source icons / ranges, reverb zones
    bool                m_ShowBones       = false; // skeletons of selected model instances
    std::size_t         m_DrawnBones      = 0;
    bool                m_ShowParticles   = true; // particle system icons / bounds
    bool                m_GameCamera      = false; // viewport renders through the scene's primary camera

    // Viewport navigation
    ViewportOptions        m_ViewportOptions;
    CameraNavigation::Drag m_NavDrag = CameraNavigation::Drag::None;
    glm::vec3              m_NavPivot{0.0f};
    int                    m_NavPanButton = 2; // which button pans (middle; right in views without perspective)
    bool                   m_NavKeysBlocked = false; // Ctrl was held with them (a shortcut): until they are up

    // The played figure
    PlayerControl             m_Player;
    bool                      m_FigureActive  = false;
    Entity                    m_PlayFigure    = NullEntity; // the temporary one
    glm::vec3                 m_PlayFigureSpawn{0.0f};
    std::string               m_FigureProblem;  // why there is none (hint)
    FlyCamera                 m_FigureFrom;     // where the temporary one starts
    PlayStart                 m_PlayStart = PlayStart::Scene;
    std::optional<Transform>  m_FigureHome; // while it waits: where the scene has it
    float                     m_FigureRetry = 0.0f; // seconds left to look for ground (streamed levels)
    std::optional<FlyCamera>  m_EditCamera;     // the editor's camera while a figure is played

    // Play mode
    PlayState   m_PlayState = PlayState::Edit;
    std::string m_PlaySnapshot; // whole scene before Play
    std::vector<ModelHandle> m_PlayModels; // of levels opened by scripts while playing (released at Stop)
    std::uint64_t            m_ConstructedRevision = ~std::uint64_t{0}; // History revision construction scripts ran for
    std::uint64_t            m_ConstructedGraphs   = 0; // graph editor revision they ran for
    double                   m_LastConstruction    = -1.0; // ImGui time of the last run (throttle while dragging)
    bool        m_StepRequested = false;

    // Edits in progress: gizmo drag, inspector widget (one undo step each when they end).
    std::optional<std::vector<StateEdit>> m_GizmoEdit;
    Entity                 m_GizmoEntity = NullEntity; // whose gizmo was drawn last
    RotateGizmo            m_RotateGizmo;              // moving and scaling: ImGuizmo
    GizmoTarget              m_GizmoTarget = GizmoTarget::Transform;
    std::string              m_IkGizmoGoal;                // GizmoTarget::IkGoal
    Entity                   m_IkGizmoEntity = NullEntity; // the controller m_IkGizmoTarget was set on
    std::optional<glm::vec3> m_IkGizmoTarget;              // world, last value given to SetIkTarget
    bool DrawTargetGizmo(const glm::mat4& view, const glm::mat4& projection); // false: not applicable
    std::optional<std::vector<StateEdit>> m_InspectorEdit; // primary first, then the multi-edited others
    std::string                           m_InspectorFrameState; // primary entity at the start of the inspector

    // Euler angles shown in the inspector: kept while the rotation is only edited through them, so
    // dragging past +-90 degrees does not flip (quaternion -> Euler is not unique).
    Entity    m_EulerEntity = NullEntity;
    glm::quat m_EulerSource{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 m_EulerDegrees{0.0f};

    // Panels
    bool m_ShowHierarchy = true, m_ShowInspector = true, m_ShowRenderer = true, m_ShowStats = true;
    bool m_ShowAssets = true, m_ShowDemo = false, m_ShowAbout = false, m_ShowBlueprint = true, m_ShowContent = true;
    bool m_ShowProjectSettings = false;
    bool m_ShowAppearance      = false;
    bool m_ShowKeys            = false;
    bool m_ShowChanges         = false; // what is different from the saved scene
    [[nodiscard]] std::string SceneText(const std::filesystem::path& file); // as saved in `file`; throws
    void                      DrawChanges();
    std::string               m_SavedText; // of the scene when it was opened or saved; empty: never saved
    std::vector<SceneChange>  m_Changes;
    std::uint64_t             m_ChangesRevision = ~std::uint64_t{0}, m_ChangesScene = 0; // m_Changes are of these

    void                                                 DrawKeys();
    void                                                 KeysChanged();
    void                                                 ChooseCameraKey(const Input& input);
    std::optional<std::pair<Keys::Command, std::size_t>> m_KeyChoice; // the next key is for this one
    bool                                                 m_FocusKeys = false;
    std::array<char, 64>                                 m_KeySearch{};

    void                                       ApplyLoadedLayout();
    void                                       DrawLayoutMenu();
    void                                       DrawAppearance();
    std::vector<std::pair<const char*, bool*>> LayoutWindows();
    std::optional<WindowLayout>                m_BuildLayout; // in the next frame
    std::string                                m_LoadLayout;  // ini text for the next frame
    std::vector<std::string>                   m_Layouts;     // names, of the menu
    std::string                                m_LayoutName;
    bool                                       m_AskLayoutName = false;
    std::optional<std::uint32_t>               m_AccentEdit; // color being dragged
    bool m_ShowPackageReport   = false;
    bool m_ShowTypes           = false; // Blueprint Types window
    bool m_ShowPhysicsMaterial = false; // physics material (.uphysmat) editor
    AssetDocument<PhysicsMaterialData> m_PhysicsMaterial;
    bool                  m_ShowSoundCue = false; // sound cue (.ucue) editor
    AssetDocument<SoundCue> m_SoundCue;
    bool                  m_AssetWindowFocused = false; // one of the small asset windows has the keyboard focus
    std::size_t           m_SoundCueVariant = 0; // variant whose sound the file dialog chooses
    bool m_ShowLevels          = true;  // Levels window (with a level streamer)
    bool m_ShowVolumes         = true;  // streaming volume boxes in the viewport
    bool m_ShowNavigation      = true;  // Navigation window (with a navigation world)
    bool m_ShowNavMesh         = true;  // navmesh overlay in the viewport
    bool m_ShowAi              = true;  // sight, awareness and routes in the viewport
    bool m_ShowTerrain         = true;  // Terrain window
    std::optional<TileTool> m_TileTool;
    TileStamp               m_TileBrush;
    struct TileStroke { // a held button: the entity before it
        std::uint64_t uuid = 0;
        std::string   before;
        glm::ivec2    start{0}, last{0};
        bool          erase = false;
    };
    std::optional<TileStroke> m_TileStroke;
    std::string               m_PaletteImage; // the image m_PaletteTexture shows
    TextureHandle             m_PaletteTexture;
    glm::ivec2                m_PaletteFrom{0};        // where a drag over the palette began
    bool                      m_TileMarkSolid = false; // the palette marks solid tiles instead of choosing the brush
    bool                      m_TileMarkAs    = true;
    bool                      m_TileGuess     = false; // a new image: its tile size is not known
    bool         m_TerrainToolOn = false;
    TerrainBrush m_TerrainBrush;
    struct TerrainStroke {               // a held brush: the data before it, the touched area
        Entity                       entity = NullEntity;
        std::string                  path;
        std::shared_ptr<TerrainData> data;
        TerrainData                  before;
        std::uint32_t                kinds = 0;
        glm::vec4                    rect{1.0f, 1.0f, 0.0f, 0.0f};
    };
    std::optional<TerrainStroke> m_TerrainStroke;
    std::optional<glm::vec3>     m_TerrainCursor;    // brush center on the surface (world)
    std::string                  m_TerrainEditPath;  // terrain the window shows
    std::optional<TerrainData>   m_TerrainCommitted; // its settings (without the big arrays) as of the last undo step
    std::unique_ptr<TerrainGeneratorInput> m_TerrainStarted;     // the last run's input: live starts when it differs
    std::string                            m_TerrainLivePath;    // terrain whose heights are the generator's
    bool                                   m_TerrainLive = true;
    bool                                   m_TerrainWasLive = false; // m_TerrainLivePath was this terrain at the last undo step
    std::shared_ptr<TerrainGrid>           m_TerrainGridBefore;  // before the generated heights that are not an undo step yet
    std::deque<std::shared_ptr<TerrainGrid>> m_TerrainUndoGrids; // all kept ones, oldest first
    int                                    m_TerrainExportSize = 0; // samples per side, 0: the terrain's
    struct TerrainMap {
        int                       mode = 0;
        Image                     image, pending; // pending: uploading
        std::uint64_t             ticket  = 0;    // UploadTicket
        std::uint64_t             texture = 0;    // ImTextureID
        double                    time    = -1.0;
        std::string               shownPath;
        std::uint64_t             shownRevision = 0;
        int                       shownMode     = -1;
        std::vector<TerrainLayer> shownLayers;
    } m_TerrainMap;
    std::uint32_t                m_TerrainAssetSlot = 0; // file dialog target: kind (high byte) + index
    float                        m_TerrainPlaneY    = 0.0f; // brush height over holes (no surface to hit)
    bool m_NavShowTiles        = false;
    std::uint32_t m_NavProfile = 0;     // profile shown / used by the test path
    enum class NavPick : std::uint8_t { None, Start, End } m_NavPick = NavPick::None;
    std::optional<glm::vec3> m_NavStart, m_NavEnd; // test path end points
    NavPath                  m_NavPath;
    bool                     m_NavOtherLevel = false; // Open Level while playing replaced the navmesh
    std::shared_ptr<const BakedGi> m_BakedGi;     // of the edit scene
    std::filesystem::path          m_BakedGiFile; // holds it; empty: not saved yet
    AssetDocument<BlueprintTypeDef, BlueprintTypeEqual> m_BlueprintType; // the enum / struct / interface edited there
    std::uint32_t m_TrashCounter = 0; // makes trash folders of one second unique
    std::vector<ModelHandle> m_RelocationKeepAlive; // models with one keep-alive entry in modelRefs (content moves)
    bool m_ProjectDirty = false; // project settings changed outside the Project Settings window (audio)
    bool m_AskQuit = false, m_QuitConfirmed = false;

    void UpdateBackup(float dt);
    [[nodiscard]] std::vector<std::filesystem::path> UnsavedFiles() const; // an unsaved scene without a file: an empty path
    void DrawBackupDialog();
    void RegisterBackupSettings();
    void RegisterWindowSettings();
    struct NamedWindow;
    // The unsaved scene as its file would be; kept, because while playing the scene is another one.
    struct BackupScene {
        std::string           text;
        std::filesystem::path file;
        std::uint64_t         revision = 0; // of the history
    };
    void                             CaptureBackupScene();
    std::unique_ptr<WorkBackup>      m_Backup;
    std::optional<WorkBackup::Found> m_FoundBackup;
    std::optional<BackupScene>       m_BackupScene;
    int                              m_BackupMinutes = 5;
    std::vector<std::filesystem::path> m_BackupFiles; // unsaved at the last backup
    std::chrono::steady_clock::time_point m_BackupIdle{}; // minimized: the last look
    float                            m_BackupTime    = 0.0f; // since the last one
    float                            m_BackupPulse   = 0.0f;
    std::string                      m_FocusWindow; // ShowWindow: its title, in the next frame

    // Content browser
    struct ContentItem {
        std::filesystem::path path;
        std::string           label;
        enum class Kind { Folder, Scene, Blueprint, Prefab, Model, Texture, Sound, Type, PhysicsMaterial, SoundCue, ParticleEffect, AnimGraph, Behavior, Terrain, Material, MaterialInstance, MaterialFunction, Other } kind = Kind::Other;
    };
    std::filesystem::path                             m_ContentDir;     // shown directory
    std::vector<ContentItem>                          m_ContentItems;
    double                                            m_ContentScanTime = -1.0; // ImGui time of the last scan
    std::string                                       m_ContentFilter;
    std::filesystem::path                             m_ContentSelected;
    std::filesystem::path                             m_ImportTargetDir;
    std::filesystem::path                             m_ImportFile; // of the last import, below m_ImportTargetDir
    std::filesystem::path                             m_MoveTarget;
    std::jthread                                      m_ImportWorker;
    std::atomic<std::uint64_t>                        m_ImportBytes{0}, m_ImportTotal{0};
    std::atomic<bool>                                 m_ImportDone{false};
    std::mutex                                        m_ImportMutex;
    std::string                                       m_ImportResult;
    bool                                              m_ImportSuccess = false;
    TextureHandle                                     m_ContentPreviewHandle;
    ModelHandle                                       m_ContentPreviewModel;
    SoundHandle                                       m_ContentPreviewSound;
    std::vector<float>                                m_ContentPreviewWaveform;
    bool                                              m_ContentPreviewWaveformReady = false;
    TextureKind                                       m_TextureImportKind = TextureKind::Color;
    std::uint64_t                                     m_ContentPreviewTexture = 0;
    std::uint32_t                                     m_ContentPreviewRevision = 0;
    std::filesystem::path                             m_RenameTarget, m_DeleteTarget;
    std::string                                       m_RenameText;
    std::vector<std::pair<ModelHandle, glm::vec3>>    m_PendingInstances; // loading, then placed

    // Frame time history (ms) for the diagnostics graph.
    static constexpr std::size_t kHistory = 240;
    std::array<float, kHistory> m_FrameTimes{};
    std::size_t                 m_FrameTimeHead = 0;

    // Scene file + dialogs
    std::filesystem::path       m_ScenePath;
    std::uint64_t               m_SceneNumber = 0; // another one after every scene change
    std::string                 m_Status; // last file operation, shown in the menu bar
    std::function<void()>       m_PendingSceneChange; // waiting for "discard changes?"
    bool                        m_ConfirmDiscard = false;
    enum class DialogPurpose { None, OpenScene, SaveScene, LoadModel, NewScript, AssignScript, AssignSound, Package, PackagePatch, PackageDlc, CreatePrefab, ImportContent, MoveContent, AssignLevel, PreviewLevel, AssignPhysicsMaterial, AssignCueSound, AssignEffect, AssignAnimGraph, AssignBehavior, ImportHeightmap, ExportHeightmap, ExportSplatmaps, ExportTerrainObj, TerrainAsset, AssignTerrain } m_DialogPurpose = DialogPurpose::None;
    Entity                      m_LevelTarget  = NullEntity; // entity whose streaming volume the dialog fills
    std::unique_ptr<GameOptions> m_PlayOptions;   // user options while playing (Options nodes)
    InputMap                     m_PlayInput; // its keys (none yet: the usual ones)
    std::unique_ptr<CookReport>  m_PackageReport; // last packaging
    // Background packaging: the worker owns m_PackagingReport / m_PackageError until m_PackageDone.
    std::jthread                 m_PackageWorker;
    std::unique_ptr<CookReport>  m_PackagingReport;
    std::string                  m_PackageError;
    bool                         m_PackageOk = false;
    bool                         m_PackageIsPatch = false;
    std::string                  m_PackageDlc; // Package DLC: the name chosen in the menu
    std::atomic<bool>            m_PackageDone{false}, m_PackageCancel{false};
    std::atomic<float>           m_PackageProgress{0.0f};
    std::mutex                   m_PackageStepMutex;
    std::string                  m_PackageStep; // guarded by m_PackageStepMutex
    std::filesystem::path        m_PackageOutput;
    Entity                      m_PrefabTarget = NullEntity; // subtree the "Create prefab" dialog saves
    Entity                      m_MaterialTarget = NullEntity; // collider the physics material dialog fills
    std::optional<std::string>  m_MaterialSlot;                // its glTF material (nullopt: the collider's)
    Entity                      m_ScriptTarget = NullEntity; // entity whose Script component the dialog fills
    Entity                      m_SoundTarget  = NullEntity; // entity whose Audio Source the dialog fills
    Entity                      m_EffectTarget = NullEntity; // entity whose Particle System the dialog fills
    Entity                      m_BehaviorTarget  = NullEntity; // entity whose AI Controller the dialog fills
    Entity                      m_AnimGraphTarget = NullEntity; // entity whose Animation Controller the dialog fills
    std::string                 m_LoadPath = "assets/models/BoxTextured.glb";
};

// Content browser file moves (trash, restore): a rename; copy + remove only across volumes (a
// partly failed remove is restored from the copy). False: ec says why.
bool MoveContentPath(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& ec);

// Why `name` cannot name a content file or folder (empty when it can). Projects move between
// platforms, so names are checked against all of them: a plain name (no separators, '.', '..',
// drive or stream colons, control characters) that Windows can store too (none of <>"|?*, no
// trailing dot or space, no reserved device name such as CON, nul.txt or COM1, in any case).
[[nodiscard]] std::string ContentNameProblem(std::string_view name);

} // namespace Engine
