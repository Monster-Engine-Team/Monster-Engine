#pragma once
/**
 * ClusterCuts.h - Which clusters of a mesh stand for it at one detail, the same all over it: for what looks at a mesh from no
 * eye, as the light's voxels do (gi/VoxelLighting.h). The lists are kept, for many copies of a mesh ask for the same one.
 */
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include <glm.hpp>

namespace se {

// How coarse it may be: the side of a plant's voxels, the error of simplified triangles. 0: the original triangles.
struct ClusterDetail {
    float Voxel = 0.0f, Triangle = 0.0f;
};

class ClusterCuts {
   public:
    // `errors(k)`: cluster k's own error and that of what its group became, negative where that is of voxels
    // (ClusterRenderer's). `scale`: the copy's; the detail is rounded down to steps of a half power of two in the mesh's space.
    template <class Errors>
    const std::vector<uint32_t>& Of(uint32_t first, uint32_t count, float scale, const ClusterDetail& detail, Errors errors) {
        const int                    voxel = Step(detail.Voxel, scale), triangle = Step(detail.Triangle, scale);
        const auto [at, made] = cuts_.try_emplace(uint64_t(first) << 32 | uint64_t(uint16_t(voxel)) << 16 | uint16_t(triangle));
        if (made) {
            const float most[2] = {Side(triangle), Side(voxel)};
            const auto  within  = [&](float e) { return e < 0.0f ? -e <= most[1] : e <= most[0]; };
            for (uint32_t k = first; k < first + count; ++k)
                if (const glm::vec2 e = errors(k); within(e.x) && !within(e.y)) at->second.push_back(k);
        }
        return at->second;
    }
    void Clear() { cuts_.clear(); }

   private:
    static constexpr int kNone = -32768;
    static int           Step(float asked, float scale) { return asked > 0.0f && scale > 0.0f ? int(std::floor(2.0f * std::log2(asked / scale))) : kNone; }
    static float         Side(int step) { return step == kNone ? 0.0f : std::exp2(0.5f * static_cast<float>(step)); }

    std::unordered_map<uint64_t, std::vector<uint32_t>> cuts_;  // the mesh's first cluster, the two steps
};

}  // namespace se
