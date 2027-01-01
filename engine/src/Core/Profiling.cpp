#include "Engine/Core/Profiling.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/SelfUpdate.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <exception>
#include <optional>
#include <system_error>

namespace Engine {

std::string TakeProfileOptions(std::vector<std::string>& args, ProfileOptions& options)
{
    std::string error;
    for (std::size_t i = 1; i < args.size();) {
        const std::string& arg = args[i];
        if (arg == "--profile") {
            options.live = true;
        } else if (arg.starts_with("--profile=")) {
            // Absolute at once: the editor changes the working directory to the project later.
            std::error_code ec;
            options.file = PathFromUtf8(arg.substr(10));
            if (options.file.empty())
                error = "--profile= needs a file name";
            else if (const auto absolute = std::filesystem::absolute(options.file, ec); !ec)
                options.file = absolute;
        } else if (arg == "--profile-port") {
            unsigned   port  = 0;
            const bool given = i + 1 < args.size();
            const std::string& text = given ? args[i + 1] : arg;
            const auto [end, code]  = std::from_chars(text.data(), text.data() + text.size(), port);
            if (!given || code != std::errc{} || end != text.data() + text.size() || port == 0 || port > 65535)
                error = "--profile-port needs a number between 1 and 65535";
            else
                options.port = static_cast<std::uint16_t>(port);
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(std::min(i + 2, args.size())));
            continue;
        } else {
            ++i;
            continue;
        }
        args.erase(args.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return error;
}

bool AlwaysProfile(const std::filesystem::path& folder)
{
    const std::optional<std::string> text = Vfs::ReadText(folder / "timesaver.json");
    const nlohmann::json             j    = text ? nlohmann::json::parse(*text, nullptr, false) : nlohmann::json();
    return !(j.is_object() && j.contains("enabled") && j["enabled"] == false);
}

bool SetAlwaysProfile(bool enabled, const std::filesystem::path& folder)
{
    return WriteFileAtomic(folder / "timesaver.json", nlohmann::json{{"enabled", enabled}}.dump(2) + '\n');
}

void NameProfiledThread(const std::string& name)
{
    timesaver::register_thread(name.c_str());
    LoadRecording::RegisterThread(name);
}

ProfilingSession::ProfilingSession(const ProfileOptions& options) : m_Exceptions(std::uncaught_exceptions())
{
    LoadRecording::RegisterThread("Main"); // for the Load window, in every build
    if (!options.Enabled())
        return;
    if (!options.program.empty()) {
        const std::string build = EngineBuildNumber() ? std::to_string(EngineBuildNumber()) : std::string();
        timesaver::set_program(options.program.c_str(), build.c_str());
    }
    if constexpr (!kProfilingBuilt) {
        // An else branch, not an early return: MSVC would call the rest unreachable (C4702).
        ENGINE_WARN("Profiling: this build has no Timesaver support (configure with -DENGINE_TIMESAVER=ON)");
    } else if (!options.file.empty()) {
        m_Active = timesaver::start_file(PathToUtf8(options.file).c_str());
        if (m_Active)
            ENGINE_INFO("Profiling: recording into '{}'", PathToUtf8(options.file));
        else
            ENGINE_WARN("Profiling: cannot create '{}'", PathToUtf8(options.file));
    } else {
        if (options.crashMemory)
            timesaver::enable_crash_memory(options.crashFolder.empty() ? nullptr : PathToUtf8(options.crashFolder).c_str());
        else
            timesaver::disable_crash_memory();
        m_Active = timesaver::start_live(options.port);
        if (m_Active)
            ENGINE_INFO("Profiling: ready for Timesaver on 127.0.0.1:{} ({})", options.port,
                        options.crashMemory ? "keeps the last seconds for the case of a crash" : "records only while it is open");
        else
            ENGINE_WARN("Profiling: live streaming could not start");
    }
    timesaver::register_thread("Main");
}

ProfilingSession::~ProfilingSession()
{
    if (std::uncaught_exceptions() > m_Exceptions)
        timesaver::save_recent(); // the program ends with an error: what it did before must not be deleted
    if (m_Active && !timesaver::finish())
        ENGINE_WARN("Profiling: the trace file is incomplete (disk full?)");
}

} // namespace Engine
