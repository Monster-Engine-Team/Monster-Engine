#include "engine/renderer/OcclusionCuller.h"

#include <algorithm>
#include <glad/glad.h>

#include <gtc/matrix_transform.hpp>

#include "engine/Log.h"
#include "engine/perf/FrameLog.h"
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

void OcclusionCuller::Shutdown() {
    if (!initialized_) return;

    SE_LOG_INFO("Shutting down OcclusionCuller");

    activeQueries_.clear();
    current_ = nullptr;
    stableView_ = false;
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
    const auto it = activeQueries_.find(objectId);
    return it == activeQueries_.end() || !it->second.submitted || !it->second.hidden || it->second.ambiguous;
}

void OcclusionCuller::BeginQuery(uint32_t objectId) {
    current_ = nullptr;
    if (!enabled_ || !queryPool_ || !initialized_ || !stableView_) return;
    auto& test = activeQueries_[objectId];
    // IDs derive from centers and can alias. Never hide either object on a collision.
    if (test.submitted) {
        test.ambiguous = true;
        return;
    }
    auto& query = test.queries[slot_];
    if (!query) query = queryPool_->Acquire();
    if (!query) return;
    test.submitted = true;
    current_ = &test;
    query->Begin();
    ++queriesIssued_;
}

void OcclusionCuller::RenderBoundingBox(const Vector3& center, const Vector3& halfExtents) {
    if (!current_ || !boundingBoxVA_ || !occlusionShader_ || !initialized_) return;
    if (current_->center != center || current_->halfExtents != halfExtents) {
        current_->hidden = false;
        current_->samples = 0;
    }
    current_->center = center;
    current_->halfExtents = halfExtents;
    current_->samples = std::min(kHistory, current_->samples + 1);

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
    if (current_) current_->queries[slot_]->End();
    current_ = nullptr;
}

void OcclusionCuller::BeginFrame() {
    BeginFrame(viewProj_, 0, 0, false);
}

void OcclusionCuller::BeginFrame(const Matrix4& unjittered, int width, int height, bool depthChanged) {
    if (!queryPool_) return;
    current_ = nullptr;
    stableView_ = enabled_ && !depthChanged && previousView_ == unjittered && previousWidth_ == width && previousHeight_ == height;
    previousView_ = unjittered;
    previousWidth_ = width;
    previousHeight_ = height;
    for (auto it = activeQueries_.begin(); it != activeQueries_.end();) {
        auto& test = it->second;
        if (!stableView_ || !test.submitted || test.ambiguous) {
            for (auto& query : test.queries)
                if (query) queryPool_->Release(std::move(query));
            it = activeQueries_.erase(it);
        } else {
            test.submitted = false;
            ++it;
        }
    }
    if (stableView_) CollectResults();
    slot_ = (slot_ + 1) % kHistory;
}

void OcclusionCuller::CollectResults() {
    if (!enabled_ || !initialized_) return;
    uint32_t ready = 0;
    for (auto& [id, test] : activeQueries_) {
        test.hidden = false;
        uint32_t hidden = 0;
        // Prefer last frame. On a queued backend the newest published answer may be older.
        // A missing answer between two samples breaks the streak.
        for (uint32_t age = 0; age < test.samples; ++age) {
            auto& query = test.queries[(slot_ + kHistory - age) % kHistory];
            if (!query || !query->IsResultAvailable()) {
                if (hidden) break;
                continue;
            }
            if (!hidden) ++ready;
            if (query->GetResult() != 0) break;
            if (++hidden == 2) {
                test.hidden = true;
                ++occludedCount_;
                break;
            }
        }
    }
    auto& log = perf::FrameLog::Get();
    log.Count("occlusion: ready", ready);
    log.Count("occlusion: hidden", occludedCount_);
}

}  // namespace se
