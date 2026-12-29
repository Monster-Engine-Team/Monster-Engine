#pragma once
/**
 * LeafVoxels.h - A crown of many small separate leaves as cluster geometry (ClusterMesh.h) whose
 * coarser levels are voxels (docs/renderer/LeafVoxels.md).
 *
 * Simplifying such a mesh takes leaves away, and the crown thins with distance. Here the leaves
 * stay whole until a cell of a grid is as small as a pixel. A cell is then drawn as one triangle
 * turned to the viewer, as large as what its leaves cover seen from there, with the normal and
 * texture coordinates of one point of theirs.
 *
 * Every level is made from the original triangles. The levels form a tree: a node's cells are
 * replaced, all together, by its parent's, twice as large.
 */
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm.hpp>

#include "engine/renderer/ClusterMesh.h"

namespace se {

struct ModelVertex;

struct LeafVoxelMesh {
    ClusterMesh Mesh;                   // level 0: the input's triangles; its indices are into the input's vertices, then Voxels
    std::vector<ModelVertex> Voxels;    // a voxel each: its place, and the normal, tangent and texture coordinates of a point in it
    std::vector<glm::uvec4>  Covers;    // ... and what it covers: PackCover

    bool Empty() const { return Mesh.Empty(); }
};

class LeafVoxels {
   public:
    // SE_LEAF_VOXELS: whether AutoClusters makes them.
    static bool Enabled();
    // Whether the mesh is one of many small separate pieces.
    static bool Suits(const ClusterMeshInput& input);
    // Uses positions, normals, texture coordinates and indices. `vertices`: the input's, whole.
    static LeafVoxelMesh Build(const std::vector<ModelVertex>& vertices, const std::vector<uint32_t>& indices);
    // How many pixels a voxel's side may cover before finer ones, or the leaves, are drawn.
    static float& Pixels();

    // Seen along the unit vector v, a cell's leaves cover sqrt(v * cover * v) of the cell's side squared if none hides
    // another. `cover`: xx, yy, zz, xy, xz, yz. `together`: how much of that is of one leaf, 0 to 1.
    static glm::uvec4 PackCover(const float (&cover)[6], float side, float together);
    // The side of the square drawn for a voxel seen along `v` (cluster_fetch.glsl does the same).
    static float Side(const glm::uvec4& cover, const glm::vec3& v);
};

}  // namespace se
