#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>

namespace Engine {

// Asset references held for systems that find their assets by path while they run (decal
// textures, terrain layer textures, foliage meshes, particle textures and meshes): Acquire loads
// a key on first use and marks it used, Touch keeps a key alive, Tick (once per frame / update)
// releases the keys not used for more than `keepTicks` ticks, Clear and the destructor release
// everything. Main thread (like the AssetManager it holds handles of).
template <class Handle>
class AssetLeaseCache {
public:
    using ReleaseFn = std::function<void(Handle)>;

    AssetLeaseCache(ReleaseFn release, std::uint64_t keepTicks) : m_Release(std::move(release)), m_Keep(keepTicks) {}
    ~AssetLeaseCache() { Clear(); }

    AssetLeaseCache(const AssetLeaseCache&)            = delete;
    AssetLeaseCache& operator=(const AssetLeaseCache&) = delete;

    // The handle of `key`, loaded by `load()` (returning a Handle) the first time.
    template <class Load>
    Handle Acquire(const std::string& key, Load&& load)
    {
        auto it = m_Entries.find(key);
        if (it == m_Entries.end())
            it = m_Entries.emplace(key, Entry{.handle = std::forward<Load>(load)()}).first;
        it->second.lastUsed = m_Tick;
        return it->second.handle;
    }

    // Marks a held key as used (no-op for keys not held).
    void Touch(const std::string& key)
    {
        if (const auto it = m_Entries.find(key); it != m_Entries.end())
            it->second.lastUsed = m_Tick;
    }

    // Advances the clock and releases what was not used for more than keepTicks ticks.
    void Tick()
    {
        ++m_Tick;
        for (auto it = m_Entries.begin(); it != m_Entries.end();) {
            if (m_Tick - it->second.lastUsed > m_Keep) {
                Handle handle = it->second.handle;
                it            = m_Entries.erase(it);
                m_Release(handle);
            } else {
                ++it;
            }
        }
    }

    void Clear()
    {
        auto entries = std::exchange(m_Entries, {});
        for (auto& [key, entry] : entries)
            m_Release(entry.handle);
    }

    [[nodiscard]] std::size_t Size() const { return m_Entries.size(); }
    [[nodiscard]] bool        Contains(const std::string& key) const { return m_Entries.contains(key); }

private:
    struct Entry {
        Handle        handle{};
        std::uint64_t lastUsed = 0; // m_Tick
    };
    std::unordered_map<std::string, Entry> m_Entries;
    ReleaseFn                              m_Release;
    std::uint64_t                          m_Keep = 0;
    std::uint64_t                          m_Tick = 0;
};

} // namespace Engine
