#include "engine/renderer/ScreenBlurPass.h"

#include <imgui.h>

#include <algorithm>

#include "engine/Log.h"
#include "engine/Shader.h"

namespace se {

void ScreenBlurPass::Init(uint32_t width, uint32_t height) {
    width_  = width;
    height_ = height;
    shader_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/screen_blur.frag");
    if (!shader_ || shader_->getID() == 0) {
        SE_LOG_ERROR("[ScreenBlurPass] Failed to load shader");
        return;
    }
    const float quad[] = {-1.0f, 1.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f,
                          -1.0f, 1.0f, 0.0f, 1.0f, 1.0f,  -1.0f, 1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f};
    glGenVertexArrays(1, &quadVAO_);
    glGenBuffers(1, &quadVBO_);
    glBindVertexArray(quadVAO_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVBO_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
    glBindVertexArray(0);
    CreateTargets();
}

void ScreenBlurPass::Shutdown() {
    DestroyTargets();
    if (quadVAO_) glDeleteVertexArrays(1, &quadVAO_);
    if (quadVBO_) glDeleteBuffers(1, &quadVBO_);
    quadVAO_ = quadVBO_ = 0;
    shader_.reset();
}

void ScreenBlurPass::Resize(uint32_t width, uint32_t height) {
    width_  = width;
    height_ = height;
    DestroyTargets();
    CreateTargets();
}

void ScreenBlurPass::CreateTargets() {
    smallW_ = std::max(1u, width_ / 4);
    smallH_ = std::max(1u, height_ / 4);
    for (int i = 0; i < 2; ++i) {
        glGenTextures(1, &tex_[i]);
        glBindTexture(GL_TEXTURE_2D, tex_[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, smallW_, smallH_, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fbo_[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_[i], 0);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void ScreenBlurPass::DestroyTargets() {
    for (int i = 0; i < 2; ++i) {
        if (fbo_[i]) glDeleteFramebuffers(1, &fbo_[i]);
        if (tex_[i]) glDeleteTextures(1, &tex_[i]);
        fbo_[i] = tex_[i] = 0;
    }
}

void ScreenBlurPass::DrawQuad() {
    glBindVertexArray(quadVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void ScreenBlurPass::Execute(GLuint inputTexture, GLuint outputFBO) {
    if (!shader_ || !enabled_ || !fbo_[0]) return;
    GLint outViewport[4];
    glGetIntegerv(GL_VIEWPORT, outViewport);  // (the pipeline's, for the last step)
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    shader_->bind();
    shader_->setInt("uSource", 0);
    glActiveTexture(GL_TEXTURE0);

    // Down to a quarter.
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_[0]);
    glViewport(0, 0, smallW_, smallH_);
    shader_->setInt("uMode", 0);
    shader_->setVec2("uTexelSize", glm::vec2(1.0f / width_, 1.0f / height_));
    glBindTexture(GL_TEXTURE_2D, inputTexture);
    DrawQuad();

    // Across, then down, at the quarter size.
    const float sigma = std::max(0.5f, sigma_ * static_cast<float>(width_) / 4.0f);
    shader_->setInt("uMode", 1);
    shader_->setFloat("uSigma", sigma);
    shader_->setVec2("uTexelSize", glm::vec2(1.0f / smallW_, 1.0f / smallH_));
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_[1]);
    shader_->setVec2("uDirection", glm::vec2(1.0f, 0.0f));
    glBindTexture(GL_TEXTURE_2D, tex_[0]);
    DrawQuad();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_[0]);
    shader_->setVec2("uDirection", glm::vec2(0.0f, 1.0f));
    glBindTexture(GL_TEXTURE_2D, tex_[1]);
    DrawQuad();

    // Back up over the whole picture.
    glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
    glViewport(outViewport[0], outViewport[1], outViewport[2], outViewport[3]);
    shader_->setInt("uMode", 2);
    glBindTexture(GL_TEXTURE_2D, tex_[0]);
    DrawQuad();
    glEnable(GL_DEPTH_TEST);
}

void ScreenBlurPass::RenderUI() {
    float s = sigma_ * 1000.0f;
    if (ImGui::SliderFloat("Deviation (per mille of width)", &s, 1.0f, 30.0f, "%.1f")) sigma_ = s / 1000.0f;
}

}  // namespace se
