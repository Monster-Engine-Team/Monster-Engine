#pragma once
/**
 * AutoClusters.h - Every static mesh drawn as cluster geometry (ClusterRenderer.h), with nothing
 * asked of whoever draws it.
 *
 * SceneRenderer::Submit hands each mesh it is given here first. The first time a mesh is seen, its
 * vertices and indices (the copies its buffers kept: VertexBuffer::CpuCopy) are read as model.vert
 * reads them, location by location (position, normal, uv, tangent, bitangent, baked light's uv), and its
 * clusters are built on a worker thread (ClusterMesh::Build, kept in the DiskCache). Until they are
 * ready the mesh is drawn as before. From then on each copy is placed in the ClusterRenderer with
 * the look it was submitted with, and drawn in every pass with its detail chosen cluster by
 * cluster on the GPU; its own buffers leave the GPU (BufferParking.h).
 *
 * Never made cluster geometry: a mesh whose vertices change (VertexBuffer::IsDynamic), one laid out
 * otherwise than model.vert reads, one without indices or with an instance buffer, a coarser level
 * of another (AutoLod: the whole mesh is made instead), one of fewer triangles than MinTriangles,
 * and one first submitted with a look below.
 * Drawn as before though it is cluster geometry: a copy fading between two levels, glass and water,
 * an impostor's card, foliage (thin pieces: MeshLod::Thin and impostors do better), and a material
 * whose shader does not read cluster_fetch.glsl.
 *
 * Skinned meshes (an experiment, SE_SKINNED_CLUSTERS=1 or SetSkinnedEnabled): a SkinnedMesh keeps
 * its bind pose (SkinnedClusterSource) when it is made; the render system places each copy with
 * its bone matrices (PlaceSkinned), and its clusters are built the same way, each vertex with its
 * four bones and weights (the simplifier does not weigh them: a vertex kept keeps its own, as
 * Unreal's Nanite does). Until they are ready, and when this is off, the mesh is drawn as before.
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

#include "engine/renderer/BufferParking.h"
#include "engine/renderer/ClusterMesh.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/ModelData.h"

namespace se {

class Shader;
class ThreadPool;
class VertexArray;
class PlantSway;
struct LeafVoxelMesh;

// A skinned mesh's bind pose, kept from when the SkinnedMesh is made until its clusters are built,
// and where they are. Its clusters go when it does.
struct SkinnedClusterSource {
    std::vector<SkinnedVertex> vertices;
    std::vector<uint32_t>      indices;
    VertexArray::ClusterSlot   slot;
    SkinnedClusterSource() = default;
    SkinnedClusterSource(const SkinnedClusterSource&)            = delete;
    SkinnedClusterSource& operator=(const SkinnedClusterSource&) = delete;
    ~SkinnedClusterSource();
};

struct AutoClusterStats {
    enum Reason { kNoIndices, kDynamic, kLayout, kInstanced, kSmall, kNoCopy, kEmpty, kLevel, kLook, kReasons };
    uint32_t Ready = 0, Building = 0, Refused = 0;  // meshes
    uint32_t SkinnedMade = 0, SkinnedPlaced = 0;    // skinned meshes made; the last frame's skinned copies placed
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
    static bool      SkinnedEnabled();  // SE_SKINNED_CLUSTERS=1 (and Enabled)
    static void      SetSkinnedEnabled(bool on);
    static uint32_t& MinTriangles();
    // A skinned vertex's bones and weights as the cluster fetch reads them: four bone numbers a
    // byte each, four weights a byte each summing to 255 (bones past 255 and weights of nothing
    // left out, the rest scaled to the whole). No weight at all: 0 (drawn as the bind pose).
    static glm::uvec2 PackSkin(const SkinnedVertex& v);
    // Whether `mesh` is or may yet be cluster geometry: the render system then submits the whole
    // mesh, never one of its coarser levels.
    static bool Wanted(const VertexArray& mesh);
    // A mesh's VertexArray is gone (its destructor): its cluster geometry goes at the next Update
    // (if the ClusterRenderer is still of that `generation`).
    static void Forget(int mesh, uint32_t generation);

    // A copy of `mesh` this frame, drawn with `look`: true when it was placed as cluster geometry
    // (nothing more to do), false when it is to be drawn as it is.
    bool LookFits(const ClusterRenderer::Look& look);  // whether what is drawn with it can be clusters
    void CountPlaced(size_t copies) { stats_.Placed += static_cast<uint32_t>(copies); }
    bool Place(ClusterRenderer& clusters, const std::shared_ptr<VertexArray>& mesh, const ClusterRenderer::Look& look, const glm::mat4& world,
               bool castsShadows);
    // The same for a skinned mesh's copy, posed by `bones` and kept within `worldSphere`
    // (ClusterRenderer::PlaceSkinned). `pose`: 0 for a model's first mesh this frame, then what it
    // was set to (its bones are handed over once for all of the model's meshes).
    bool PlaceSkinned(ClusterRenderer& clusters, const std::shared_ptr<SkinnedClusterSource>& mesh, const ClusterRenderer::Look& look, const glm::mat4& world,
                      const glm::mat4* bones, size_t boneCount, uint32_t& pose, const glm::vec4& worldSphere, bool castsShadows);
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
        std::vector<glm::uvec2>  skin;      // empty: not skinned
        double                   ms = 0.0;
        bool                     voxels = false;  // LeafVoxels: the last vertices are voxels
        std::vector<uint32_t>      follows;  // ... and the bones of each (PlantBones::Pack)
        std::shared_ptr<PlantSway> sway;     // the plant's, if it has bones
    };
    struct Job {
        std::weak_ptr<VertexArray>          array;  // one of the two
        std::weak_ptr<SkinnedClusterSource> skinned;
        std::shared_ptr<Material>  shading;
        std::shared_future<std::vector<Built>> result;    // of a plant: shared by its parts' jobs
        size_t                     part      = 0;         // ... which is this one's
        uint64_t                   triangles = 0;
        bool                       keepsLeaves = false;   // VertexArray::KeepsLeaves
    };
    // A mesh's vertices as model.vert would read them.
    struct Source {
        std::vector<ModelVertex> vertices;
        std::vector<glm::vec2>   lightUVs;
        std::vector<uint32_t>    indices;
    };
    // kReasons: read.
    static AutoClusterStats::Reason Read(const VertexArray& mesh, Source& out);
    static std::vector<Built>       BuildPlant(std::vector<Source>& parts);
    static void                     GiveBones(const std::vector<Source>& parts, const std::vector<LeafVoxelMesh>& made, std::vector<Built>& out);
    // The bones of the plant at `world` this frame, the same for all its parts.
    struct Swayed {
        const PlantSway* plant = nullptr;
        glm::mat4        world{1.0f};
        uint32_t         pose  = 0;
        float            reach = 0.0f;
    };
    const Swayed& Sway(ClusterRenderer& clusters, const std::shared_ptr<PlantSway>& plant, const glm::mat4& world);
    // With voxels far off if the parts of its model, or it alone, are a plant. False: they cannot be.
    bool StartPlant(const std::shared_ptr<VertexArray>& mesh, const ClusterRenderer::Look& look);
    void Start(const std::shared_ptr<VertexArray>& mesh, const ClusterRenderer::Look& look);
    void StartSkinned(const std::shared_ptr<SkinnedClusterSource>& mesh, const std::shared_ptr<Material>& shading);
    // `keepCharts`: no coarser triangle reaches over the edge of a chart of `lightUVs`.
    void Submit(Job job, std::shared_ptr<std::vector<ModelVertex>> vertices, std::shared_ptr<std::vector<glm::vec2>> lightUVs, bool keepCharts,
                std::shared_ptr<std::vector<glm::uvec2>> skin, std::shared_ptr<std::vector<uint32_t>> indices);
    void Refuse(VertexArray::ClusterSlot& slot, AutoClusterStats::Reason why, uint64_t triangles);
    void HandOver(ClusterRenderer& clusters, bool all);

    std::unique_ptr<ThreadPool>                   pool_;
    std::vector<Job>                              jobs_;
    BufferParking                                 parking_;
    std::unordered_map<const Shader*, bool>       readsClusters_;
    std::unordered_multimap<size_t, Swayed>       swayed_;  // this frame's
    AutoClusterStats                              stats_;
    double                                        lastHandOver_ = 0.0;
};

}  // namespace se
