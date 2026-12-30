#pragma once
// Temporal anti-aliasing for a picture drawn smaller than it is shown (SceneRenderer::SetRenderScale):
// temporal_upscale.comp puts the shown size together from the drawn pixels of several frames, each frame's
// at other places (Jitter). In place of TemporalResolve, which is for a picture drawn at its own size.
#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {
class ComputeShader;

class TemporalUpscale {
   public:
    struct Frame {
        glm::ivec2 Drawn{0}, Shown{0};
        uint32_t   Colour = 0, Depth = 0, Moved = 0;  // of the drawn size: rgba16f and pre-exposed; GBufferPass's
        glm::mat4  ViewProj{1.0f};                    // without the jitter
        glm::vec2  Jitter{0.0f};
        float      PreExposure = 1.0f;
        int        Levels      = 1;  // room for smaller copies of the picture (PictureHistory)
    };
    TemporalUpscale() = default;
    ~TemporalUpscale();
    TemporalUpscale(const TemporalUpscale&)            = delete;
    TemporalUpscale& operator=(const TemporalUpscale&) = delete;

    // Where frame `index`'s pixels stand, from their middles, in drawn pixels: each shown pixel has 8 places in turn.
    static glm::vec2 Jitter(uint32_t index, float scale);
    bool             Execute(const Frame& in);  // false: nothing was made
    uint32_t         GetTexture() const { return picture_[cur_]; }
    void             Reset() { valid_ = false; }

   private:
    bool MakeShader();
    void MakeTextures(const glm::ivec2& size, int levels);
    void Release();

    std::shared_ptr<ComputeShader> shader_;
    uint32_t   picture_[2] = {0, 0}, gathered_[2] = {0, 0};
    glm::ivec2 size_{0};
    int        cur_ = 0, levels_ = 0;
    bool       valid_ = false, failed_ = false;
    float      wasPreExposure_ = 1.0f;
    glm::mat4  wasViewProj_{1.0f};
};

}  // namespace se
