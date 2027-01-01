#include "Engine/Assets/MeshOptimizer.h"
#include "Engine/Core/Profiling.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>

namespace Engine {

namespace {
constexpr float kOverdrawThreshold = 1.05f; // allowed vertex cache degradation for less overdraw

// Vertex range [first, first + count) of every submesh; true where no other submesh overlaps it.
std::vector<bool> ExclusiveVertexRanges(const ModelData& data, const std::vector<std::uint32_t>& counts)
{
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges; // begin, end
    for (const Mesh& mesh : data.meshes)
        for (const Submesh& sm : mesh.submeshes) {
            const auto begin = static_cast<std::uint64_t>(sm.vertexOffset);
            ranges.emplace_back(begin, begin + counts[ranges.size()]);
        }
    std::vector<std::size_t> order(ranges.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) { return ranges[a] < ranges[b]; });

    std::vector<bool> exclusive(ranges.size(), true);
    std::uint64_t     reach = 0;
    std::size_t       reachOwner = 0;
    for (std::size_t k = 0; k < order.size(); ++k) {
        const auto [begin, end] = ranges[order[k]];
        if (k > 0 && begin < reach) { // overlaps an earlier range
            exclusive[order[k]] = false;
            exclusive[reachOwner] = false;
        }
        if (end > reach) {
            reach      = end;
            reachOwner = order[k];
        }
    }
    return exclusive;
}

std::uint32_t PackCone(const meshopt_Bounds& b)
{
    const auto byte = [](signed char v) { return static_cast<std::uint32_t>(static_cast<std::uint8_t>(v)); };
    return byte(b.cone_axis_s8[0]) | byte(b.cone_axis_s8[1]) << 8 | byte(b.cone_axis_s8[2]) << 16 |
           byte(b.cone_cutoff_s8) << 24;
}

// Clusters of one level; its indices are rewritten in cluster order.
void ClusterLevel(std::vector<MeshCluster>& out, std::span<std::uint32_t> indices, const Vertex* vertices)
{
    constexpr std::size_t kMaxVertices = 128;
    constexpr float       kConeWeight  = 0.25f; // some preference for clusters that face one way
    const std::size_t     vertexCount  = std::size_t{std::ranges::max(indices)} + 1;
    for (const std::uint32_t i : indices) {
        const glm::vec3& p = vertices[i].position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            return; // no usable bounds
    }
    std::vector<meshopt_Meshlet> meshlets(meshopt_buildMeshletsBound(indices.size(), kMaxVertices, kMaxClusterTriangles));
    std::vector<unsigned int>    meshletVertices(meshlets.size() * kMaxVertices);
    std::vector<unsigned char>   meshletTriangles(meshlets.size() * kMaxClusterTriangles * 3);
    meshlets.resize(meshopt_buildMeshlets(meshlets.data(), meshletVertices.data(), meshletTriangles.data(), indices.data(),
                                          indices.size(), &vertices[0].position.x, vertexCount, sizeof(Vertex),
                                          kMaxVertices, kMaxClusterTriangles, kConeWeight));
    std::size_t written = 0;
    for (const meshopt_Meshlet& m : meshlets) {
        const std::span<std::uint32_t> target = indices.subspan(written, std::size_t{m.triangle_count} * 3);
        glm::vec3 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
        for (std::size_t i = 0; i < target.size(); ++i) {
            target[i]          = meshletVertices[m.vertex_offset + meshletTriangles[m.triangle_offset + i]];
            const glm::vec3& p = vertices[target[i]].position;
            lo                 = glm::min(lo, p);
            hi                 = glm::max(hi, p);
        }
        const meshopt_Bounds bounds = meshopt_computeClusterBounds(target.data(), target.size(), &vertices[0].position.x,
                                                                   vertexCount, sizeof(Vertex));
        const glm::vec3 center = lo * 0.5f + hi * 0.5f;
        out.push_back({.center    = center,
                       .triangles = static_cast<std::uint32_t>(written / 3) << 7 | (m.triangle_count - 1),
                       .extent    = glm::max(hi - center, center - lo),
                       .cone      = PackCone(bounds)});
        written += target.size();
    }
}
} // namespace

