#pragma once
#include "Engine/Assets/AssetHandle.h"
#include "Engine/Audio/AudioTypes.h"
#include "Engine/Core/FlatMap.h"
#include "Engine/Script/ScriptValue.h"
#include "Engine/ECS/Entity.h"
#include "Engine/Sprites/TileGrid.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

struct Name {
    std::string value;
};

// Stable identity (never 0): survives save/load and editor undo, unlike Entity handles.
struct Uuid {
    std::uint64_t value = 0;
};

// Local TRS relative to the parent.
struct Transform {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f}; // w, x, y, z
    glm::vec3 scale{1.0f};

    [[nodiscard]] glm::mat4 LocalMatrix() const;
    bool operator==(const Transform&) const = default;
};

// Written by Scene::UpdateTransforms(); read-only for everyone else.
struct WorldTransform {
    glm::mat4 matrix{1.0f};
};

struct Hierarchy {
    Entity              parent = NullEntity;
    std::vector<Entity> children;
};

// Resolved through the AssetManager each frame; renders nothing until the model is Ready.
// Morph target weights of the mesh on this entity (MeshRenderer), one per target of the mesh;
// missing entries use the mesh's default weights. Animation clips with weight channels and the
// "Set Morph Weight" node write them.
struct MorphWeights {
    std::vector<float> weights;
};

struct MeshRenderer {
    ModelHandle   model;
    std::uint32_t meshIndex = 0;
};

// Custom materials of a MeshRenderer (MaterialGraph.h): a .umat / .uminst per submesh of its mesh
// ("" or missing: the model's glTF material) and parameter values on top of the material's
// (scalar: x, vector: rgba; also set by blueprints at runtime). Call MarkChanged after edits.
struct MaterialParameterOverride {
    std::string  name{};
    glm::vec4    value{0.0f};
    std::int32_t submesh = -1; // -1: every submesh
    bool operator==(const MaterialParameterOverride&) const = default;
};

struct MaterialOverrides {
    std::vector<std::string>               materials{}; // absolute in memory, relative to the scene in files
    std::vector<MaterialParameterOverride> parameters{};
    bool operator==(const MaterialOverrides&) const = default;
};

// Root entity of an instantiated model (InstantiateModel). Its node entities carry ModelNodeRef;
// RefreshModelInstances re-syncs them when the model is reloaded with a different structure.
struct ModelInstance {
    ModelHandle model;
};

// Playback state attached to an instantiated model root. Newly instantiated animated models play
// their first clip by default; editor controls can change these fields at runtime.
struct Animator {
    std::uint32_t clipIndex = 0;
    std::uint32_t sampledClip = ~std::uint32_t{0};
    std::uint32_t blendClipIndex = ~std::uint32_t{0};
    std::uint32_t sampledBlendClip = ~std::uint32_t{0};
    std::uint32_t rootMotionNode = 0;
    float         timeSeconds = 0.0f;
    float         blendTimeSeconds = 0.0f;
    float         blendWeight = 0.0f;
    float         speed = 1.0f;
    bool          looping = true;
    bool          playing = true;
    bool          applyRootMotion = false;
};

// Animation graph (.uanim) driving an instantiated model root (AnimationSystem); takes over from
// the Animator while enabled. Parameters / IK targets are runtime state of the AnimationSystem.
struct AnimationController {
    std::string graph{};             // absolute in memory, relative to the scene in files
    bool        enabled = true;
    float       speed   = 1.0f;
    bool        applyRootMotion = false; // the graph's root motion bone moves the entity (or its character)
    bool        ik = true;               // IK goals of the graph

    bool operator==(const AnimationController&) const = default;
};

// Screen-space UI canvas. Canvases are independent of the 3D scene camera and are ordered by
// sortOrder; scaleWithViewport preserves a design resolution while adapting to the game window.
struct UiCanvas {
    glm::vec2 designSize{1920.0f, 1080.0f};
    std::int32_t sortOrder = 0;
    bool scaleWithViewport = true;
    bool visible = true;
};

enum class UiWidgetType : std::uint8_t { Text, Image, Panel, Button, Checkbox, Slider, ProgressBar };

