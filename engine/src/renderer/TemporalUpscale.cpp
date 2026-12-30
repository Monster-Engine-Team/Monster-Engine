#include "engine/renderer/TemporalUpscale.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/ShaderPreprocessor.h"

namespace se {

namespace {

constexpr float kMostStill = 16.0f, kMostMoving = 3.0f;  // whole pixels kept at most: standing still, moving 40 px a frame

float Halton(uint32_t index, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    for (uint32_t i = index; i > 0; i /= base) f /= static_cast<float>(base), r += f * static_cast<float>(i % base);
    return r;
}

void MakeTexture(uint32_t& t, GLenum format, const glm::ivec2& size, int levels) {
    if (t) glDeleteTextures(1, &t);
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, levels, format, size.x, size.y);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

}  // namespace

TemporalUpscale::~TemporalUpscale() { Release(); }

void TemporalUpscale::Release() {
    for (uint32_t* t : {&picture_[0], &picture_[1], &gathered_[0], &gathered_[1]})
        if (*t) glDeleteTextures(1, t), *t = 0;
}

glm::vec2 TemporalUpscale::Jitter(uint32_t index, float scale) {
    const uint32_t places = std::max(8u, static_cast<uint32_t>(std::ceil(8.0f / (scale * scale))));
    const uint32_t i      = index % places + 1;
    return {Halton(i, 2) - 0.5f, Halton(i, 3) - 0.5f};
}

bool TemporalUpscale::MakeShader() {
    if (shader_ || failed_) return shader_ != nullptr;
    shader_ = std::make_shared<ComputeShader>();
    if (!shader_->LoadFromSource("#version 430 core\n" + ShaderPreprocessor::ProcessFile("assets/shaders/postprocess/temporal_upscale.comp"))) {
        SE_LOG_ERROR("[temporal upscale] the shader did not build");
        shader_.reset();
        failed_ = true;
        return false;
    }
    shader_->SetLabel("temporal upscale");
    return true;
}

void TemporalUpscale::MakeTextures(const glm::ivec2& size, int levels) {
    if (size == size_ && levels == levels_) return;
    for (uint32_t& t : picture_) MakeTexture(t, GL_RGBA16F, size, levels);
    for (uint32_t& t : gathered_) MakeTexture(t, GL_R16F, size, 1);
    glBindTexture(GL_TEXTURE_2D, 0);
    size_ = size, levels_ = levels, valid_ = false;
}

bool TemporalUpscale::Execute(const Frame& in) {
    if (in.Drawn.x <= 0 || in.Drawn.y <= 0 || in.Shown.x <= 0 || in.Shown.y <= 0 || !in.Colour || !in.Depth || !in.Moved || !MakeShader()) return false;
    MakeTextures(in.Shown, std::max(in.Levels, 1));
    const int was = cur_;
    cur_          = 1 - cur_;
    shader_->Bind();
    glBindImageTexture(0, picture_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, gathered_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    const std::pair<const char*, uint32_t> read[] = {{"uNow", in.Colour}, {"uHistory", picture_[was]}, {"uDepth", in.Depth}, {"uMoved", in.Moved}, {"uGathered", gathered_[was]}};
    for (int i = 0; i < 5; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, read[i].second);
        shader_->SetInt(read[i].first, i);
    }
    glActiveTexture(GL_TEXTURE0);
    shader_->SetMat4("uInvViewProj", glm::inverse(in.ViewProj));
    shader_->SetMat4("uPrevViewProj", wasViewProj_);
    shader_->SetFloat("uHistoryScale", in.PreExposure / std::max(wasPreExposure_, 1e-12f));
    shader_->SetFloat("uMostStill", kMostStill);
    shader_->SetFloat("uMostMoving", kMostMoving);
    shader_->SetInt("uHasHistory", valid_ ? 1 : 0);
    glUniform2i(glGetUniformLocation(shader_->GetID(), "uDrawn"), in.Drawn.x, in.Drawn.y);
    glUniform2i(glGetUniformLocation(shader_->GetID(), "uShown"), in.Shown.x, in.Shown.y);
    glUniform2f(glGetUniformLocation(shader_->GetID(), "uJitter"), in.Jitter.x, in.Jitter.y);
    shader_->Dispatch(static_cast<uint32_t>((in.Shown.x + 7) / 8), static_cast<uint32_t>((in.Shown.y + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    wasViewProj_ = in.ViewProj, wasPreExposure_ = in.PreExposure, valid_ = true;
    return true;
}

}  // namespace se
