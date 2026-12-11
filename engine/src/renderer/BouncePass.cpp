#include "engine/renderer/BouncePass.h"

#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/renderer/LocalGiPass.h"

namespace se {

void BouncePass::Shutdown() {
    for (int i = 0; i < 2; ++i) {
        if (fbo_[i]) glDeleteFramebuffers(1, &fbo_[i]);
        if (texture_[i]) glDeleteTextures(1, &texture_[i]);
        fbo_[i] = texture_[i] = 0;
    }
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    vao_ = vbo_ = 0;
    trace_.reset();
    blur_.reset();
    width_ = height_ = 0;
}

bool BouncePass::Ensure(uint32_t width, uint32_t height) {
    if (!tried_) {
        tried_ = true;
        trace_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/bounce.frag");
        blur_  = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/bounce_blur.frag");
        if (!trace_ || trace_->getID() == 0 || !blur_ || blur_->getID() == 0) {
            SE_LOG_ERROR("[BouncePass] Failed to load shaders: no bounced light from what moves");
            trace_.reset();
            blur_.reset();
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
    if (!trace_ || !blur_) return false;
    const uint32_t w = width / 2 > 0 ? width / 2 : 1, h = height / 2 > 0 ? height / 2 : 1;
    if (w == width_ && h == height_ && fbo_[0]) return true;
    for (int i = 0; i < 2; ++i) {
        if (!fbo_[i]) glGenFramebuffers(1, &fbo_[i]);
        if (texture_[i]) glDeleteTextures(1, &texture_[i]);
        glGenTextures(1, &texture_[i]);
        glBindTexture(GL_TEXTURE_2D, texture_[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture_[i], 0);
    }
    width_  = w;
    height_ = h;
    return true;
}

bool BouncePass::Execute(uint32_t width, uint32_t height, uint32_t depth, uint32_t normal, uint32_t albedo, uint32_t history, const glm::mat4& viewProj,
                         const glm::mat4& prevViewProj, const glm::vec4& proj, float reach, bool skipGround, const glm::vec4& giLightPos, const glm::vec4& giLightDir,
                         uint32_t occluderNodes, uint32_t occluderShapes, int occluderCount, const LocalGiPass* probes) {
    GLint was = 0, viewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &was);
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (!Ensure(width, height)) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(was));
        return false;
    }
    const GLboolean depthTest = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND), cull = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glViewport(0, 0, static_cast<GLsizei>(width_), static_cast<GLsizei>(height_));
    const auto bind = [](int unit, uint32_t texture) {
        glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
        glBindTexture(GL_TEXTURE_2D, texture);
    };
    const auto draw = [&] {
        glBindVertexArray(vao_);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glBindVertexArray(0);
    };

    // 1. The rays.
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_[0]);
    trace_->bind();
    trace_->setMat4("uViewProj", viewProj);
    trace_->setMat4("uInvViewProj", glm::inverse(viewProj));
    trace_->setMat4("uPrevViewProj", prevViewProj);
    trace_->setVec4("uProj", proj);
    trace_->setFloat("uReach", reach);
    trace_->setFloat("uSkipGround", skipGround ? 1.0f : 0.0f);
    // (A moving light the probes bounce: what it lights on what stands still is theirs.)
    const bool still = occluderCount > 0 && giLightPos.w > 0.0f;
    trace_->setVec4("uGiLightPos", still ? giLightPos : glm::vec4(0.0f));
    trace_->setVec4("uGiLightDir", giLightDir);
    trace_->setInt("uOccluderCount", still ? occluderCount : 0);
    // (And with the probes following it on themselves, what they light on what stands still too.)
    trace_->setInt("uGiTake", still && probes ? 1 : 0);
    if (still && probes) probes->Bind(*trace_, true, true);
    else trace_->setInt("uGiOn", 0);
    if (still) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, occluderNodes);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, occluderShapes);
    }
    bind(0, depth), bind(1, normal), bind(2, albedo), bind(3, history);
    draw();

    // 2. Smoothed across, then down (back into the first target).
    blur_->bind();
    blur_->setVec4("uProj", proj);
    bind(1, depth);
    for (int axis = 0; axis < 2; ++axis) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[1 - axis]);
        bind(0, texture_[axis]);
        blur_->setVec2("uStep", axis == 0 ? glm::vec2(1.0f / static_cast<float>(width_), 0.0f) : glm::vec2(0.0f, 1.0f / static_cast<float>(height_)));
        draw();
    }

    for (int unit = 3; unit >= 0; --unit) bind(unit, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(was));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    if (depthTest) glEnable(GL_DEPTH_TEST);
    if (blend) glEnable(GL_BLEND);
    if (cull) glEnable(GL_CULL_FACE);
    return true;
}

}  // namespace se
