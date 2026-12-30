#pragma once
/**
 * SeenArea.h - How much of each triangle of a thing is seen from outside it, on the mean over the sides: what stands for
 * many of them takes its colour from those that show (LeafVoxels.cpp).
 */
#include <cstdint>
#include <vector>

#include <glm.hpp>

namespace se {

// In the square of the positions' unit. `sphere`: round all of it. Small triangles may come out at 0 though they show: it is
// right for the sum of some.
std::vector<float> SeenArea(const std::vector<glm::vec3>& at, const std::vector<uint32_t>& indices, const glm::vec4& sphere);

}  // namespace se
