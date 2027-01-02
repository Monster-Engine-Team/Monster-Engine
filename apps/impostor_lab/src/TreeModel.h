#pragma once
// A plant read from a glTF file, for the scene and for the atlas alike. Leaves whose colour has no alpha take it from the picture
// beside it ("..._alpha_..." for "..._diff_...").
#include <string>

#include "engine/impostor/Plant.h"

namespace lab {

using namespace se::impostor;

struct TreeModel : Plant {
    float foot = 0.0f;  // the lowest vertex

    // False, and `why`: it cannot be read.
    bool Load(const std::string& file, std::string& why);
};

}  // namespace lab
