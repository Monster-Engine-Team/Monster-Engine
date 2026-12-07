#pragma once
/**
 * LodModel - a model drawn with as much detail as its distance needs, with no change of level seen.
 *
 * It is made of parts, each with its own material (TextureMaterial) and its levels: the original,
 * then coarser ones. A solid part's levels are fewer triangles over the same surface
 * (MeshLod::Build). A part made of many small separate pieces (leaves, blades of grass: `pieces`)
 * keeps fewer of them at each level, each grown to cover about as much (MeshLod::Thin). Each level
 * knows how far it strays from the original; drawn from where that covers less than `pixels`
 * pixels (pieces: `piecePixels`) it cannot be told from it.
 *
 * Changing level is a hand-over, not a jump: over a band of distance past each change (`fadeBand`
 * of it) both levels are drawn, each over its own share of the pixels by a fixed pattern
 * (SceneRenderer::SubmitFaded), the coarser one's share growing from none to all. The level drawn
 * depends on the distance alone (no state kept), so the same view always draws the same. A
 * LodBatch copy added with an id hands over in time instead (LodBatch::Add).
 *
 * The vertex layout is the scene's plain one: 8 floats a vertex (position, normal, texture
 * coordinate); the shading works the tangents out where it has none.
 */
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <glm.hpp>

namespace se {

class Impostor;
class Material;
class SceneRenderer;
class VertexArray;
struct TextureMaterial;

struct LodPartDesc {
    std::string                      name;
    std::vector<float>               vertices;  // 8 floats a vertex: position, normal, texture coordinate
    std::vector<uint32_t>            indices;
    std::shared_ptr<TextureMaterial> look;
    bool                             pieces  = false;  // many small separate pieces: thinned, not simplified
    bool                             shadows = true;
    // Pieces: how much each kept piece may grow (MeshLod::Thin's maxGrowth), and the least share of
    // the original's cover a level must keep (its pieces kept times their grown area) to be a level:
    // a crown's leaves are not drawn sparse at any distance (0: any level is kept, as twigs).
    float growth   = 2.5f;
    float minCover = 0.0f;
};

struct LodModelOptions {
    std::vector<float> ratios{0.5f, 0.25f, 0.12f, 0.05f};  // a solid part's levels: the share of its triangles each keeps
    std::vector<float> keeps{0.5f, 0.25f, 0.12f, 0.06f};   // a pieces part's: the share of its pieces
    float              maxError    = 0.05f;  // no solid level strays further than this share of the part's size
    float              pixels      = 1.0f;   // a solid level is drawn once its error covers no more pixels than this
    float              piecePixels = 3.0f;   // a pieces level once its pieces' growth covers no more than this
    float              fadeBand    = 0.25f;  // the hand-over: from the change's distance to (1 + this) times it
    // A pieces part with more triangles than this keeps only so many of its pieces even when
    // nearest (0: all of them); its finest level then strays from the original by its growth.
    size_t maxPieceTriangles = 0;
};

class LodModel {
   public:
    struct Level {
        std::shared_ptr<VertexArray> mesh;
        float                        error     = 0.0f;  // in the model's units
        uint32_t                     triangles = 0;
    };
    struct Part {
        std::string                      name;
        std::shared_ptr<TextureMaterial> look;
        std::vector<Level>               levels;  // finest first
        bool                             pieces = false, shadows = true;
    };
    // What to draw of a part: `level`, or, handing over, `level` and `next` (the coarser), the
    // next one's share of the pixels `share`.
    struct Pick {
        int   level = 0, next = -1;
        float share = 0.0f;
    };

    static std::shared_ptr<LodModel> Build(std::vector<LodPartDesc> parts, const LodModelOptions& options = {});

    // Draws it with `transform`, each part at the level its distance from the eye needs (the eye,
    // the field of view and the picture's height are the renderer's). `shadows`: whether it casts
    // any (each part's own flag as well).
    void Submit(SceneRenderer& r, const std::shared_ptr<Material>& material, const glm::mat4& transform, bool shadows = true) const;
    // The choice for a part seen from `distance` m (the model drawn at `scale`).
    Pick Choose(const Part& part, float distance, float scale, float fovY, float viewportHeight) const;
    // The distance from which a part's level `i` is drawn alone (the hand-over to it is then over), at scale 1.
    float From(const Part& part, int i, float fovY, float viewportHeight) const;

    const std::vector<Part>& Parts() const { return parts_; }
    const glm::vec3&         Min() const { return min_; }
    const glm::vec3&         Max() const { return max_; }
    glm::vec3                Centre() const { return 0.5f * (min_ + max_); }
    float                    Radius() const { return 0.5f * glm::length(max_ - min_); }
    const LodModelOptions&   Options() const { return options_; }
    uint32_t                 Triangles(int level) const;  // all parts at that level (or their coarsest)

    // A picture of it drawn in its place from far off (LodBatch), from where a texel of the picture
    // covers no more than `pixels` pixels, and no nearer than `depth` times the card's half width:
    // the card is flat, and a crown as deep as it is wide, nearer, shows it (its near boughs drawn
    // as far as its trunk, the picture's light flat over it). The hand-over to it as between levels.
    void            SetImpostor(std::shared_ptr<Impostor> impostor, float pixels = 1.5f, float depth = 4.0f);
    const Impostor* GetImpostor() const { return impostor_.get(); }
    float           ImpostorFrom(float fovY, float viewportHeight) const;  // the distance at scale 1 (0: none)

