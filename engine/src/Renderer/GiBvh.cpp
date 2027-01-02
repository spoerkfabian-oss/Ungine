#include "GiBvh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

namespace Engine {

namespace {
constexpr std::uint32_t kBins       = 12;
constexpr std::uint32_t kFreeLevels = 12; // below, halves of equal size: the depth stays within the shader's stack

struct Box {
    glm::vec3 lo{std::numeric_limits<float>::max()};
    glm::vec3 hi{std::numeric_limits<float>::lowest()};
    void Add(const glm::vec3& a, const glm::vec3& b)
    {
        lo = glm::min(lo, a);
        hi = glm::max(hi, b);
    }
    [[nodiscard]] float Area() const
    {
        const glm::vec3 d = glm::max(hi - lo, glm::vec3(0.0f));
        return d.x * d.y + d.y * d.z + d.z * d.x;
    }
};
} // namespace

GiTree BuildGiTree(std::span<const Aabb> boxes, std::uint32_t leafSize)
{
    GiTree tree;
    if (boxes.empty())
        return tree;
    leafSize = std::max(leafSize, 1u);
    tree.order.resize(boxes.size());
    std::iota(tree.order.begin(), tree.order.end(), 0u);
    tree.nodes.reserve(boxes.size());
    tree.nodes.push_back({.lo = {}, .first = 0, .hi = {}, .count = static_cast<std::uint32_t>(boxes.size())});
    const auto center = [&](std::uint32_t i) { return 0.5f * boxes[i].min + 0.5f * boxes[i].max; };

    struct Work {
        std::uint32_t node, depth;
    };
    std::vector<Work> stack{{0, 0}};
    while (!stack.empty()) {
        const Work work = stack.back();
        stack.pop_back();
        const std::uint32_t first = tree.nodes[work.node].first, count = tree.nodes[work.node].count;
        Box                 bounds, centers;
        for (std::uint32_t i = first; i < first + count; ++i) {
            bounds.Add(boxes[tree.order[i]].min, boxes[tree.order[i]].max);
            centers.Add(center(tree.order[i]), center(tree.order[i]));
        }
        tree.nodes[work.node].lo = bounds.lo;
        tree.nodes[work.node].hi = bounds.hi;
        if (count <= leafSize)
            continue;
        const glm::vec3 extent = centers.hi - centers.lo;
        const int       axis   = extent.x >= extent.y && extent.x >= extent.z ? 0 : extent.y >= extent.z ? 1 : 2;
        std::uint32_t   split  = 0; // elements on the left
        if (work.depth < kFreeLevels && extent[axis] > 0.0f) { // where the two boxes together get smallest
            struct Bin {
                Box           box;
                std::uint32_t count = 0;
            };
            std::array<Bin, kBins> bins{};
            const float            scale = static_cast<float>(kBins) / extent[axis];
            const auto             binOf = [&](std::uint32_t i) {
                return std::min(static_cast<std::uint32_t>(std::max((center(i)[axis] - centers.lo[axis]) * scale, 0.0f)), kBins - 1);
            };
            for (std::uint32_t i = first; i < first + count; ++i) {
                Bin& bin = bins[binOf(tree.order[i])];
                bin.box.Add(boxes[tree.order[i]].min, boxes[tree.order[i]].max);
                ++bin.count;
            }
            std::array<float, kBins> right{};
            Bin                      sum;
            for (std::uint32_t b = kBins - 1; b > 0; --b) {
                sum.box.Add(bins[b].box.lo, bins[b].box.hi);
                sum.count += bins[b].count;
                right[b] = sum.count ? sum.box.Area() * static_cast<float>(sum.count) : 0.0f;
            }
            sum                = {};
            float         best = std::numeric_limits<float>::max();
            std::uint32_t cut  = 0;
            for (std::uint32_t b = 0; b + 1 < kBins; ++b) {
                sum.box.Add(bins[b].box.lo, bins[b].box.hi);
                sum.count += bins[b].count;
                if (sum.count == 0 || sum.count == count)
                    continue;
                if (const float cost = sum.box.Area() * static_cast<float>(sum.count) + right[b + 1]; cost < best) {
                    best = cost;
                    cut  = b + 1;
                }
            }
            if (cut > 0) {
                const auto middle = std::partition(tree.order.begin() + first, tree.order.begin() + first + count,
                                                   [&](std::uint32_t i) { return binOf(i) < cut; });
                split = static_cast<std::uint32_t>(middle - (tree.order.begin() + first));
            }
        }
        if (split == 0 || split == count) {
            split = count / 2;
            std::nth_element(tree.order.begin() + first, tree.order.begin() + first + split, tree.order.begin() + first + count,
                             [&](std::uint32_t l, std::uint32_t r) { return center(l)[axis] < center(r)[axis]; });
        }
        const auto child             = static_cast<std::uint32_t>(tree.nodes.size());
        tree.nodes[work.node].first = child;
        tree.nodes[work.node].count = 0;
        tree.nodes.push_back({.lo = {}, .first = first, .hi = {}, .count = split});
        tree.nodes.push_back({.lo = {}, .first = first + split, .hi = {}, .count = count - split});
        stack.push_back({child, work.depth + 1});
        stack.push_back({child + 1, work.depth + 1});
    }
    return tree;
}

std::vector<GiNode> BuildGiMesh(std::vector<GiTriangle>& triangles)
{
    std::erase_if(triangles, [](const GiTriangle& t) {
        const glm::vec3 sum = glm::abs(t.a) + glm::abs(t.b) + glm::abs(t.c);
        return !std::isfinite(sum.x + sum.y + sum.z);
    });
    std::vector<Aabb> boxes(triangles.size());
    for (std::size_t i = 0; i < triangles.size(); ++i)
        boxes[i] = {glm::min(triangles[i].a, glm::min(triangles[i].b, triangles[i].c)),
                    glm::max(triangles[i].a, glm::max(triangles[i].b, triangles[i].c))};
    GiTree                  tree = BuildGiTree(boxes, 4);
    std::vector<GiTriangle> sorted(triangles.size());
    for (std::size_t i = 0; i < sorted.size(); ++i)
        sorted[i] = triangles[tree.order[i]];
    triangles = std::move(sorted);
    return std::move(tree.nodes);
}

} // namespace Engine
