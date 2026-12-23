#pragma once

#include <algorithm>
#include <array>
#include <glm.hpp>
#include <glad/glad.h>

namespace lab {

/** @brief Shared geometry for the two-room lighting scene. Each pair stores the bounds of one occluder. */
struct StressScene {
    static constexpr int kParts = 11;
    static constexpr int kCells = kParts * 6 * 12 * 12;
    std::array<glm::vec4, 2 * kParts> bounds{};

    void Place(float opening) {
        const auto part = [&](int i, glm::vec3 lo, glm::vec3 hi) {
            bounds[2 * i] = glm::vec4(lo, 0.0f);
            bounds[2 * i + 1] = glm::vec4(hi, 0.0f);
        };
        // The shutter retracts into the lintel. At full closure the rooms share no opening.
        part(0, {0.49f, 0, 0}, {0.51f, 1, 0.36f});
        part(1, {0.49f, 0, 0.64f}, {0.51f, 1, 1});
        part(2, {0.49f, 0.52f, 0.36f}, {0.51f, 1, 0.64f});
        part(3, {0.49f, 0.52f * std::clamp(opening, 0.0f, 1.0f), 0.36f}, {0.51f, 0.52f, 0.64f});
        for (int i = 0; i < 3; ++i) {
            const float z = 0.18f + 0.10f * i;
            part(4 + i, {0.72f, 0, z}, {0.98f, 0.09f * (3 - i), z + 0.10f});
        }
        part(7, {0.04f, 0.23f, 0.17f}, {0.42f, 0.26f, 0.41f});
        part(8, {0.06f, 0, 0.19f}, {0.09f, 0.23f, 0.39f});
        part(9, {0.37f, 0, 0.19f}, {0.40f, 0.23f, 0.39f});
        part(10, {0.68f, 0, 0.68f}, {0.77f, 1, 0.77f});
    }

    // Bounds are normalized for camera collision, but the transport operates in texel coordinates.
    void Bind(unsigned program, float n) const {
        const int loc = glGetUniformLocation(program, "uBounds[0]");
        if (loc < 0) return;
        constexpr float albedo[kParts] = {0.70f, 0.70f, 0.70f, 0.38f, 0.55f, 0.55f, 0.55f, 0.44f, 0.32f, 0.32f, 0.62f};
        auto world = bounds;
        for (int i = 0; i < 2 * kParts; ++i) {
            world[i] *= n;
            world[i].w = albedo[i / 2];
        }
        glUniform4fv(loc, 2 * kParts, &world.front().x);
    }

    float Distance(glm::vec3 p) const {
        float result = 1e9f;
        for (int i = 0; i < kParts; ++i) {
            const glm::vec3 lo(bounds[2 * i]), hi(bounds[2 * i + 1]);
            if (hi.y > lo.y) result = std::min(result, glm::distance(p, glm::clamp(p, lo, hi)));
        }
        return result;
    }
};

}  // namespace lab
