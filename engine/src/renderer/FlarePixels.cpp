#include "engine/renderer/FlarePixels.h"

#include <glad/glad.h>

#include <cstdlib>

#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"

namespace se {

bool FlarePixels::Wanted() {
    static const bool wanted = [] {
        const char* v = std::getenv("SE_FLARE_PICK");
        return !v || v[0] != '0';
    }();
    return wanted;
}

FlarePixels::~FlarePixels() {
    if (draws_) glDeleteBuffers(1, &draws_);
    if (picked_) glDeleteBuffers(1, &picked_);
}

void FlarePixels::Make(glm::ivec2 size) {
    if (!draws_) glGenBuffers(1, &draws_), glGenBuffers(1, &picked_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, draws_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 8 * sizeof(uint32_t), nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, picked_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(size.x) * size.y * static_cast<GLsizeiptr>(sizeof(uint32_t)), nullptr, GL_DYNAMIC_COPY);
    size_ = size;
}

bool FlarePixels::Pick(uint32_t picture, glm::ivec2 size, const Judge& judge) {
    if (!shader_) shader_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/postprocess/lens_flare_pick.comp"));
    if (!shader_ || !shader_->IsValid()) return false;
    if (size != size_) Make(size);
    const uint32_t none[8] = {0, 1, 0, 0, 4, 0, 0, 0};  // (glDrawArraysIndirect's count, instances, first, base, twice)
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, draws_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(none), none);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, draws_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, picked_);
    shader_->Bind();
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, judge.adapted ? judge.adapted : picture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, picture);
    shader_->SetInt("uInput", 0), shader_->SetInt("uAdapted", 1);
    glUniform2i(glGetUniformLocation(shader_->GetID(), "uPixels"), size.x, size.y);
    shader_->SetFloat("uThreshold", judge.threshold), shader_->SetFloat("uExposure", judge.exposure);
    shader_->SetFloat("uAuto", judge.adapted ? 1.0f : 0.0f);
    shader_->SetVec3("uKeyRange", judge.keyRange);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
    shader_->Dispatch(static_cast<uint32_t>((size.x + 7) / 8), static_cast<uint32_t>((size.y + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    return true;
}

void FlarePixels::DrawShapes() const {
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, picked_);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, draws_);
    glDrawArraysIndirect(GL_TRIANGLES, nullptr);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
}

void FlarePixels::DrawGhost() const {
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, draws_);
    glDrawArraysIndirect(GL_TRIANGLE_STRIP, reinterpret_cast<const void*>(4 * sizeof(uint32_t)));
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
}

}  // namespace se
