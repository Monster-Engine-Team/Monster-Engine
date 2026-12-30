#include "engine/renderer/BloomPass.h"
#include "engine/Log.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace se {

void BloomPass::Init(uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;

    SE_LOG_INFO("[BloomPass] Initializing {}x{}", width, height);

    thresholdShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/bloom_threshold.frag"
    );
    downsampleShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/bloom_downsample.frag"
    );
    upsampleShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/bloom_upsample.frag"
    );
    upsampleAddShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/bloom_upsample_add.frag"
    );
    compositeShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/bloom_composite.frag"
    );

    CreateMipChain();
    flareBlurShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/lens_flare_blur.vert", "assets/shaders/postprocess/lens_flare_blur.frag");
    flareShader_     = Shader::CreateFromFiles("assets/shaders/postprocess/lens_flare.vert", "assets/shaders/postprocess/lens_flare.frag");
    glGenVertexArrays(1, &flareEmptyVao_);
    SetFlareAperture(0);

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

    SE_LOG_INFO("[BloomPass] Created {} mip levels", MIP_COUNT);
}

void BloomPass::Shutdown() {
    DestroyMipChain();

    if (quadVAO_) {
        glDeleteVertexArrays(1, &quadVAO_);
        quadVAO_ = 0;
    }
    if (quadVBO_) {
        glDeleteBuffers(1, &quadVBO_);
        quadVBO_ = 0;
    }

    DestroyFlareTarget();
    if (flareEmptyVao_) glDeleteVertexArrays(1, &flareEmptyVao_), flareEmptyVao_ = 0;
    if (apertureTexture_) glDeleteTextures(1, &apertureTexture_), apertureTexture_ = 0;
    flareBlades_ = -1;
    flareBlurShader_.reset();
    flareShader_.reset();
    thresholdShader_.reset();
    downsampleShader_.reset();
    upsampleShader_.reset();
    upsampleAddShader_.reset();
    compositeShader_.reset();
}

void BloomPass::Resize(uint32_t width, uint32_t height) {
    if (width == width_ && height == height_) return;

    width_ = width;
    height_ = height;

    DestroyMipChain();
    CreateMipChain();
}

// The weight of each level of the scattered bloom. Unreal's six gaussians (size in % of the
// screen's width, times its size scale 4, is the kernel's diameter; its gaussian is
// exp(-16.7 (x / radius)^2), a sigma of radius / 5.78) laid on the levels here: level j's blur,
// carried up through the 13-tap downsamples, the bilinear upsamples and the tents, has a sigma of
// about 1.37 * 2^j full-resolution pixels (its variance summed filter by filter). A gaussian
// between two levels is shared between them in stops.
std::vector<float> BloomPass::ScatterWeights(uint32_t width, int levels, float intensity) {
    struct Stage { float size, tint; };
    constexpr Stage kStages[] = {{0.3f, 0.3465f}, {1.0f, 0.138f}, {2.0f, 0.1176f},
                                 {10.0f, 0.066f}, {30.0f, 0.066f}, {64.0f, 0.061f}};
    std::vector<float> w(static_cast<size_t>(levels), 0.0f);
    for (const Stage& s : kStages) {
        const float radius = static_cast<float>(width) * s.size * 4.0f * 0.01f * 0.5f;
        const float level  = std::clamp(std::log2(radius / 5.78f / 1.37f), 0.0f, static_cast<float>(levels - 1));
        const int   lo     = std::min(static_cast<int>(level), levels - 1);
        const int   hi     = std::min(lo + 1, levels - 1);
        const float f      = level - static_cast<float>(lo);
        const float weight = s.tint * intensity / 6.0f;
        w[lo] += weight * (1.0f - f);
        w[hi] += weight * f;
    }
    return w;
}

