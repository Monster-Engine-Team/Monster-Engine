#pragma once
// How many clusters a copy of a mesh can have drawn at most, from how near and how far it stands: what
// ClusterRenderer gives its lists room for. Never fewer than cluster_select.comp chooses, whatever the view.
#include <cstdint>
#include <vector>

#include <glm.hpp>

namespace se {

struct ClusterMesh;

class ClusterCutBound {
   public:
    ClusterCutBound() = default;
    explicit ClusterCutBound(const ClusterMesh& mesh);

    // Around every sphere an error of the mesh is judged from, in the mesh's space.
    const glm::vec4& Sphere() const { return sphere_; }
    // nearest, furthest: between which every one of those spheres counts as being (ClusterMesh::EdgeDepth, EyeDistance).
    // pixelScale: an error e at the depth d covers e * pixelScale / d pixels.
    uint32_t Most(float nearest, float furthest, float pixelScale) const;

   private:
    std::vector<float> own_, group_;  // the clusters' own errors, and what their groups became's, in order
    glm::vec4          sphere_{0.0f};
    uint32_t           leaves_ = 0;
};

}  // namespace se
