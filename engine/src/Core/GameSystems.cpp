#include "Engine/Core/GameSystems.h"

#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Core/Project.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/LevelStreaming.h"
#include "Engine/Script/ScriptSystem.h"

namespace Engine {

GameSystems::GameSystems(const Desc& desc) : m_SceneRenderer(desc.sceneRenderer)
{
    m_Physics = std::make_unique<PhysicsWorld>(desc.jobs, desc.events, &desc.assets);
    m_Audio   = std::make_unique<AudioSystem>(desc.audio, &desc.assets, m_Physics.get());
    if (desc.settings)
        m_Audio->Apply(desc.settings->audio);
    m_Scripts  = std::make_unique<ScriptSystem>(desc.events, desc.input, m_Physics.get(), &desc.assets, m_Audio.get());
    m_Streamer = std::make_unique<LevelStreamer>(desc.jobs, &desc.assets, &desc.events);
    ScriptSystem* scripts = m_Scripts.get();
    m_Streamer->SetUnloadHook([scripts](Scene& scene, std::span<const Entity> roots) { scripts->EndPlayFor(scene, roots); });
    m_Scripts->SetLevelStreamer(m_Streamer.get());
    m_Particles = std::make_unique<ParticleWorld>(&desc.jobs, &desc.assets, m_Physics.get());
    m_Scripts->SetParticleWorld(m_Particles.get());
    if (m_SceneRenderer)
        m_SceneRenderer->particles = m_Particles.get();
    m_Navigation = std::make_unique<NavigationWorld>(&desc.jobs, &desc.assets, m_Physics.get());
    if (desc.settings)
        m_Navigation->SetSettings(desc.settings->navigation);
    m_Scripts->SetNavigationWorld(m_Navigation.get());
    m_Animation = std::make_unique<AnimationSystem>(&desc.assets, m_Physics.get(), &desc.events);
    m_Animation->SetAudio(m_Audio.get());
    m_Animation->SetParticles(m_Particles.get());
    m_Scripts->SetAnimationSystem(m_Animation.get());
}

GameSystems::~GameSystems()
{
    // Reverse construction order; every system is unwired before it goes.
    m_Scripts->SetAnimationSystem(nullptr);
    m_Animation.reset(); // points to audio and particles
    m_Scripts->SetNavigationWorld(nullptr);
    m_Navigation.reset();
    m_Scripts->SetParticleWorld(nullptr);
    if (m_SceneRenderer && m_SceneRenderer->particles == m_Particles.get())
        m_SceneRenderer->particles = nullptr;
    m_Particles.reset(); // releases its textures / meshes
    m_Scripts->SetLevelStreamer(nullptr);
    m_Streamer->SetUnloadHook({});
    m_Streamer.reset();
    m_Scripts.reset(); // points to audio and physics
    m_Audio.reset();   // releases its sounds
    m_Physics.reset();
}

} // namespace Engine
