#include "engine/renderer/InstancedMesh.h"

#include <cstring>

#include "engine/Log.h"
#include "engine/renderer/RenderCommand.h"

namespace se {

InstancedMesh::InstancedMesh(const std::shared_ptr<VertexArray>& baseVA, uint32_t maxInstances)
    : maxInstances_(maxInstances) {
    instanceBuffer_ =
        CreateInstanceBuffer(InstanceData::GetStride(), maxInstances, InstanceBufferUsage::Dynamic);
    if (!instanceBuffer_) {
        SE_LOG_ERROR("Failed to create instance buffer for InstancedMesh");
        return;
    }

    instancedVA_ = std::make_shared<VertexArray>();

    // Copy vertex buffers from base VA
    for (const auto& vb : baseVA->GetVertexBuffers()) { 
        instancedVA_->AddVertexBuffer(vb); 
    }

    // Set index buffer from base VA
    if (baseVA->GetIndexBuffer()) { 
        instancedVA_->SetIndexBuffer(baseVA->GetIndexBuffer()); 
    }

    // Add instance buffer with layout
    instancedVA_->AddInstanceBuffer(instanceBuffer_, InstanceData::GetLayout());
    if (baseVA->HasLocalBounds()) instancedVA_->SetLocalBounds(baseVA->LocalBoundsMin(), baseVA->LocalBoundsMax());
}

void InstancedMesh::SetInstances(const std::vector<InstanceData>& instances) {
    if (instances.empty()) {
        if (currentInstanceCount_ != 0) ++version_, boundsDirty_ = true;
        currentInstanceCount_ = 0;
        instances_.clear();
        return;
    }

    uint32_t count = static_cast<uint32_t>(instances.size());
    if (count > maxInstances_) {
        SE_LOG_WARN("Instance count {} exceeds max {}, clamping", count, maxInstances_);
        count = maxInstances_;
    }

    // The same copies as last time (a batch that stands still, set again every frame): nothing to send.
    if (count == currentInstanceCount_ && std::memcmp(instances.data(), instances_.data(), count * sizeof(InstanceData)) == 0) return;
    instanceBuffer_->SetData(instances.data(), count * InstanceData::GetStride(), count);
    currentInstanceCount_ = count;
    instances_.assign(instances.begin(), instances.begin() + count);
    ++version_, boundsDirty_ = true;
}

bool InstancedMesh::WorldBounds(Vector3& centre, float& radius) const {
    if (boundsDirty_) {
        boundsDirty_ = false;
        boundsKnown_ = instancedVA_ && instancedVA_->HasLocalBounds() && currentInstanceCount_ > 0;
        if (boundsKnown_) BallRound(instancedVA_->LocalBoundsMin(), instancedVA_->LocalBoundsMax(), instances_.data(), currentInstanceCount_, boundsCentre_, boundsRadius_);
    }
    centre = boundsCentre_, radius = boundsRadius_;
    return boundsKnown_;
}

void InstancedMesh::BallRound(const Vector3& lo, const Vector3& hi, const InstanceData* copies, uint32_t count, Vector3& centre, float& radius) {
    // Each copy's ball (its box's middle moved, the box's half diagonal times its largest scale),
    // the box round those, the ball round that.
    const Vector3 mid  = 0.5f * (lo + hi);
    const float   half = 0.5f * glm::length(hi - lo);
    Vector3       low(1e30f), high(-1e30f);
    for (uint32_t i = 0; i < count; ++i) {
        const Matrix4& m = copies[i].Transform;
        const Vector3  c = Vector3(m * Vector4(mid, 1.0f));
        const float    r = half * glm::max(glm::max(glm::length(Vector3(m[0])), glm::length(Vector3(m[1]))), glm::length(Vector3(m[2])));
        low = glm::min(low, c - Vector3(r)), high = glm::max(high, c + Vector3(r));
    }
    centre = count > 0 ? 0.5f * (low + high) : Vector3(0.0f);
    radius = count > 0 ? 0.5f * glm::length(high - low) : 0.0f;
}

void InstancedMesh::UpdateInstance(uint32_t index, const InstanceData& data) {
    if (index >= currentInstanceCount_) {
        SE_LOG_WARN("Instance index {} out of range (count={})", index, currentInstanceCount_);
        return;
    }

    instanceBuffer_->SetSubData(&data, index * InstanceData::GetStride(),
                                InstanceData::GetStride());
    if (index < instances_.size()) instances_[index] = data;
    ++version_, boundsDirty_ = true;
}

void InstancedMesh::Draw(const std::shared_ptr<Material>& material) {
    if (currentInstanceCount_ == 0) return;
    if (!material) {
        SE_LOG_WARN("InstancedMesh::Draw called with null material");
        return;
    }

    material->Bind();
    RenderCommand::DrawIndexedInstanced(instancedVA_.get(), currentInstanceCount_);
}

void InstancedMesh::DrawWithoutMaterial() {
    if (currentInstanceCount_ == 0) return;
    RenderCommand::DrawIndexedInstanced(instancedVA_.get(), currentInstanceCount_);
}

}  // namespace se
