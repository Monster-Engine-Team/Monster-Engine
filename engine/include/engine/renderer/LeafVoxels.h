#pragma once
/**
 * LeafVoxels.h - A crown of many small separate leaves as cluster geometry (ClusterMesh.h) whose
 * coarser levels are voxels (docs/renderer/LeafVoxels.md).
 *
 * Simplifying such a mesh takes leaves away, and the crown thins with distance. Here the leaves
 * stay whole until a cell of a grid is as small as a few pixels. A cell is then drawn as one triangle
 * turned to the viewer (or a cube: Cubes), as large as what its leaves cover seen from there, with the
 * normal and texture coordinates of one point of theirs.
 *
 * Every level is made from the original triangles. The levels form a tree: a node's cells are
 * replaced, all together, by its parent's, twice as large.
 *
 * The parts of one plant (leaves, twigs, trunk: a material each) share the grid. A cell is one
 * voxel, of the part a point picked in it belongs to. A solid part (a trunk) is simplified as
 * other meshes are, up to the first level where voxels are fewer than its triangles of the same error or
 * the triangles have lost some of its surface. Its voxels are boxes, which meet and leave no hole.
 */
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm.hpp>

#include "engine/renderer/ClusterMesh.h"

namespace se {

struct ModelVertex;

struct LeafVoxelPart {
    const std::vector<ModelVertex>* Vertices = nullptr;
    const std::vector<uint32_t>*    Indices  = nullptr;
};

// Positions, normals and texture coordinates as ClusterMesh::Build reads them.
ClusterMeshInput ClusterInputOf(const LeafVoxelPart& part);

struct LeafVoxelMesh {
    ClusterMesh Mesh;                   // level 0: the input's triangles; its indices are into the input's vertices, then Voxels
    std::vector<ModelVertex> Voxels;    // a voxel each: its place, and the normal, tangent and texture coordinates of a point in it
    std::vector<glm::uvec4>  Covers;    // ... and what it covers: PackCover
    std::vector<uint32_t>    From;      // ... and the input's vertex nearest to that point

    uint32_t Solid = 0;  // remains solid after testing how much of the part survives mesh simplification

    bool Empty() const { return Mesh.Empty(); }
};

class LeafVoxels {
   public:
    // SE_LEAF_VOXELS: whether AutoClusters makes them.
    static bool Enabled();
    // Whether the mesh is one of many small separate pieces.
    static bool Suits(const ClusterMeshInput& input);
    // One mesh a part, in the parts' order. Without a part that Suits: all as ClusterMesh::Build makes them.
    static std::vector<LeafVoxelMesh> BuildPlant(const std::vector<LeafVoxelPart>& parts);
    // The same for a crown alone.
    static LeafVoxelMesh Build(const std::vector<ModelVertex>& vertices, const std::vector<uint32_t>& indices);
    // How many pixels a voxel's side may cover before finer ones, or the leaves, are drawn.
    static constexpr float kPixels = 2.0f;  // what it starts at
    static float&          Pixels();
    // Whether a voxel of leaves is drawn as large as its cell from wherever it is seen, not as what its leaves cover from
    // there: the crown closes more than its leaves do.
    static bool& Whole();
    // A test of what a voxel's parts cost, not a way to draw them. 0: as they are. 1: a voxel's pixels read its colour and no
    // other map; 2: one colour for a whole material, no map read where the voxel is; 3: and no bones, nor a normal turned to the eye.
    static int& Plain();
    // A solid part's triangle levels end where their error is this many times smaller than the cell of the voxels that
    // take over: with voxels of up to so many pixels for a pixel of a triangle's error, all of them have given way by then.
    static constexpr float kVoxelPixels = 4.0f;
    // How many times coarser a plant's triangles are chosen where a voxel may cover `voxelError` times a triangle's
    // error: past kVoxelPixels its finer levels would be drawn along with the voxels.
    static float TriangleError(float voxelError) { return voxelError > kVoxelPixels ? voxelError / kVoxelPixels : 1.0f; }

    // Seen along the unit vector v, a cell's leaves cover sqrt(v * cover * v) of the cell's side squared if none hides
    // another. `cover`: xx, yy, zz, xy, xz, yz. `together`: how much of that is of one leaf, 0 to 1.
    static glm::uvec4 PackCover(const float (&cover)[6], float side, float together);
    // A solid part's voxel is a box: the three of its faces turned to the viewer, kBoxTriangles in all. `half`: its size, halved.
    static constexpr uint32_t kBoxTriangles = 6;
    static glm::uvec4 PackBox(const glm::vec3& half);
    static bool       IsBox(const glm::uvec4& cover, glm::vec3& half);
    // SE_LEAF_CUBES (off): the leaves' voxels are cubes too, of the size that covers as much, not one triangle each.
    static bool Cubes();
    // SE_LEAF_THIN_WOOD (on): of the cells with nothing but a thin branch in them, a few have a voxel, as much larger.
    static bool ThinsWood();
    // Keep the solid parts on a single grid at the levels where their triangles give way to voxels.
    static bool GridWood();
    static float WoodStep(float cell);
    // Whether this one is, and the half of its side seen along `v`.
    static bool IsCube(const glm::uvec4& cover, const glm::vec3& v, float& half);
    // The side of the square drawn for a voxel seen along `v` (cluster_fetch.glsl does the same).
    static float Side(const glm::uvec4& cover, const glm::vec3& v);
};

}  // namespace se
