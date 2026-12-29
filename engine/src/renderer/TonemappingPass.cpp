#include "engine/renderer/TonemappingPass.h"

#include <imgui.h>

#include <cmath>
#include <cstdlib>

#include "engine/Log.h"
#include "engine/core/Time.h"
#include "engine/renderer/StageDump.h"

namespace se {

namespace {
// (SE_METER_LIGHT=0: the exposure follows how bright the picture is, whatever its surfaces are.)
bool MetersLight() {
    static const bool on = [] {
        const char* v = std::getenv("SE_METER_LIGHT");
        return !(v && v[0] == '0');
    }();
    return on;
}
constexpr GLenum kSurfaceUnit = GL_TEXTURE0 + 46;  // (model.frag's)
constexpr int kLuminanceSize = 64, kLuminanceLastMip = 6;
// The local exposure's grid: 16 x 16 cells over the screen, 32 steps of brightness over 24 stops
// round the adapted luminance (0.75 stop a step), and the blurred luminance's share of the base
// (Unreal's defaults: 32 steps, a 0.6 share).
constexpr int   kGridCells = 16, kGridBins = 32;
constexpr float kGridRange = 24.0f, kBlurredShare = 0.6f;
}

void TonemappingPass::Init(uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;

    SE_LOG_INFO("[TonemappingPass] Initializing");

    tonemapShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/tonemap.frag"
    );

    float quadVertices[] = {
        -1.0f,  1.0f,  0.0f, 1.0f,
        -1.0f, -1.0f,  0.0f, 0.0f,
         1.0f, -1.0f,  1.0f, 0.0f,
        -1.0f,  1.0f,  0.0f, 1.0f,
         1.0f, -1.0f,  1.0f, 0.0f,
         1.0f,  1.0f,  1.0f, 1.0f
    };

    glGenVertexArrays(1, &quadVAO_);
    glGenBuffers(1, &quadVBO_);
    glBindVertexArray(quadVAO_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVBO_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
    glBindVertexArray(0);

    // Auto exposure: the scene's log luminance, small, with mips; and what the eye is adapted to.
    luminanceShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/luminance.frag");
    adaptShader_     = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/adapt_luminance.frag");
    glGenTextures(1, &luminanceTex_);
    glBindTexture(GL_TEXTURE_2D, luminanceTex_);
    glTexStorage2D(GL_TEXTURE_2D, kLuminanceLastMip + 1, GL_RGBA16F, kLuminanceSize, kLuminanceSize);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &luminanceFBO_);
    glBindFramebuffer(GL_FRAMEBUFFER, luminanceFBO_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, luminanceTex_, 0);
    const float start[4] = {0.18f, 0.18f, 0.18f, 1.0f};
    for (int i = 0; i < 2; ++i) {
        glGenTextures(1, &adaptTex_[i]);
        glBindTexture(GL_TEXTURE_2D, adaptTex_[i]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_R16F, 1, 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &adaptFBO_[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, adaptFBO_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, adaptTex_[i], 0);
        glClearBufferfv(GL_COLOR, 0, start);
    }
    gridShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/local_exposure_grid.frag");
    glGenTextures(1, &gridTex_);
    glBindTexture(GL_TEXTURE_2D, gridTex_);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RG16F, kGridCells * kGridBins, kGridCells);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &gridFBO_);
    glBindFramebuffer(GL_FRAMEBUFFER, gridFBO_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gridTex_, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
}

