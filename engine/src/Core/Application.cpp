#include "Engine/Core/Application.h"

#include <algorithm>
#include <chrono>

namespace Engine {

Application::Application(const ApplicationDesc& desc)
    : m_Desc(desc)
    , m_Window(std::make_unique<Window>(desc.window, m_Events))
    , m_Context(std::make_unique<VulkanContext>(
          *m_Window, VulkanContextDesc{.appName = desc.window.title,
                                       .enableValidation = desc.enableValidation,
                                       .pipelineCache    = desc.pipelineCache}))
    , m_Renderer(std::make_unique<Renderer>(*m_Context, *m_Window, m_Events, desc.renderer))
    , m_Jobs(std::make_unique<ThreadPool>(desc.workerThreads))
    , m_Assets(std::make_unique<AssetManager>(*m_Renderer, *m_Jobs, m_Events, m_Desc.assets))
    , m_Audio(std::make_unique<AudioEngine>(m_Desc.audio))
{
    ENGINE_INFO("Worker threads: {}", m_Jobs->ThreadCount());
}

Application::~Application() = default;

void Application::Run()
{
    using Clock = std::chrono::steady_clock;

    {
        PROFILE_ZONE("Initialize");
        OnInit();
    }

    auto   previous    = Clock::now();
    double accumulator = 0.0;

    while (!m_Window->ShouldClose()) {
        {
            PROFILE_ZONE("Window events");
            m_Input.NewFrame();     // clear last frame's deltas before new events arrive
            m_Window->PollEvents(); // immediate events (input, resize) dispatched here
            m_Events.Flush();       // deferred events (e.g. from loader threads)
        }

        if (m_Window->IsMinimized()) {
            // No frames: sleep, but wake up regularly so background loads still finish (their
            // uploads are submitted and acquired directly instead of by BeginFrame).
            m_Window->WaitEvents(0.1);
            m_Renderer->GetUploader().Flush();
            m_Assets->Update();
            OnIdle();
            previous = Clock::now(); // don't count minimized time as a frame
            m_Load.SkipTime();
            continue;
        }

        const auto now = Clock::now();
        const double elapsed   = std::chrono::duration<double>(now - previous).count();
        const double frameTime = std::min(elapsed, m_Desc.maxFrameTime); // the game never jumps further
        previous = now;

        accumulator += frameTime;
        while (accumulator >= m_Desc.fixedTimestep) {
            PROFILE_ZONE("Fixed update");
            OnFixedUpdate(m_Desc.fixedTimestep);
            accumulator -= m_Desc.fixedTimestep;
        }

        {
            PROFILE_ZONE("Asset updates");
            m_Assets->Update(); // finished loads -> AssetLoadedEvent before game code runs
        }
        {
            PROFILE_ZONE("Update");
            OnUpdate(frameTime);
        }

        if (auto frame = [&] {
                PROFILE_WAIT("Wait for GPU"); // a stutter here: the GPU is behind
                return m_Renderer->BeginFrame();
            }()) {
            {
                PROFILE_ZONE_COLOR("Render", 80, 160, 255);
                OnRender(*frame, accumulator / m_Desc.fixedTimestep);
            }
            PROFILE_ZONE("Submit + present");
            m_Renderer->EndFrame(*frame);
        }
        TS_COUNTER("Frame time ms", elapsed * 1000.0);
        TS_FRAME();
        if (m_Load.Recording())
            m_Load.EndFrame(&m_Renderer->Profiler(), m_Context->MemoryInUse());
    }

    m_Context->WaitIdle(); // GPU must be idle before any resource is destroyed
    OnShutdown();
}

} // namespace Engine