   private:
    std::vector<Part>         parts_;
    glm::vec3                 min_{0.0f}, max_{0.0f};
    LodModelOptions           options_;
    std::shared_ptr<Impostor> impostor_;
    float                     impostorPixels_ = 1.5f;
    float                     impostorDepth_  = 4.0f;
};

// Many copies of LodModels drawn a batch a mesh (SceneRenderer::SubmitBatch): a wood of a few kinds
// of tree is a few draws a pass, not one a tree and part. Each copy's parts are at the levels its
// distance needs, as LodModel::Submit chooses them; the renderer leaves each copy out of each view
// it is not in. Begin, Add each copy, Submit, every frame.
class LodBatch {
   public:
    // A frame seen from the renderer's eye (its field of view and picture height); `dt`: the
    // seconds since the last frame (the timed hand-overs of the copies added with an id).
    void Begin(const SceneRenderer& r, float dt = 0.0f);
    // A copy of `model` at `transform`; `shadows`: whether it casts any (each part's own as well).
    // Past its impostor's distance the impostor is drawn, and its parts cast its shadow unseen.
    void Add(const LodModel& model, const glm::mat4& transform, bool shadows = true);
    // The same, for a copy that keeps its `id` from frame to frame: it changes level, or to its
    // impostor, over `HandOver` seconds rather than over a band of distance, and in the band it
    // keeps the level it has (no back and forth on its edge). Without a dithered screen the band's
    // pattern of pixels shows on every copy standing in it (a lattice over the trunks); in time it
    // shows only while a hand-over runs. A copy not added the frame before starts whole.
    void Add(const LodModel& model, const glm::mat4& transform, bool shadows, uint32_t id);
    float& HandOver() { return handOver_; }
    size_t HandingOver() const { return handing_; }  // copies with an id handing over this frame
    size_t Impostors() const { return impostors_; }  // copies drawn as their impostor (this frame)
    // The shadow's levels: each part's shadow cast by the level it would be drawn at `scale` times
    // as far (a shadow map's texel is wider than the picture's pixel, and the shadow is blurred:
    // the coarser level casts the same shadow, for fewer triangles). 1: the level drawn casts.
    void  SetShadowLod(float scale) { shadowLod_ = std::max(scale, 1.0f); }
    float ShadowLod() const { return shadowLod_; }
    // From `metres` away (to its near side), a copy with an impostor casts the impostor card's
    // shadow (facing the sun: SceneRenderer's cut-out shadow shader) instead of its parts', though
    // its parts are still drawn: a tree's crown of a hundred thousand leaves casts much the same
    // dappled shadow as its picture. 0: off.
    void  SetShadowCardFrom(float metres) { shadowCardFrom_ = std::max(metres, 0.0f); }
    float ShadowCardFrom() const { return shadowCardFrom_; }
    uint64_t ShadowTriangles() const { return shadowTriangles_; }  // what was added to cast shadows (hand-overs: both)
    // Submits what was added and empties the batches (they keep their room for the next frame).
    void Submit(SceneRenderer& r, const std::shared_ptr<Material>& material);
    uint64_t Triangles() const { return triangles_; }  // what was added, at the levels chosen (hand-overs: both)
    size_t   Batches() const { return batches_; }       // how many were submitted

   private:
    struct Batch {
        std::shared_ptr<VertexArray>     mesh;
        std::shared_ptr<TextureMaterial> look;
        std::vector<glm::mat4>           transforms;
        std::vector<float>               fades;
    };
    // By mesh, whether it casts shadows, whether its copies are handing over (drawn by the
    // cut-out shaders: those whole are kept apart, drawn by the plain ones), whether it is seen.
    std::map<std::tuple<const VertexArray*, bool, bool, bool>, Batch> batches_by_;
    glm::vec3 eye_{0.0f};
    float     fovY_ = 1.0f, height_ = 1.0f;
    uint64_t  triangles_ = 0, shadowTriangles_ = 0;
    size_t    batches_   = 0, impostors_ = 0;
    float     shadowLod_ = 4.0f, shadowCardFrom_ = 0.0f;
    void      Put(const std::shared_ptr<VertexArray>& mesh, const std::shared_ptr<TextureMaterial>& look, uint32_t triangles, const glm::mat4& transform,
                  float fade, bool cast, bool seen = true);
    // A copy with an id, as it was last frame.
    struct Held {
        const LodModel*     model    = nullptr;
        uint64_t            frame    = 0;      // the last frame it was added in
        bool                impostor = false;  // where it is going: to its impostor
        float               imp      = 0.0f;   // its impostor's share of the pixels now
        std::vector<int8_t> level, from;       // each part's level, and the one it hands over from (-1: none)
        std::vector<float>  t;                 // that level's share of the pixels so far
    };
    std::unordered_map<uint32_t, Held> held_;
    uint64_t frame_    = 0;
    float    dt_       = 0.0f;
    float    handOver_ = 0.3f;
    size_t   handing_  = 0;
};

}  // namespace se
