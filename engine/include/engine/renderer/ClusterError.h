#pragma once
// How near a cluster's sphere counts as, for its error on the screen (assets/shaders/include/cluster_error.glsl says why;
// the same steps in the same order: keep the two alike).
#include <algorithm>
#include <cmath>

#include <glm.hpp>

namespace se {

// cos^2 of the widest angle off the view's axis that a picture shows: the corner of 100 degrees upright at 16:9.
constexpr float kErrorCorner2 = 1.0f / 7.0f;
constexpr float kErrorCorner  = 0.37796447f;  // its root

// centre: in view space, the camera looking along -z. An error e anywhere in the sphere, where seen, covers at most
// e * S / result pixels (S: pixels a metre covers at one metre). Never more for a sphere than for one inside it.
inline float ErrorDistance(const glm::vec3& centre, float radius, float nearPlane) {
    const float least = nearPlane * kErrorCorner;
    const float ahead = -centre.z;
    const float side2 = centre.x * centre.x + centre.y * centre.y;
    const float dist2 = side2 + ahead * ahead;
    const float dist  = std::sqrt(dist2);
    if (dist <= radius) return least;
    const float along  = ahead * std::sqrt(std::max(dist2 - radius * radius, 0.0f));
    const float across = std::sqrt(side2) * radius;
    const float widest = std::max((along - across) / dist2, kErrorCorner);
    const float hidden = std::clamp((kErrorCorner - (along + across) / dist2) / (1.0f + kErrorCorner), 0.0f, 1.0f);
    const float share  = std::max(widest * widest, kErrorCorner2 + (1.0f - kErrorCorner2) * hidden);
    return std::max((dist - radius) * share, least);
}

}  // namespace se
