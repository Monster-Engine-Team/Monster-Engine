#pragma once
// The normals that a normal map makes out of a surface's own. How far they tilt is measured: 30 maps
// of rock (1024 texels a side), the roughest of the 265 maps at hand. Median 14 degrees, 90 % within
// 35, 99 % within 57. The Bistro's 185 maps: median 1.3, 90 % within 27.
#include <array>

#include <glm.hpp>

namespace se::bake {

constexpr int kFitTilts = 24, kTestTilts = 64;
using Tilts = std::array<glm::vec3, kFitTilts>;

const Tilts&                             FitTilts();   // what a texel's lean is fitted to; z is the surface's normal
const std::array<glm::vec3, kTestTilts>& TestTilts();  // what it is judged by: none of the fitted ones
float                                    TiltOf(float share);  // degrees: this share of the normals tilts less

// The surface's normal as the third column, with any two axes across it.
glm::mat3 FrameOf(const glm::vec3& normal);

}  // namespace se::bake
