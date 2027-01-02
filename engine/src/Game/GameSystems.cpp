#include "Engine/Game/GameSystems.h"

#include "Engine/Ai/AiSystem.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Core/Project.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/LevelStreaming.h"
#include "Engine/Script/ScriptSystem.h"

#include <stdexcept>

namespace Engine {

GameSystems::GameSystems(const Desc& desc)
{
    try {
        Build(desc);
    } catch (...) {
        Teardown(); // the destructor does not run for a constructor that throws
        throw;
    }
    // Only a fully built object hands its particles out: nothing can dangle if a system above throws.
    m_SceneRenderer = desc.sceneRenderer;
    if (m_SceneRenderer)
        m_SceneRenderer->particles = m_Particles.get();
}

void GameSystems::Build(const Desc& desc)
{
    std::uint32_t built = 0;
    const auto    step  = [&] {
        if (++built == desc.failAfterForTesting)
            throw std::runtime_error("GameSystems: injected construction failure");
    };
    m_Physics = std::make_unique<PhysicsWorld>(desc.jobs, desc.events, &desc.assets);
    step();
    m_Audio = std::make_unique<AudioSystem>(desc.audio, &desc.assets, m_Physics.get());
    if (desc.settings)
        m_Audio->Apply(desc.settings->audio);
    step();
    m_Scripts = std::make_unique<ScriptSystem>(desc.events, desc.input, m_Physics.get(), &desc.assets, m_Audio.get());
    step();
    m_Streamer = std::make_unique<LevelStreamer>(desc.jobs, &desc.assets, &desc.events);
    ScriptSystem* scripts = m_Scripts.get();
    m_Streamer->SetUnloadHook([scripts](Scene& scene, std::span<const Entity> roots) { scripts->EndPlayFor(scene, roots); });
    m_Scripts->SetLevelStreamer(m_Streamer.get());
    step();
    m_Particles = std::make_unique<ParticleWorld>(&desc.jobs, &desc.assets, m_Physics.get());
    m_Scripts->SetParticleWorld(m_Particles.get());
    step();
    m_Navigation = std::make_unique<NavigationWorld>(&desc.jobs, &desc.assets, m_Physics.get());
    if (desc.settings)
        m_Navigation->SetSettings(desc.settings->navigation);
    m_Scripts->SetNavigationWorld(m_Navigation.get());
    step();
    m_Animation = std::make_unique<AnimationSystem>(&desc.assets, m_Physics.get(), &desc.events);
    m_Animation->SetAudio(m_Audio.get());
    m_Animation->SetParticles(m_Particles.get());
    m_Scripts->SetAnimationSystem(m_Animation.get());
    step();
    m_Ai = std::make_unique<AiSystem>(&desc.events, m_Physics.get(), m_Navigation.get(), m_Animation.get());
    m_Scripts->SetAiSystem(m_Ai.get());
    m_Ai->SetRemoveHook([scripts](Scene& scene, Entity e) { scripts->EndPlayFor(scene, std::span(&e, 1)); });
    step();
}

GameSystems::~GameSystems() { Teardown(); }

AiLighting AiLightingOf(const SceneRenderer& renderer)
{
    const SceneLighting& light = renderer.lighting;
    return {light.sky.sunDirection, light.sky.sunIntensity, light.sky.skyIntensity * light.iblIntensity};
}

void GameSystems::UpdateAi(Scene& scene, float dt)
{
    if (m_SceneRenderer)
        m_Ai->SetLighting(AiLightingOf(*m_SceneRenderer));
    m_Ai->Update(scene, dt);
}

void GameSystems::Teardown() noexcept
{
    // Reverse construction order; every system is unwired before it goes. Members not built yet
    // (a constructor that threw) are null.
    if (m_Scripts)
        m_Scripts->SetAiSystem(nullptr);
    m_Ai.reset(); // points to physics, navigation and animation
    if (m_Scripts)
        m_Scripts->SetAnimationSystem(nullptr);
    m_Animation.reset(); // points to audio and particles
    if (m_Scripts)
        m_Scripts->SetNavigationWorld(nullptr);
    m_Navigation.reset(); // stops its character agents in the physics
    if (m_Scripts)
        m_Scripts->SetParticleWorld(nullptr);
    if (m_SceneRenderer && m_Particles && m_SceneRenderer->particles == m_Particles.get())
        m_SceneRenderer->particles = nullptr;
    m_Particles.reset(); // releases its textures / meshes
    if (m_Scripts)
        m_Scripts->SetLevelStreamer(nullptr);
    if (m_Streamer)
        m_Streamer->SetUnloadHook({});
    m_Streamer.reset();
    m_Scripts.reset(); // points to audio and physics
    m_Audio.reset();   // releases its sounds
    m_Physics.reset();
}

} // namespace Engine