// Measures the picture and eases the adapted luminance towards it (the viewport is put back).
void TonemappingPass::Adapt(GLuint inputTexture) {
    if (!luminanceShader_ || !adaptShader_ || luminanceFBO_ == 0) return;
    // By the game's frames, not the clock: a test with frames of a fixed length then gives the same
    // picture.
    const uint64_t frame = Time::FrameCount();
    const float    dt =
        lastFrame_ == 0
               ? 1.0f / 60.0f
               : std::fmin(static_cast<float>(frame - lastFrame_) * Time::UnscaledDeltaTime(), 0.25f);
    lastFrame_ = frame;
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    glDisable(GL_DEPTH_TEST);

    glBindFramebuffer(GL_FRAMEBUFFER, luminanceFBO_);
    glViewport(0, 0, kLuminanceSize, kLuminanceSize);
    luminanceShader_->bind();
    luminanceShader_->setInt("uTexture", 0);
    luminanceShader_->setVec2("uCell", glm::vec2(1.0f / kLuminanceSize));
    const bool known = MetersLight() && surfaces_.depth && surfaces_.albedo && surfaces_.surface;
    luminanceShader_->setInt("uKnowsSurfaces", known ? 1 : 0);
    if (known) {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, surfaces_.depth);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, surfaces_.albedo);
        glActiveTexture(kSurfaceUnit);
        glBindTexture(GL_TEXTURE_2D, surfaces_.surface);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTexture);
    RenderQuad();
    glBindTexture(GL_TEXTURE_2D, luminanceTex_);
    glGenerateMipmap(GL_TEXTURE_2D);
    if (StageDump::Active()) StageDump::Write("meter", luminanceTex_, GL_TEXTURE_2D, 0, 4);

    const int to = 1 - adaptNow_;
    glBindFramebuffer(GL_FRAMEBUFFER, adaptFBO_[to]);
    glViewport(0, 0, 1, 1);
    adaptShader_->bind();
    adaptShader_->setInt("uLogLuminance", 0);
    adaptShader_->setInt("uPrevious", 1);
    adaptShader_->setInt("uSpares", known ? 1 : 0);
    adaptShader_->setFloat("uLastMip", static_cast<float>(kLuminanceLastMip));
    adaptShader_->setFloat("uBlend", snapNext_ ? 1.0f : 1.0f - std::exp(-dt * 2.5f));      // into the light: about half a second
    adaptShader_->setFloat("uBlendDown", snapNext_ ? 1.0f : 1.0f - std::exp(-dt * 1.0f));  // into the dark: slower
    snapNext_ = false;
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, adaptTex_[adaptNow_]);
    RenderQuad();
    adaptNow_ = to;

    if (localContrast_ != glm::vec2(1.0f) && gridShader_ && gridFBO_) {
        glBindFramebuffer(GL_FRAMEBUFFER, gridFBO_);
        glViewport(0, 0, kGridCells * kGridBins, kGridCells);
        gridShader_->bind();
        gridShader_->setInt("uLogLuminance", 0);
        gridShader_->setInt("uAdapted", 1);
        gridShader_->setInt("uCells", kGridCells);
        gridShader_->setInt("uBins", kGridBins);
        gridShader_->setFloat("uRange", kGridRange);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, luminanceTex_);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, adaptTex_[adaptNow_]);
        RenderQuad();
    }
    glActiveTexture(GL_TEXTURE0);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
}

void TonemappingPass::Shutdown() {
    if (quadVAO_) {
        glDeleteVertexArrays(1, &quadVAO_);
        quadVAO_ = 0;
    }
    if (quadVBO_) {
        glDeleteBuffers(1, &quadVBO_);
        quadVBO_ = 0;
    }
    tonemapShader_.reset();
    luminanceShader_.reset();
    adaptShader_.reset();
    gridShader_.reset();
    if (gridFBO_) glDeleteFramebuffers(1, &gridFBO_);
    if (gridTex_) glDeleteTextures(1, &gridTex_);
    gridFBO_ = gridTex_ = 0;
    if (luminanceFBO_) glDeleteFramebuffers(1, &luminanceFBO_);
    if (luminanceTex_) glDeleteTextures(1, &luminanceTex_);
    glDeleteFramebuffers(2, adaptFBO_);
    glDeleteTextures(2, adaptTex_);
    luminanceFBO_ = luminanceTex_ = 0;
    adaptFBO_[0] = adaptFBO_[1] = adaptTex_[0] = adaptTex_[1] = 0;
}

void TonemappingPass::Resize(uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;
}

