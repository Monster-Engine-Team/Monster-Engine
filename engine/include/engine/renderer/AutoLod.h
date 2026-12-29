#pragma once
/**
 * AutoLod.h - Levels of detail for every mesh, with nothing asked of whoever draws it.
 *
 * AttachLods gives a vertex array its coarser levels (MeshLod::Build over its triangles: the same
 * vertex buffers, shorter index lists, kept in the DiskCache from one load to the next). The
 * render system then draws, of every MeshRenderComponent, the coarsest level whose error covers
 * less than a pixel from where the eye is (PickLod), and of every skinned model the same
 * (SkinnedMesh builds its own levels when it is created). A mesh too small to gain anything is
 * left as it is.
 *
 * SE_AUTO_LOD=0 (or SetEnabled(false)) draws everything whole.
 */
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <glm.hpp>

#include "engine/renderer/MeshLod.h"

namespace se {

class VertexArray;

struct SkinnedSubMeshData;

// How the levels are made. Each keeps half the triangles of the one before; none may stray from
// the original by more than 2% of the mesh's size (3.4 cm on a person: past that a simplifier
// starts to break shapes); a closed mesh keeps its volume (3.5% may go in the first two levels,
// twice that in each one after); the shading (normals) weighs as much as the surface, and
// vertices that follow different bones are joined last. Which level is drawn is then decided by
// its measured error on screen, not by a fixed distance; the fourth, sound but plainly faceted,
// only from three times as far as that.
struct AutoLodOptions {
    size_t         MinTriangles = 300;  // a mesh with fewer keeps no levels
    MeshLodOptions Lod;                 // (its Normals and Extra are set from the arguments)
    AutoLodOptions() {
        Lod.Ratios        = {0.5f, 0.25f, 0.125f, 0.0625f};
        Lod.MaxError         = 0.02f;
        Lod.NormalWeight     = 1.0f;
        Lod.MaxVolumeLoss    = 0.035f;
        Lod.VolumeLossGrowth = 2.0f;   // 3.5% for the first two levels, 7% for the third, 14% for the fourth
        Lod.PruneFrom        = 2;
        Lod.CautionFrom      = 3;      // the fourth level: only from three times as far as its error alone would allow
        Lod.Caution          = 3.0f;
    }
};

// What was drawn this frame through the levels: the triangles sent, and what the same meshes
// whole would have been.
struct AutoLodStats {
    uint64_t Drawn = 0, Full = 0;         // static meshes
    uint64_t SkinnedDrawn = 0, SkinnedFull = 0;
    uint32_t Coarser = 0;                 // submissions drawn below their finest level
};

class AutoLod {
   public:
    static bool Enabled();
    static void SetEnabled(bool on);
    // How many pixels a level's error may cover (1: under a pixel).
    static float& Pixels();
    // A skinned mesh changes level over this many seconds, both levels drawn meanwhile, each over
    // its own share of the pixels (0: at once). SE_AUTO_LOD_FADE=0 sets it to 0.
    static float& HandOver();

    // Builds the levels of `mesh` and hangs them on it (VertexArray::SetLods). `positions`: three
    // floats a vertex, `stride` bytes apart; `normals` the same, or null. Returns how many levels
    // were made (0: too small, turned off, or nothing coarser was worth keeping).
    static int Attach(const std::shared_ptr<VertexArray>& mesh, const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices,
                      size_t indexCount, const float* normals = nullptr, size_t normalStride = 0, const AutoLodOptions& options = {});

    // The level of `mesh` to draw from `distance` m to its near side, drawn `scale` times its own
    // size, in a view `fovY` radians tall and `viewportHeight` pixels tall: `mesh` itself or one of
    // its Lods(). `level` (in and out, may be null): the level drawn last, kept until the choice is
    // clear (MeshLod::Select), -1 for none.
    static const std::shared_ptr<VertexArray>& Pick(const std::shared_ptr<VertexArray>& mesh, float distance, float scale, float fovY,
                                                    float viewportHeight, int* level = nullptr);
    // The distance from the eye to the near side of a mesh's box drawn with `world` (to the
    // transform's origin where it has no box), and the largest scale `world` gives it.
    static float Distance(const VertexArray& mesh, const glm::mat4& world, const glm::vec3& eye, float* scale = nullptr);

    // The coarser levels of a skinned mesh, as SkinnedMesh makes them when it is created (over its
    // bind pose; each vertex's bones weigh in, so a level bends where the original does). Those
    // that do not save a fifth of the level before are left out.
    static std::vector<MeshLodLevel> SkinnedLevels(const SkinnedSubMeshData& mesh, const AutoLodOptions& options = {});
    // The levels a skinned mesh casts shadows at: only its outline counts there, so its vertices are
    // joined where they stand whatever their normals and coordinates, and it goes down much further.
    static std::vector<MeshLodLevel> CasterLevels(const SkinnedSubMeshData& mesh);

    static AutoLodStats& Stats();  // filled by the render system; zeroed at the start of its frame
};

}  // namespace se
