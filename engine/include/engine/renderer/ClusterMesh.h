#pragma once
/**
 * ClusterMesh.h - A mesh as clusters of up to 128 triangles in a graph of levels of detail
 * (docs/renderer/ClusterGeometry.md has the whole method and where it comes from).
 *
 * Build cuts the mesh into clusters; then, level after level, joins neighbouring clusters into
 * groups of 8 to 32, simplifies each group to half its triangles with its border to the rest of
 * the mesh held where it is, and cuts the result into new clusters, until nothing more comes off.
 * Each cluster knows its error (how far it strays from the original, in the mesh's units) and the
 * sphere that error is judged from; each group, the error of what it was simplified into.
 *
 * What to draw is then decided per cluster, per copy of the mesh: a cluster is drawn when its own
 * error covers less than a pixel and the error of what its group became does not (Drawn below;
 * the GPU does the same in shaders/include/cluster_lod.glsl). Errors and spheres only grow up the
 * graph, so the clusters drawn cover the surface once, and they meet without cracks: where two
 * clusters of different levels meet, the edge was held still when the coarser one was made.
 *
 * Clusters keep one material each. Their triangles index the mesh's own vertices (the simplifier
 * keeps a subset of them, it moves none), so the vertex buffer is shared by every level.
 *
 * Build keeps what it makes in the DiskCache, keyed by all of its input.
 */
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm.hpp>

namespace se {

struct ClusterMeshInput {
    const float*    Positions      = nullptr;  // three floats a vertex, PositionStride bytes apart
    size_t          VertexCount    = 0;
    size_t          PositionStride = 3 * sizeof(float);
    const uint32_t* Indices        = nullptr;  // three a triangle
    size_t          IndexCount     = 0;
    // Optional. Unit normals (three floats) and texture coordinates (two): a simplification that
    // would turn the shading or stretch the texture costs more, and is made later.
    const float* Normals      = nullptr;
    size_t       NormalStride = 0;
    const float* UVs          = nullptr;
    size_t       UVStride     = 0;
    // Optional. Each vertex's place in a map of baked light (two floats): kept as the texture
    // coordinates are, so that no coarser triangle reaches over the edge of a chart.
    const float* LightUVs      = nullptr;
    size_t       LightUVStride = 0;
    // One a triangle (null: all 0). Give each material its own vertices: a vertex counts as the
    // material of the first triangle that uses it.
    const uint32_t* Materials = nullptr;
    // No coarser levels: its own triangles are drawn from anywhere (a crown, which coarser levels would take leaves from).
    bool Whole = false;
};

struct ClusterMeshCluster {
    glm::vec4 Bounds{0.0f};     // a sphere around its triangles (xyz centre, w radius): what is culled
    glm::vec4 LodBounds{0.0f};  // the sphere its error is judged from
    float     LodError = 0.0f;  // how far it strays from the original (0: the original's own triangles)
    uint32_t  Group    = 0;     // the group it is part of: Groups[Group]
    uint32_t  FirstIndex    = 0;  // its triangles: Indices[FirstIndex .. FirstIndex + 3 * TriangleCount)
    uint32_t  TriangleCount = 0;  // 1 to 128
    uint32_t  Material      = 0;
    uint32_t  Level         = 0;  // 0: the original's triangles
    uint32_t  Voxels        = 0;  // 1: each "triangle" is a voxel (LeafVoxels.h), its three indices the same; LodError: its side
};

struct ClusterMeshGroup {
    glm::vec4 LodBounds{0.0f};    // encloses its clusters' LodBounds
    float     ParentError = 0.0f; // the error of the clusters it was simplified into (kRootError: it was not)
    uint32_t  Level       = 0;
    uint32_t  Children    = 0;    // how many clusters are in it
    uint32_t  Parents     = 0;    // how many it was simplified into
    uint32_t  ParentVoxels = 0;   // 1: into voxels
};

// One level's totals, for tools and tests.
struct ClusterMeshLevel {
    uint32_t Clusters = 0, Triangles = 0, Groups = 0;
    float    MaxError = 0.0f;
};

struct ClusterMesh {
    static constexpr uint32_t kMaxTriangles = 128;
    static constexpr float    kRootError    = 1e10f;

    std::vector<uint32_t>           Indices;  // three a triangle, into the input's vertices
    std::vector<ClusterMeshCluster> Clusters; // level 0 first, then each level after
    std::vector<ClusterMeshGroup>   Groups;
    std::vector<ClusterMeshLevel>   Levels;

    bool Empty() const { return Clusters.empty(); }

    static ClusterMesh Build(const ClusterMeshInput& input);
    static ClusterMesh BuildUncached(const ClusterMeshInput& input);

    // How near a sphere comes, as far as judging an error on it goes: over the sphere, the least of
    // (depth along the view axis) x (cosine of the angle off it), the near plane the closest
    // anything counts. An error e on it covers about e * lodScale / EdgeDepth pixels. `center` is in
    // view space (the eye at 0, looking down -z). A sphere wholly behind the near plane: how near
    // its nearest point is to the eye (not under the near plane), as if the eye were turned to it.
    // (No view draws it, but the shadows' list chooses its levels here too. At 0 no level of it
    // passed, its finest's error being 0 too: what stood behind the eye cast no shadow.)
    static float EdgeDepth(const glm::vec3& center, float radius, float nearPlane);
    // ... for the shadows' list: how near it comes to the eye, wherever the eye looks.
    static float EyeDistance(const glm::vec3& center, float radius, float nearPlane);
    // 0.5 x the projection's [1][1] x the viewport's height in pixels, over the pixels an error may cover.
    static float LodScale(float fovY, float viewportHeight, float pixels = 1.0f);

    // Whether cluster `c` is drawn for a copy placed by `modelView` (the mesh's space to view space):
    // its own error covers less than a pixel and the error of what its group became does not.
    bool Drawn(uint32_t c, const glm::mat4& modelView, float lodScale, float nearPlane) const;
    // Every cluster drawn for that copy (no culling), and the triangles they hold.
    std::vector<uint32_t> Cut(const glm::mat4& modelView, float lodScale, float nearPlane, uint32_t* triangles = nullptr) const;
};

}  // namespace se
