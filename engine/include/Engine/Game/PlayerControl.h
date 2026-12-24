#pragma once
#include "Engine/ECS/Entity.h"

#include <glm/glm.hpp>

namespace Engine {

class AiWorld;
class Input;
class PhysicsWorld;
class Scene;

// What the user wants the figure to do in one frame.
struct PlayerInput {
    glm::vec2 move{0.0f}; // x right, y forward; longer than 1 is shortened
    glm::vec2 look{0.0f}; // radians: x right, y up
    bool      jump   = false; // held: jumps as soon as the figure stands
    bool      sprint = false;
    bool      crouch = false;
    bool      attack = false; // held: hits again and again
};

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
        bool mouse    = true;  // the cursor is captured
        bool keyboard = true;  // false: a text field has it
        bool menu     = false; // clickable widgets show: arrow keys, Space and gamepad South are theirs
    };
    [[nodiscard]] static PlayerInput Read(const Input& input, float degreesPerPixel, const Devices& devices, float dt);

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

    // The figure walks and looks as `input` says; false without a figure. A new figure starts
    // looking where its entity faces (-Z). With an AiWorld it can attack. Dead (Health at 0) it only
    // looks around.
    bool Update(Scene& scene, PhysicsWorld& physics, const PlayerInput& input, float dt, AiWorld* ai = nullptr);
    // Stands still (pause, focus lost) but keeps the view.
    void Halt(PhysicsWorld& physics);
    void Reset() { *this = {}; } // another scene

    [[nodiscard]] Entity Figure() const { return m_Figure; } // of the last Update
    [[nodiscard]] Entity Camera() const { return m_Camera; } // the "Player Camera" entity
    // Puts the camera where the figure is now (Update does it too).
    void UpdateView(Scene& scene, const PhysicsWorld& physics) const;
    void SetView(float yaw, float pitch); // radians, as FlyCamera; after the first Update

private:
    void ShowHealth(Scene& scene, float dt);

    Entity m_Figure = NullEntity;
    Entity m_Camera = NullEntity;
    Entity m_Replaced = NullEntity; // the primary camera before
    Entity m_Screen   = NullEntity; // canvas with the health bar
    Entity m_HealthBar = NullEntity;
    Entity m_Pain      = NullEntity; // red over the whole screen
    float  m_LastHealth = 0.0f;
    float  m_PainLeft   = 0.0f; // 1 .. 0 after a hit
    float  m_NextAttack = 0.0f; // s until it can hit again
    float  m_Yaw    = 0.0f; // FlyCamera convention: 0 = -Z, positive turns right
    float  m_Pitch  = 0.0f;
    float  m_Crouch = 0.0f; // 0 standing .. 1 crouching (the eyes follow smoothly)
};

} // namespace Engine
