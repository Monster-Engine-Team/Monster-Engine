#include "OffScreen.h"

#include <glad/glad.h>

namespace sample {

Picture DrawOffScreen(se::SceneRenderer& renderer, const Camera& camera, int width, int height, int frames, const std::function<void()>& submit) {
    Picture picture{width, height, std::vector<glm::vec3>(static_cast<size_t>(width) * height)};
    for (int i = 0; i < frames; ++i) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, width, height);
        renderer.BeginFrame();
        renderer.BeginScene(camera, camera.getProjectionMatrix(static_cast<float>(width) / static_cast<float>(height)));
        submit();
        renderer.EndScene();
        if (i + 1 == frames) {
            // The renderer's own HDR target is still bound, the post passes not yet run.
            std::vector<glm::vec4> rows(picture.pixels.size());
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_FLOAT, rows.data());
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) picture.pixels[static_cast<size_t>(y) * width + x] = glm::vec3(rows[static_cast<size_t>(height - 1 - y) * width + x]);
        }
        renderer.FinishFrame();
    }
    return picture;
}

}  // namespace sample
