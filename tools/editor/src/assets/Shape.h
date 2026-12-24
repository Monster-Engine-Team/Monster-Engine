#pragma once
/**
 * Shape.h - a model, a material's ball or the bones of an animation, drawn to a picture by the
 * processor alone. It needs no graphics context, so any thread can do it.
 */
#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <string>
#include <vector>

#include "engine/animation/AnimationClip.h"
#include "engine/resources/ModelData.h"

namespace mst {

// Four bytes a pixel, the top row first.
struct Pixels {
    int                  width = 0, height = 0;
    std::vector<uint8_t> rgba;

    explicit operator bool() const {
        return !rgba.empty();
    }
};

// Shrunk so that neither side is longer than `longest`; as it is when it already fits.
Pixels Shrunk(Pixels from, int longest);

struct Surface {
    glm::vec3                     color{0.6f};  // linear
    glm::vec3                     glow{0.0f};
    float                         metallic = 0.0f, roughness = 0.75f;
    std::shared_ptr<const Pixels> colorMap, metallicMap, roughnessMap;
};

struct ShapePart {
    std::vector<se::SkinnedVertex> vertices;
    std::vector<uint32_t>          indices;
    int                            surface = 0;
};

struct Shape {
    std::vector<ShapePart> parts;
    std::vector<Surface>   surfaces;

    // What moves it. Without parts, the bones themselves are drawn.
    std::vector<se::BoneInfo>                       bones;
    glm::mat4                                       rootInverse{1.0f};
    std::vector<std::unique_ptr<se::AnimationClip>> clips;
};

Shape Ball(const Surface& surface);

// Where the camera stands so that all of the shape is in view, whatever the clip does.
struct Framing {
    glm::vec3 center{0.0f};
    float     radius = 1.0f;
};
Framing FrameOf(const Shape& shape, int clip);

struct ShapeView {
    float yaw = 35.0f, pitch = 18.0f;  // degrees, around the shape
    float zoom    = 1.0f;
    int   clip    = -1;  // none: as it was made
    float seconds = 0.0f;
    // In place of a clip: each bone's own transform, from its parent.
    std::shared_ptr<const std::vector<glm::mat4>> pose;
};
Framing   FrameOf(const Shape& shape, const ShapeView& view);   // of a pose, or all of a clip
glm::vec3 MiddleOf(const Shape& shape, const ShapeView& view);  // of the bones
// See-through where the shape is not. `close`: the shape fills the picture, instead of having
// room to turn.
Pixels DrawShape(const Shape& shape, const Framing& framing, const ShapeView& view, int width,
                 int height, bool close);

}  // namespace mst
