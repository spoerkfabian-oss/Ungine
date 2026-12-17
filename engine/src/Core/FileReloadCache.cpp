#include "Engine/Core/FileReloadCache.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace Engine {

FileReloadCache::FileReloadCache(double intervalSeconds, Clock clock)
    : m_Clock(std::move(clock)), m_Interval(std::max(intervalSeconds, 0.0))
{
}

void FileReloadCache::SetClock(Clock clock)
{
    m_Clock  = std::move(clock);
    m_Polled = false; // the new clock has another origin
}

double FileReloadCache::Now() const
{
    if (m_Clock)
        return m_Clock();
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void FileReloadCache::MarkLoaded(const std::string& path)
{
    const auto time = Vfs::ModifiedTime(PathFromUtf8(path));
    m_Files[path]   = {time, time};
}

void FileReloadCache::Forget(const std::string& path) { m_Files.erase(path); }

void FileReloadCache::Clear() { m_Files.clear(); }

bool FileReloadCache::Watching(const std::string& path) const { return m_Files.contains(path); }

bool FileReloadCache::Changed(const std::string& path) const
{
    const auto it = m_Files.find(path);
    return it != m_Files.end() && Vfs::ModifiedTime(PathFromUtf8(path)) != it->second.loaded;
}

std::vector<std::string> FileReloadCache::Poll()
{
    std::vector<std::string> changed;
    const double             now = Now();
    if (m_Polled && now < m_NextPoll)
        return changed;
    m_Polled   = true;
    m_NextPoll = now + m_Interval;
    for (auto& [path, times] : m_Files) {
        const auto time   = Vfs::ModifiedTime(PathFromUtf8(path));
        const bool stable = time == times.seen;
        times.seen        = time;
        if (time != times.loaded && stable)
            changed.push_back(path);
    }
    std::ranges::sort(changed); // deterministic reload order
    return changed;
}

} // namespace Engine