void BloomPass::Execute(GLuint inputTexture, GLuint outputFBO) {
    if (mipChain_.empty()) return;
    const int levels = scatter_ && upChain_.size() + 1 >= mipChain_.size()
                           ? static_cast<int>(mipChain_.size())
                           : std::min(kClassicLevels, static_cast<int>(mipChain_.size()));

    glDisable(GL_DEPTH_TEST);

    // 1. Threshold + first downsample
    glBindFramebuffer(GL_FRAMEBUFFER, mipChain_[0].fbo);
    glViewport(0, 0, mipChain_[0].width, mipChain_[0].height);
    
    thresholdShader_->bind();
    thresholdShader_->setInt("uTexture", 0);
    thresholdShader_->setFloat("uThreshold", scatter_ ? -1.0f : threshold_);
    thresholdShader_->setFloat("uSoftKnee", softKnee_);
    
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTexture);
    RenderQuad();

    // 2. Downsample chain
    downsampleShader_->bind();
    downsampleShader_->setInt("uTexture", 0);
    
    for (int i = 1; i < levels; ++i) {
        glBindFramebuffer(GL_FRAMEBUFFER, mipChain_[i].fbo);
        glViewport(0, 0, mipChain_[i].width, mipChain_[i].height);
        
        downsampleShader_->setVec2("uTexelSize", glm::vec2(
            1.0f / mipChain_[i-1].width,
            1.0f / mipChain_[i-1].height
        ));
        
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, mipChain_[i-1].texture);
        RenderQuad();
    }

    GLuint bloomTexture = mipChain_[0].texture;
    // (The flares' shapes from the quarter-size picture now, before the upsamples add to it.)
    const bool flares = flares_.on && levels > 1 && DrawFlareShapes(mipChain_[1].texture, mipChain_[1].width, mipChain_[1].height);
    if (scatter_ && levels > 1) {
        // 3. Each level's weighted picture plus the blur carried up from the coarser ones.
        const std::vector<float> w = ScatterWeights(width_, levels, scatterIntensity_);
        upsampleAddShader_->bind();
        upsampleAddShader_->setInt("uTexture", 0);
        upsampleAddShader_->setInt("uLevel", 1);
        upsampleAddShader_->setFloat("uFilterRadius", filterRadius_);
        for (int i = levels - 2; i >= 0; --i) {
            glBindFramebuffer(GL_FRAMEBUFFER, upChain_[i].fbo);
            glViewport(0, 0, upChain_[i].width, upChain_[i].height);
            const bool top = i == levels - 2;
            upsampleAddShader_->setFloat("uCarry", top ? w[levels - 1] : 1.0f);
            upsampleAddShader_->setFloat("uWeight", w[i]);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, top ? mipChain_[levels - 1].texture : upChain_[i + 1].texture);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, mipChain_[i].texture);
            RenderQuad();
        }
        glActiveTexture(GL_TEXTURE0);
        bloomTexture = upChain_[0].texture;
        if (flares) DrawFlareGhosts(upChain_[0].fbo, upChain_[0].width, upChain_[0].height, scatterIntensity_);
    } else {
    // 3. Upsample chain with additive blend
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    
    upsampleShader_->bind();
    upsampleShader_->setInt("uTexture", 0);
    upsampleShader_->setFloat("uFilterRadius", filterRadius_);
    
    for (int i = levels - 2; i >= 0; --i) {
        glBindFramebuffer(GL_FRAMEBUFFER, mipChain_[i].fbo);
        glViewport(0, 0, mipChain_[i].width, mipChain_[i].height);
        
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, mipChain_[i+1].texture);
        RenderQuad();
    }
    
    glDisable(GL_BLEND);
    // (The composite below scales the bloom by its intensity, the flares with it.)
    if (flares) DrawFlareGhosts(mipChain_[0].fbo, mipChain_[0].width, mipChain_[0].height, 1.0f);
    }

    // 4. Composite bloom with original
    glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
    // IMPORTANT: Restore viewport to full resolution after mip chain operations
    // The mip chain changes viewport to progressively smaller sizes, so we must
    // restore it for the composite output. Pipeline will adjust for final output.
    glViewport(0, 0, width_, height_);
    glClear(GL_COLOR_BUFFER_BIT);
    
    compositeShader_->bind();
    compositeShader_->setInt("uSceneTexture", 0);
    compositeShader_->setInt("uBloomTexture", 1);
    compositeShader_->setFloat("uIntensity", scatter_ ? 1.0f : intensity_);
    
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTexture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, bloomTexture);
    RenderQuad();

    glEnable(GL_DEPTH_TEST);
}

