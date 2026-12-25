#include "engine/renderer/LocalExposure.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdlib>
#include <glm.hpp>

#include "engine/Shader.h"

namespace se {

namespace {

constexpr uint32_t kShrink = 32;
// The first filter takes a surface's texture out before the regions are told from it: its blur, 16 pixels of 1080, and
// the spread (0.45 stops either side) under which a contrast is texture. The regions' edges are over 0.55 stops.
constexpr float kTextureShare = 1.0f / 67.5f, kTextureSpread = 0.2f, kRegionSpread = 0.3f;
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
    for (Small* s : {&texture_, &region_}) {
        if (s->textures[0]) glDeleteTextures(2, s->textures), glDeleteFramebuffers(2, s->frames);
        *s = {};
    }
}

LocalExposure::Small LocalExposure::MakeSmall(uint32_t width, uint32_t height) {
    Small s;
    s.width  = std::max(1u, width);
    s.height = std::max(1u, height);
    glGenTextures(2, s.textures);
    glGenFramebuffers(2, s.frames);
    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, s.textures[i]);
        // (Whole floats: a variance is a small difference of large squares.)
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, s.width, s.height, 0, GL_RG, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, s.frames[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s.textures[i], 0);
    }
    return s;
}

void LocalExposure::MakeTargets(uint32_t width, uint32_t height) {
    Release();
    width_ = width, height_ = height;
    texture_ = MakeSmall(width / kShrink, height / kShrink);
    region_  = MakeSmall(texture_.width, texture_.height);
}

void LocalExposure::Draw(uint32_t source, const Small& small, int target) {
    glViewport(0, 0, static_cast<GLsizei>(small.width), static_cast<GLsizei>(small.height));
    glBindFramebuffer(GL_FRAMEBUFFER, small.frames[target]);
    glBindTexture(GL_TEXTURE_2D, source);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

// One draw of the small picture's step from `source`, a blur of that share of its height.
void LocalExposure::Step(int step, uint32_t source, const Small& small, int target, float share) {
    shader_->setInt("uStep", step);
    shader_->setVec2("uTexel", glm::vec2(1.0f / small.width, 1.0f / small.height));
    shader_->setFloat("uSigma", share * static_cast<float>(small.height));
    Draw(source, small, target);
}

void LocalExposure::Execute(uint32_t picture, uint32_t width, uint32_t height) {
    if (!shader_) {
        shader_ = Shader::CreateFromFiles("assets/shaders/lens/lens_triangle.vert", "assets/shaders/lens/region_light.frag");
        glGenVertexArrays(1, &vao_);
    }
    if (!shader_ || !shader_->getID()) return;
    if (!texture_.textures[0] || width_ != width || height_ != height) MakeTargets(width, height);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glBindVertexArray(vao_);
    glActiveTexture(GL_TEXTURE0);
    shader_->bind();
    shader_->setInt("uSource", 0);
    shader_->setInt("uRegions", 1);
    shader_->setInt("uStep", 0);
    shader_->setVec2("uTexel", glm::vec2(1.0f / width, 1.0f / height));
    Draw(picture, texture_, 0);
    shader_->setFloat("uOwnSpread", kRegionSpread);
    Step(1, texture_.textures[0], region_, 1, kRegionShare);
    Step(2, region_.textures[1], region_, 0, kRegionShare);
    // The regions' line of the first filter's line is one line again: the tone mapping reads the two as one.
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, region_.textures[0]);
    glActiveTexture(GL_TEXTURE0);
    shader_->setFloat("uOwnSpread", kTextureSpread);
    Step(3, texture_.textures[0], texture_, 1, kTextureShare);
    glBindVertexArray(0);
}

void LocalExposure::Bind(const Shader& shader, int unit, bool on) const {
    shader.setFloat("uRegionLightOn", on && texture_.textures[1] ? 1.0f : 0.0f);
    shader.setInt("uRegionLight", unit);
    if (!texture_.textures[0]) return;
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture_.textures[1]);
}

}  // namespace se
