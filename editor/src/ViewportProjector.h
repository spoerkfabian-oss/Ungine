#pragma once
#include "Engine/Assets/Model.h"
#include "Engine/ECS/Registry.h"
#include "Engine/Scene/Components.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <imgui.h>

#include <cmath>
#include <cstddef>
#include <vector>

namespace Engine {

// World -> viewport pixels through clip space; segments are clipped against w = epsilon (in front of
// the camera). The engine flips Y with the viewport, so NDC +Y is up.
struct ViewportProjector {
    glm::mat4 viewProj;
    ImVec2    origin;
    ImVec2    size;

    [[nodiscard]] ImVec2 ToScreen(const glm::vec4& clip) const
    {
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        return {origin.x + (ndc.x * 0.5f + 0.5f) * size.x, origin.y + (0.5f - ndc.y * 0.5f) * size.y};
    }
    [[nodiscard]] bool Project(const glm::vec3& p, ImVec2& out) const
    {
        const glm::vec4 clip = viewProj * glm::vec4(p, 1.0f);
        if (clip.w <= 1e-4f)
            return false;
        out = ToScreen(clip);
        return true;
    }
    void Line(ImDrawList* list, const glm::vec3& a, const glm::vec3& b, ImU32 color) const
    {
        constexpr float kMinW = 1e-4f;
        glm::vec4       ca    = viewProj * glm::vec4(a, 1.0f);
        glm::vec4       cb    = viewProj * glm::vec4(b, 1.0f);
        if (ca.w <= kMinW && cb.w <= kMinW)
            return;
        if (ca.w <= kMinW)
            ca = glm::mix(ca, cb, (kMinW - ca.w) / (cb.w - ca.w));
        else if (cb.w <= kMinW)
            cb = glm::mix(cb, ca, (kMinW - cb.w) / (ca.w - cb.w));
        list->AddLine(ToScreen(ca), ToScreen(cb), color, 1.5f);
    }
    void Triangle(ImDrawList* list, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, ImU32 color) const
    {
        ImVec2 pa, pb, pc;
        if (Project(a, pa) && Project(b, pb) && Project(c, pc))
            list->AddTriangleFilled(pa, pb, pc, color);
    }
    // Circle of `radius` around `center` in the plane spanned by u and v (unit vectors).
    void Circle(ImDrawList* list, const glm::vec3& center, const glm::vec3& u, const glm::vec3& v, float radius,
                ImU32 color) const
    {
        constexpr int kSegments = 48;
        glm::vec3     prev      = center + u * radius;
        for (int i = 1; i <= kSegments; ++i) {
            const float     t    = glm::two_pi<float>() * static_cast<float>(i) / kSegments;
            const glm::vec3 next = center + (u * std::cos(t) + v * std::sin(t)) * radius;
            Line(list, prev, next, color);
            prev = next;
        }
    }
};

struct DrawnJoint {
    Entity      entity = NullEntity;
    std::size_t node   = 0; // Model::nodes
    ImVec2      at{};       // screen
};

// The skeleton of a model instance: bones from the parent joint and a dot per joint, colored by
// color(entity, node). Returns the joints in front of the camera.
template <class Color>
std::vector<DrawnJoint> DrawSkeleton(Registry& registry, Entity root, const Model& model, const ViewportProjector& projector,
                                     ImDrawList* list, float radius, const Color& color)
{
    std::vector<bool> joint(model.nodes.size(), false);
    for (const Skin& skin : model.skins)
        for (const SkinJoint& j : skin.joints)
            if (j.node >= 0 && static_cast<std::size_t>(j.node) < joint.size())
                joint[static_cast<std::size_t>(j.node)] = true;
    std::vector<DrawnJoint> drawn;
    registry.ViewOf<ModelNodeRef, WorldTransform>().Each([&](Entity e, ModelNodeRef& ref, WorldTransform& world) {
        if (ref.instanceRoot != root || ref.node >= joint.size() || !joint[ref.node])
            return;
        const glm::vec3 position = glm::vec3(world.matrix[3]);
        const ImU32     tint     = color(e, static_cast<std::size_t>(ref.node));
        if (const Hierarchy* h = registry.TryGet<Hierarchy>(e); h && registry.Valid(h->parent))
            if (const ModelNodeRef* parent = registry.TryGet<ModelNodeRef>(h->parent);
                parent && parent->instanceRoot == root && parent->node < joint.size() && joint[parent->node])
                projector.Line(list, glm::vec3(registry.Get<WorldTransform>(h->parent).matrix[3]), position, tint);
        ImVec2 p;
        if (!projector.Project(position, p))
            return;
        list->AddCircleFilled(p, radius, tint);
        list->AddCircle(p, radius + 1.0f, IM_COL32(0, 0, 0, 200));
        drawn.push_back({e, static_cast<std::size_t>(ref.node), p});
    });
    return drawn;
}

} // namespace Engine
