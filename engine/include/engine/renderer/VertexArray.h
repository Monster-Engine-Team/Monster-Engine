#pragma once

#include <memory>
#include <vector>

#include <glm.hpp>

#include "engine/renderer/Buffer.h"

namespace se {

class IInstanceBuffer;

class VertexArray {
   public:
    VertexArray();
    ~VertexArray();

    void Bind() const;
    void Unbind() const;

    void AddVertexBuffer(const std::shared_ptr<VertexBuffer>& vertexBuffer);
    void AddInstanceBuffer(const std::shared_ptr<IInstanceBuffer>& instanceBuffer,
                           const BufferLayout&                     layout);
    void SetIndexBuffer(const std::shared_ptr<IndexBuffer>& indexBuffer);

    const std::vector<std::shared_ptr<VertexBuffer>>& GetVertexBuffers() const {
        return vertexBuffers_;
    }
    const std::shared_ptr<IInstanceBuffer>& GetInstanceBuffer() const {
        return instanceBuffer_;
    }
    const std::shared_ptr<IndexBuffer>& GetIndexBuffer() const {
        return indexBuffer_;
    }
    uint32_t GetRendererId() const { return rendererId_; }

    // The box the vertices lie in, in the mesh's own space, when whoever built the mesh knows it.
    // With it a submission is culled by where its vertices are; without it, by a unit cube at the
    // transform's origin (what a primitive scaled into place is).
    void SetLocalBounds(const glm::vec3& min, const glm::vec3& max) {
        boundsMin_ = min;
        boundsMax_ = max;
        hasBounds_ = true;
    }
    bool             HasLocalBounds() const { return hasBounds_; }
    const glm::vec3& LocalBoundsMin() const { return boundsMin_; }
    const glm::vec3& LocalBoundsMax() const { return boundsMax_; }

   private:
    glm::vec3                                  boundsMin_{0.0f}, boundsMax_{0.0f};
    bool                                       hasBounds_ = false;
    uint32_t                                   rendererId_;
    uint32_t                                   vertexBufferIndex_ = 0;
    std::vector<std::shared_ptr<VertexBuffer>> vertexBuffers_;
    std::shared_ptr<IInstanceBuffer>           instanceBuffer_;
    std::shared_ptr<IndexBuffer>               indexBuffer_;
};

}  // namespace se
