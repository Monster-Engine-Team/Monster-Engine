#pragma once

#include <cmath>
#include <glm.hpp>
#include <vector>

namespace se {

/** @brief A room-local lattice of irradiance SH, optionally sampled in two lighting states. */
struct ProbeBrick {
    glm::vec3 center{0.0f}, halfSize{0.0f};
    float yaw = 0.0f;  // radians around world Y
    glm::ivec3 count{0};
    // R, G, B in consecutive blocks of four floats per cell. Cell centres are half a step from the boundary.
    std::vector<float> base, alternate;
    static constexpr int MaxSide = 24, MaxBricks = 8;

    bool ValidBounds() const {
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(center[i]) || !std::isfinite(halfSize[i]) || halfSize[i] <= 0.0f) return false;
        return std::isfinite(yaw) && glm::all(glm::greaterThanEqual(count, glm::ivec3(2))) && glm::all(glm::lessThanEqual(count, glm::ivec3(MaxSide)));
    }

    bool Valid() const {
        if (!ValidBounds()) return false;
        const auto size = static_cast<size_t>(count.x * count.y * count.z) * 12;
        return base.size() == size && (alternate.empty() || alternate.size() == size);
    }
};

}  // namespace se
