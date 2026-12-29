#pragma once
// Places to measure at.
#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

#include "engine/lightbake/Light.h"
#include "engine/lightbake/Scene.h"

namespace se::bake {

// Places spread evenly over a mesh, worked out in doubles, none nearer than `inset` to an edge.
inline std::vector<Place> Scatter(const Mesh& mesh, int count, uint32_t seed, double inset = 0.0) {
    std::mt19937_64                        random(seed);
    std::uniform_real_distribution<double> unit;
    std::vector<double>                    area;
    double                                 all = 0.0;
    const auto                             At  = [&](size_t i) { return glm::dvec3(mesh.position[mesh.index[i]]); };
    for (size_t i = 0; i < mesh.index.size(); i += 3) area.push_back(all += glm::length(glm::cross(At(i + 1) - At(i), At(i + 2) - At(i))));
    std::vector<Place> places;
    while (places.size() < static_cast<size_t>(count)) {
        const size_t     i = 3 * static_cast<size_t>(std::ranges::upper_bound(area, unit(random) * all) - area.begin());
        const double     r = std::sqrt(unit(random)), v = unit(random);
        const glm::dvec3 a = At(i), b = At(i + 1), c = At(i + 2), across = glm::cross(b - a, c - a), weights(1.0 - r, r * (1.0 - v), r * v);
        const glm::dvec3 heights = glm::length(across) / glm::dvec3(glm::length(c - b), glm::length(c - a), glm::length(b - a));
        if (glm::any(glm::lessThan(weights * heights, glm::dvec3(inset)))) continue;
        const vec3 normal = mesh.normal[mesh.index[i]] * float(weights.x) + mesh.normal[mesh.index[i + 1]] * float(weights.y) +
                            mesh.normal[mesh.index[i + 2]] * float(weights.z);
        places.push_back({vec3(a * weights.x + b * weights.y + c * weights.z), glm::normalize(normal), vec3(glm::normalize(across))});
    }
    return places;
}

inline std::vector<Range> OneEach(size_t count) {
    std::vector<Range> ranges;
    for (uint32_t i = 0; i < count; ++i) ranges.push_back({i, 1});
    return ranges;
}

}  // namespace se::bake
