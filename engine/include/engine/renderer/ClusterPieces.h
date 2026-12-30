#pragma once
/**
 * ClusterPieces.h - Cluster geometry (ClusterMesh.h) for a mesh of many small separate pieces: a
 * tree's leaves or twigs.
 *
 * ClusterMesh's simplifier folds such pieces away one by one and leaves the crown bare. Here a
 * group of clusters is brought to half its triangles in two steps: each piece loses triangles while
 * its outline holds, then whole pieces go and those that stay grow about their own middle until
 * together they cover as much as before. No piece touches another, so no border is held still.
 */
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm.hpp>

#include "engine/renderer/ClusterMesh.h"

namespace se {

struct ClusterPiecesOptions {
    float MaxGrowth = 1e6f;  // most times its first size a kept piece becomes
    // What the errors are multiplied by: 1/8 lets a leaf's edge stray by 8 pixels where a surface may by one.
    float ErrorScale = 1.0f;
    // The finest level's most triangles (0: all): the pieces are simplified to fit, and only past that left out.
    size_t MostTriangles = 0;
};

struct ClusterPieces {
    ClusterMesh            Mesh;       // its indices are into the two lists below
    std::vector<uint32_t>  Source;     // the input's vertex each one is a copy of (normal, texture coordinates)
    std::vector<glm::vec3> Positions;  // where it stands: a grown piece's have moved

    // Uses the input's positions and indices alone; every cluster is of material 0. Kept in the DiskCache.
    static ClusterPieces Build(const ClusterMeshInput& input, const ClusterPiecesOptions& options = {});
};

}  // namespace se
