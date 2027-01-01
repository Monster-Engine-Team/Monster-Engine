#pragma once
/**
 * FarPlants - Models drawn as octahedral impostors once they are far enough for a texel of their pictures to be no larger than a
 * pixel. Nearer than that they are drawn as ever. Over the last stretch before the change the impostor comes in under the model,
 * a few pixels more with every metre, and the model goes only when all of it is there.
 */
#include <glm.hpp>
#include <memory>
#include <unordered_map>
#include <vector>

#include "engine/impostor/ImpostorCard.h"

namespace se {

class Material;
class Model;
class SceneRenderer;
struct LodView;

class FarPlants {
   public:
    struct Options {
        float                      pixels = 1.7f;  // of the screen that a texel may cover where the impostor takes over
        float                      traced = 0.5f;  // times that distance: from there on the pictures are blended, not traced (under 0.8: all of them); 0: always traced
        impostor::PlantBakeOptions bake;
    };

    // Photographs the model now, in one go, or reads the photographs an earlier run kept. False: it has nothing to photograph.
    bool Add(const std::shared_ptr<Model>& model, const Options& o);
    void Clear() { plants_.clear(); }

    void Begin(SceneRenderer& renderer, const LodView& view, size_t blocks);
    // A model of block `block` (from any thread, a block each). True: its impostor alone is drawn, not the model.
    bool Stand(size_t block, const Model* model, const glm::mat4& world);
    void Submit(SceneRenderer& renderer, const std::shared_ptr<Material>& material);

   private:
    struct Kind {
        std::shared_ptr<Model>  model;  // held: no other comes to have its address
        impostor::ImpostorCard  card;
        glm::vec3               center{0.0f};
        float                   radius = 0.0f, texel = 0.0f, pixels = 1.0f, traced = 0.0f;
        float                   from = 0.0f;  // m from the eye, for a copy of the model's own size
        std::vector<glm::mat4>  places;
        std::vector<float>      shares;
    };
    struct Standing {
        Kind*     kind;
        glm::mat4 world;
        float     share;  // of its pixels
    };

    std::unordered_map<const Model*, std::unique_ptr<Kind>> plants_;
    std::vector<std::vector<Standing>>                      standing_;  // a block each
    glm::vec3                                               eye_{0.0f};
    bool                                                    on_ = false;
};

}  // namespace se
