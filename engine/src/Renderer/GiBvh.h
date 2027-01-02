#pragma once
// Ray tree of bounced light (gi_trace.glsl): binary tree of boxes, built on the CPU.
#include "Engine/Scene/Frustum.h"

#include "engine_shared.h"

#include <cstdint>
#include <glm/glm.hpp>
#include <span>
#include <vector>

namespace Engine {

struct GiNode { // mirrors GiNode in gi_trace.glsl
    glm::vec3     lo{0.0f};
    std::uint32_t first = 0; // inner: left child, the right one follows; leaf: first element
    glm::vec3     hi{0.0f};
    std::uint32_t count = 0; // 0: inner
};
static_assert(sizeof(GiNode) == 32);

struct GiTriangle { // mirrors GiTriangle in gi_trace.glsl
    glm::vec3     a{0.0f};
    std::uint32_t ia = 0;
    glm::vec3     b{0.0f};
    std::uint32_t ib = 0;
    glm::vec3     c{0.0f};
    std::uint32_t ic = 0;
};
static_assert(sizeof(GiTriangle) == 48);

// Tree over `boxes`; `order[i]` = the box at place i of the leaves. At most ENGINE_GI_STACK levels
// for up to 2^20 boxes. Empty input: no nodes.
struct GiTree {
    std::vector<GiNode>        nodes;
    std::vector<std::uint32_t> order;
};
[[nodiscard]] GiTree BuildGiTree(std::span<const Aabb> boxes, std::uint32_t leafSize);
// The triangles are put into the order of the leaves; ones with numbers that are none are dropped.
[[nodiscard]] std::vector<GiNode> BuildGiMesh(std::vector<GiTriangle>& triangles);

} // namespace Engine