// Anchors and offsets are relative to the parent widget's content rectangle (or the canvas).
// A zero-size anchor range is positioned by pivot; a stretched range uses both offset edges.
struct UiWidget {
    UiWidgetType type = UiWidgetType::Panel;
    glm::vec2 anchorMin{0.0f};
    glm::vec2 anchorMax{0.0f};
    glm::vec2 offsetMin{0.0f};
    glm::vec2 offsetMax{160.0f, 48.0f};
    glm::vec2 pivot{0.0f};
    glm::vec4 color{1.0f};
    glm::vec4 background{0.12f, 0.14f, 0.18f, 0.95f};
    std::string text{};
    std::string image{};
    float value = 0.0f;
    float minimum = 0.0f;
    float maximum = 1.0f;
    float fontSize = 24.0f;
    bool checked = false;
    bool visible = true;
    bool enabled = true;
    bool interactable = true;
};

struct ModelNodeRef {
    std::uint32_t node = 0; // index into Model::nodes
    Entity        instanceRoot = NullEntity;
};

enum class LightType : std::uint8_t { Point, Spot };

// Punctual light with KHR_lights_punctual semantics. Position and direction (local -Z) come from
// the WorldTransform. Intensity is in candela on the same scale as the sun's illuminance
// (SkySettings::sunIntensity): at distance d the illuminance is intensity / d^2.
struct Light {
    LightType type           = LightType::Point;
    glm::vec3 color{1.0f};
    float     intensity      = 10.0f;
    float     range          = 0.0f; // world units; 0 = derived from the intensity (see EffectiveRange)
    float     innerConeAngle = 0.0f; // spot, radians from the axis: full intensity inside
    float     outerConeAngle = glm::quarter_pi<float>(); // spot: zero outside
    bool      castShadows    = true; // candidate for the shadow atlas (the renderer picks the most important)
    float     sourceRadius   = 0.0f; // world units of the emitting sphere: > 0 = contact-hardening (PCSS) shadows
};

// --- Physics (simulated by PhysicsWorld; a body needs RigidBody + Collider) ---

enum class BodyType : std::uint8_t { Static, Kinematic, Dynamic };

// Static: never moves (moving it by hand teleports it). Kinematic: follows its Transform (animation,
// gizmo) and pushes dynamic bodies. Dynamic: simulated, the physics writes its Transform.
struct RigidBody {
    BodyType type           = BodyType::Dynamic;
    float    mass           = 1.0f; // kg, dynamic only
    float    linearDamping  = 0.05f;
    float    angularDamping = 0.05f;
    float    gravityFactor  = 1.0f;
    bool     allowSleeping  = true;
    bool     continuous     = false; // dynamic: swept collision (no tunneling of fast bodies), costs more
    bool     keepInPlane    = false; // dynamic, 2D: moves only along X and Y and turns only about Z

    bool operator==(const RigidBody&) const = default;
};

enum class ColliderShape : std::uint8_t { Box, Sphere, Capsule, Mesh };

// Collision shape in the entity's local space, scaled by its world scale (box and mesh per axis,
// sphere and capsule by the largest axis). Capsules are Y-up before `rotation`. Mesh uses the triangles of the
// entity's MeshRenderer and is static or kinematic only (dynamic falls back to static).
struct Collider {
    ColliderShape shape = ColliderShape::Box;
    glm::vec3     halfExtents{0.5f};  // box
    float         radius     = 0.5f;  // sphere, capsule
    float         halfHeight = 0.5f;  // capsule: half the cylinder part
    glm::vec3     center{0.0f};       // offset in local space
    glm::quat     rotation{1.0f, 0.0f, 0.0f, 0.0f}; // shape orientation in local space (e.g. a capsule along X)
    float         friction    = 0.5f;
    float         restitution = 0.0f;
    bool          trigger     = false; // sensor: reports CollisionEvents, no collision response
    std::uint8_t  layer       = 0;     // collision layer 0..15 (PhysicsSettings::layerCollision)
    // Physics material (.uphysmat, absolute path in memory, relative to the scene in files): its
    // friction / restitution replace the two above and its surface is reported in hits and contacts.
    std::string material{};
    // Mesh colliders: material per glTF material of the mesh (name -> .uphysmat); others use `material`.
    FlatMap<std::string, std::string> meshMaterials{};

    bool operator==(const Collider&) const = default;
};

