#pragma once
/**
 * ClusterRenderer.h - Draws cluster geometry (ClusterMesh), its levels chosen on the GPU per
 * cluster, per copy, every frame (docs/renderer/ClusterGeometry.md).
 *
 * A mesh is added once (Add: its vertices, its clusters, a material for each of its materials);
 * its copies are placed every frame (Place). Select then runs on the GPU (shaders/core/
 * cluster_select.comp): every cluster of every copy is tested as Unreal's Nanite tests it, its own
 * error under a pixel and the error of what its group was simplified into not, seen from the
 * camera; what is outside the view is left out; what is left is listed per material. Each
 * material is then drawn with one glDrawArraysIndirect, a copy (instance) a cluster, its vertices
 * read by the vertex shader itself (shaders/include/cluster_fetch.glsl). The scene's own shaders
 * do the rest: a cluster mesh is lit, shadowed and shaded as any other mesh.
 *
 * Two lists are made each frame: what the camera sees, and what casts shadows (every copy that
 * casts, within the shadow's reach of the eye; its levels still chosen from the camera, so a
 * shadow has the shape of what casts it).
 *
 * SceneRenderer owns one (SceneRenderer::Clusters()) and submits a material list as it submits
 * any mesh. SE_CLUSTERS=0 turns the whole of it off: nothing placed is drawn.
 */
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <glm.hpp>

#include "engine/renderer/ClusterMesh.h"

namespace se {

class ComputeShader;
class Material;
class Shader;
struct TextureMaterial;
class VertexArray;
struct ModelVertex;

class ClusterRenderer {
   public:
    // One material of one mesh: one indirect draw a pass.
    struct Bucket {
        int                              Mesh = -1;
        std::shared_ptr<Material>        Shading;  // the scene pass's (its shader, its maps)
        std::shared_ptr<TextureMaterial> Look;
    };
    // What the last Select chose (ReadStats: read back from the GPU).
    struct Stats {
        uint32_t Copies = 0;            // placed
        uint64_t Tested = 0;            // clusters of the copies placed
        uint64_t FullTriangles = 0;     // the copies' triangles, every one whole
        uint32_t Clusters = 0, Triangles = 0;              // the camera's list
        uint32_t ShadowClusters = 0, ShadowTriangles = 0;  // the shadows' list
        bool     Overflow = false;      // a list was longer than it had room for (some clusters not drawn)
        uint32_t CpuClusters = 0;       // the camera's list as CpuSelect works it out
        uint64_t CpuTriangles = 0;
    };

    ClusterRenderer();
    ~ClusterRenderer();
    ClusterRenderer(const ClusterRenderer&)            = delete;
    ClusterRenderer& operator=(const ClusterRenderer&) = delete;

    static bool Enabled();  // SE_CLUSTERS=0: false

    // A mesh: its vertices (the clusters' triangles index them), its clusters, and for each of its
    // materials (ClusterMeshCluster::Material) the scene material and look it is drawn with.
    // Returns its number, -1 if it has nothing to draw.
    int Add(const ModelVertex* vertices, size_t vertexCount, const ClusterMesh& mesh, const std::vector<std::shared_ptr<Material>>& shading,
            const std::vector<std::shared_ptr<TextureMaterial>>& looks);
    void Clear();  // every mesh gone (their numbers no longer mean anything)
    // A copy of `mesh` drawn this frame.
    void   Place(int mesh, const glm::mat4& world, bool castsShadows = true);
    size_t Copies() const { return copies_.size(); }
    void   BeginScene();  // the last frame's copies go

    // Chooses, on the GPU, what is drawn this frame: after every copy is placed, before any pass.
    // `shadowReach`: how far from the eye a cluster can still cast a shadow that is drawn.
    void Select(const glm::mat4& view, const glm::mat4& projection, float viewportHeight, float shadowReach);
    // The material lists with copies this frame, and what each is.
    const std::vector<int>& Lists() const { return drawnBuckets_; }
    const Bucket&           GetBucket(int b) const { return buckets_[static_cast<size_t>(b)]; }
    // Draws list `bucket` with `shader` (bound, its pass's uniforms set): the shadows' clusters or the camera's.
    void Draw(Shader& shader, int bucket, bool shadow);
    // A vertex array that stands for a list in a submission (it draws nothing of its own).
    const std::shared_ptr<VertexArray>& Stub();

    Stats ReadStats();  // waits for the GPU: for tools and tests
    // The next Select reads its lists back (waiting for the GPU) and checks them on the CPU;
    // TakeReport then hands the numbers over, once.
    void RequestReport() { reportAsked_ = true; }
    bool TakeReport(Stats& out);
    // The camera's list as the CPU works it out, the same tests in the same order (what Select
    // should have chosen: a check of the GPU's): clusters, triangles.
    std::pair<uint32_t, uint64_t> CpuSelect(const glm::mat4& view, const glm::mat4& projection, float viewportHeight) const;
    // How many pixels an error may cover (1: under one, as Unreal's r.Nanite.MaxPixelsPerEdge).
    static float& Pixels();
    // The debug view, as Nanite's: each drawn triangle (1), cluster (2) or group (3) a flat colour
    // of its own, or each level a colour of a ramp (4: level 0 blue, then cyan, green, yellow,
    // red); 0 off. SE_CLUSTER_VIEW sets it at the start. In the scene pass (model.frag).
    enum ViewMode { kViewOff, kViewTriangles, kViewClusters, kViewGroups, kViewLevels, kViewModes };
    static int&        View();
    static const char* ViewName(int mode);

   private:
    struct GpuVertex {
        glm::vec4 posU, normalV, tangent;
    };
    struct GpuCluster {
        glm::vec4 bounds, lodBounds, groupLodBounds;
        glm::vec2 errors;
        uint32_t  firstIndex, packed;
    };
    struct GpuCopy {
        glm::mat4  world;
        glm::uvec4 mesh;
        glm::vec4  sphere;
    };
    struct MeshInfo {
        uint32_t  firstCluster = 0, clusterCount = 0, firstBucket = 0, bucketCount = 0, leafClusters = 0;
        uint64_t  triangles = 0;
        glm::vec4 sphere{0.0f};  // around all of it, in its own space
    };
    struct List {  // one of the two each frame: what the camera sees, what casts shadows
        uint32_t visible = 0, buckets = 0, commands = 0, draws = 0;  // GL buffers
        size_t   capacity = 0, bucketCapacity = 0;
    };
    void Upload();
    void Grow(List& list, size_t capacity, size_t limit);
    void Run(List& list, bool shadow, const glm::mat4& view, float lodScale, float nearPlane, const glm::vec4* planes, const glm::vec3& eye, float reach);

    std::vector<GpuVertex>  vertices_;
    std::vector<uint32_t>   indices_;
    std::vector<GpuCluster> clusters_;
    std::vector<MeshInfo>   meshes_;
    std::vector<Bucket>     buckets_;
    std::vector<GpuCopy>    copies_;
    std::vector<uint8_t>    bucketUsed_;
    std::vector<int>        drawnBuckets_;
    bool                    dirty_ = false, reportAsked_ = false, reportReady_ = false;
    Stats                   report_;
    uint32_t                vertexBuf_ = 0, indexBuf_ = 0, clusterBuf_ = 0, copyBuf_ = 0;
    List                    lists_[2];
    uint64_t                tested_ = 0, fullTriangles_ = 0, leafTotal_ = 0;
    std::shared_ptr<ComputeShader> select_;
    std::shared_ptr<VertexArray>   stub_;
};

}  // namespace se
