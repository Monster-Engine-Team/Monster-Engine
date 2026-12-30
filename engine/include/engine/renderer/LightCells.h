#pragma once

#include <cstdint>
#include <glm.hpp>
#include <vector>

namespace se::light_cells {

// The view cut into tiles of the picture (y from the bottom) by slices of depth, each as much deeper than the last.
inline constexpr int   kX = 16, kY = 9, kZ = 16;
inline constexpr float kNear = 0.1f, kFar = 100.0f;  // m; the last slice goes on for ever

// Which spheres (xyz: the middle, w: the radius, m) reach which cell, the cell taken as the box round it in the eye's axes:
// a few too many, never one too few. `data`: for each cell (x + kX * (y + kY * z)) where its list starts and how long it is,
// then the lists. `cones`, one a sphere from its middle: xyz the unit way, w the cosine of its half angle, -1 for all round.
// False for a view that is not a perspective.
bool Sort(const glm::mat4& view, const glm::mat4& projection, const std::vector<glm::vec4>& spheres, const std::vector<glm::vec4>* cones, std::vector<uint32_t>& data);

}  // namespace se::light_cells
