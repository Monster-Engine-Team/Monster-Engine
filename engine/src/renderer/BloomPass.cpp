#include "engine/renderer/BloomPass.h"
#include "engine/Log.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>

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

void BloomPass::RenderQuad() {
    glBindVertexArray(quadVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

}  // namespace se