// Kinematic character (capsule, feet at the entity's position) moved by PhysicsWorld::SetCharacterInput:
// walks up steps and ramps up to maxSlope, sticks to the floor, jumps, pushes dynamic bodies.
// Takes precedence over RigidBody / Collider on the same entity.
// How the physics turns a character about its up axis (yaw only):
//   None: never (scripts / the editor rotate it), Movement: towards the horizontal move input,
//   Camera: towards the primary camera's yaw (ignored when the camera is the character's descendant),
//   Script: towards the yaw set by PhysicsWorld::SetCharacterYaw (Blueprint "Set Character Yaw").
enum class CharacterRotation : std::uint8_t { None, Movement, Camera, Script };

struct CharacterController {
    float radius     = 0.3f;
    float height     = 1.8f;  // total, incl. the hemispheres
    float maxSlope   = 0.87266463f; // radians (50 degrees)
    float stepHeight = 0.35f;
    float jumpSpeed  = 5.0f;  // m/s
    CharacterRotation rotation  = CharacterRotation::None;
    float             turnSpeed = 720.0f; // degrees per second (0: turn at once)
    float crouchHeight      = 1.0f;  // total height while crouching (stands up only with room above)
    float mass              = 70.0f; // kg: how hard it pushes dynamic bodies
    float pushStrength      = 100.0f; // N: maximum force on dynamic bodies it walks into
    bool  slideOnSteepSlopes = true; // slopes steeper than maxSlope: slide down (false: stand still)
    bool  movingPlatforms    = true; // inherits the velocity (and turn) of what it stands on
    bool  keepInPlane        = false; // games seen from the side: stays at its Z

    bool operator==(const CharacterController&) const = default;
};

// The figure the user plays: the engine moves the entity's CharacterController with WASD / the left
// stick, mouse / right stick / arrow keys, Space and Shift, and shows the scene through its eyes or
// from behind it (PlayerControl). Needs a CharacterController on the same entity; the first one of
// a scene is used. No scripts necessary; it replaces the primary camera while it exists.
// How the player sees the figure: 3D (first or third person), or from a fixed direction.
enum class PlayerView : std::uint8_t {
    ThreeD,    // looks around with the mouse
    Side,      // along -Z: A / D walk along X, W or Space jumps, S crouches
    Above,     // straight down: walks in all directions of the ground, W is -Z
    Isometric, // down from the south-west: W walks towards the upper edge of the image
};

struct PlayerController {
    float walkSpeed        = 3.0f;  // m/s
    float sprintSpeed      = 6.0f;  // m/s, Shift held
    float eyeHeight        = 1.65f; // above the feet (the point a third-person view turns around)
    float cameraDistance   = 0.0f;  // 0: first person, else that far behind the figure
    float mouseSensitivity = 0.12f; // degrees per pixel
    float fovY             = 1.2217305f; // radians (70 degrees)
    PlayerView view        = PlayerView::ThreeD;
    // The fixed directions:
    float viewHeight = 10.0f; // meters of the world from the lower to the upper edge (at the figure)
    bool  parallel   = true;  // no perspective (2D); false: with perspective (2.5D)
    float followTime = 0.12f; // seconds the camera takes to follow (0: at once)
    // The attack ("Figure Attack"): hits the nearest one in front of the figure.
    float attackDamage = 0.0f; // Health it takes (0: no attack)
    float attackReach  = 2.0f; // m
    bool  showHealth   = true; // a bar on the screen while the figure has Health

    bool operator==(const PlayerController&) const = default;
};

// --- Joints (constraints between two bodies, simulated by PhysicsWorld) ---

enum class JointType : std::uint8_t { Fixed, Hinge, Slider, Ball, Distance, Cone, SwingTwist, SixDof };
enum class JointMotorMode : std::uint8_t { Off, Velocity, Position };
enum class JointAxisMode : std::uint8_t { Free, Limited, Locked }; // 6DOF axes

// Hinge / slider: drives the angle (rad) or position (m); swing-twist: the twist angle.
struct JointMotor {
    JointMotorMode mode      = JointMotorMode::Off;
    float          target    = 0.0f;    // velocity (rad/s, m/s) or position (rad, m)
    float          maxForce  = 1000.0f; // N or N*m
    float          frequency = 2.0f;    // position mode: spring frequency (Hz)
    float          damping   = 1.0f;    // position mode: damping ratio

    bool operator==(const JointMotor&) const = default;
};

