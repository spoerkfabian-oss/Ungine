#pragma once
#include "Engine/Assets/AssetManager.h"
#include "Engine/Audio/AudioEngine.h"
#include "Engine/Core/Input.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Core/ThreadPool.h"
#include "Engine/Core/Window.h"
#include "Engine/Events/EventBus.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/Vulkan/VulkanContext.h"

#include <memory>

namespace Engine {

#ifdef ENGINE_DEBUG
inline constexpr bool kDebugBuild = true;
#else
inline constexpr bool kDebugBuild = false;
#endif

struct ApplicationDesc {
    WindowDesc    window{};
    RendererDesc  renderer{};
    AssetManagerDesc assets{}; // texture import / cache, mesh LODs, hot reload
    AudioEngineDesc  audio{};  // falls back to offline mixing without an output device
    std::filesystem::path pipelineCache = "asset_cache/pipelines.bin"; // empty: not persisted
    bool          enableValidation = kDebugBuild;
    double        fixedTimestep    = 1.0 / 60.0; // physics tick (Jolt, Phase 3)
    double        maxFrameTime     = 0.25;       // clamp to avoid "spiral of death"
    std::uint32_t workerThreads    = 0;          // 0 = ThreadPool::DefaultThreadCount()
    ProfileOptions profile{};                    // --profile: Timesaver (Engine/Core/Profiling.h)
};

class Application {
public:
    explicit Application(const ApplicationDesc& desc);
    virtual ~Application();

    Application(const Application&)            = delete;
    Application& operator=(const Application&) = delete;

    void Run();

protected:
    virtual void OnInit() {}
    virtual void OnFixedUpdate(double /*dt*/) {}
    virtual void OnUpdate(double /*dt*/) {}
    virtual void OnRender(const FrameContext& /*frame*/, double /*interpolationAlpha*/) {}
    virtual void OnIdle() {} // minimized: no updates or frames, about ten times a second
    virtual void OnShutdown() {}

    [[nodiscard]] EventBus&      GetEvents()   { return m_Events; }
    [[nodiscard]] Input&         GetInput()    { return m_Input; }
    [[nodiscard]] Window&        GetWindow()   { return *m_Window; }
    [[nodiscard]] VulkanContext& GetContext()  { return *m_Context; }
    [[nodiscard]] Renderer&      GetRenderer() { return *m_Renderer; }
    [[nodiscard]] ThreadPool&    GetJobs()     { return *m_Jobs; }
    [[nodiscard]] AssetManager&  GetAssets()   { return *m_Assets; }
    [[nodiscard]] AudioEngine&   GetAudio()    { return *m_Audio; }
    [[nodiscard]] LoadMonitor&   GetLoad()     { return m_Load; } // gets every frame while it records

private:
    ApplicationDesc m_Desc;
    // Declaration order = reverse destruction order:
    // audio -> assets -> jobs -> renderer -> context -> window -> input -> event bus -> profiling.
    ProfilingSession               m_Profiling{m_Desc.profile}; // first: every thread is measured
    LoadMonitor                    m_Load;
    EventBus                       m_Events;
    Input                          m_Input{m_Events};
    std::unique_ptr<Window>        m_Window;
    std::unique_ptr<VulkanContext> m_Context;
    std::unique_ptr<Renderer>      m_Renderer;
    std::unique_ptr<ThreadPool>    m_Jobs;
    std::unique_ptr<AssetManager>  m_Assets; // waits for its jobs, defers GPU frees to the renderer
    std::unique_ptr<AudioEngine>   m_Audio;
};

} // namespace Engine
