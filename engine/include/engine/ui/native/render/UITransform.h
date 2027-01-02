#pragma once

#include <algorithm>
#include <cmath>
#include <glm.hpp>

// Where a transform of the interface puts a point. Most only move, turn and scale; one that is seen
// in perspective has a last row of its own, and its points are divided by it.
namespace se::ui {

inline bool Tilted(const glm::mat3& m) {
    return m[0].z != 0.0f || m[1].z != 0.0f;
}

// How much further away a point is than the plane of the screen: 1 on it, 0 or less behind the eye.
inline float DepthAt(const glm::mat3& m, const glm::vec2& p) {
    return Tilted(m) ? m[0].z * p.x + m[1].z * p.y + m[2].z : 1.0f;
}

inline glm::vec2 Through(const glm::mat3& m, const glm::vec2& p) {
    const glm::vec3 at = m * glm::vec3(p, 1.0f);
    if (!Tilted(m)) return glm::vec2(at);
    return std::abs(at.z) < 1e-9f ? glm::vec2(0.0f) : glm::vec2(at) / at.z;
}

// What one unit to the right and one down are on the screen, near a point.
inline glm::mat2 Along(const glm::mat3& m, const glm::vec2& p) {
    if (!Tilted(m)) return glm::mat2(m);
    const glm::vec2 at    = Through(m, p);
    const float     depth = DepthAt(m, p);
    if (std::abs(depth) < 1e-9f) return glm::mat2(0.0f);
    return {(glm::vec2(m[0]) - at * m[0].z) / depth, (glm::vec2(m[1]) - at * m[1].z) / depth};
}

// How long those two are. In perspective both are the longer one: a tilt makes an element look
// narrow, but its corners and its lines keep their shape on it.
inline glm::vec2 ScaleAt(const glm::mat3& m, const glm::vec2& p) {
    const glm::mat2 along = Along(m, p);
    const glm::vec2 scale{glm::length(along[0]), glm::length(along[1])};
    return Tilted(m) ? glm::vec2(std::max(scale.x, scale.y)) : scale;
}

// Closer to the eye than this, nothing is drawn.
inline constexpr float kNearest = 0.02f;

}  // namespace se::ui