// Joins body A (this entity, or ownerBody) to body B (connectedBody, 0: the world). The joint frame
// is this entity's world transform times the anchor: its X axis is the hinge / slider / twist axis,
// its Y axis the reference normal. Bodies keep the relative pose they have when the joint is made.
struct Joint {
    JointType     type          = JointType::Hinge;
    std::uint64_t connectedBody = 0; // UUID of body B (0: the world)
    std::uint64_t ownerBody     = 0; // UUID of body A (0: this entity)
    glm::vec3     anchor{0.0f};      // joint frame in this entity's local space
    glm::quat     anchorRotation{1.0f, 0.0f, 0.0f, 0.0f};
    bool          limits      = true;
    float         minLimit    = -glm::quarter_pi<float>(); // hinge / twist angle (rad), slider / distance (m)
    float         maxLimit    = glm::quarter_pi<float>();
    float         coneAngle   = glm::quarter_pi<float>(); // cone, swing-twist: half angle about the normal (rad)
    float         planeAngle  = glm::quarter_pi<float>(); // swing-twist: half angle about the plane axis (rad)
    float         limitSpring = 0.0f; // soft limits: spring frequency (Hz, 0: hard)
    float         limitDamping = 0.0f;
    float         friction    = 0.0f; // hinge / slider / swing-twist: friction force (N) or torque (N*m)
    JointMotor    motor{};
    // 6DOF: translation X Y Z, rotation X Y Z (rotation limits: X = twist, Y/Z = swing half angles).
    std::array<JointAxisMode, 6> axes{JointAxisMode::Locked, JointAxisMode::Locked, JointAxisMode::Locked,
                                      JointAxisMode::Free,   JointAxisMode::Free,   JointAxisMode::Free};
    std::array<float, 6>         axisMin{-0.1f, -0.1f, -0.1f, -glm::quarter_pi<float>(), -glm::quarter_pi<float>(),
                                 -glm::quarter_pi<float>()};
    std::array<float, 6>         axisMax{0.1f, 0.1f, 0.1f, glm::quarter_pi<float>(), glm::quarter_pi<float>(),
                                 glm::quarter_pi<float>()};
    float breakForce  = 0.0f; // N; 0: unbreakable (a broken joint is disabled: enabled = false)
    float breakTorque = 0.0f; // N*m; 0: unbreakable
    bool  collideConnected = false; // the two bodies collide with each other
    bool  enabled          = true;

    bool operator==(const Joint&) const = default;
};

// Bone of a ragdoll (CreateRagdoll): its body is kinematic or dynamic as the Ragdoll above says.
struct RagdollBone {
    bool operator==(const RagdollBone&) const = default;
};

// Ragdoll of an instantiated, skinned model (on its root; bones carry RigidBody + Collider + Joint,
// see CreateRagdoll). simulate: the bones are dynamic and the animation pauses; otherwise they are
// kinematic and follow the animation (they still push dynamic bodies).
struct Ragdoll {
    bool  simulate = false;
    float mass     = 70.0f; // kg, spread over the bones by volume

    bool operator==(const Ragdoll&) const = default;
};

// Game camera: UnginePlayer renders through the first primary one (looking down local -Z).
struct CameraComponent {
    float fovY      = 1.0471976f; // radians (60 degrees)
    float nearPlane = 0.05f;
    bool  primary   = true;
    bool  parallel   = false; // no perspective (2D, isometric): everything keeps its size however far it is
    float viewHeight = 10.0f; // parallel: meters from the lower to the upper edge of the image

    bool operator==(const CameraComponent&) const = default;
};

// Visual script (.ugraph, see Script/ScriptGraph.h) run by ScriptSystem while playing. graph: file
// path (absolute or relative to the working directory at runtime; scene files store it relative
// to the scene file).
struct ScriptVariableOverride {
    ScriptValue   value = 0.0f;
    std::uint64_t entityUuid = 0; // entity variables: the referenced entity (0: none)

    bool operator==(const ScriptVariableOverride& o) const { return entityUuid == o.entityUuid && ValuesEqual(value, o.value); }
};

struct ScriptComponent {
    ScriptComponent() = default;
    ScriptComponent(std::string graphFile) : graph(std::move(graphFile)) {} // NOLINT(google-explicit-constructor)

    std::string graph;
    // Values of the graph's exposed ("instance editable") variables for this entity, by name.
    // (Components must move without throwing: no std::map, see FlatMap.)
    FlatMap<std::string, ScriptVariableOverride> variables;

    bool operator==(const ScriptComponent&) const = default;
};

// Free-form labels (Blueprint nodes find entities by tag).
struct Tags {
    std::vector<std::string> values;

