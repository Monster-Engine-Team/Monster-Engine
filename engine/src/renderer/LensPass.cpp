#include "engine/renderer/LensPass.h"

#include <imgui.h>

#include "engine/Log.h"
#include "engine/Shader.h"

namespace se {

void LensPassBase::Load(uint32_t width, uint32_t height, const char* fragment) {
    width_  = width;
    height_ = height;
    shader_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", fragment);
    if (!shader_ || shader_->getID() == 0) {
        SE_LOG_ERROR("[LensPass] Failed to load {}", fragment);
        shader_.reset();
        return;
    }
    const float quad[] = {-1.0f, 1.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
    glBindVertexArray(0);
}

void LensPassBase::Shutdown() {
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    vao_ = vbo_ = 0;
    shader_.reset();
}

bool LensPassBase::Begin(GLuint inputTexture, GLuint outputFBO) {
    if (!shader_ || !enabled_ || depth_ == 0) return false;
    glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    shader_->bind();
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, depth_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTexture);
    return true;
}

void LensPassBase::End() {
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_DEPTH_TEST);
}

void MotionBlurPass::Execute(GLuint inputTexture, GLuint outputFBO) {
    if (!Begin(inputTexture, outputFBO)) return;
    shader_->setMat4("uInvViewProj", invViewProj_);
    shader_->setMat4("uPrevViewProj", prevViewProj_);
    shader_->setFloat("uShutter", shutter_);
    shader_->setFloat("uKeepCentre", keepCentre_);
    End();
}

void MotionBlurPass::RenderUI() { ImGui::SliderFloat("Shutter (share of the frame)", &shutter_, 0.0f, 1.0f); }

void DepthOfFieldPass::Execute(GLuint inputTexture, GLuint outputFBO) {
    if (!Begin(inputTexture, outputFBO)) return;
    shader_->setVec4("uProj", proj_);
    shader_->setFloat("uFocus", focus_);
    shader_->setFloat("uRange", range_);
    shader_->setFloat("uMaxBlur", maxBlur_);
    shader_->setFloat("uNearShare", nearShare_);
    End();
}

void UnderwaterPass::Execute(GLuint inputTexture, GLuint outputFBO) {
    if (!Begin(inputTexture, outputFBO)) return;
    shader_->setMat4("uInvViewProj", invViewProj_);
    shader_->setVec3("uCameraPos", cameraPos_);
    shader_->setFloat("uSurface", settings_.Surface);
    shader_->setVec3("uExtinction", settings_.Extinction);
    shader_->setVec3("uDown", settings_.Down);
    shader_->setVec3("uGlow", settings_.Glow);
    shader_->setFloat("uShafts", settings_.Shafts);
    shader_->setFloat("uSunShare", settings_.SunShare);
    shader_->setVec3("uToSun", toSun_);
    shader_->setVec3("uSunLight", sunLight_);
    shader_->setFloat("uTime", time_);
    End();
}

void UnderwaterPass::RenderUI() {
    ImGui::Text("Surface %.2f m, camera %.2f m under it", settings_.Surface, settings_.Surface - cameraPos_.y);
    ImGui::SliderFloat("Shafts", &settings_.Shafts, 0.0f, 3.0f);
    ImGui::SliderFloat("Sun share", &settings_.SunShare, 0.0f, 1.0f);
}

void DepthOfFieldPass::RenderUI() {
    ImGui::SliderFloat("Focus (m)", &focus_, 0.3f, 60.0f);
    ImGui::SliderFloat("Sharp either side (m)", &range_, 0.0f, 10.0f);
    ImGui::SliderFloat("Widest blur (of the height)", &maxBlur_, 0.0f, 0.03f, "%.4f");
    ImGui::SliderFloat("Share of it nearer than the focus", &nearShare_, 0.0f, 1.0f);
}

}  // namespace se
