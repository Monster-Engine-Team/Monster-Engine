#pragma once
/**
 * GroundCover - tens of thousands of small plants on the ground (grass, moss, seedlings), drawn
 * a few batches a frame with the cost held to what the eye can tell apart.
 *
 * The copies are put in square cells of the ground; a cell out of the view or past `reach` is
 * left out whole. Each copy has its own fixed rank in [0, 1). Out to `full` every copy is drawn;
 * past it only those whose rank is under (full / distance)^2, so about as many copies fall on each
 * patch of the picture near and far. A copy whose turn to go is coming sinks into the ground over
 * `fade` of its rank (no copy pops out), and those kept grow, up to `grow` times, to cover about as
 * much as the ones gone did. Each copy is drawn at the level of its LodModel its distance needs,
 * handing over between levels as LodModel does; the copies of a level are one SubmitBatch. A kind
 * whose model has an impostor (LodModel::SetImpostor, before AddKind) is drawn as its picture on a
 * card past the impostor's distance, handing over to it as LodBatch does: a tuft of grass is
 * hundreds of blades, each a pixel wide a few metres off.
 */
#include <cstdint>
#include <memory>
#include <vector>

#include <glm.hpp>

namespace se {

class LodModel;
class Material;
class SceneRenderer;
class VertexArray;
struct TextureMaterial;

struct GroundCoverOptions {
    float cell        = 6.0f;   // m: the side of a cell
    float full        = 6.0f;   // m: every copy drawn out to here
    float reach       = 35.0f;  // m: none past this (thinning out to none over its last fifth)
    float fade        = 0.35f;  // the share of its rank over which a going copy sinks into the ground
    float grow        = 1.6f;   // most a kept copy grows as the others thin out
    float shadowReach = 0.0f;   // m: copies nearer than this cast shadows (0: none do)
    float lodBias     = 1.0f;   // each copy's level chosen as if this many times as far (2: coarser at half the distance)
};

class GroundCover {
   public:
    // A kind of plant: its copies are drawn by its levels. Its number for Add.
    int  AddKind(std::shared_ptr<LodModel> model);
    // A copy standing at `at` (its model's origin), turned `yaw` about y, scaled.
    void Add(int kind, const glm::vec3& at, float yaw, float scale);
    // Sorts the copies into cells (after the last Add; again after more).
    void Build(const GroundCoverOptions& options = {});
    void Clear();

    // Submits what the renderer's eye needs of it this frame (its view, its field of view).
    void Submit(SceneRenderer& r, const std::shared_ptr<Material>& material);

    // The share of the copies drawn at `distance` m (1 near, fewer past `full`, none past `reach`).
    float Kept(float distance) const;
    static float Density(float distance, float full, float reach);
    size_t Copies() const { return copies_.size(); }
    size_t Cells() const { return cells_.size(); }
    const GroundCoverOptions& Options() const { return options_; }

    struct Stats {
        size_t   drawn = 0, cellsSeen = 0, batches = 0, casting = 0, impostors = 0;
        uint64_t triangles = 0;
    };
    const Stats& LastFrame() const { return last_; }

   private:
    struct Copy {
        glm::vec3 at{0.0f};
        float     cs = 1.0f, sn = 0.0f, scale = 1.0f, rank = 0.0f;
        int       kind = 0;
        uint32_t  cell = 0;
    };
    struct Cell {
        glm::vec3 min{0.0f}, max{0.0f};
        uint32_t  first = 0, count = 0;
    };
    // One level of one part of one kind, whole or handing over, casting or not: one batch.
    struct Batch {
        std::shared_ptr<VertexArray>     mesh;
        std::shared_ptr<TextureMaterial> look;
        uint32_t                         triangles = 0;
        bool                             faded = false, casts = false;
        std::vector<glm::mat4>           transforms;
        std::vector<float>               fades;
    };
    struct Kind {
        std::shared_ptr<LodModel> model;
        float                     radius = 0.5f;
        std::vector<uint32_t>     partBase;  // each part's first batch: level * 4 + faded * 2 + casts
        std::vector<int>          partLevels;
        std::vector<float>        starts;  // each part's levels' hand-over starts (at scale 1), flattened like partBase / 4
        std::vector<uint32_t>     startBase;
        uint32_t                  impBase = UINT32_MAX;  // its impostor's batches: faded * 2 + casts
        float                     impFrom = 0.0f;        // the impostor from here (at scale 1; 0: none)
    };
    std::vector<Kind>   kinds_;
    std::vector<Copy>   copies_;
    std::vector<Cell>   cells_;
    std::vector<Batch>  batches_;
    GroundCoverOptions  options_;
    Stats               last_;
    float               fovY_ = 0.0f, height_ = 0.0f;  // the starts were worked out for these

    void Starts(float fovY, float height);
};

}  // namespace se