void TonemappingPass::Execute(GLuint inputTexture, GLuint outputFBO) {
    const bool adapts = autoExposure_ && fixedExposure_ <= 0.0f;
    // (By regions, the older way of local exposure is left at no change.)
    const glm::vec2 amounts   = autoExposure_ ? localContrast_ : glm::vec2(1.0f);
    const bool      byRegions = LocalExposure::Wanted() && amounts != glm::vec2(1.0f);
    const glm::vec2 kept      = localContrast_;
    if (byRegions) localContrast_ = glm::vec2(1.0f);
    if (adapts) Adapt(inputTexture);
    if (byRegions) {
        GLint view[4];
        glGetIntegerv(GL_VIEWPORT, view);
        regions_.Execute(inputTexture, width_, height_);
        glViewport(view[0], view[1], view[2], view[3]);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
    // NOTE: Viewport is NOT set here - caller is responsible for setting correct viewport
    // This allows external framebuffers with different sizes to work correctly
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_DEPTH_TEST);

    tonemapShader_->bind();
    tonemapShader_->setInt("uHDRTexture", 0);
    tonemapShader_->setFloat("uExposure", fixedExposure_ > 0.0f ? fixedExposure_ : exposure_);
    tonemapShader_->setFloat("uGamma", gamma_);
    tonemapShader_->setInt("uOutputCurve", outputSrgb_ ? 1 : 0);
    tonemapShader_->setInt("uTonemapOperator", static_cast<int>(tonemapOp_));
    if (tonemapOp_ == TonemapOperator::ToeShoulder) {
        const ToeShoulderCurve::Solved curve = filmShape_.Solve();
        tonemapShader_->setVec4("uCurveToe", curve.toe);
        tonemapShader_->setVec4("uCurveShoulder", curve.shoulder);
        tonemapShader_->setVec4("uCurveEnds", curve.ends);
    }
    tonemapShader_->setInt("uAdaptedLuminance", 1);
    tonemapShader_->setFloat("uAutoExposure", adapts ? 1.0f : 0.0f);
    tonemapShader_->setFloat("uKey", key_);
    tonemapShader_->setFloat("uMinExposure", minExposure_);
    tonemapShader_->setFloat("uMaxExposure", maxExposure_);
    tonemapShader_->setVec2("uLocalContrast", byRegions ? glm::vec2(1.0f) : amounts);
    localContrast_ = kept;
    tonemapShader_->setVec2("uRegionAmounts", amounts);
    regions_.Bind(*tonemapShader_, 4, byRegions);
    tonemapShader_->setInt("uLogLuminance", 2);
    tonemapShader_->setInt("uLumGrid", 3);
    tonemapShader_->setInt("uGridCells", kGridCells);
    tonemapShader_->setInt("uGridBins", kGridBins);
    tonemapShader_->setFloat("uGridRange", kGridRange);
    tonemapShader_->setFloat("uBlurredShare", kBlurredShare);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, gridTex_);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, luminanceTex_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, adaptTex_[adaptNow_]);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTexture);

    RenderQuad();

    glEnable(GL_DEPTH_TEST);
}

void TonemappingPass::RenderUI() {
    ImGui::SliderFloat("Exposure##tonemap", &exposure_, 0.1f, 5.0f);
    ImGui::SliderFloat("Gamma", &gamma_, 1.0f, 3.0f);
    ImGui::SliderFloat2("Local exposure (highlights, shadows)##tonemap", &localContrast_.x, 0.2f, 1.0f);
    ImGui::Checkbox("sRGB output", &outputSrgb_);

    const char* operators[] = { "ACES", "Reinhard", "Uncharted2", "Neutral", "AgX", "Uchimura (GT)", "PBR Neutral",
                                "Film", "ACES (Hill)", "Toe and shoulder", "Gran Turismo 7", "Retina" };
    int currentOp = static_cast<int>(tonemapOp_);
    if (ImGui::Combo("Operator", &currentOp, operators, IM_ARRAYSIZE(operators))) {
        tonemapOp_ = static_cast<TonemapOperator>(currentOp);
    }
    if (tonemapOp_ == TonemapOperator::ToeShoulder) {
        ImGui::SliderFloat("Toe strength##tonemap", &filmShape_.toeStrength, 0.0f, 0.98f);
        ImGui::SliderFloat("Toe length##tonemap", &filmShape_.toeLength, 0.02f, 1.0f);
        ImGui::SliderFloat("Shoulder strength (stops)##tonemap", &filmShape_.shoulderStrength, 0.0f, 8.0f);
        ImGui::SliderFloat("Shoulder length##tonemap", &filmShape_.shoulderLength, 0.02f, 0.98f);
        ImGui::SliderFloat("Shoulder angle##tonemap", &filmShape_.shoulderAngle, 0.01f, 1.0f);
    }
}

void TonemappingPass::RenderQuad() {
    glBindVertexArray(quadVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

}  // namespace se
