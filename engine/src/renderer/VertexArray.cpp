#include "engine/renderer/VertexArray.h"

#include "engine/renderer/UvDensity.h"

#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/IInstanceBuffer.h"

namespace se {

static GLenum ShaderDataTypeToOpenGLBaseType(ShaderDataType type) {
    switch (type) {
        case ShaderDataType::Float:
        case ShaderDataType::Float2:
        case ShaderDataType::Float3:
        case ShaderDataType::Float4:
        case ShaderDataType::Mat3:
        case ShaderDataType::Mat4:
            return GL_FLOAT;
        case ShaderDataType::Int:
        case ShaderDataType::Int2:
        case ShaderDataType::Int3:
        case ShaderDataType::Int4:
            return GL_INT;
        case ShaderDataType::Bool:
            return GL_BOOL;
        default:
            return 0;
    }
}

float VertexArray::UvPerUnit() {
    if (uvPerUnit_ < 0.0f) uvPerUnit_ = UvPerUnitOf(*this);
    return uvPerUnit_;
}

VertexArray::VertexArray() {
    glGenVertexArrays(1, &rendererId_);
}

VertexArray::~VertexArray() {
    if (cluster_.mesh >= 0) AutoClusters::Forget(cluster_.mesh, cluster_.generation);  // (its cluster geometry goes at the next frame)
    glDeleteVertexArrays(1, &rendererId_);
}

void VertexArray::Bind() const {
    for (const auto& buffer : vertexBuffers_) buffer->Wake();
    if (indexBuffer_) indexBuffer_->Wake();
    glBindVertexArray(rendererId_);
}

void VertexArray::Unbind() const {
    glBindVertexArray(0);
}

void VertexArray::AddVertexBuffer(const std::shared_ptr<VertexBuffer>& vertexBuffer) {
    if (vertexBuffer->GetLayout().GetElements().size() == 0) {
        throw std::runtime_error("Vertex Buffer has no layout!");
    }

    glBindVertexArray(rendererId_);
    vertexBuffer->Bind();

    const auto& layout = vertexBuffer->GetLayout();
    for (const auto& element : layout) {
        glEnableVertexAttribArray(vertexBufferIndex_);
        glVertexAttribPointer(vertexBufferIndex_, element.GetComponentCount(),
                              ShaderDataTypeToOpenGLBaseType(element.Type),
                              element.Normalized ? GL_TRUE : GL_FALSE, layout.GetStride(),
                              (const void*)(intptr_t)element.Offset);
        vertexBufferIndex_++;
    }

    vertexBuffers_.push_back(vertexBuffer);
}

void VertexArray::AddInstanceBuffer(const std::shared_ptr<IInstanceBuffer>& instanceBuffer,
                                    const BufferLayout&                     layout) {
    glBindVertexArray(rendererId_);
    instanceBuffer->Bind();

    for (const auto& element : layout) {
        if (element.Type == ShaderDataType::Mat4) {
            for (int i = 0; i < 4; i++) {
                glEnableVertexAttribArray(vertexBufferIndex_);
                glVertexAttribPointer(
                    vertexBufferIndex_, 4, GL_FLOAT, GL_FALSE, layout.GetStride(),
                    (const void*)(intptr_t)(element.Offset + sizeof(float) * 4 * i));
                glVertexAttribDivisor(vertexBufferIndex_, element.InstanceDivisor);
                vertexBufferIndex_++;
            }
        }
        else if (element.Type == ShaderDataType::Mat3) {
            for (int i = 0; i < 3; i++) {
                glEnableVertexAttribArray(vertexBufferIndex_);
                glVertexAttribPointer(
                    vertexBufferIndex_, 3, GL_FLOAT, GL_FALSE, layout.GetStride(),
                    (const void*)(intptr_t)(element.Offset + sizeof(float) * 3 * i));
                glVertexAttribDivisor(vertexBufferIndex_, element.InstanceDivisor);
                vertexBufferIndex_++;
            }
        } else {
            glEnableVertexAttribArray(vertexBufferIndex_);
            glVertexAttribPointer(vertexBufferIndex_, element.GetComponentCount(),
                                  ShaderDataTypeToOpenGLBaseType(element.Type),
                                  element.Normalized ? GL_TRUE : GL_FALSE, layout.GetStride(),
                                  (const void*)(intptr_t)element.Offset);
            glVertexAttribDivisor(vertexBufferIndex_, element.InstanceDivisor);
            vertexBufferIndex_++;
        }
    }

    instanceBuffer_ = instanceBuffer;
}

void VertexArray::SetIndexBuffer(const std::shared_ptr<IndexBuffer>& indexBuffer) {
    glBindVertexArray(rendererId_);
    indexBuffer->Bind();
    indexBuffer_ = indexBuffer;
}

}  // namespace se
