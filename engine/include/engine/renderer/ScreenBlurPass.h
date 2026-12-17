#pragma once
// ScreenBlurPass - the whole picture blurred, for a menu over the game (a weapon wheel, a pause
// screen). Off by default; while off it costs nothing. Works at a quarter of the size: down, one
// Gaussian each way, up.

#include <memory>

#include "engine/renderer/PostProcessPass.h"

namespace se {

class Shader;

class ScreenBlurPass : public PostProcessPass {
   public:
    ScreenBlurPass() { enabled_ = false; }
    ~ScreenBlurPass() override = default;

    void        Init(uint32_t width, uint32_t height) override;
    void        Shutdown() override;
    void        Resize(uint32_t width, uint32_t height) override;
    void        Execute(GLuint inputTexture, GLuint outputFBO) override;
    void        RenderUI() override;
    const char* GetName() const override { return "Screen blur"; }

    // The Gaussian's deviation as a fraction of the picture's width (1/120: 16 px at 1920).
    void  SetSigma(float fractionOfWidth) { sigma_ = fractionOfWidth; }
    float Sigma() const { return sigma_; }

   private:
    void CreateTargets();
    void DestroyTargets();
    void DrawQuad();

    std::shared_ptr<Shader> shader_;
    GLuint                  quadVAO_ = 0, quadVBO_ = 0;
    GLuint                  fbo_[2] = {0, 0}, tex_[2] = {0, 0};
    uint32_t                smallW_ = 0, smallH_ = 0;
    float                   sigma_ = 1.0f / 120.0f;
};

}  // namespace se
