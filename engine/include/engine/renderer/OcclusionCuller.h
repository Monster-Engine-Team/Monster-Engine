#pragma once

#include <glm.hpp>
#include <memory>
#include <unordered_map>
#include <vector>

#include "engine/renderer/Frustum.h"
#include "engine/renderer/OcclusionQuery.h"
#include "engine/renderer/VertexArray.h"

namespace se {

class Shader;

/**
 * OcclusionCuller - GPU-based occlusion culling using hardware queries.
 *
 * Each object's box is tested against the depth of the frame it is asked in. The answer is read when the
 * GPU has it, some frames later, and never waited for: waiting held the CPU for the whole frame's GPU work.
 * Until an answer comes an object counts as seen; one that was hidden shows that many frames late.
 */
class OcclusionCuller {
   public:
    OcclusionCuller();
    ~OcclusionCuller();

    OcclusionCuller(const OcclusionCuller&)            = delete;
    OcclusionCuller& operator=(const OcclusionCuller&) = delete;

    void Init();
    // In place of Init, for checks without a graphics device: queries of the caller's own, no boxes drawn.
    void UsePool(std::unique_ptr<OcclusionQueryPool> pool);
    void Shutdown();

    // Set the view-projection matrix for frustum extraction
    void SetViewProjection(const Matrix4& viewProj);

    // Get the frustum for external frustum culling
    const Frustum& GetFrustum() const {
        return frustum_;
    }

    // Test if a bounding sphere is visible (frustum only, fast)
    bool IsSphereVisible(const Vector3& center, float radius) const;

    // Test if an AABB is visible (frustum only, fast)
    bool IsAABBVisible(const Vector3& min, const Vector3& max) const;

    // What the last answer read said of the object; true while there is none, or it was not asked about last frame.
    bool WasVisibleLastFrame(uint32_t objectId) const;

    // Begin occlusion query for an object's bounding box
    void BeginQuery(uint32_t objectId);

    // Render bounding box for the current query
    void RenderBoundingBox(const Vector3& center, const Vector3& halfExtents);

    // End current query
    void EndQuery();

    // Takes the answers the GPU has by now. Never waits.
    void CollectResults();

    // Reset for new frame
    void BeginFrame();

    // Get current view-projection matrix
    const Matrix4& GetViewProjection() const {
        return viewProj_;
    }

    // Statistics
    uint32_t GetQueriesIssued() const {
        return queriesIssued_;
    }
    uint32_t GetOccludedCount() const {
        return occludedCount_;
    }

    void ResetStats() {
        queriesIssued_ = 0;
        occludedCount_ = 0;
    }

    // Enable/disable occlusion culling
    void SetEnabled(bool enabled) {
        enabled_ = enabled;
    }
    bool IsEnabled() const {
        return enabled_;
    }

   private:
    Frustum                             frustum_;
    Matrix4                             viewProj_{1.0f};
    std::unique_ptr<OcclusionQueryPool> queryPool_;

    // Bounding box for occlusion tests
    std::shared_ptr<VertexArray> boundingBoxVA_;
    std::shared_ptr<Shader>      occlusionShader_;

    struct Known {
        bool     visible = true;
        uint64_t since   = 0;  // the first of the frames in a row BeginQuery named it in
        uint64_t asked   = 0;  // ... and the last
    };
    struct Pending {
        uint32_t                         object = 0;
        uint64_t                         frame  = 0;
        std::shared_ptr<IOcclusionQuery> query;
    };
    std::unordered_map<uint32_t, Known> known_;
    std::vector<Pending>                pending_;  // queries without an answer yet, oldest first
    std::shared_ptr<IOcclusionQuery>                               open_;     // between BeginQuery and EndQuery
    uint64_t                                                       frame_ = 0;

    // Statistics
    uint32_t queriesIssued_ = 0;
    uint32_t occludedCount_ = 0;

    bool enabled_     = true;
    bool initialized_ = false;
};

}  // namespace se
