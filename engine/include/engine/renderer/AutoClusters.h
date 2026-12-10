#pragma once
/**
 * AutoClusters.h - Every static mesh drawn as cluster geometry (ClusterRenderer.h), with nothing
 * asked of whoever draws it.
 *
 * SceneRenderer::Submit hands each mesh it is given here first. The first time a mesh is seen, its
 * vertices and indices (the copies its buffers kept: VertexBuffer::CpuCopy) are read as model.vert
 * reads them, location by location (position, normal, uv, tangent, bitangent, lightmap uv), and its
 * clusters are built on a worker thread (ClusterMesh::Build, kept in the DiskCache). Until they are
 * ready the mesh is drawn as before. From then on each copy is placed in the ClusterRenderer with
 * the look it was submitted with, and drawn in every pass with its detail chosen cluster by
 * cluster on the GPU; the copies of the buffers are let go.
 *
 * Never made cluster geometry: a mesh whose vertices change (VertexBuffer::IsDynamic), one laid out
 * otherwise than model.vert reads, one without indices or with an instance buffer, a coarser level
 * of another (AutoLod: the whole mesh is made instead), one of fewer triangles than MinTriangles,
 * and one first submitted with a look below.
 * Drawn as before though it is cluster geometry: a copy fading between two levels, glass and water,
 * an impostor's card, foliage (thin pieces: MeshLod::Thin and impostors do better), and a material
 * whose shader does not read cluster_fetch.glsl. Skinned meshes do not come through here.
 *
 * SE_AUTO_CLUSTERS=0 (or SetEnabled(false) before any mesh is made) turns it off; SE_CLUSTERS=0
 * turns cluster geometry off altogether. SE_AUTO_CLUSTER_MIN: the fewest triangles (1).
 * SE_AUTO_CLUSTER_LOG=1 prints each mesh made and each refused, and why.
 */
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <glm.hpp>

#include "engine/renderer/ClusterMesh.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/resources/ModelData.h"

namespace se {

class Shader;
class ThreadPool;
class VertexArray;

struct AutoClusterStats {
    enum Reason { kNoIndices, kDynamic, kLayout, kInstanced, kSmall, kNoCopy, kEmpty, kLevel, kLook, kReasons };
    uint32_t Ready = 0, Building = 0, Refused = 0;  // meshes
    uint32_t RefusedBy[kReasons] = {};
    uint64_t Triangles = 0;                         // of the meshes ready, whole
    uint32_t Placed = 0, Declined = 0;              // the last frame's submissions: as clusters, as before
    static const char* ReasonName(int reason);
};

class AutoClusters {
   public:
    AutoClusters();
    ~AutoClusters();
    AutoClusters(const AutoClusters&)            = delete;
    AutoClusters& operator=(const AutoClusters&) = delete;

    static bool      Enabled();  // SE_AUTO_CLUSTERS=0 or SE_CLUSTERS=0: false
    static void      SetEnabled(bool on);
    static uint32_t& MinTriangles();
    // Whether `mesh` is or may yet be cluster geometry: the render system then submits the whole
    // mesh, never one of its coarser levels.
    static bool Wanted(const VertexArray& mesh);
    // A mesh's VertexArray is gone (its destructor): its cluster geometry goes at the next Update
    // (if the ClusterRenderer is still of that `generation`).
    static void Forget(int mesh, uint32_t generation);

    // A copy of `mesh` this frame, drawn with `look`: true when it was placed as cluster geometry
    // (nothing more to do), false when it is to be drawn as it is.
    bool Place(ClusterRenderer& clusters, const std::shared_ptr<VertexArray>& mesh, const ClusterRenderer::Look& look, const glm::mat4& world,
               bool castsShadows);
    // Once a frame, before anything is placed: the meshes gone removed, the builds done handed over.
    void Update(ClusterRenderer& clusters);
    // (Tests.) Until every build started is done, then Update.
    void Finish(ClusterRenderer& clusters);
    const AutoClusterStats& Stats() const { return stats_; }

   private:
    struct Built {
        ClusterMesh              mesh;
        std::vector<ModelVertex> vertices;
        std::vector<glm::vec2>   lightUVs;  // empty: none
        double                   ms = 0.0;
    };
    struct Job {
        std::weak_ptr<VertexArray> array;
        std::shared_ptr<Material>  shading;
        std::future<Built>         result;
        uint64_t                   triangles = 0;
    };
    void Start(const std::shared_ptr<VertexArray>& mesh, const std::shared_ptr<Material>& shading);
    void Refuse(VertexArray& mesh, AutoClusterStats::Reason why, uint64_t triangles);
    bool LookFits(const ClusterRenderer::Look& look);
    void HandOver(ClusterRenderer& clusters, bool all);

    std::unique_ptr<ThreadPool>                   pool_;
    std::vector<Job>                              jobs_;
    std::unordered_map<const Shader*, bool>       readsClusters_;
    AutoClusterStats                              stats_;
    double                                        lastHandOver_ = 0.0;
};

}  // namespace se
