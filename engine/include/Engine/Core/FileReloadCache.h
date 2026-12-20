#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

// Hot reload by polling (data files that systems cache by path: physics materials, animation
// graphs, sound cues, particle effects). Remembers the modification time (Vfs::ModifiedTime) each
// watched file had when it was loaded. Poll reports a file once its time differs from that one and
// was the same at the previous poll: the writer is done (debounce, like AssetManager::PollFiles).
// Polls run at most once per interval of the clock. Paths are UTF-8 keys as the owner uses them.
// Not thread-safe.
class FileReloadCache {
public:
    using Clock = std::function<double()>; // seconds, never decreasing

    // An empty clock is std::chrono::steady_clock. The first Poll runs at once.
    explicit FileReloadCache(double intervalSeconds = 1.0, Clock clock = {});

    void SetClock(Clock clock); // tests and tools (empty: steady_clock)

    // `path` was (re)loaded: its current time is the loaded one. Starts watching it.
    void MarkLoaded(const std::string& path);
    void Forget(const std::string& path);
    void Clear();
    [[nodiscard]] bool Watching(const std::string& path) const;

    // Whether `path` differs from its loaded time right now (no interval, no debounce): for a file
    // the user just saved and wants to see at once.
    [[nodiscard]] bool Changed(const std::string& path) const;

    // The watched paths that changed and stayed unchanged since the previous poll (see above); empty
    // between intervals. The caller reloads them and calls MarkLoaded.
    [[nodiscard]] std::vector<std::string> Poll();

private:
    struct Times {
        std::filesystem::file_time_type loaded{};
        std::filesystem::file_time_type seen{};
    };
    [[nodiscard]] double Now() const;

    std::unordered_map<std::string, Times> m_Files;
    Clock                                  m_Clock;
    double                                 m_Interval = 1.0;
    double                                 m_NextPoll = 0.0;
    bool                                   m_Polled   = false;
};

} // namespace Engine
