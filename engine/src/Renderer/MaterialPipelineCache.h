#pragma once
// Pipelines of custom materials outside the GPU scene (particles, terrain, foliage), keyed by the
// compiled shader set and what is drawn. Engine-private.
#include "Engine/Core/Log.h"
#include "Engine/Material/MaterialAsset.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/Vulkan/Bindless.h"
#include "Engine/Renderer/Vulkan/Pipeline.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <map>
#include <utility>

namespace Engine {

// The material's parameter block in this frame's transient memory.
[[nodiscard]] inline VkDeviceAddress PushMaterialBlock(Renderer& renderer, const MaterialAsset& material)
{
    const std::size_t         bytes = material.block.size() * sizeof(glm::vec4);
    const TransientAllocation a     = renderer.AllocateTransient(std::max(bytes, sizeof(glm::vec4)), 16);
    std::memcpy(a.cpu, material.block.data(), bytes);
    return a.gpu;
}

class MaterialPipelineCache {
public:
    explicit MaterialPipelineCache(Renderer& renderer) : m_Renderer(renderer) {}
    ~MaterialPipelineCache() { Release(0); }

    MaterialPipelineCache(const MaterialPipelineCache&)            = delete;
    MaterialPipelineCache& operator=(const MaterialPipelineCache&) = delete;

    // The pipeline of `variant`, built by build(builder) -> void (state and shaders) on first use;
    // nullptr if that failed (logged once). Stays valid until a Tick without a use for a while.
    template <class Build>
    const Pipeline* Get(const MaterialShaders& shaders, MaterialShader variant, Build&& build)
    {
        Entry& entry   = m_Entries[{shaders.key, variant}];
        entry.lastUsed = m_Frame;
        if (!entry.pipeline && !entry.failed) {
            try {
                GraphicsPipelineBuilder builder;
                build(builder);
                entry.pipeline = builder.Build(m_Renderer.GetContext().Device(), m_Renderer.GetBindless().PipelineLayout());
            } catch (const std::exception& e) {
                ENGINE_ERROR("Material pipeline ({}): {}", ToString(variant), e.what());
                entry.failed = true;
            }
        }
        return entry.failed ? nullptr : &entry.pipeline;
    }

    // Once per frame: frees pipelines unused for a while (after the frames in flight).
    void Tick()
    {
        ++m_Frame;
        Release(kKeepFrames);
    }

private:
    static constexpr std::uint64_t kKeepFrames = 240;
    struct Entry {
        Pipeline      pipeline;
        std::uint64_t lastUsed = 0;
        bool          failed   = false;
    };
    void Release(std::uint64_t keep)
    {
        std::erase_if(m_Entries, [&](auto& item) {
            if (keep != 0 && m_Frame - item.second.lastUsed < keep)
                return false;
            if (item.second.pipeline)
                m_Renderer.DeferRelease(std::move(item.second.pipeline));
            return true;
        });
    }

    Renderer&                                                 m_Renderer;
    std::map<std::pair<std::uint64_t, MaterialShader>, Entry> m_Entries;
    std::uint64_t                                             m_Frame = 0;
};

} // namespace Engine
