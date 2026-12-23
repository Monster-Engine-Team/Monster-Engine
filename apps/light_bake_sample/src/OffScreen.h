#pragma once
#include <functional>
#include <vector>

#include <glm.hpp>

#include "engine/Camera.h"
#include "engine/renderer/SceneRenderer.h"

namespace sample {

// What the renderer draws, before exposure and tone mapping. Rows from the top.
struct Picture {
    int                    width = 0, height = 0;
    std::vector<glm::vec3> pixels;
    const glm::vec3&       At(int x, int y) const { return pixels[static_cast<size_t>(y) * width + x]; }
};

// Draws `frames` pictures, none of them shown, and gives the last one. `submit` hands the renderer its meshes.
Picture DrawOffScreen(se::SceneRenderer& renderer, const Camera& camera, int width, int height, int frames, const std::function<void()>& submit);

}  // namespace sample