void BloomPass::RenderUI() {
    ImGui::Checkbox("Scattered (no threshold, six gaussians)##bloom", &scatter_);
    ImGui::SliderFloat("Threshold", &threshold_, 0.0f, 5.0f);
    ImGui::SliderFloat("Soft Knee", &softKnee_, 0.0f, 1.0f);
    ImGui::SliderFloat("Intensity", &intensity_, 0.0f, 2.0f);
    ImGui::SliderFloat("Filter Radius", &filterRadius_, 0.001f, 0.02f);
}

void BloomPass::CreateMipChain() {
    mipChain_.resize(MIP_COUNT);

    uint32_t mipWidth = width_ / 2;
    uint32_t mipHeight = height_ / 2;

    for (int i = 0; i < MIP_COUNT; ++i) {
        mipChain_[i].width = std::max(mipWidth, 1u);
        mipChain_[i].height = std::max(mipHeight, 1u);

        glGenFramebuffers(1, &mipChain_[i].fbo);
        glGenTextures(1, &mipChain_[i].texture);

        glBindTexture(GL_TEXTURE_2D, mipChain_[i].texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R11F_G11F_B10F, mipChain_[i].width, mipChain_[i].height, 0, GL_RGB, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glBindFramebuffer(GL_FRAMEBUFFER, mipChain_[i].fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mipChain_[i].texture, 0);

        mipWidth /= 2;
        mipHeight /= 2;
    }

    upChain_.resize(MIP_COUNT - 1);
    for (int i = 0; i < MIP_COUNT - 1; ++i) {
        BloomMip& up = upChain_[i];
        up.width     = mipChain_[i].width;
        up.height    = mipChain_[i].height;
        glGenFramebuffers(1, &up.fbo);
        glGenTextures(1, &up.texture);
        glBindTexture(GL_TEXTURE_2D, up.texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R11F_G11F_B10F, up.width, up.height, 0, GL_RGB, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, up.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, up.texture, 0);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void BloomPass::DestroyMipChain() {
    for (auto& mip : mipChain_) {
        if (mip.fbo) glDeleteFramebuffers(1, &mip.fbo);
        if (mip.texture) glDeleteTextures(1, &mip.texture);
    }
    mipChain_.clear();
    for (auto& up : upChain_) {
        if (up.fbo) glDeleteFramebuffers(1, &up.fbo);
        if (up.texture) glDeleteTextures(1, &up.texture);
    }
    upChain_.clear();
}

void BloomPass::DestroyFlareTarget() {
    if (flareFbo_) glDeleteFramebuffers(1, &flareFbo_), flareFbo_ = 0;
    if (flareTarget_) glDeleteTextures(1, &flareTarget_), flareTarget_ = 0;
    flareW_ = flareH_ = 0;
}

void BloomPass::SetFlareAperture(int blades) {
    blades = blades < 3 ? 0 : std::min(blades, 16);
    if (blades == flareBlades_ && apertureTexture_) return;
    flareBlades_ = blades;
    // White inside the opening, its edge a pixel and a half soft.
    constexpr int kSide = 64;
    std::vector<uint8_t> px(static_cast<size_t>(kSide * kSide * 4));
    const float kPi = 3.14159265f, inner = 0.92f, soft = 3.0f / kSide;
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x) {
            const float u = (x + 0.5f) / kSide * 2.0f - 1.0f, v = (y + 0.5f) / kSide * 2.0f - 1.0f;
            float d = std::sqrt(u * u + v * v);
            if (blades) {  // (the farthest of the blades' edges: their normals, a flat edge at the top)
                d = 0.0f;
                for (int i = 0; i < blades; ++i) {
                    const float a = kPi * 0.5f + (static_cast<float>(i) + 0.5f) * 2.0f * kPi / static_cast<float>(blades);
                    d             = std::max(d, u * std::cos(a) + v * std::sin(a));
                }
            }
            const uint8_t c = static_cast<uint8_t>(std::clamp((inner - d) / soft + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
            uint8_t*      p = &px[static_cast<size_t>((y * kSide + x) * 4)];
            p[0] = p[1] = p[2] = c, p[3] = 255;
        }
    if (!apertureTexture_) glGenTextures(1, &apertureTexture_);
    glBindTexture(GL_TEXTURE_2D, apertureTexture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kSide, kSide, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

bool BloomPass::DrawFlareShapes(GLuint source, uint32_t sourceW, uint32_t sourceH) {
    if (!flareBlurShader_ || !flareShader_ || flares_.intensity <= 0.0f || flares_.size <= 0.0f || sourceW == 0 || sourceH == 0) return false;
    if (flareW_ != sourceW || flareH_ != sourceH) {
        DestroyFlareTarget();
        flareW_ = sourceW, flareH_ = sourceH;
        glGenTextures(1, &flareTarget_);
        glBindTexture(GL_TEXTURE_2D, flareTarget_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, static_cast<GLsizei>(sourceW), static_cast<GLsizei>(sourceH), 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &flareFbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, flareFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, flareTarget_, 0);
    }
    const std::shared_ptr<Shader> picking = FlarePixels::Wanted() ? flareBlurShader_->Variant("SE_PICKED") : nullptr;
    const FlarePixels::Judge      judge{flares_.threshold, flareExposure_, flareAdapted_, flareKey_};
    flaresPicked_ = picking && flarePixels_.Pick(source, glm::ivec2(sourceW, sourceH), judge);
    const std::shared_ptr<Shader> shapes = flaresPicked_ ? picking : flareBlurShader_;
    const GLboolean culled = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);  // (a ghost turned through the middle is drawn the other way round)
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBindVertexArray(flareEmptyVao_);

    // 1. The bright pixels' shapes, at half size in the middle of the target.
    glBindFramebuffer(GL_FRAMEBUFFER, flareFbo_);
    glViewport(0, 0, static_cast<GLsizei>(sourceW), static_cast<GLsizei>(sourceH));
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    shapes->bind();
    shapes->setInt("uInput", 0);
    shapes->setInt("uBokeh", 1);
    shapes->setVec2("uSize", glm::vec2(static_cast<float>(sourceW), static_cast<float>(sourceH)));
    shapes->setFloat("uKernel", flares_.size * 0.01f * static_cast<float>(sourceW));
    shapes->setFloat("uThreshold", flares_.threshold);
    shapes->setFloat("uExposure", flareExposure_);
    shapes->setInt("uAdapted", 2);
    shapes->setFloat("uAuto", flareAdapted_ ? 1.0f : 0.0f);
    shapes->setVec3("uKeyRange", flareKey_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, flareTexture_ ? flareTexture_ : apertureTexture_);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, flareAdapted_ ? flareAdapted_ : apertureTexture_);
    if (flaresPicked_) flarePixels_.DrawShapes();
    else glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(6u * sourceW * sourceH));
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    if (culled) glEnable(GL_CULL_FACE);
    return true;
}

void BloomPass::DrawFlareGhosts(GLuint targetFbo, uint32_t targetW, uint32_t targetH, float bloomIntensity) {
    const GLboolean culled = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBindVertexArray(flareEmptyVao_);
    // 2. Eight ghosts over the bloom. (The target held the picture at half size: a scale of 2
    // lays it back where it was, and a quarter of the light keeps it as bright.)
    glBindFramebuffer(GL_FRAMEBUFFER, targetFbo);
    glViewport(0, 0, static_cast<GLsizei>(targetW), static_cast<GLsizei>(targetH));
    flareShader_->bind();
    flareShader_->setInt("uShapes", 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, flareTarget_);
    const float     last = static_cast<float>(flares_.tints.size() - 1);
    const glm::vec3 base = flares_.tint * flares_.intensity * bloomIntensity * 0.25f;
    for (const glm::vec4& t : flares_.tints) {
        flareShader_->setFloat("uScale", (t.a * last - 0.5f * last) * 2.0f);
        flareShader_->setVec3("uColor", base * glm::vec3(t));
        if (flaresPicked_) flarePixels_.DrawGhost();
        else glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    if (culled) glEnable(GL_CULL_FACE);
}

void BloomPass::RenderQuad() {
    glBindVertexArray(quadVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

}  // namespace se
