#pragma once

#include "engine/renderer/PostProcessPass.h"
#include "engine/Shader.h"

#include <memory>
#include <vector>

namespace se {

class BloomPass : public PostProcessPass {
public:
    BloomPass() = default;
    ~BloomPass() override = default;

    void Init(uint32_t width, uint32_t height) override;
    void Shutdown() override;
    void Resize(uint32_t width, uint32_t height) override;
    void Execute(GLuint inputTexture, GLuint outputFBO) override;
    void RenderUI() override;
    const char* GetName() const override { return "Bloom"; }

    float GetThreshold() const { return threshold_; }
    void SetThreshold(float t) { threshold_ = t; }
    float GetIntensity() const { return intensity_; }
    void SetIntensity(float i) { intensity_ = i; }
    // Scattered bloom, as Unreal's default (threshold -1, six gaussians): no threshold, the whole
    // picture spread by six gaussians from about 1 % to 2.5 times the screen's width, their
    // weights Unreal's tints times intensity / 6 (0.675: 9 % of the light scattered in all).
    // Off: the thresholded bloom above.
    void SetScatter(bool on, float intensity = 0.675f) { scatter_ = on, scatterIntensity_ = intensity; }
    bool IsScatter() const { return scatter_; }
    // The scattered bloom's weight for each of `levels` levels (the first at half resolution) at
    // this width.
    static std::vector<float> ScatterWeights(uint32_t width, int levels, float intensity);

private:
    void CreateMipChain();
    void DestroyMipChain();
    void RenderQuad();

    struct BloomMip {
        GLuint fbo = 0;
        GLuint texture = 0;
        uint32_t width = 0;
        uint32_t height = 0;
    };

    std::shared_ptr<Shader> thresholdShader_;
    std::shared_ptr<Shader> downsampleShader_;
    std::shared_ptr<Shader> upsampleShader_;
    std::shared_ptr<Shader> compositeShader_;

    std::vector<BloomMip> mipChain_;
    std::vector<BloomMip> upChain_;  // the scattered bloom's sums, one per level but the last
    std::shared_ptr<Shader> upsampleAddShader_;
    // Levels made; the thresholded bloom uses the first kClassicLevels.
    static constexpr int MIP_COUNT = 10, kClassicLevels = 6;
    bool  scatter_ = false;
    float scatterIntensity_ = 0.675f;

    float threshold_ = 1.612f;
    float softKnee_ = 0.084f;
    float intensity_ = 0.088f;
    float filterRadius_ = 0.001f;

    GLuint quadVAO_ = 0;
    GLuint quadVBO_ = 0;
};

}  // namespace se
