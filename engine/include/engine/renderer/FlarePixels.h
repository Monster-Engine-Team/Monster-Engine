#pragma once
// Which pixels of a small picture are bright enough to leave a lens flare, found by the GPU (lens_flare_pick.comp), and the
// draws made from them: a quad for each such pixel, and the ghosts only when there is one.
#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {

class ComputeShader;

class FlarePixels {
   public:
    // How bright is bright: the light as it will be shown (BloomPass::SetFlareExposure).
    struct Judge {
        float     threshold = 1.0f, exposure = 1.0f;
        uint32_t  adapted = 0;  // 0: no auto exposure
        glm::vec3 keyRange{0.18f, 0.5f, 3.0f};
    };

    static bool Wanted();  // SE_FLARE_PICK, read once
    ~FlarePixels();

    bool Pick(uint32_t picture, glm::ivec2 size, const Judge& judge);  // false: nothing was made
    void DrawShapes() const;  // six vertices a pixel; the pixels are on storage buffer 1
    void DrawGhost() const;   // a strip of four

   private:
    void Make(glm::ivec2 size);

    std::shared_ptr<ComputeShader> shader_;
    uint32_t   draws_ = 0, picked_ = 0;
    glm::ivec2 size_{0};
};

}  // namespace se
