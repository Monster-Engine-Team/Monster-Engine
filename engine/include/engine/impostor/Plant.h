#pragma once
/**
 * Plant - What an octahedral impostor is made of: a model's parts, each with its look, and the ball they stand in.
 */
#include <glm.hpp>
#include <memory>
#include <vector>

#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace se {
class Model;
}

namespace se::impostor {

struct PlantPart {
    std::shared_ptr<VertexArray>     mesh;
    std::shared_ptr<TextureMaterial> look;
};

struct Plant {
    std::vector<PlantPart> parts;
    glm::vec3              center{0.0f};
    float                  radius    = 0.0f;  // of the ball round `center` that holds every vertex
    size_t                 triangles = 0;

    // No parts: none of the model's meshes can be photographed.
    static Plant Of(const Model& model);
};

}  // namespace se::impostor
