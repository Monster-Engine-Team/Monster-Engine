#include "engine/renderer/LocalExposure.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdlib>
#include <glm.hpp>

#include "engine/Shader.h"

namespace se {

namespace {

constexpr uint32_t kShrink = 32;
// A region: the blur's deviation as a share of the picture's height. Its window, 5 deviations, is a fifth of the height,
// a window or a lamp's pool on a wall at the distances of a room.
constexpr float kRegionShare = 1.0f / 24.0f;

}  // namespace

bool LocalExposure::Wanted() {
    static const bool wanted = [] {
        const char* v = std::getenv("SE_LOCAL_EXPOSURE");
        return v && v[0] == '1';
    }();
    return wanted;
}

LocalExposure::~LocalExposure() {
    Release();
}

void LocalExposure::Release() {
    if (textures_[0]) glDeleteTextures(2, textures_), glDeleteFramebuffers(2, frames_);
    textures_[0] = textures_[1] = frames_[0] = frames_[1] = 0;
}

void LocalExposure::MakeTargets(uint32_t width, uint32_t height) {
    Release();
    width_  = std::max(1u, width / kShrink);
    height_ = std::max(1u, height / kShrink);
    glGenTextures(2, textures_);
    glGenFramebuffers(2, frames_);
    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, textures_[i]);
        // (Whole floats: a variance is a small difference of large squares.)
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, width_, height_, 0, GL_RG, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, frames_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures_[i], 0);
    }
}

void LocalExposure::Draw(uint32_t source, int target) {
    glBindFramebuffer(GL_FRAMEBUFFER, frames_[target]);
    glBindTexture(GL_TEXTURE_2D, source);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void LocalExposure::Execute(uint32_t picture, uint32_t width, uint32_t height) {
    if (!shader_) {
        shader_ = Shader::CreateFromFiles("assets/shaders/lens/lens_triangle.vert", "assets/shaders/lens/region_light.frag");
        glGenVertexArrays(1, &vao_);
    }
    if (!shader_ || !shader_->getID()) return;
    if (!textures_[0] || width_ != std::max(1u, width / kShrink) || height_ != std::max(1u, height / kShrink)) MakeTargets(width, height);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glViewport(0, 0, static_cast<GLsizei>(width_), static_cast<GLsizei>(height_));
    glBindVertexArray(vao_);
    glActiveTexture(GL_TEXTURE0);
    shader_->bind();
    shader_->setInt("uSource", 0);
    shader_->setInt("uStep", 0);
    shader_->setVec2("uTexel", glm::vec2(1.0f / width, 1.0f / height));
    Draw(picture, 0);

    shader_->setVec2("uTexel", glm::vec2(1.0f / width_, 1.0f / height_));
    shader_->setFloat("uSigma", kRegionShare * static_cast<float>(height_));
    for (const int step : {1, 2}) {  // the light's mean and spread to a line, then the lines' own mean
        shader_->setInt("uStep", step);
        Draw(textures_[(step + 1) % 2], step % 2);
    }
    glBindVertexArray(0);
}

void LocalExposure::Bind(const Shader& shader, int unit, bool on) const {
    shader.setFloat("uRegionLightOn", on && textures_[0] ? 1.0f : 0.0f);
    shader.setInt("uRegionLight", unit);
    if (!textures_[0]) return;
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, textures_[0]);
}

}  // namespace se
