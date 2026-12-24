#pragma once
#include <cstdint>
#include <functional>

namespace Engine {

// Typed, trivially copyable reference to an asset owned by the AssetManager.
// Stale handles (asset unloaded, slot reused) are detected via the generation.
template <class T>
struct AssetHandle {
    std::uint32_t index      = 0;
    std::uint32_t generation = 0; // 0 = null handle

    [[nodiscard]] explicit operator bool() const { return generation != 0; }
    friend bool operator==(AssetHandle, AssetHandle) = default;
};

// Generation of a slot after its asset is gone. 0: the counter is used up and the slot must be
// retired; starting over would make handles from long ago valid again.
[[nodiscard]] constexpr std::uint32_t NextHandleGeneration(std::uint32_t generation) noexcept { return generation + 1; }

struct Model;
struct Texture;
struct SoundData;
using ModelHandle   = AssetHandle<Model>;
using TextureHandle = AssetHandle<Texture>;
using SoundHandle   = AssetHandle<SoundData>;

enum class AssetState : std::uint8_t {
    Invalid,   // null or stale handle
    Loading,   // CPU work on a worker thread (file IO, decoding)
    Uploading, // GPU resources created, transfer in flight (not for sounds)
    Ready,
    Failed,    // see AssetFailedEvent / AssetManager::Error
};

} // namespace Engine

template <class T>
struct std::hash<Engine::AssetHandle<T>> {
    std::size_t operator()(Engine::AssetHandle<T> h) const noexcept
    {
        return std::hash<std::uint64_t>{}((std::uint64_t{h.generation} << 32) | h.index);
    }
};