    [[nodiscard]] bool Has(std::string_view tag) const { return std::ranges::find(values, tag) != values.end(); }
    bool operator==(const Tags&) const = default;
};

// Sound emitter played by AudioSystem while playing (play mode, player). sound: file path like
// ScriptComponent::graph. Spatial sources follow the entity (doppler from its motion) and are
// low-passed when physics geometry blocks the line to the listener (occlusion).
// `sound`: a sound file or a sound cue (.ucue), absolute in memory, relative in scene files.
struct AudioSource {
    std::string sound;
    AudioBus    bus         = AudioBus::World;
    float       volume      = 1.0f;
    float       pitch       = 1.0f;
    bool        loop        = false;
    bool        playOnStart = true;
    bool        stream      = false; // always stream from the file (long files stream anyway)
    float       fadeIn      = 0.0f;  // seconds
    bool        spatial     = true;
    Attenuation attenuation = Attenuation::Inverse;
    float       minDistance = 1.0f;
    float       maxDistance = 50.0f;
    float       rolloff     = 1.0f;
    float       doppler     = 1.0f;
    bool        occlusion   = true;
    std::uint8_t priority   = kDefaultVoicePriority; // plain sounds; a cue (.ucue) brings its own

    bool operator==(const AudioSource&) const = default;
};

// Where the scene is heard from (the first one; without, the primary camera, else the view).
struct AudioListener {
    bool operator==(const AudioListener&) const = default;
};

// Box (entity transform, halfExtents in local space) with its own room reverb. The listener
// blends the zones it is in (full weight inside, fading out over blendDistance around the box).
struct ReverbZone {
    glm::vec3    halfExtents{5.0f};
    float        blendDistance = 2.0f;
    ReverbParams reverb{.roomSize = 0.7f, .damping = 0.5f, .wet = 0.5f, .width = 1.0f};

    bool operator==(const ReverbZone&) const = default;
};

// Plays a particle effect (.uparticle) at the entity (ParticleWorld). `effect`: absolute in memory,
// relative in scene files. The scales / tint apply live to the running effect.
struct ParticleSystem {
    std::string   effect{};
    bool          autoPlay = true;
    float         speed    = 1.0f; // simulation rate
    std::uint32_t seed     = 0;    // 0: random per start
    float         spawnScale    = 1.0f;
    float         sizeScale     = 1.0f;
    float         velocityScale = 1.0f;
    float         lifetimeScale = 1.0f;
    glm::vec4     tint{1.0f};

    bool operator==(const ParticleSystem&) const = default;
};

// Projected decal (clustered, applied before lighting): the box +-halfExtents in entity space,
// projected along the entity's -Z axis onto whatever surface lies inside. Texture paths are
// absolute in memory, relative to the scene in files; an empty albedo path is a plain color.
struct Decal {
    glm::vec3     halfExtents{0.5f, 0.5f, 0.25f};
    std::string   albedo{};   // sRGB, alpha = coverage
    std::string   normal{};   // tangent space (decal X/Y), optional
    std::string   mask{};     // glTF metallic-roughness style: G roughness, B metallic (optional)
    std::string   emissive{}; // sRGB, times emissiveColor (optional; without it emissiveColor x coverage)
    glm::vec4     color{1.0f};          // albedo tint, a = opacity
    glm::vec3     emissiveColor{0.0f};  // HDR
    float         roughness       = 0.6f;
    float         metallic        = 0.0f;
    float         materialOpacity = 1.0f; // how far roughness / metallic follow the decal (0 = keep the surface)
    float         normalStrength  = 1.0f;
    float         angleFade       = 70.0f; // degrees between surface and projection axis where fading starts
    float         edgeFade        = 0.1f;  // fraction of the box depth faded at the front / back
    std::int32_t  sortOrder       = 0;     // higher draws on top
    float         lifetime        = 0.0f;  // seconds, 0 = forever (UpdateDecals ages and removes them)
    float         fadeOut         = 1.0f;  // last seconds of the lifetime: opacity to 0
    float         age             = 0.0f;  // runtime

    bool operator==(const Decal&) const = default;
};

