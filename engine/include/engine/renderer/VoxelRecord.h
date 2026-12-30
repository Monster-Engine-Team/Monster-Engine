#pragma once
/**
 * VoxelRecord.h - A plant's voxel (LeafVoxels.h) as the GPU reads it, in 24 bytes. Six words, after
 * one another in ClusterRenderer's index buffer, where a cluster of triangles has its indices
 * (docs/renderer/LeafVoxels.md has the layout; cluster_fetch.glsl reads it).
 */
#include <array>
#include <cstdint>

#include <glm.hpp>

namespace se {

struct VoxelRecord {
    static constexpr uint32_t kWords = 6;
    using Words                      = std::array<uint32_t, kWords>;

    glm::vec3  Position{0.0f}, Normal{0.0f, 1.0f, 0.0f}, Tangent{1.0f, 0.0f, 0.0f};
    float      Side = 1.0f;  // which side the bitangent is on, 1 or -1
    glm::vec2  TexCoord{0.0f};
    glm::uvec4 Cover{0u};   // LeafVoxels::PackCover or PackBox
    uint32_t   Bones = 0u;  // PlantBones::Pack

    // `bounds`: a sphere the places of all the cluster's voxels lie in; `cell`: the side of theirs.
    Words              Pack(const glm::vec4& bounds, float cell) const;
    static VoxelRecord Unpack(const uint32_t* words, const glm::vec4& bounds, float cell);
    static glm::vec3   PositionOf(const uint32_t* words, const glm::vec4& bounds);
    static uint32_t    BonesOf(const uint32_t* words) { return words[3] & 0x3FFFFFu; }
};

}  // namespace se
