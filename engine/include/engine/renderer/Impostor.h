#pragma once
/**
 * Impostor - a model seen from afar drawn as a picture of it on one flat card, turned to the eye
 * round the upright axis (what stands on the ground is seen from about level).
 *
 * The pictures are taken once, from `views` directions all round it, into one atlas: its colour,
 * cut out where the model is not, and its normals in the picture's own frame (right, up, towards
 * the eye), so that the card is lit as the model would be, by the scene's own shading (model.vert
 * places the card: TextureMaterial::kShadingImpostor). Seen from between two of the directions,
 * the two pictures are blended by the shader, colour and cut-out alike (impostor.glsl), so the
 * picture never jumps as one walks round it. (Each drawn over its share of the pixels instead,
 * their outlines' differences were holes: a lattice over the trunk.) LodModel hands over to it
 * as between its levels (LodBatch).
 */
#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {

class LodModel;
class VertexArray;
struct TextureMaterial;

struct ImpostorOptions {
    int   views        = 16;    // directions round it
    int   cellWidth    = 256;   // pixels across each picture (its height as the model is tall)
    float cutoff       = 0.5f;  // the colour's alpha under which the card is cut away
    float translucency = 0.6f;  // the sun through it from behind (TextureMaterial::kLeafTranslucency)
    float roughness    = 0.85f;
};

class Impostor {
   public:
    // The pictures of `model` (each part's finest level, its look's colour map). Needs the GL
    // context. Null if the model is empty.
    static std::shared_ptr<Impostor> Bake(const LodModel& model, const ImpostorOptions& options = {});

    const std::shared_ptr<VertexArray>&     Card() const { return card_; }
    const std::shared_ptr<TextureMaterial>& Look() const { return look_; }
    int                                     Views() const { return views_; }
    // How big one texel of a picture is, in the model's units.
    float Texel() const { return texel_; }
    // Half the card's width (round its axis: as far as the model reaches), in the model's units.
    float HalfWidth() const { return half_; }
    // The two pictures to draw of the copy at `transform` seen from `eye`, and the second's share.
    void Choose(const glm::mat4& transform, const glm::vec3& eye, int& a, int& b, float& share) const;

   private:
    std::shared_ptr<VertexArray>     card_;
    std::shared_ptr<TextureMaterial> look_;
    int                              views_ = 0;
    float                            texel_ = 0.0f;
    float                            half_  = 0.0f;
    glm::vec2                        axis_{0.0f};
};

}  // namespace se
