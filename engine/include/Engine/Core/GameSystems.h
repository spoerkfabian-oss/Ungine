#pragma once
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
class SceneRenderer;
class ScriptSystem;
class ThreadPool;
struct ProjectSettings;

// The gameplay systems a game, the editor or the sandbox runs a scene with: physics, audio, visual
// scripts, level streaming, particles, navigation and animation, wired to each other once (scripts
// reach every system, animation plays sounds and effects, streamed sub-levels end their scripts,
// the scene renderer draws the particles). Destruction runs in reverse order and unwires first, so
// no system outlives one it points to (animation before audio and particles, scripts before audio,
// physics last). Main thread; End the scripts / audio of a playing scene before destroying it.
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

private:
    SceneRenderer*                   m_SceneRenderer = nullptr;
    // Construction order; destroyed in reverse (see ~GameSystems).
    std::unique_ptr<PhysicsWorld>    m_Physics;
    std::unique_ptr<AudioSystem>     m_Audio;
    std::unique_ptr<ScriptSystem>    m_Scripts;
    std::unique_ptr<LevelStreamer>   m_Streamer;
    std::unique_ptr<ParticleWorld>   m_Particles;
    std::unique_ptr<NavigationWorld> m_Navigation;
    std::unique_ptr<AnimationSystem> m_Animation;
};

} // namespace Engine