// Local volumetric fog (SceneRenderer, FogSettings::volumetric): extra density inside the box
// (entity space), faded towards the faces. Needs the volumetric fog of the renderer enabled.
struct FogVolume {
    glm::vec3 halfExtents{5.0f, 2.0f, 5.0f};
    float     density = 0.1f;          // extinction per meter
    glm::vec3 albedo{1.0f};            // scattering color
    glm::vec3 emissive{0.0f};          // HDR, emitted per meter of fog
    float     edgeFade = 1.0f;         // entity-space units faded at the faces

    bool operator==(const FogVolume&) const = default;
};

// Heightmap terrain (TerrainData file, shared through TerrainStore): centered on the entity's world
// X/Z, height 0 at its world Y; rotation and scale are ignored.
struct Terrain {
    std::string data{};                // .uterrain (absolute in memory, relative to the scene in files)
    bool        castShadows     = true;
    bool        collision       = true; // Jolt height field (PhysicsWorld)
    bool        navigation      = true; // navmesh source inside NavMeshBounds
    float       lodDistance     = 24.0f; // meters covered by the finest LOD; each coarser level doubles
    float       foliageDensity  = 1.0f;  // multiplier of the layers' densities
    float       foliageDistance = 1.0f;  // multiplier of the layers' view distances

    bool operator==(const Terrain&) const = default;
};

// --- Navigation (NavigationWorld, Recast/Detour). Geometry: colliders (not triggers) of static
// bodies or without a RigidBody. Area / profile names refer to NavSettings (project). ---

// The navmesh is built inside the union of these boxes (entity space, world-axis-aligned bounds).
struct NavMeshBounds {
    glm::vec3 halfExtents{20.0f, 5.0f, 20.0f};

    bool operator==(const NavMeshBounds&) const = default;
};

// Marks the walkable surface inside a box (entity space) with an area type: path costs and agent
// filters per area (NavSettings::areas). kNavAreaBlocked removes the surface.
struct NavArea {
    glm::vec3   halfExtents{1.0f};
    std::string area = "Default";

    bool operator==(const NavArea&) const = default;
};

// Off-mesh link (jump, ladder, gap) from `start` to `end` (entity space; both must lie near the
// navmesh). Agents of the profiles in `profiles` (bit per NavSettings::profiles) may use it.
struct NavLink {
    glm::vec3     start{0.0f};
    glm::vec3     end{0.0f, 0.0f, 2.0f};
    float         radius        = 0.5f; // snapping distance of the end points to the mesh
    bool          bidirectional = true;
    std::string   area          = "Default";
    std::uint32_t profiles      = 0xFFFFFFFFu;

    bool operator==(const NavLink&) const = default;
};

// Moving obstacle cut out of the navmesh at runtime (tile cache), e.g. crates or doors: follows the
// entity (box: yaw only). Cheaper than rebuilding tiles from geometry.
enum class NavObstacleShape : std::uint8_t { Box, Cylinder };

struct NavObstacle {
    NavObstacleShape shape = NavObstacleShape::Box;
    glm::vec3        halfExtents{0.5f}; // box, scaled by the entity
    float            radius  = 0.5f;    // cylinder (base at the entity), scaled by the largest XZ axis
    float            height  = 1.0f;
    bool             enabled = true;

    bool operator==(const NavObstacle&) const = default;
};

// Crowd agent (DetourCrowd): moves along the navmesh of its profile towards a target
// (NavigationWorld::MoveTo, Blueprint "AI Move To"), avoiding other agents. With a
// CharacterController (and driveCharacter) the velocity goes to the character, else the
// navigation moves the entity itself.
enum class NavAvoidance : std::uint8_t { Off, Low, Medium, High };

struct NavAgent {
    std::string   profile = "Default";
    float         maxSpeed          = 3.5f;  // m/s
    float         acceleration      = 10.0f; // m/s^2
    float         stoppingDistance  = 0.2f;  // arrives within this distance of the target
    float         separationWeight  = 2.0f;
    NavAvoidance  avoidance         = NavAvoidance::Medium;
    bool          faceMovement      = true;  // turns the entity (yaw) towards its velocity
    bool          driveCharacter    = true;
    std::uint32_t areaMask          = 0xFFFFFFFFu; // bit per NavSettings::areas the agent may walk on

    bool operator==(const NavAgent&) const = default;
};

