#pragma once
/**
 * PlantBones.h - Bones for the branches of a plant whose mesh has none, found from the mesh.
 *
 * The wood's cells of a grid are joined into a graph, and each has its distance from the foot of
 * the trunk along the wood. Cells joined to each other at about the same distance are one stretch
 * of one branch, which grows out of the stretch before it (Xu, Gossett and Chen, "Knowledge and
 * heuristic-based modeling of laser-scanned trees", 2007). The stretches that carry the most are
 * bones; the others move with the one they grow from. A leaf moves whole, with the wood nearest to
 * it.
 */
#include <cstdint>
#include <glm.hpp>
#include <vector>

#include "engine/renderer/LeafVoxels.h"

namespace se {

struct PlantBone {
    int       Parent = -1;  // before it in the list; the first bone, at the ground, has none
    glm::vec3 From{0.0f};   // it turns about this point
    glm::vec3 To{0.0f};
    float     Carries = 0.0f;  // surface of all that hangs from it, its own with it, m2
    float     Radius  = 0.0f;  // of the wood
    float     Front   = 0.0f;  // of all that hangs from it, what the wind meets, m2
    glm::vec4 Sphere{0.0f};    // around the vertices that follow it
};

struct PlantBones {
    static constexpr uint32_t kMost = 96;

    std::vector<PlantBone>             Bones;
    std::vector<std::vector<uint32_t>> Skin;  // a part's vertices each: Pack

    // Empty: the parts have no wood.
    static PlantBones Build(const std::vector<LeafVoxelPart>& parts);

    // A vertex follows `bone` by `weight` (kept in 63rds) and that bone's parent by the rest. 22
    // bits.
    static uint32_t Pack(uint32_t bone, uint32_t parent, float weight) {
        return bone | parent << 8 | static_cast<uint32_t>(weight * 63.0f + 0.5f) << 16;
    }
    static uint32_t BoneOf(uint32_t packed) {
        return packed & 0xFFu;
    }
    static uint32_t ParentOf(uint32_t packed) {
        return packed >> 8 & 0xFFu;
    }
    static float WeightOf(uint32_t packed) {
        return static_cast<float>(packed >> 16 & 63u) / 63.0f;
    }
};

}  // namespace se
