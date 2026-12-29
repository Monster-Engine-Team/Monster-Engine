#pragma once

#include <cstdint>
#include <memory>

#include "engine/Shader.h"
#include "engine/renderer/LocalExposure.h"
#include "engine/renderer/PostProcessPass.h"
#include "engine/renderer/ToeShoulderCurve.h"

namespace se {

enum class TonemapOperator {
    ACES = 0,
    Reinhard,
    Uncharted2,
    Neutral,
    AgX,
    Uchimura,    // Gran Turismo Sport's curve: straight through the mid tones
    PbrNeutral,  // Khronos PBR Neutral: hue kept, only the highlights compressed (made for products on a grey ground: it takes 0.04 off the shade)
    Film,        // the Academy's rendering with Unreal's stock: a photograph's
    AcesPublic,    // the Academy's film look in Stephen Hill's published fit (include/display_curves.glsl, as the three below)
    ToeShoulder,   // Hable 2017: a toe, a straight line and a shoulder, each with its control
    GranTurismo7,  // Polyphony Digital, SIGGRAPH 2025: hue mostly kept
    Retina         // a photoreceptor's response, hue held in OKLab
};

class TonemappingPass : public PostProcessPass {
public:
    TonemappingPass() = default;
    ~TonemappingPass() override = default;

    void Init(uint32_t width, uint32_t height) override;
    void Shutdown() override;
    void Resize(uint32_t width, uint32_t height) override;
    void Execute(GLuint inputTexture, GLuint outputFBO) override;
    void RenderUI() override;
    const char* GetName() const override { return "Tonemapping"; }

    float GetExposure() const { return exposure_; }
    void SetExposure(float e) { exposure_ = e; }
    // A picture that is not light (a debug view in colours): shown at this exposure, the eye left
    // adapted to what it saw before. 0: as always.
    void SetFixedExposure(float exposure) { fixedExposure_ = exposure; }
    float GetGamma() const { return gamma_; }
    void SetGamma(float g) { gamma_ = g; }
    // On: the picture leaves in sRGB's own encoding, what the screen decodes (the gamma above is
    // then unused). Off: a plain power with the gamma, the older look.
    bool IsOutputSrgb() const { return outputSrgb_; }
    void SetOutputSrgb(bool on) { outputSrgb_ = on; }
    TonemapOperator GetOperator() const { return tonemapOp_; }
    void SetOperator(TonemapOperator op) { tonemapOp_ = op; }
    // The controls of the operator ToeShoulder.
    ToeShoulderCurve& FilmShape() { return filmShape_; }

    // Exposure that follows the picture, as an eye does: the scene's mean luminance (eased over
    // time: faster going into the light than into the dark) is brought to `key`, the exposure
    // kept between `minExposure` and `maxExposure`. Off by default: the exposure set is the one.
    void SetAutoExposure(bool on, float key = 0.18f, float minExposure = 0.5f, float maxExposure = 3.0f) {
        autoExposure_ = on;
        key_          = key;
        minExposure_  = minExposure;
        maxExposure_  = maxExposure;
    }
    bool IsAutoExposure() const { return autoExposure_; }
    // What the picture's surfaces are made of, for this frame: the exposure then follows the light on them, not
    // how dark they are (a wood in the sun is not opened up as if it stood in the shade). surface 0: not known.
    struct Surfaces {
        GLuint depth = 0, albedo = 0, surface = 0;  // GBufferPass's
    };
    void SetSurfaces(const Surfaces& surfaces) { surfaces_ = surfaces; }
    // The next frame's exposure adapted at once to the picture, not eased towards it (a cut, a
    // level just shown: no seconds of the eye coming round from where it was before).
    void SnapAdaptation() { snapNext_ = true; }
    // Local exposure (bilateral, as Unreal's): the light of each part of the view (edges kept)
    // brought closer to middle grey, its distance in stops scaled by highlights (over middle grey)
    // and shadows (under it), the detail on it kept. 1 1: off. Needs the auto exposure.
    void SetLocalExposure(float highlights, float shadows) { localContrast_ = glm::vec2(highlights, shadows); }
    glm::vec2 GetLocalExposure() const { return localContrast_; }
    // The exposure this pass will give the picture, for a pass before it that must judge
    // brightness as it will be shown (the lens flares' threshold): the set exposure, and with the
    // auto exposure the adapted luminance (last frame's, a 1 x 1 texture) and its key and range.
    struct Applied {
        float  scale   = 1.0f;
        GLuint adapted = 0;  // 0: no auto exposure
        float  key = 0.18f, minExposure = 0.5f, maxExposure = 3.0f;
    };
    Applied GetApplied() const {
        const bool adapts = autoExposure_ && fixedExposure_ <= 0.0f;
        return {fixedExposure_ > 0.0f ? fixedExposure_ : exposure_, adapts ? adaptTex_[adaptNow_] : 0u, key_, minExposure_, maxExposure_};
    }

private:
    void RenderQuad();
    void Adapt(GLuint inputTexture);

    std::shared_ptr<Shader> tonemapShader_;
    std::shared_ptr<Shader> luminanceShader_, adaptShader_;

    float exposure_ = 0.898f;
    float fixedExposure_ = 0.0f;  // SetFixedExposure
    float gamma_ = 1.161f;
    bool  outputSrgb_ = false;
    TonemapOperator tonemapOp_ = TonemapOperator::ACES;
    ToeShoulderCurve filmShape_;
    LocalExposure regions_;  // SE_LOCAL_EXPOSURE=1

    bool  autoExposure_ = false;
    float key_ = 0.18f, minExposure_ = 0.5f, maxExposure_ = 3.0f;
    glm::vec2 localContrast_{1.0f, 1.0f};
    Surfaces  surfaces_;
    std::shared_ptr<Shader> gridShader_;
    GLuint gridFBO_ = 0, gridTex_ = 0;
    // The scene's log luminance and the light's at 64 x 64 with mips, and the adapted luminance (two 1 x 1
    // textures, one read while the other is written).
    GLuint luminanceFBO_ = 0, luminanceTex_ = 0;
    GLuint adaptFBO_[2] = {0, 0}, adaptTex_[2] = {0, 0};
    int    adaptNow_ = 0;
    uint64_t lastFrame_ = 0;  // of the game, when the eye last adapted; 0: never
    bool   snapNext_ = false;

    GLuint quadVAO_ = 0;
    GLuint quadVBO_ = 0;
};

}  // namespace se
