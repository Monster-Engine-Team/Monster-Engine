#pragma once

#include <memory>
#include <vector>
#include <glad/glad.h>
#include <glm.hpp>

#include "engine/renderer/LensFlare.h"
#include "engine/renderer/PostProcessPass.h"
#include "engine/renderer/TonemappingPass.h"
#include "engine/Shader.h"

namespace se {

class BloomPass;
class GpuMarks;
class PictureMeter;

class PostProcessPipeline {
public:
    // Where Execute marks each pass's GPU time, by its name (SceneRenderer::GiMarks), or none.
    GpuMarks* Marks = nullptr;
    PostProcessPipeline() = default;
    ~PostProcessPipeline();

    void Init(uint32_t width, uint32_t height);
    void Shutdown();
    void Resize(uint32_t width, uint32_t height);

    void Execute(GLuint sceneTexture, GLuint sceneDepth, GLuint targetFBO = 0, 
                 uint32_t targetWidth = 0, uint32_t targetHeight = 0);
    // A picture of plain colours, not of light: only taken to the screen (exposure 1, colours kept),
    // smoothed and blurred under a menu as those two passes are set. Every other pass is left out.
    void ExecutePlain(GLuint sceneTexture, GLuint targetFBO, uint32_t targetWidth, uint32_t targetHeight);

    GLuint GetOutputTexture() const { return pingPongTextures_[currentOutput_]; }

    template <typename T, typename... Args>
    T* AddPass(Args&&... args) {
        auto pass = std::make_unique<T>(std::forward<Args>(args)...);
        T* ptr = pass.get();
        if (initialized_) {
            pass->Init(width_, height_);
        }
        passes_.push_back(std::move(pass));
        return ptr;
    }

    template <typename T>
    T* GetPass() {
        for (auto& pass : passes_) {
            if (T* typed = dynamic_cast<T*>(pass.get())) {
                return typed;
            }
        }
        return nullptr;
    }

    void RenderUI();

    bool IsInitialized() const { return initialized_; }
    size_t GetPassCount() const { return passes_.size(); }

    void SetFlareSun(const LensFlare::Sun& sun) { flareSun_ = sun; }  // for SE_LENS_FLARE, each frame

private:
    // SE_LENS_FLARE: LensFlare's ghosts in place of the bloom's own, by the same settings (a picture for the iris: round).
    void ExecuteBloomWithLens(BloomPass& bloom, GLuint picture, GLuint target, glm::ivec2 targetSize);
    void MeasureLight(PictureMeter& meter, GLuint light);
    void CreateFramebuffers();
    void DestroyFramebuffers();
    void InitFullscreenQuad();

    std::vector<std::unique_ptr<PostProcessPass>> passes_;
    std::shared_ptr<LensFlare> lensFlare_;
    TonemappingPass::Applied   flareExposure_;
    LensFlare::Sun             flareSun_;
    
    GLuint pingPongFBOs_[2] = {0, 0};
    GLuint pingPongTextures_[2] = {0, 0};
    int currentOutput_ = 0;

    GLuint quadVAO_ = 0;
    GLuint quadVBO_ = 0;

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool initialized_ = false;
};

}  // namespace se
