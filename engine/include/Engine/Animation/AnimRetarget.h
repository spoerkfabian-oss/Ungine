#pragma once
#include "Engine/Animation/AnimGraph.h"
#include "Engine/Assets/Model.h"

#include <cstdint>
#include <span>
#include <vector>

namespace Engine {

// Retargeting: plays the clips of another model (an animation library) on a model. Bones map by
// name (case-insensitive, without a "namespace:" prefix such as "mixamorig:"), overridden per bone
// by AnimSource::bones. Rotations apply relative to the rest poses, in bone space (same bone axes)
// or in model space (any bone axes), see AnimRetargetMode. Translations only move the mapped root
// bones, scaled by the ratio of their rest offsets (taller characters take longer steps). Unmapped
// target bones keep their rest pose.
struct AnimRetarget {
    const Model*              source = nullptr;
    AnimRetargetMode          mode   = AnimRetargetMode::BoneAxes;
    std::vector<int>          sourceOf; // per target node: the source node, -1 when unmapped
    std::vector<std::uint8_t> root;     // per target node: a mapped bone that also takes translations
    std::vector<float>        scale;    // per target node: translation scale (roots)
    // Model space modes, per target node: source bone space -> target bone space (both animated,
    // model space), and the source's parent space -> the target's (rest poses; translations).
    std::vector<glm::quat>    offset;
    std::vector<glm::quat>    turn;

    [[nodiscard]] std::size_t Mapped() const;
    // A translation (rest offset, root motion) of the source of target node `t`, in t's parent space.
    [[nodiscard]] glm::vec3 Translation(std::size_t t, glm::vec3 sourceOffset) const;
};

[[nodiscard]] AnimRetarget BuildRetarget(const Model& target, const Model& source, const AnimSource& settings = {});
// sourcePose: AnimationPoseSize(source); targetPose: AnimationPoseSize(target) (rest-filled here).
void RetargetPose(const AnimRetarget& map, const Model& target, std::span<const Transform> sourcePose,
                  std::span<Transform> targetPose);
// A CPU-only model (nodes, meshes for the pose layout, clips) of loaded model data: an animation
// source does not need GPU resources.
[[nodiscard]] Model AnimationSourceModel(ModelData&& data);

} // namespace Engine