void BuildMeshClusters(ModelData& data)
{
    data.clusters.clear();
    for (Mesh& mesh : data.meshes)
        for (Submesh& sm : mesh.submeshes) {
            for (SubmeshLod& lod : sm.lods)
                lod.firstCluster = lod.clusterCount = 0;
            if (!data.skinInfluences.empty() || mesh.morph.TargetCount() > 0)
                continue;
            for (std::uint32_t l = 0; l < std::min(sm.lodCount, kMaxLods); ++l) {
                SubmeshLod& lod = sm.lods[l];
                if (lod.indexCount % 3 != 0 || lod.indexCount / 3 < kMinClusterTriangles)
                    continue;
                lod.firstCluster = static_cast<std::uint32_t>(data.clusters.size());
                ClusterLevel(data.clusters, std::span(data.indices).subspan(lod.firstIndex, lod.indexCount),
                             data.vertices.data() + sm.vertexOffset);
                lod.clusterCount = static_cast<std::uint32_t>(data.clusters.size()) - lod.firstCluster;
            }
        }
}

MeshOptimizeStats OptimizeMeshes(ModelData& data, const MeshOptimizeSettings& settings)
{
    PROFILE_ZONE("Optimize model");
    MeshOptimizeStats stats;
    const std::uint32_t lodCount = std::clamp(settings.lodCount, 1u, kMaxLods);
    if (data.optimized) // cooked: already done (a second pass would add LODs of LODs)
        return stats;
    data.optimized = true;
    if (!settings.optimize && lodCount == 1)
        return stats;

    if (!data.skinInfluences.empty() && data.skinInfluences.size() != data.vertices.size())
        throw std::runtime_error("OptimizeMeshes: skin influences do not match the vertices");
    // Vertex count of each submesh: highest referenced index + 1.
    std::vector<std::uint32_t> counts;
    for (const Mesh& mesh : data.meshes)
        for (const Submesh& sm : mesh.submeshes) {
            if (std::uint64_t{sm.firstIndex} + sm.indexCount > data.indices.size())
                throw std::runtime_error("OptimizeMeshes: index range out of bounds");
            std::uint32_t highest = 0;
            for (std::uint32_t i = 0; i < sm.indexCount; ++i)
                highest = std::max(highest, data.indices[sm.firstIndex + i]);
            const std::uint64_t count = sm.indexCount > 0 ? std::uint64_t{highest} + 1 : 0;
            if (sm.vertexOffset < 0 || static_cast<std::uint64_t>(sm.vertexOffset) + count > data.vertices.size())
                throw std::runtime_error("OptimizeMeshes: vertex range out of bounds");
            counts.push_back(static_cast<std::uint32_t>(count));
        }
    const std::vector<bool> exclusive = ExclusiveVertexRanges(data, counts);

    std::vector<std::uint32_t> indices, scratch, remap;
    std::size_t                k = 0;
    for (Mesh& mesh : data.meshes) {
        for (Submesh& sm : mesh.submeshes) {
            const std::uint32_t vertexCount = counts[k];
            const bool          ownVertices = exclusive[k];
            ++k;
            ++stats.submeshes;
            if (sm.indexCount < 3 || sm.indexCount % 3 != 0)
                continue;

            Vertex* const  vertices  = data.vertices.data() + sm.vertexOffset;
            const float*   positions = &vertices[0].position.x;
            std::uint32_t* lod0      = data.indices.data() + sm.firstIndex;
            indices.assign(lod0, lod0 + sm.indexCount);

            if (settings.optimize) {
                scratch.resize(indices.size());
                meshopt_optimizeVertexCache(scratch.data(), indices.data(), indices.size(), vertexCount);
                meshopt_optimizeOverdraw(indices.data(), scratch.data(), indices.size(), positions, vertexCount,
                                         sizeof(Vertex), kOverdrawThreshold);
                if (ownVertices) { // shared vertices would break the other submesh
                    remap.resize(vertexCount);
                    meshopt_optimizeVertexFetchRemap(remap.data(), indices.data(), indices.size(), vertexCount);
                    meshopt_remapVertexBuffer(vertices, vertices, vertexCount, sizeof(Vertex), remap.data());
                    if (!data.skinInfluences.empty()) // the influences belong to the vertices
                        meshopt_remapVertexBuffer(data.skinInfluences.data() + sm.vertexOffset,
                                                  data.skinInfluences.data() + sm.vertexOffset, vertexCount,
                                                  sizeof(VertexSkinInfluence), remap.data());
                    // So do the morph deltas: per target the (position, normal) pairs of this range.
                    MeshMorph& morph = mesh.morph;
                    if (morph.TargetCount() > 0 && sm.vertexOffset >= static_cast<std::int32_t>(morph.vertexBase) &&
                        std::uint64_t(sm.vertexOffset) + vertexCount <= std::uint64_t{morph.vertexBase} + morph.vertexCount) {
                        const std::uint32_t first = static_cast<std::uint32_t>(sm.vertexOffset) - morph.vertexBase;
                        for (std::uint32_t t = 0; t < morph.TargetCount(); ++t) {
                            glm::vec4* pairs = morph.deltas.data() + (std::size_t{t} * morph.vertexCount + first) * 2;
                            meshopt_remapVertexBuffer(pairs, pairs, vertexCount, 2 * sizeof(glm::vec4), remap.data());
                        }
                    }
                    meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap.data());
                    ++stats.reorderedMeshes;
                }
                std::ranges::copy(indices, lod0);
            }

            sm.lodCount = 1;
            sm.lods[0]  = {.firstIndex = sm.firstIndex, .indexCount = sm.indexCount, .error = 0.0f};
            if (lodCount == 1 || sm.indexCount / 3 < settings.minLodTriangles)
                continue;

            const float scale  = meshopt_simplifyScale(positions, vertexCount, sizeof(Vertex));
            std::size_t target = sm.indexCount;
            for (std::uint32_t level = 1; level < lodCount; ++level) {
                target = static_cast<std::size_t>(static_cast<float>(target) * settings.lodRatio) / 3 * 3;
                if (target < 3)
                    break;
                scratch.resize(indices.size());
                float error = 0.0f;
                // Always from LOD 0: errors do not accumulate across levels.
                const std::size_t count = meshopt_simplify(scratch.data(), indices.data(), indices.size(), positions,
                                                           vertexCount, sizeof(Vertex), target, settings.maxLodError,
                                                           meshopt_SimplifyLockBorder, &error);
                const std::uint32_t previous = sm.lods[level - 1].indexCount;
                if (count == 0 || count * 10 > std::size_t{previous} * 9) // < 10 % fewer: not worth a level
                    break;
                scratch.resize(count);
                meshopt_optimizeVertexCache(scratch.data(), scratch.data(), count, vertexCount);

                sm.lods[level] = {.firstIndex = static_cast<std::uint32_t>(data.indices.size()),
                                  .indexCount = static_cast<std::uint32_t>(count),
                                  .error      = error * scale};
                data.indices.insert(data.indices.end(), scratch.begin(), scratch.end());
                lod0     = data.indices.data() + sm.firstIndex; // insert may reallocate
                target   = count;
                sm.lodCount = level + 1;
                ++stats.lodLevels;
                stats.lodIndices += count;
            }
        }
    }
    if (settings.optimize && settings.clusters)
        BuildMeshClusters(data);
    return stats;
}

} // namespace Engine