// Lets an entity think: AiSystem runs its behavior tree (.ubt) and its senses while playing. It walks
// with the NavAgent of the same entity. Targets are others of another team (see AiTarget).
struct AiController {
    std::string   behavior{};             // file; absolute in memory, relative to the scene in files
    bool          enabled = true;
    std::string   team    = "Enemies";    // members never fight each other
    std::uint64_t patrolRoute = 0;        // UUID of an entity whose children are the points, in order (0: none)
    // Sight
    float sightRange      = 18.0f;  // m (0: blind)
    float sightAngle      = 110.0f; // degrees, whole cone
    float eyeHeight       = 1.6f;   // m above the entity
    float noticeTime      = 0.6f;   // s until it is sure at the edge of its sight (three times faster up close)
    float lightEffect     = 0.7f;   // 0: sees in the dark, 1: darkness hides completely
    float crouchEffect    = 0.5f;   // 0: crouching does not help, 1: hides completely (never up close)
    // Other senses
    float hearing         = 1.0f;   // times the radius of a noise (0: deaf); half of it through walls
    bool  feelsTouch      = true;
    bool  feelsDamage     = true;
    float memory          = 12.0f;  // s until it forgets a target or a noise
    float alarmRadius     = 20.0f;  // tells its team within this distance (m, 0: does not)

    bool operator==(const AiController&) const = default;
};

// What the senses of others notice. Player Controller figures (team "Player") and enabled AI
// Controllers (their team) are targets without it. It changes how easy they are noticed and the team, but an AI
// keeps the team of its controller (unless empty here) and is no target while switched off.
struct AiTarget {
    std::string team       = "Player"; // empty: nobody minds it
    float       visibility = 1.0f;     // 0: invisible, 1: normal
    float       height     = 1.8f;     // m, without a Character Controller
    float       stepNoise  = 1.5f;     // m of hearing distance per m/s of walking (characters; a quarter crouching)

    bool operator==(const AiTarget&) const = default;
};

// Hit points of whatever can be hurt: figures, enemies, a crate. Damage comes from the Attack box of
// behavior trees, the Blueprint node Apply Damage and the attack of the player's figure; hits on a part
// count for the nearest entity above with Health. At 0 it is dead (AiSystem: On Death, no AI, no target).
struct Health {
    float max          = 100.0f;
    float current      = 100.0f;
    float respawnAfter = 0.0f;  // s until it lives again where it was at first (0: does not)
    float removeAfter  = 0.0f;  // s until it is removed from the scene (0: stays; only without respawnAfter)
    bool  fallOver     = false; // a Character Controller becomes a falling body (not the player's figure)

    bool operator==(const Health&) const = default;
};

// --- Sprites (2D pictures in the world, see Sprites/Sprite.h) ---

enum class SpriteFacing : std::uint8_t {
    Fixed,   // as the entity is turned: the picture lies in its XY plane, seen from +Z
    Camera,  // always turned to the viewer
    Upright, // turned to the viewer, but standing upright
};

struct Sprite {
    std::string  image;                 // image file; `columns` x `rows` pictures of the same size
    int          columns = 1, rows = 1;
    int          frame   = 0;           // which of them, from the upper left, row by row
    float        pixelsPerMeter = 100.0f; // size: pixels of the image per meter
    glm::vec2    pivot{0.5f, 0.5f};     // the point of the picture at the entity's position; 0, 0: lower left corner
    glm::vec4    color{1.0f};           // multiplied; a: opacity
    bool         flipX  = false, flipY = false;
    int          order  = 0;            // higher: in front of lower ones, whatever their distance
    bool         lit    = false;        // light and shadow fall on it (false: shows its colors as they are)
    bool         smooth = true;         // false: pixel art (hard pixels)
    SpriteFacing facing = SpriteFacing::Fixed;
    glm::vec2    repeat{1.0f};          // how often the picture is laid side by side (backgrounds, ground)
    glm::vec2    parallax{0.0f};        // backgrounds: share of the camera's way it goes along (0: none, 1: always in view)

    bool operator==(const Sprite&) const = default;
};

struct SpriteClip {
    std::string name = "Idle";
    int         first = 0, count = 1; // pictures of the sheet
    float       fps  = 8.0f;
    bool        loop = true;          // false: stops at the last picture

    bool operator==(const SpriteClip&) const = default;
};

enum class SpriteLook : std::uint8_t { Side, Up, Down };

// Plays the clips of the Sprite on the same entity.
struct SpriteAnimator {
    std::vector<SpriteClip> clips;
    std::string clip      = "Idle"; // the one that plays
    float       speed     = 1.0f;
    bool        automatic = false;  // picks the clip by what the character (it or one above) does, see UpdateSprites

