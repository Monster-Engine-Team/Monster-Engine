#include "engine/renderer/OcclusionCuller.h"

#include <glad/glad.h>

#include <gtc/matrix_transform.hpp>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/RenderCommand.h"

namespace {

// Minimal shader for bounding box depth testing
const char* kOcclusionVertexShader = R"(#version 330 core
layout(location = 0) in vec3 a_Position;

uniform mat4 uMVP;

void main() {
    gl_Position = uMVP * vec4(a_Position, 1.0);
}
)";

const char* kOcclusionFragmentShader = R"(#version 330 core
void main() {
    // Depth-only pass, no color output needed
}
)";

// Unit cube vertices (-0.5 to 0.5)
const float kCubeVertices[] = {
    -0.5f, -0.5f, 0.5f,  0.5f, -0.5f, 0.5f,  0.5f, 0.5f, 0.5f,  -0.5f, 0.5f, 0.5f,
    -0.5f, -0.5f, -0.5f, 0.5f, -0.5f, -0.5f, 0.5f, 0.5f, -0.5f, -0.5f, 0.5f, -0.5f,
};

const uint32_t kCubeIndices[] = {
    0, 1, 2, 2, 3, 0,  // Front
    1, 5, 6, 6, 2, 1,  // Right
    5, 4, 7, 7, 6, 5,  // Back
    4, 0, 3, 3, 7, 4,  // Left
    3, 2, 6, 6, 7, 3,  // Top
    4, 5, 1, 1, 0, 4,  // Bottom
};

}  // namespace

namespace se {

OcclusionCuller::OcclusionCuller() {}

OcclusionCuller::~OcclusionCuller() {
    if (initialized_) { Shutdown(); }
}

void OcclusionCuller::Init() {
    if (initialized_) return;

    SE_LOG_INFO("Initializing OcclusionCuller");

    // Create query pool
    queryPool_ = CreateOcclusionQueryPool(256);

    // Create bounding box VAO
    boundingBoxVA_ = std::make_shared<VertexArray>();
    auto vb        = std::make_shared<VertexBuffer>(kCubeVertices, sizeof(kCubeVertices));
    vb->SetLayout({{ShaderDataType::Float3, "a_Position"}});
    boundingBoxVA_->AddVertexBuffer(vb);
    auto ib = std::make_shared<IndexBuffer>(kCubeIndices, sizeof(kCubeIndices) / sizeof(uint32_t));
    boundingBoxVA_->SetIndexBuffer(ib);

    // Create occlusion test shader
    occlusionShader_ = std::make_shared<Shader>(kOcclusionVertexShader, kOcclusionFragmentShader);
    if (!occlusionShader_ || occlusionShader_->getID() == 0) {
        SE_LOG_ERROR("Failed to create occlusion shader");
        return;
    }

    initialized_ = true;
    SE_LOG_INFO("OcclusionCuller initialized successfully");
}

void OcclusionCuller::UsePool(std::unique_ptr<OcclusionQueryPool> pool) {
    queryPool_   = std::move(pool);
    initialized_ = true;
}

void OcclusionCuller::Shutdown() {
    if (!initialized_) return;

    SE_LOG_INFO("Shutting down OcclusionCuller");

    pending_.clear(), open_.reset();
    known_.clear();
    boundingBoxVA_.reset();
    occlusionShader_.reset();
    queryPool_.reset();

    initialized_ = false;
}

void OcclusionCuller::SetViewProjection(const Matrix4& viewProj) {
    viewProj_ = viewProj;
    frustum_.ExtractPlanes(viewProj);
}

bool OcclusionCuller::IsSphereVisible(const Vector3& center, float radius) const {
    return frustum_.IsSphereInside(center, radius);
}

bool OcclusionCuller::IsAABBVisible(const Vector3& min, const Vector3& max) const {
    return frustum_.IsBoxInside(min, max);
}

bool OcclusionCuller::WasVisibleLastFrame(uint32_t objectId) const {
    const auto it = known_.find(objectId);
    return it == known_.end() || it->second.visible;
}

void OcclusionCuller::BeginQuery(uint32_t objectId) {
    if (!enabled_ || !queryPool_ || !initialized_) return;

    Known& known = known_.try_emplace(objectId, Known{true, frame_, frame_}).first->second;
    known.asked  = frame_;
    open_ = queryPool_->Acquire();
    if (!open_) return;
    open_->Begin();
    pending_.push_back({objectId, frame_, open_});
    queriesIssued_++;
}

void OcclusionCuller::RenderBoundingBox(const Vector3& center, const Vector3& halfExtents) {
    if (!open_ || !boundingBoxVA_ || !occlusionShader_ || !initialized_) return;

    // Create model matrix for the bounding box
    Matrix4 model = glm::translate(Matrix4(1.0f), center);
    model         = glm::scale(model, halfExtents * 2.0f);
    Matrix4 mvp   = viewProj_ * model;

    occlusionShader_->bind();
    occlusionShader_->setMat4("uMVP", mvp);

    // Disable color and depth writes - we only want to test against existing depth
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glDepthMask(GL_FALSE);

    RenderCommand::DrawIndexed(boundingBoxVA_.get());

    // Restore state
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
}

void OcclusionCuller::EndQuery() {
    if (!enabled_ || !initialized_) return;

    if (open_) open_->End();
    open_.reset();
}

void OcclusionCuller::BeginFrame() {
    if (!queryPool_) return;  // Not initialized yet
    ++frame_;
    CollectResults();  // (first: an object whose answer came is asked about again in this frame)
    // What was not asked about in the last frame (out of view, or gone) is taken as seen when it comes back.
    std::erase_if(known_, [&](const auto& k) { return k.second.asked + 1 < frame_; });
}

void OcclusionCuller::CollectResults() {
    if (!enabled_ || !initialized_) return;

    // (Oldest first: the last answer read of an object is the one that holds.)
    std::erase_if(pending_, [&](const Pending& p) {
        if (!p.query->IsResultAvailable()) return false;
        const bool visible = p.query->GetResult() > 0;
        // (An answer from before the object was last out of view is of a view it has left.)
        if (const auto k = known_.find(p.object); k != known_.end() && p.frame >= k->second.since) k->second.visible = visible;
        if (!visible) occludedCount_++;
        queryPool_->Release(p.query);
        return true;
    });
}

}  // namespace se
