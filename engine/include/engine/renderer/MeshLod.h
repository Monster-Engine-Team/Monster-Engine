#pragma once
/**
 * MeshLod.h - Levels of detail for a mesh, and which of them to draw.
 *
 * A level is a shorter list of triangles over the mesh's own vertices (nothing is copied or
 * moved: a mesh whose vertices are changed afterwards, dented or skinned, takes its levels with
 * it). Each knows how far its surface strays from the original's, in the mesh's units; drawn
 * from far enough that this is less than a pixel, it cannot be told from the original. Select
 * picks the coarsest level that is, with a margin against going back and forth at the boundary.
 *
 * The simplification is meshoptimizer's (third_party/meshoptimizer, MIT): quadric edge collapse,
 * led by the normals as well as the positions where they are given.
 *
 * tools/lod_tool builds the levels of a model file and prints, for each, its triangles, its
 * error and the distance from which it can stand in for the original.
 *
 * Build and Thin keep what they make in the DiskCache, keyed by all of their input: the same mesh
 * and options a second time (the next load) are read back, not worked out again. BuildUncached and
 * ThinUncached always work them out.
 */

#include <cstddef>
#include <cstdint>
#include <vector>

namespace se {

struct MeshLodLevel {
    std::vector<uint32_t> Indices;       // into the mesh's own vertices; in an order kind to the vertex cache
    float                 Error = 0.0f;  // the furthest its surface is from the original's, in the mesh's units
};

struct MeshLodOptions {
    // The share of the original's triangles each level keeps (level 0 is the original itself).
    std::vector<float> Ratios{0.5f, 0.25f, 0.12f, 0.05f};
    // No level strays further than this share of the mesh's size; one that would is cut short
    // of its ratio (and the levels after it are not made, if it gains nothing over the one before).
    float MaxError = 0.05f;
    // The mesh's open edges stay where they are (a part that meets another along them).
    bool LockBorder = false;
    // Unit normals, three floats a vertex, `NormalStride` bytes apart: where given, a collapse
    // that would turn the shading is put off (0: positions alone).
    const float* Normals      = nullptr;
    size_t       NormalStride = 0;
    float        NormalWeight = 0.5f;
    // Other values a vertex carries that a collapse should not smear together: `ExtraCount` floats
    // a vertex, `ExtraStride` bytes apart (which bones it follows, its colour). Two vertices far
    // apart in them are joined last. Null: none.
    const float* Extra        = nullptr;
    size_t       ExtraStride  = 0;
    int          ExtraCount   = 0;
    float        ExtraWeight  = 0.05f;
    // A closed mesh keeps its volume: a level that encloses less than this share less of it than
    // the original (a head caving in, a limb thinning) is made again with half the error allowed,
    // until it holds (or is not worth keeping). 0: not looked at. Only the closed parts of a mesh
    // are counted (an open one encloses nothing).
    float MaxVolumeLoss = 0.0f;
    // The share allowed doubles (times this) with each level after the second: a level drawn from
    // further off may give up more, as it covers fewer pixels. 1: the same for every level.
    float VolumeLossGrowth = 1.0f;
    float VolumeLossAt(int level) const {  // level: 0 the first coarser one
        float share = MaxVolumeLoss;
        for (int i = 1; i < level; ++i) share *= VolumeLossGrowth;
        return share;
    }
    // Levels from `CautionFrom` on (0: the first coarser one; -1: none) are treated as straying
    // `Caution` times as far as they do, so they are drawn only from that many times further off:
    // for the coarsest levels, sound in shape but plainly faceted, kept for the far distance.
    int   CautionFrom = -1;
    float Caution     = 1.0f;
    // From this level on (0: the first coarser one; -1: never) small parts not joined to the rest
    // may be dropped whole once they are smaller than the error allowed, rather than be worn down
    // to a few crooked triangles.
    int PruneFrom = -1;
};

// A level of a mesh made of many small pieces (MeshLod::Thin): fewer of them, each grown.
struct MeshThinLevel {
    std::vector<uint32_t> Vertices;   // the original vertex each of this level's vertices is (to copy what else it carries)
    std::vector<float>    Positions;  // three floats a vertex, where each now is
    std::vector<uint32_t> Indices;    // into this level's vertices
    float                 Keep  = 1.0f;  // the share of the pieces kept
    float                 Error = 0.0f;  // how far the edge of a piece of mean size moved out, in the mesh's units
};

class MeshLod {
   public:
    // Levels of a mesh made of many small separate pieces (leaves, blades of grass): simplifying
    // such a mesh only shrinks each piece to a few triangles and then loses it, so a level keeps
    // `keeps[i]` of the pieces instead, each grown about its middle by 1/sqrt(keep) so that
    // together they cover about as much. A piece is what its triangles join up through shared
    // vertices (or vertices in the same place). Which pieces stay is fixed by each piece's own
    // number, so each level's pieces are among the level before's: handing over from one to the
    // next only takes pieces away (and grows the rest). `maxGrowth` caps the growth.
    static std::vector<MeshThinLevel> Thin(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount,
                                           const std::vector<float>& keeps, float maxGrowth = 2.5f);

    // The levels after the original, coarser and coarser. `positions`: three floats a vertex,
    // `stride` bytes apart.
    static std::vector<MeshLodLevel> Build(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount, const MeshLodOptions& options = {});

    static std::vector<MeshLodLevel>  BuildUncached(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount,
                                                    const MeshLodOptions& options = {});
    static std::vector<MeshThinLevel> ThinUncached(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount,
                                                   const std::vector<float>& keeps, float maxGrowth = 2.5f);

    // The same triangles in an order that lets the graphics card use a vertex again while it still has it, if they are
    // in a poor one now (a file's own often runs each vertex three times). SE_MESH_ORDER=0: left as they are.
    static void OrderForReuse(std::vector<uint32_t>& indices);

    // The share of the mesh's enclosed volume a level keeps (1: all of it), counted over the parts of
    // the mesh that are closed surfaces; 1 where it has none. What MaxVolumeLoss is held to.
    static float VolumeKept(const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices, size_t indexCount, const uint32_t* level, size_t levelCount);
    // How many pixels `error` covers seen from `distance` (a view `fovY` radians tall drawn `viewportHeight` pixels tall).
    static float Pixels(float error, float distance, float fovY, float viewportHeight);
    // The distance from which `error` covers `pixels` pixels.
    static float Distance(float error, float fovY, float viewportHeight, float pixels = 1.0f);
    // The level to draw. `errors[i]` is level i's error (level 0, the original: 0), growing with
    // i. The coarsest whose error covers no more than `pixels`; `current` (the level drawn last,
    // -1 none) is kept until the choice is clear by a fifth either way.
    static int Select(const std::vector<float>& errors, float distance, float fovY, float viewportHeight, float pixels = 1.0f, int current = -1);
};

}  // namespace se