    // Run time (not saved).
    float      time     = 0.0f; // in pictures
    bool       finished = false;
    SpriteLook look     = SpriteLook::Side;

    bool operator==(const SpriteAnimator& o) const
    {
        return clips == o.clips && clip == o.clip && speed == o.speed && automatic == o.automatic;
    }
};

// A level of tiles: pictures of one image, painted into square cells. The map lies in the entity's XY
// plane and is seen from +Z (levels seen from above are turned by -90 degrees about X). Tiles in
// `solid` block characters and bodies; no collider or rigid body is needed.
enum class TileDrawing : std::uint8_t {
    Flat,      // every tile fills its cell
    Isometric, // pictures of diamonds, drawn upright one by one: for the isometric view of a map on the ground
};

struct TileMap {
    std::string  image{};               // image file; `columns` x `rows` tiles of the same size, numbered from 1
    int          columns = 1, rows = 1;
    float        tileSize = 1.0f;       // m
    TileGrid     tiles{};
    std::vector<std::uint16_t> solid{}; // tiles that block (sorted)
    float        solidDepth = 4.0f;     // m: how thick they are, half before and half behind the map
    bool         ground     = false;    // solid ground below every painted tile (maps on the ground)
    TileDrawing  drawing    = TileDrawing::Flat;
    int          order      = 0;        // as Sprite::order
    glm::vec4    color{1.0f};
    bool         lit        = false;
    bool         smooth     = false;    // false: pixel art

    bool operator==(const TileMap&) const = default;
};

// Illuminance below which a light without explicit range is cut off (lights need a finite range
// for clustering).
inline constexpr float kLightCutoffIlluminance = 0.005f;

[[nodiscard]] inline float EffectiveRange(const Light& light)
{
    if (light.range > 0.0f)
        return light.range;
    const float peak = light.intensity * std::max({light.color.r, light.color.g, light.color.b});
    return std::sqrt(std::max(peak, 0.0f) / kLightCutoffIlluminance);
}

struct PrefabAsset; // parsed prefab file (Prefab.cpp)

// Root of a prefab instance (see Prefab.h). prefab: the .uprefab file (absolute; scene files
// store it relative like ScriptComponent::graph).
struct PrefabInstance {
    PrefabInstance() = default;
    explicit PrefabInstance(std::string file) : prefab(std::move(file)) {}

    std::string prefab;
    // Runtime only: the prefab content the instance was built from (overrides are computed
    // against it), and the scene-file data of an instance whose prefab could not be read
    // (written back unchanged when the scene is saved).
    std::shared_ptr<const PrefabAsset> built;
    std::shared_ptr<const std::string> unresolved;

    bool operator==(const PrefabInstance& o) const { return prefab == o.prefab; }
};

// Member of a prefab instance: the instance root's UUID and the entity's UUID in the prefab file.
struct PrefabLink {
    std::uint64_t instance = 0;
    std::uint64_t source   = 0;

    bool operator==(const PrefabLink&) const = default;
};

// Level streaming (see Scene/LevelStreaming.h). A box in the entity's space: while a streaming
// source (an entity with StreamingSource, else the camera) is inside the box grown by loadMargin,
// the sub-level is loaded additively; it is unloaded once every source is outside the box grown
// by loadMargin + unloadMargin (hysteresis against flickering at the border).
struct LevelStreamingVolume {
    std::string level{};          // scene file (absolute in memory, relative to the scene in files)
    glm::vec3   halfExtents{10.0f};
    float       loadMargin   = 0.0f;
    float       unloadMargin = 5.0f;

    bool operator==(const LevelStreamingVolume&) const = default;
};

// Streaming volumes follow this entity (the player character); without any, the camera.
struct StreamingSource {
    bool operator==(const StreamingSource&) const = default;
};

// Root entity of a streamed sub-level (runtime only: not saved, not in snapshots). The whole
// subtree belongs to the level and goes when it is unloaded.
struct StreamedLevel {
    std::string level{}; // normalized scene file

    bool operator==(const StreamedLevel&) const = default;
};

// Made by the construction script of another entity (the owner's UUID): rebuilt whenever it runs,
// not saved in scene files (kept in memory snapshots: undo, play).
struct ConstructionOwned {
    std::uint64_t owner = 0;

    bool operator==(const ConstructionOwned&) const = default;
};

} // namespace Engine
