#include "engine/renderer/SunReach.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/ShaderPreprocessor.h"

namespace se {

namespace {
constexpr int kLevels = 12;  // 2048 down to 1
}

void SunReach::Shutdown() {
    if (texture_) glDeleteTextures(1, &texture_);
    texture_ = 0;
    shader_.reset();
    cpu_.clear();
    tried_ = ready_ = false;
    row_ = -1, stood_ = 0;
}

bool SunReach::Ensure() {
    if (tried_) return texture_ != 0;
    tried_  = true;
    shader_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/sun_reach.comp"));
    shader_->SetLabel("sun_reach.comp");
    if (!shader_->IsValid()) {
        SE_LOG_ERROR("[SunReach] sun_reach.comp did not build: every caster is drawn into the sun's maps");
        return false;
    }
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexStorage2D(GL_TEXTURE_2D, kLevels, GL_R32F, kSize, kSize);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    return true;
}

void SunReach::Update(const glm::vec3& sunDir, const glm::vec3& eye, const glm::vec3& lo, const glm::vec3& hi, uint32_t nodes, uint32_t shapes, int count, uint32_t stamp) {
    if (count <= 0) {
        ready_ = false, row_ = -1, stood_ = 0;
        return;
    }
    const bool moved = sunDir != dir_ || stamp != stamp_;
    // (A place too large for one picture: the part round the eye, made again once it has gone far.)
    const bool left = !moved && !whole_ && stood_ >= kStood && glm::length(glm::vec2(glm::dot(eye - middle_, across_), glm::dot(eye - middle_, up_))) > 0.25f * kSize * texel_;
    if (moved || left) {
        dir_ = sunDir, stamp_ = stamp;
        ready_ = false, row_ = -1, stood_ = left ? kStood : 0;
    }
    if (ready_ || (fills_ > 0 && ++stood_ < kStood) || !Ensure()) return;
    if (row_ < 0) {
        across_ = glm::normalize(glm::cross(std::abs(dir_.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f), dir_));
        up_     = glm::cross(dir_, across_);
        glm::vec3 a(1e30f), b(-1e30f);  // the box, across, up and along
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 c((i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z);
            const glm::vec3 q(glm::dot(c, across_), glm::dot(c, up_), glm::dot(c, dir_));
            a = glm::min(a, q), b = glm::max(b, q);
        }
        const float wanted = std::max(b.x - a.x, b.y - a.y) * 1.01f + 0.5f, most = kTexel * kSize;
        whole_             = wanted <= most;
        const float     side = std::min(wanted, most);
        const glm::vec2 mid  = whole_ ? 0.5f * glm::vec2(a + b) : glm::vec2(glm::dot(eye, across_), glm::dot(eye, up_));
        const float     top  = a.z - 1.0f;
        texel_  = side / kSize;
        deep_   = b.z - a.z + 2.0f;
        middle_ = eye;
        corner_ = across_ * (mid.x - 0.5f * side) + up_ * (mid.y - 0.5f * side) + dir_ * top;
        rowAcross_ = glm::vec4(across_ / side, 0.5f - mid.x / side);
        rowUp_     = glm::vec4(up_ / side, 0.5f - mid.y / side);
        rowAlong_  = glm::vec4(dir_, -top);
        row_       = 0;
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, nodes);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, shapes);
    shader_->Bind();
    shader_->SetInt("uFrom", 0);
    shader_->SetInt("uOccluderCount", count);
    shader_->SetVec4("uCorner", glm::vec4(corner_, deep_));
    shader_->SetVec3("uAcross", across_ * texel_);
    shader_->SetVec3("uUp", up_ * texel_);
    shader_->SetVec3("uDown", dir_);
    shader_->SetInt("uFromLevel", -1);
    shader_->SetInt("uRow", row_);
    glBindImageTexture(0, texture_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
    shader_->Dispatch(kSize / 8, kRows / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    if ((row_ += kRows) < kSize) return;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture_);
    for (int level = 1; level < kLevels; ++level) {
        glBindImageTexture(0, texture_, level, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
        shader_->SetInt("uFromLevel", level - 1);
        const uint32_t groups = static_cast<uint32_t>(std::max((kSize >> level) / 8, 1));
        shader_->Dispatch(groups, groups, 1);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    // (Read back once a fill, waiting for it.)
    const int side = kSize >> kCpuLevel;
    cpu_.assign(static_cast<size_t>(side * side), 1e9f);
    glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
    glGetTexImage(GL_TEXTURE_2D, kCpuLevel, GL_RED, GL_FLOAT, cpu_.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    litShare_ = static_cast<float>(std::count_if(cpu_.begin(), cpu_.end(), [](float v) { return v > 1e8f; })) / static_cast<float>(cpu_.size());
    ready_ = true, row_ = -1;
    ++fills_;
}

void SunReach::Bind(const Shader& shader) const {
    shader.setInt("uSunReachOn", ready_ ? 1 : 0);
    if (!ready_) return;
    glActiveTexture(GL_TEXTURE0 + 42);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glActiveTexture(GL_TEXTURE0);
    shader.setVec4("uSunReachAcross", rowAcross_);
    shader.setVec4("uSunReachUp", rowUp_);
    shader.setVec4("uSunReachAlong", rowAlong_);
}

void SunReach::Bind(const ComputeShader& shader) const {
    shader.SetInt("uSunReachOn", ready_ ? 1 : 0);
    if (!ready_) return;
    glActiveTexture(GL_TEXTURE0 + 42);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glActiveTexture(GL_TEXTURE0);
    shader.SetVec4("uSunReachAcross", rowAcross_);
    shader.SetVec4("uSunReachUp", rowUp_);
    shader.SetVec4("uSunReachAlong", rowAlong_);
}

bool SunReach::Dark(const glm::vec3& centre, float radius) const {
    if (!ready_) return false;
    const int       side = kSize >> kCpuLevel;
    const glm::vec2 at(glm::dot(glm::vec3(rowAcross_), centre) + rowAcross_.w, glm::dot(glm::vec3(rowUp_), centre) + rowUp_.w);
    const float     r = radius * glm::length(glm::vec3(rowAcross_));
    if (at.x - r < 0.001f || at.y - r < 0.001f || at.x + r > 0.999f || at.y + r > 0.999f || r > 0.1f) return false;
    const float nearest = glm::dot(glm::vec3(rowAlong_), centre) + rowAlong_.w - radius - 0.05f;
    const int   x0 = static_cast<int>((at.x - r) * side), x1 = static_cast<int>((at.x + r) * side), y0 = static_cast<int>((at.y - r) * side), y1 = static_cast<int>((at.y + r) * side);
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            if (cpu_[static_cast<size_t>(y * side + x)] >= nearest) return false;
    return true;
}

}  // namespace se
