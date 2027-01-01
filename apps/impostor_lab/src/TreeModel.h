#pragma once
// A plant read from a glTF file, for the scene and for the atlas alike. Leaves whose colour has no alpha take it from the picture
// beside it ("..._alpha_..." for "..._diff_...").
#include <glm.hpp>
#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace lab {

struct TreePart {
    std::shared_ptr<se::VertexArray>     mesh;
    std::shared_ptr<se::TextureMaterial> look;
};

struct TreeModel {
    std::vector<TreePart> parts;
    glm::vec3             center{0.0f};
    float                 radius    = 0.0f;  // of the sphere round `center` that holds every vertex
    float                 foot      = 0.0f;  // the lowest vertex
    size_t                triangles = 0;

    // False, and `why`: it cannot be read.
    bool Load(const std::string& file, std::string& why);
};

}  // namespace lab
