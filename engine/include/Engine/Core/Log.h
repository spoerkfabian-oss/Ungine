#pragma once
#include <cstdio>
#include <format>
#include <string>
#include <utility>

namespace Engine::Log {

enum class Level { Trace, Info, Warn, Error };

// Optional copy of all output (GUI apps without a console). Set once at startup, before other
// threads log; closed by CloseFile (or at exit).
inline std::FILE* g_File = nullptr;
// Everything to stderr: programs whose stdout is their result or a protocol (UngineCli).
inline bool g_ConsoleToStderr = false;
// Also gets every message, on the thread that logs it (the editor's remote control). Set like g_File.
inline void (*g_Tap)(Level level, const std::string& message) = nullptr;
bool OpenFile(const char* utf8Path); // Platform.cpp
void CloseFile();

template <class... Args>
void Write(Level level, std::format_string<Args...> fmt, Args&&... args)
{
    static constexpr const char* kTags[] = {"TRACE", "INFO ", "WARN ", "ERROR"};
    const std::string msg = std::format(fmt, std::forward<Args>(args)...);
    std::FILE* out = level >= Level::Warn || g_ConsoleToStderr ? stderr : stdout;
    std::fprintf(out, "[%s] %s\n", kTags[static_cast<int>(level)], msg.c_str());
    if (g_File) {
        std::fprintf(g_File, "[%s] %s\n", kTags[static_cast<int>(level)], msg.c_str());
        if (level >= Level::Warn)
            std::fflush(g_File);
    }
    if (g_Tap)
        g_Tap(level, msg);
}

} // namespace Engine::Log

#define ENGINE_TRACE(...) ::Engine::Log::Write(::Engine::Log::Level::Trace, __VA_ARGS__)
#define ENGINE_INFO(...)  ::Engine::Log::Write(::Engine::Log::Level::Info,  __VA_ARGS__)
#define ENGINE_WARN(...)  ::Engine::Log::Write(::Engine::Log::Level::Warn,  __VA_ARGS__)
#define ENGINE_ERROR(...) ::Engine::Log::Write(::Engine::Log::Level::Error, __VA_ARGS__)
