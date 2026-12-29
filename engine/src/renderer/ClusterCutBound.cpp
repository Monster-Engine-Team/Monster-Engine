#include "engine/renderer/ClusterCutBound.h"

#include <algorithm>

#include "engine/renderer/ClusterMesh.h"

namespace se {

ClusterCutBound::ClusterCutBound(const ClusterMesh& mesh) {
    glm::vec3 lo(1e30f), hi(-1e30f);
    // (A root's group became nothing: its error is without end, and its sphere is not read.)
    auto each = [&](auto&& take) {
        for (const ClusterMeshCluster& c : mesh.Clusters) {
            take(c.LodBounds);
            const ClusterMeshGroup& g = mesh.Groups[c.Group];
            if (g.ParentError < ClusterMesh::kRootError) take(g.LodBounds);
        }
    };
    each([&](const glm::vec4& s) { lo = glm::min(lo, glm::vec3(s) - s.w), hi = glm::max(hi, glm::vec3(s) + s.w); });
    const glm::vec3 centre = 0.5f * (lo + hi);
    float           radius = 0.0f;
    each([&](const glm::vec4& s) { radius = std::max(radius, glm::length(glm::vec3(s) - centre) + s.w); });
    sphere_ = glm::vec4(centre, radius);
    for (const ClusterMeshCluster& c : mesh.Clusters) {
        own_.push_back(c.LodError);
        group_.push_back(mesh.Groups[c.Group].ParentError);
        if (c.Level == 0) ++leaves_;
    }
    std::sort(own_.begin(), own_.end());
    std::sort(group_.begin(), group_.end());
}

uint32_t ClusterCutBound::Most(float nearest, float furthest, float pixelScale) const {
    if (pixelScale <= 0.0f) return leaves_;
    constexpr float kSlack = 1e-3f;  // the GPU's rounding of the same sums
    const auto      from   = [](const std::vector<float>& errors, float error) { return static_cast<uint32_t>(errors.end() - std::lower_bound(errors.begin(), errors.end(), error)); };
    const uint32_t  coarse = from(group_, nearest * (1.0f - kSlack) / pixelScale);  // what their groups became may show
    const uint32_t  shown  = from(own_, furthest * (1.0f + kSlack) / pixelScale);   // ... and of them, their own error surely does
    return std::min(coarse - std::min(shown, coarse), leaves_);
}

}  // namespace se
