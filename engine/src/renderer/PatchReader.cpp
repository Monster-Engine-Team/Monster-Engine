#include "engine/renderer/PatchReader.h"

#include <algorithm>
#include <string>

#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"

namespace se {

namespace {
constexpr int    kPoints = static_cast<int>(PatchReader::Point::Count);
constexpr GLuint kSlot   = 0;
}  // namespace

void PatchReader::Measure(GLuint picture, const glm::uvec2& size, Point point) {
    if (quads_.empty()) return;
    if (!shader_) shader_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/postprocess/meter_patches.comp"));
    if (!shader_->IsValid()) return;
    if (!buffer_) {
        const std::vector<glm::vec4> none(static_cast<size_t>(kPoints * kMost), glm::vec4(0.0f));
        glGenBuffers(1, &buffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(none.size() * sizeof(glm::vec4)), none.data(), GL_DYNAMIC_COPY);
    }
    shader_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kSlot, buffer_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, picture);
    shader_->SetInt("uPicture", 0);
    shader_->SetVec2("uSize", glm::vec2(size));
    shader_->SetInt("uFirst", static_cast<int>(point) * kMost);
    for (int i = 0; i < kMost; ++i) {
        const Quad        quad  = i < static_cast<int>(quads_.size()) ? quads_[static_cast<size_t>(i)] : Quad{};
        const std::string index = "[" + std::to_string(i) + "]";
        shader_->SetVec4("uQuads" + index, {quad.middle, quad.seen ? 1.0f : 0.0f, 0.0f});
        shader_->SetVec4("uAxes" + index, {quad.right, quad.up});
    }
    shader_->Dispatch(kMost, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
}

void PatchReader::Read() {
    if (!buffer_) return;
    std::array<glm::vec4, static_cast<size_t>(kPoints* kMost)> all;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(all), all.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    for (size_t i = 0; i < all.size(); ++i) means_[i / kMost][i % kMost] = {glm::vec3(all[i]), all[i].w > 0.0f && !quads_.empty()};
}

void PatchReader::Release() {
    if (buffer_) glDeleteBuffers(1, &buffer_);
    buffer_ = 0;
    shader_.reset();
}

}  // namespace se
