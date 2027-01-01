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

    // UvDensity.h, worked out the first time it is asked for.
    float UvPerUnit();

    // Coarser levels of this mesh (AutoLod.h): each a vertex array over the same vertex buffers
    // with a shorter list of triangles. `errors`: how far each surface strays from this one's, in
    // the mesh's units, this mesh's own (0) first, so one longer than `levels`. The render system
    // draws the coarsest one that cannot be told from this at the distance it is seen from. None:
    // always drawn as it is.
    void SetLods(std::vector<std::shared_ptr<VertexArray>> levels, std::vector<float> errors) {
        lods_      = std::move(levels);
        lodErrors_ = std::move(errors);
    }
    const std::vector<std::shared_ptr<VertexArray>>& Lods() const { return lods_; }
    const std::vector<float>&                        LodErrors() const { return lodErrors_; }

    // This mesh as cluster geometry (AutoClusters.h): where its making is, and its number in the
    // scene's ClusterRenderer once made.
    struct ClusterSlot {
        enum State : uint8_t { kUnseen, kBuilding, kReady, kRefused };
        State    state      = kUnseen;
        int      mesh       = -1;
        uint32_t generation = 0;  // the ClusterRenderer's (ClusterRenderer::Generation) when it was made
        std::shared_ptr<class PlantSway> sway;  // of a plant with bones: one for all its parts (Wind.h)
    };
    // The parts of one model, always drawn together in one place: made into one plant's voxels (LeafVoxels.h).
    struct ClusterParts {
        std::vector<std::weak_ptr<VertexArray>> all;
    };
    void                                 SetParts(std::shared_ptr<ClusterParts> parts) { parts_ = std::move(parts); }
    const std::shared_ptr<ClusterParts>& Parts() const { return parts_; }

    // Of a model that is never drawn from far away: a crown in it keeps all its leaves as cluster geometry (ClusterMeshInput::Whole).
    void KeepLeaves() { keepsLeaves_ = true; }
    bool KeepsLeaves() const { return keepsLeaves_; }

    ClusterSlot&       Cluster() { return cluster_; }
    const ClusterSlot& Cluster() const { return cluster_; }

    // Where each copy of the mesh was drawn this frame and the last, for how many frames it has stood
    // there and whether it has moved lately (SceneRenderer::TrackMover).
    struct PlacesKept {
        struct One {
            glm::mat4 world{1.0f};
            int       frames = 0;
            bool      moves  = false;
        };
        std::vector<One> now, was;
        uint64_t         frame = 0;
        void             Turn(uint64_t to) {  // the frame's list starts, if it has not
            if (frame == to) return;
            was.swap(now);
            now.clear();
            if (frame + 1 != to) was.clear();
            frame = to;
        }
    };
    PlacesKept& Places() { return places_; }

   private:
    PlacesKept                                 places_;
    glm::vec3                                  boundsMin_{0.0f}, boundsMax_{0.0f};
    bool                                       hasBounds_ = false;
    float                                      uvPerUnit_ = -1.0f;  // under 0: not asked for
    uint32_t                                   rendererId_;
    uint32_t                                   vertexBufferIndex_ = 0;
    std::vector<std::shared_ptr<VertexBuffer>> vertexBuffers_;
    std::shared_ptr<IInstanceBuffer>           instanceBuffer_;
    std::shared_ptr<IndexBuffer>               indexBuffer_;
    std::vector<std::shared_ptr<VertexArray>>  lods_;
    std::vector<float>                         lodErrors_;
    ClusterSlot                                cluster_;
    bool                                       keepsLeaves_ = false;
    std::shared_ptr<ClusterParts>              parts_;
};

}  // namespace se
