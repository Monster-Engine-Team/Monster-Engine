#pragma once

#include <cstdint>
#include <vector>

#include "engine/resources/ModelData.h"

namespace se {

// How the vertices of a skinned mesh lie in its vertex buffer. Compact: directions in 10 bits an axis,
// 16-bit bone numbers, weights in bytes that add up to 255. The fetch unpacks them: no shader knows.
struct SkinnedVertexFormat {
    bool compact = false;
    bool shortUv = false;  // texture coordinates as 16-bit fractions: only where all of them lie in 0..1

    uint32_t Stride() const;
    void     SetAttributes() const;  // of the bound vertex buffer, into the bound vertex array

    static bool CompactEnabled();  // SE_COMPACT_VERTICES
};

// The bytes of `vertices` for the GPU. Fills in the format they are in.
std::vector<uint8_t> PackSkinnedVertices(const std::vector<SkinnedVertex>& vertices, bool compact, SkinnedVertexFormat& format);

// A direction as GL_INT_2_10_10_10_REV; its length is lost (a null one stays null).
uint32_t PackDirection(const glm::vec3& direction);

}  // namespace se
