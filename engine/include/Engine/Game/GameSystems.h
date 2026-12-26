#pragma once
#include "Engine/Ai/AiSystem.h"

#include <cstdint>
#include <memory>

namespace Engine {

class AnimationSystem;
class AssetManager;
class AudioEngine;
class AudioSystem;
class EventBus;
class Input;
class LevelStreamer;
class NavigationWorld;
class ParticleWorld;
class PhysicsWorld;
class Scene;
class SceneRenderer;
class ScriptSystem;
class ThreadPool;
struct ProjectSettings;

// The light the AI sees by: the sky of a scene renderer.
[[nodiscard]] AiLighting AiLightingOf(const SceneRenderer& renderer);

// The gameplay systems a game, the editor or the sandbox runs a scene with: physics, audio, visual
// scripts, level streaming, particles, navigation, animation and AI, wired to each other once (scripts
// reach every system, animation plays sounds and effects, streamed sub-levels end their scripts,
// the scene renderer draws the particles). Destruction runs in reverse order and unwires first, so
// no system outlives one it points to (AI before all, animation before audio and particles, navigation before
// physics (its character agents), scripts before audio, physics last). A constructor that throws
// part-way tears down what it built the same way and leaves the scene renderer untouched.
// Main thread; End the scripts / audio of a playing scene before destroying it.
//
// The accessors return references that stay valid for the lifetime of the GameSystems object;
// owners keep the object (not pointers into it) and reach the systems through it.
class GameSystems {
public:
    struct Desc {
        ThreadPool&    jobs;
        EventBus&      events;
        AssetManager&  assets;
        AudioEngine&   audio;
        const Input*   input         = nullptr;
        SceneRenderer* sceneRenderer = nullptr; // draws the particles (optional)
        // Audio mix and navigation settings of the project (optional: defaults).
        const ProjectSettings* settings = nullptr;
        // Tests: the constructor throws after building this many systems (1..8; 0 = never).
        std::uint32_t failAfterForTesting = 0;
    };

    explicit GameSystems(const Desc& desc);
    ~GameSystems();

    GameSystems(const GameSystems&)            = delete;
    GameSystems& operator=(const GameSystems&) = delete;

    [[nodiscard]] PhysicsWorld&    Physics() { return *m_Physics; }
    [[nodiscard]] AudioSystem&     Audio() { return *m_Audio; }
    [[nodiscard]] ScriptSystem&    Scripts() { return *m_Scripts; }
    [[nodiscard]] LevelStreamer&   Streamer() { return *m_Streamer; }
    [[nodiscard]] ParticleWorld&   Particles() { return *m_Particles; }
    [[nodiscard]] NavigationWorld& Navigation() { return *m_Navigation; }
    [[nodiscard]] AnimationSystem& Animation() { return *m_Animation; }
    [[nodiscard]] AiSystem&        Ai() { return *m_Ai; }

    // One frame of the AI (after the scripts, before the navigation) with the light of the scene renderer's sky.
    void UpdateAi(Scene& scene, float dt);

private:
    void Build(const Desc& desc);
    void Teardown() noexcept; // reverse order; also for a partially built object

    SceneRenderer*                   m_SceneRenderer = nullptr;
    // Construction order; destroyed in reverse (see ~GameSystems).
    std::unique_ptr<PhysicsWorld>    m_Physics;
    std::unique_ptr<AudioSystem>     m_Audio;
    std::unique_ptr<ScriptSystem>    m_Scripts;
    std::unique_ptr<LevelStreamer>   m_Streamer;
    std::unique_ptr<ParticleWorld>   m_Particles;
    std::unique_ptr<NavigationWorld> m_Navigation;
    std::unique_ptr<AnimationSystem> m_Animation;
    std::unique_ptr<AiSystem>        m_Ai;
};

} // namespace Engine
