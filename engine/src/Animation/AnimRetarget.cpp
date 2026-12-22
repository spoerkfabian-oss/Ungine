#include "Engine/Animation/AnimRetarget.h"
#include "Engine/Assets/Animation.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Engine {

namespace {

// "mixamorig:LeftArm" -> "leftarm"
std::string BoneKey(std::string_view name)
{
    if (const std::size_t colon = name.rfind(':'); colon != std::string_view::npos)
        name.remove_prefix(colon + 1);
    std::string key(name);
    std::ranges::transform(key, key.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return key;
}

glm::quat Unit(const glm::quat& q)
{
    const float length = glm::dot(q, q);
    return std::isfinite(length) && length > 1.0e-8f ? q / std::sqrt(length) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

// `values` per node, parents first: the parent's value (identity for roots).
glm::quat ParentOf(const std::vector<ModelNode>& nodes, const std::vector<glm::quat>& values, std::size_t node)
{
    const int parent = nodes[node].parent;
    return parent >= 0 && static_cast<std::size_t>(parent) < node ? values[static_cast<std::size_t>(parent)]
                                                                   : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

struct RestGlobals {
    std::vector<glm::quat> rotation;
    std::vector<glm::vec3> position;
};

RestGlobals GlobalsOf(const std::vector<ModelNode>& nodes)
{
    RestGlobals            rest;
    std::vector<glm::mat4> world(nodes.size());
    for (std::size_t n = 0; n < nodes.size(); ++n) {
        const int  parent = nodes[n].parent;
        const bool child  = parent >= 0 && static_cast<std::size_t>(parent) < n;
        world[n] = child ? world[static_cast<std::size_t>(parent)] * nodes[n].local.LocalMatrix() : nodes[n].local.LocalMatrix();
        rest.position.emplace_back(world[n][3]);
        rest.rotation.push_back(Unit(ParentOf(nodes, rest.rotation, n) * nodes[n].local.rotation));
    }
    return rest;
}

// The shortest rotation from one direction to another.
glm::quat Arc(glm::vec3 from, glm::vec3 to)
{
    const float d = glm::dot(from, to);
    if (d < -0.9999f) { // opposite: any perpendicular axis
        const glm::vec3 other = std::abs(from.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
        return glm::angleAxis(3.14159265f, glm::normalize(glm::cross(from, other)));
    }
    const glm::vec3 c = glm::cross(from, to);
    return Unit(glm::quat(1.0f + d, c.x, c.y, c.z));
}

// Per target bone the model space rotation that bends its rest pose to the source's: along the
// chain, each bone with one mapped child bone turns until the child lies in the source's direction;
// bones with several (hips, hands) and end bones follow their parent.
std::vector<glm::quat> RestAlignment(const AnimRetarget& map, const Model& target, const RestGlobals& targetRest,
                                     const RestGlobals& sourceRest)
{
    const std::size_t        count = target.nodes.size();
    std::vector<int>         above(count, -1); // nearest mapped ancestor
    std::vector<int>         child(count, -1); // the only mapped bone below, -2: several
    for (std::size_t t = 0; t < count; ++t) {
        const int parent = target.nodes[t].parent;
        if (parent >= 0 && static_cast<std::size_t>(parent) < t) {
            const auto p = static_cast<std::size_t>(parent);
            above[t] = map.sourceOf[p] >= 0 ? parent : above[p];
        }
        if (map.sourceOf[t] >= 0 && above[t] >= 0) {
            int& only = child[static_cast<std::size_t>(above[t])];
            only      = only == -1 ? static_cast<int>(t) : -2;
        }
    }
    std::vector<glm::quat> align(count, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    for (std::size_t t = 0; t < count; ++t) {
        align[t] = ParentOf(target.nodes, align, t);
        if (map.sourceOf[t] < 0 || child[t] < 0)
            continue;
        const auto      c    = static_cast<std::size_t>(child[t]);
        const glm::vec3 have = align[t] * (targetRest.position[c] - targetRest.position[t]);
        const glm::vec3 want = sourceRest.position[static_cast<std::size_t>(map.sourceOf[c])] -
                               sourceRest.position[static_cast<std::size_t>(map.sourceOf[t])];
        const float haveLength = glm::length(have), wantLength = glm::length(want);
        if (haveLength > 1.0e-5f && wantLength > 1.0e-5f && std::isfinite(haveLength) && std::isfinite(wantLength))
            align[t] = Unit(Arc(have / haveLength, want / wantLength) * align[t]);
    }
    return align;
}

void BuildModelSpace(AnimRetarget& map, const Model& target, const Model& source)
{
    const glm::quat   identity(1.0f, 0.0f, 0.0f, 0.0f);
    const RestGlobals targetRest = GlobalsOf(target.nodes);
    const RestGlobals sourceRest = GlobalsOf(source.nodes);
    std::vector<glm::quat> align(target.nodes.size(), identity);
    if (map.mode == AnimRetargetMode::MatchPose)
        align = RestAlignment(map, target, targetRest, sourceRest);
    map.offset.assign(target.nodes.size(), identity);
    map.turn.assign(target.nodes.size(), identity);
    for (std::size_t t = 0; t < target.nodes.size(); ++t) {
        if (map.sourceOf[t] < 0)
            continue;
        const auto s  = static_cast<std::size_t>(map.sourceOf[t]);
        map.offset[t] = Unit(glm::inverse(sourceRest.rotation[s]) * align[t] * targetRest.rotation[t]);
        map.turn[t]   = Unit(glm::inverse(ParentOf(target.nodes, targetRest.rotation, t)) *
                             ParentOf(source.nodes, sourceRest.rotation, s));
    }
}

} // namespace

std::size_t AnimRetarget::Mapped() const
{
    return static_cast<std::size_t>(std::ranges::count_if(sourceOf, [](int s) { return s >= 0; }));
}

glm::vec3 AnimRetarget::Translation(std::size_t t, glm::vec3 sourceOffset) const
{
    return (t < turn.size() ? turn[t] * sourceOffset : sourceOffset) * scale[t];
}

AnimRetarget BuildRetarget(const Model& target, const Model& source, const AnimSource& settings)
{
    AnimRetarget map;
    map.source = &source;
    map.mode   = settings.mode;
    map.sourceOf.assign(target.nodes.size(), -1);
    map.root.assign(target.nodes.size(), 0);
    map.scale.assign(target.nodes.size(), 1.0f);
    std::unordered_map<std::string, int> byKey, byName;
    for (std::size_t s = 0; s < source.nodes.size(); ++s) {
        byKey.emplace(BoneKey(source.nodes[s].name), static_cast<int>(s)); // the first of equal names
        byName.emplace(source.nodes[s].name, static_cast<int>(s));
    }
    std::unordered_map<std::string_view, const std::string*> overrides;
    for (const AnimBonePair& pair : settings.bones)
        overrides.insert_or_assign(pair.target, &pair.source);
    for (std::size_t t = 0; t < target.nodes.size(); ++t) {
        const std::string& name = target.nodes[t].name;
        if (const auto o = overrides.find(name); o != overrides.end()) {
            if (const auto it = byName.find(*o->second); it != byName.end() && !o->second->empty())
                map.sourceOf[t] = it->second;
        } else if (const auto it = byKey.find(BoneKey(name)); it != byKey.end()) {
            map.sourceOf[t] = it->second;
        }
    }
    // Nodes are stored parents first: a mapped node is a root unless an ancestor is mapped. Mapped
    // ancestors without a rest offset on either side (an "Armature" node at the origin) do not
    // count: the hips below them carry the movement.
    std::vector<std::uint8_t> mappedBelow(target.nodes.size(), 0); // has a mapped ancestor
    std::vector<std::uint8_t> pivot(target.nodes.size(), 0);       // mapped, with a rest offset
    for (std::size_t t = 0; t < target.nodes.size(); ++t) {
        const int parent = target.nodes[t].parent;
        if (parent >= 0 && static_cast<std::size_t>(parent) < t)
            mappedBelow[t] = mappedBelow[static_cast<std::size_t>(parent)] || pivot[static_cast<std::size_t>(parent)];
        if (map.sourceOf[t] < 0)
            continue;
        const float targetLength = glm::length(target.nodes[t].local.position);
        const float sourceLength = glm::length(source.nodes[static_cast<std::size_t>(map.sourceOf[t])].local.position);
        pivot[t] = targetLength > 1.0e-4f || sourceLength > 1.0e-4f;
        if (mappedBelow[t])
            continue;
        map.root[t] = 1;
        if (std::isfinite(targetLength) && std::isfinite(sourceLength) && targetLength > 1.0e-4f && sourceLength > 1.0e-4f)
            map.scale[t] = targetLength / sourceLength;
    }
    if (map.mode != AnimRetargetMode::BoneAxes)
        BuildModelSpace(map, target, source);
    return map;
}

void RetargetPose(const AnimRetarget& map, const Model& target, std::span<const Transform> sourcePose,
                  std::span<Transform> targetPose)
{
    RestPose(target, targetPose);
    if (!map.source)
        return;
    const std::vector<ModelNode>& sourceNodes = map.source->nodes;
    const bool modelSpace = map.mode != AnimRetargetMode::BoneAxes;
    // Model space rotations of the animated poses (scratch, kept between calls).
    thread_local std::vector<glm::quat> sourceGlobal, targetGlobal;
    if (modelSpace) {
        sourceGlobal.resize(sourceNodes.size());
        targetGlobal.resize(target.nodes.size());
        for (std::size_t s = 0; s < sourceNodes.size(); ++s)
            sourceGlobal[s] = Unit(ParentOf(sourceNodes, sourceGlobal, s) *
                                   (s < sourcePose.size() ? sourcePose[s].rotation : sourceNodes[s].local.rotation));
    }
    for (std::size_t t = 0; t < target.nodes.size() && t < map.sourceOf.size() && t < targetPose.size(); ++t) {
        const Transform& targetRest = target.nodes[t].local;
        const int        s          = map.sourceOf[t];
        const bool mapped = s >= 0 && static_cast<std::size_t>(s) < sourcePose.size() &&
                            static_cast<std::size_t>(s) < sourceNodes.size();
        const glm::quat parent = modelSpace ? ParentOf(target.nodes, targetGlobal, t) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        if (mapped) {
            const Transform& sourceRest = sourceNodes[static_cast<std::size_t>(s)].local;
            const Transform& animated   = sourcePose[static_cast<std::size_t>(s)];
            const glm::quat  rotation   = modelSpace
                ? glm::inverse(parent) * sourceGlobal[static_cast<std::size_t>(s)] * map.offset[t]
                : targetRest.rotation * glm::inverse(sourceRest.rotation) * animated.rotation;
            if (glm::dot(rotation, rotation) > 1.0e-8f)
                targetPose[t].rotation = glm::normalize(rotation);
            if (map.root[t])
                targetPose[t].position = targetRest.position + map.Translation(t, animated.position - sourceRest.position);
        }
        if (modelSpace)
            targetGlobal[t] = Unit(parent * targetPose[t].rotation);
    }
}

Model AnimationSourceModel(ModelData&& data)
{
    Model model;
    model.name       = std::move(data.name);
    model.nodes      = std::move(data.nodes);
    model.meshes     = std::move(data.meshes);
    model.animations = std::move(data.animations);
    for (Mesh& mesh : model.meshes)
        mesh.morph.deltas = {}; // only the layout matters here
    BuildMorphPoseLayout(model);
    return model;
}

} // namespace Engine
