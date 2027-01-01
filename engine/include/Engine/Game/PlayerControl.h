#pragma once
#include "Engine/ECS/Entity.h"

#include <glm/glm.hpp>

namespace Engine {

class AiSystem;
class Input;
struct InputMap;
class PhysicsWorld;
class Scene;
struct CameraData;

// What the user wants the figure to do in one frame.
struct PlayerInput {
    glm::vec2 move{0.0f}; // x right, y forward; longer than 1 is shortened
    glm::vec2 look{0.0f}; // radians: x right, y up
    glm::vec2 arrows{0.0f}; // arrow keys (-1..1): walk where the view has a fixed direction
    bool      jump   = false; // held: jumps as soon as the figure stands
    bool      sprint = false;
    bool      crouch = false;
    bool      attack = false; // held: hits again and again
};

inline constexpr float kFigureAttack = 25.0f; // PlayerController::attackDamage of ready-made figures

// Drives the PlayerController figure of a scene (game player, editor Play mode): input to the
// physics, and a "Player Camera" entity that shows its view. That camera becomes the scene's primary
// one, so rendering, sound, level streaming and Blueprint camera nodes follow the figure; a script
// may switch to another camera (Set Active Camera) and back. The entity is made at run time: use
// this on scenes that play, not on ones that are edited or saved. Main thread. Per frame: Update,
// then UpdateView after PhysicsWorld::Interpolate.
class PlayerControl {
public:
    // The figure: an entity with a PlayerController and a CharacterController. `current` is kept while
    // it has them (another one that is streamed in does not take over); else the lowest UUID.
    [[nodiscard]] static Entity Find(Scene& scene, Entity current = NullEntity);
    // What of the devices belongs to the figure.
    struct Devices {
        bool mouse    = true;  // the cursor is captured: its motion looks around
        bool buttons  = true;  // of the mouse: false while they click something else
        bool keyboard = true;  // false: a text field has it
        bool menu     = false; // clickable widgets show: arrow keys and those that press a button are theirs (no jump)
    };
    // `map`: the keys of the figure (FigureActions); actions it does not have: the usual keys.
    [[nodiscard]] static PlayerInput Read(const Input& input, float degreesPerPixel, const Devices& devices, float dt, const InputMap* map = nullptr);

    // Takes over the scene's figure (if any) before the scripts begin: a camera that BeginPlay
    // chooses stays then. After PhysicsWorld::Sync, which the bodies come from.
    void Begin(Scene& scene, PhysicsWorld& physics)
    {
        Reset();
        (void)Update(scene, physics, {}, 0.0f);
    }
    // Gives the view back: removes the Player Camera; the camera it replaced is primary again,
    // unless a script has chosen one meanwhile.
    void Leave(Scene& scene, PhysicsWorld& physics);

    // The figure walks, looks and hits (only with `ai`) as `input` says; false without a figure. A new
    // figure starts looking where its entity faces (-Z). Dead (Health) it only looks around. Shows its
    // Health on the screen ("Player Screen", a canvas made at run time).
    bool Update(Scene& scene, PhysicsWorld& physics, const PlayerInput& input, float dt, AiSystem* ai = nullptr);
    // Stands still (pause, focus lost) but keeps the view.
    void Halt(PhysicsWorld& physics);
    void Reset() { *this = {}; } // another scene

    [[nodiscard]] Entity Figure() const { return m_Figure; } // of the last Update
    [[nodiscard]] Entity Camera() const { return m_Camera; } // the "Player Camera" entity
    // Puts the camera where the figure is now (Update does it too).
    void UpdateView(Scene& scene, const PhysicsWorld& physics) const;
    // Whether the mouse turns the view (it is captured then); false: the pointer stays free.
    [[nodiscard]] static bool UsesMouse(const Scene& scene, Entity figure);
    void SetView(float yaw, float pitch); // radians, as FlyCamera; after the first Update

private:
    void ShowHealth(Scene& scene, float dt);
    void HideHealth(Scene& scene);

    Entity m_Figure = NullEntity;
    Entity m_Camera = NullEntity;
    Entity m_Replaced = NullEntity; // the primary camera before
    float  m_Yaw    = 0.0f; // FlyCamera convention: 0 = -Z, positive turns right
    float  m_Pitch  = 0.0f;
    glm::vec3 m_ViewAt{0.0f};     // fixed directions: the point the camera looks at (follows the figure)
    bool      m_ViewSet = false;
    // What the camera's lens was last set to: only changes of the Player Controller overwrite it (Set View Height stays).
    float     m_LensHeight = 0.0f; // <= 0: not set yet
    bool      m_LensParallel = false;
    float  m_Crouch = 0.0f; // 0 standing .. 1 crouching (the eyes follow smoothly)
    glm::vec3 m_Ahead{0.0f, 0.0f, -1.0f}; // where it hits: where it looks, in fixed views where it walked last
    float     m_NextAttack = 0.0f;        // s
    Entity    m_Screen = NullEntity, m_HealthBar = NullEntity, m_Pain = NullEntity;
    float     m_LastHealth = 0.0f, m_PainLeft = 0.0f; // the image is red for a moment after a hit (1 .. 0)
};

// Where the game happens for whoever looks through `camera`: the camera itself, but for figures seen from a fixed
// direction and for cameras without perspective, which stand far away, the point of the plane of the game in the middle of
// the image. The ears and level streaming are there.
[[nodiscard]] glm::vec3 ViewFocus(Scene& scene, const CameraData& camera);

} // namespace Engine
