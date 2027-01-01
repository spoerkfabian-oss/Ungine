#pragma once
// Live profiling with Timesaver (https://github.com/spoerkfabian-oss/Timesaver).
//
// Built with -DENGINE_TIMESAVER=ON (the releases) the editor connects to Timesaver whenever that
// runs on this computer and keeps its last seconds for the case of a crash, unless the user switched
// it off; the player and the sandbox only with --profile, without crash memory. Without ENGINE_TIMESAVER the TS_* macros compile to nothing and --profile only
// prints a warning.
//
// PROFILE_ZONE("Name") measures to the end of the block, PROFILE_WAIT does so for waiting (for the graphics card, the
// screen); both go to Timesaver and to the editor's Load window (LoadMonitor.h), which works in every build. Only for
// Timesaver, from the vendored trace_client.hpp: TS_FRAME() marks a frame, TS_COUNTER("Name", value) records a value.
// They never allocate, lock, wait or do I/O, so they are fine on the render, physics and audio threads.
#include "Engine/Core/LoadMonitor.h"

#include <trace_client.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#define ENGINE_PROFILE_JOIN2(a, b) a##b
#define ENGINE_PROFILE_JOIN(a, b) ENGINE_PROFILE_JOIN2(a, b)
#define PROFILE_ZONE(name) \
    TS_ZONE(name);         \
    const ::Engine::LoadRecording::Zone ENGINE_PROFILE_JOIN(loadZone, __LINE__)(name)
#define PROFILE_ZONE_COLOR(name, r, g, b) \
    TS_ZONE_COLOR(name, r, g, b);         \
    const ::Engine::LoadRecording::Zone ENGINE_PROFILE_JOIN(loadZone, __LINE__)(name)
#define PROFILE_WAIT(name)               \
    TS_ZONE_COLOR(name, 200, 80, 80);    \
    const ::Engine::LoadRecording::Zone ENGINE_PROFILE_JOIN(loadZone, __LINE__)(name, true)

namespace Engine {

/// Setup of a thread whose zones are to be recorded (Timesaver and the Load window): once, before its work.
void NameProfiledThread(const std::string& name);

/// Whether this build can profile (configured with ENGINE_TIMESAVER).
#ifdef ENABLE_TIMESAVER
inline constexpr bool kProfilingBuilt = true;
#else
inline constexpr bool kProfilingBuilt = false;
#endif

struct ProfileOptions {
    bool                  live = false; // stream to `trace-app live` on 127.0.0.1
    std::filesystem::path file;         // or record into this .trace file
    std::uint16_t         port = timesaver::kDefaultPort;
    std::string           program;      // name in the viewer (empty: the executable's), with the build number
    bool                  crashMemory = false; // live: keep the last seconds on disk for the case of a crash
    std::filesystem::path crashFolder;         // of the crash memory, for tests (empty: where Timesaver looks)

    [[nodiscard]] bool Enabled() const { return live || !file.empty(); }
};

/// Takes --profile (live), --profile=FILE.trace and --profile-port N out of `args` (the program
/// name at index 0 stays). Returns an error text for a bad port, else an empty one.
[[nodiscard]] std::string TakeProfileOptions(std::vector<std::string>& args, ProfileOptions& options);

/// The user's switch in `folder` (UserConfigDirectory()): whether the editor always offers itself to
/// Timesaver. On unless it was switched off.
[[nodiscard]] bool AlwaysProfile(const std::filesystem::path& folder);
bool               SetAlwaysProfile(bool enabled, const std::filesystem::path& folder);

/// Starts recording for its lifetime; Application holds one, so that every thread it starts is
/// measured. The thread that makes it is "Main" (also the render thread: frames are recorded there).
/// When an exception ends it, the crash memory is kept as after a crash. Does nothing if the options are off or the build has no profiling.
class ProfilingSession {
public:
    explicit ProfilingSession(const ProfileOptions& options);
    ~ProfilingSession();
    ProfilingSession(const ProfilingSession&)            = delete;
    ProfilingSession& operator=(const ProfilingSession&) = delete;

    [[nodiscard]] bool Active() const { return m_Active; }

private:
    bool m_Active     = false;
    int  m_Exceptions = 0; // in flight when it was made
};

} // namespace Engine
