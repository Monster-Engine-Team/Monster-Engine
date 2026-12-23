#pragma once
// Where light is asked for and how the answer is written down. Everything that traces and everything
// that stores or reads light agrees on this file.
//
// "Light" is irradiance over pi: the radiance a white surface would send back. A closed box whose
// walls glow with radiance 1 and reflect nothing gives 1.
#include <array>
#include <cstdint>
#include <vector>

#include <glm.hpp>

namespace se::bake {

// A point on a surface. `normal` is the one that lights it (smooth, or tilted by a normal map);
// `face` is the triangle's, on the lit side. No light comes from below `face`.
struct Place {
    glm::vec3 at{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    glm::vec3 face{0.0f, 1.0f, 0.0f};
};

// The places that share one answer: the points of one texel. The answer is their mean.
struct Range {
    uint32_t first = 0, count = 1;
};

// Real spherical harmonics up to the second order, in this order:
// 1, y, z, x, xy, yz, 3z2-1, xz, x2-y2, with their usual normalisation (Y00 = 0.282095).
inline std::array<float, 9> ShBasis(const glm::vec3& d) {
    return {0.28209479f,
            0.48860251f * d.y,
            0.48860251f * d.z,
            0.48860251f * d.x,
            1.09254843f * d.x * d.y,
            1.09254843f * d.y * d.z,
            0.31539157f * (3.0f * d.z * d.z - 1.0f),
            1.09254843f * d.x * d.z,
            0.54627422f * (d.x * d.x - d.y * d.y)};
}

// What arrives at a place.
struct Arriving {
    glm::vec3                light{0.0f};  // irradiance over pi along `normal`
    std::array<glm::vec3, 9> radiance{};   // the arriving radiance on ShBasis, over the half sphere above `face`
    float                    inside = 0.0f;  // share of the rays that met the back of a face
};

// Irradiance over pi along `n` out of the harmonics of the radiance: exact up to the second order.
// `orders` 1 keeps the first four.
inline glm::vec3 LightAlong(const std::array<glm::vec3, 9>& radiance, const glm::vec3& n, int orders = 2) {
    const auto basis = ShBasis(n);
    glm::vec3  sum   = radiance[0] * basis[0];
    for (int i = 1; i < 4; ++i) sum += radiance[i] * basis[i] * (2.0f / 3.0f);
    if (orders > 1)
        for (int i = 4; i < 9; ++i) sum += radiance[i] * basis[i] * 0.25f;
    return sum;
}

inline float Luminance(const glm::vec3& c) {
    return glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f));
}

// A lightmap before it is made small: what the baker writes and the formats read.
struct Lightmap {
    int                   width = 0, height = 0;
    std::vector<Arriving> texels;
    std::vector<uint8_t>  filled;  // 1: traced; 2: copied from its neighbours; 0: nothing there
    // Of the meshes that keep their light at their vertices: a list a mesh in the scene's order, one
    // answer a vertex, blended over each triangle. Empty for the meshes in the map, and as a whole
    // when all of them are.
    std::vector<std::vector<Arriving>> vertices;
};

}  // namespace se::bake
