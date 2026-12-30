#pragma once

#include "engine/renderer/FlarePixels.h"
#include "engine/renderer/PostProcessPass.h"
#include "engine/Shader.h"

#include <array>
#include <memory>
#include <vector>

#include <glm.hpp>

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

    // Lens flares, Unreal's way (PostProcessLensFlares): every pixel of the quarter-resolution
    // picture whose red + green + blue reaches the threshold spreads its light over a quad of the
    // aperture's shape, `size` % of the width across; that picture is then laid over the bloom
    // eight times, each tinted and scaled about the screen's middle (negative: turned through it),
    // faded towards the edges. What covers a light covers its flares with it, edge by edge. Their
    // strength is intensity times the bloom's (Unreal's defaults: 1, 8, 3 %; its flares are off
    // unless a project turns them on).
    struct Flares {
        bool  on        = false;
        float intensity = 1.0f;
        float threshold = 8.0f;
        float size      = 3.0f;  // % of the quarter picture's width
        glm::vec3 tint{1.0f};
        // Each ghost's colour; alpha sets its scale, (a * 7 - 3.5) * 2 (Unreal's LensFlareTints).
        std::array<glm::vec4, 8> tints{{{1.0f, 0.8f, 0.4f, 0.6f}, {1.0f, 1.0f, 0.6f, 0.53f}, {0.8f, 0.8f, 1.0f, 0.46f},
                                        {0.5f, 1.0f, 0.4f, 0.39f}, {0.5f, 0.8f, 1.0f, 0.31f}, {0.9f, 1.0f, 0.8f, 0.27f},
                                        {1.0f, 0.8f, 0.4f, 0.22f}, {0.9f, 0.7f, 0.7f, 0.15f}}};
    };
    Flares& GetFlares() { return flares_; }
    // The aperture's shape: an opening of `blades` straight blades (0: round), drawn here.
    void SetFlareAperture(int blades);
    int  GetFlareAperture() const { return flareBlades_; }
    // A picture of the shape instead (0: the aperture's again). Not owned.
    void SetFlareTexture(GLuint texture) { flareTexture_ = texture; }
    // The exposure the passes after this one give the picture (the pipeline sets it each frame):
    // the threshold is judged on the picture as it will be shown, as Unreal's is on its
    // pre-exposed scene colour. `adapted`: the auto exposure's adapted luminance (0: none).
    void SetFlareExposure(float scale, GLuint adapted, float key, float minExposure, float maxExposure) {
        flareExposure_ = scale, flareAdapted_ = adapted, flareKey_ = glm::vec3(key, minExposure, maxExposure);
    }

private:
    void CreateMipChain();
    void DestroyMipChain();
    void RenderQuad();
    bool DrawFlareShapes(GLuint source, uint32_t sourceW, uint32_t sourceH);
    void DrawFlareGhosts(GLuint targetFbo, uint32_t targetW, uint32_t targetH, float bloomIntensity);
    void DestroyFlareTarget();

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

    Flares                  flares_;
    std::shared_ptr<Shader> flareBlurShader_, flareShader_;
    GLuint                  flareFbo_ = 0, flareTarget_ = 0, flareEmptyVao_ = 0;
    uint32_t                flareW_ = 0, flareH_ = 0;
    GLuint                  apertureTexture_ = 0, flareTexture_ = 0;
    int                     flareBlades_ = -1;
    float                   flareExposure_ = 1.0f;
    GLuint                  flareAdapted_  = 0;
    glm::vec3               flareKey_{0.18f, 0.5f, 3.0f};
    FlarePixels             flarePixels_;
    bool                    flaresPicked_ = false;  // this frame's shapes and ghosts are drawn by its draws
};

}  // namespace se
