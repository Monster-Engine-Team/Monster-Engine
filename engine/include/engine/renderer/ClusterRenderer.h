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
 *
 * A copy may be drawn with a look of its own (Place with a Look): each mesh then has a material
 * list for each look it is placed with, made the first time. AutoClusters (AutoClusters.h) adds
 * every static mesh the scene submits this way.
 *
 * A skinned mesh (Add with each vertex's bones) is placed with its copy's bone matrices
 * (PlaceSkinned) and skinned in cluster_fetch.glsl, as Unreal's Nanite skins: its levels are
 * chosen from the bind pose's spheres, and its clusters are not culled one by one (where they
 * are depends on the pose), only the copy, by the sphere it is given.
 */
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include <glm.hpp>

#include "engine/renderer/ClusterCuts.h"
#include "engine/renderer/MotionTracker.h"
#include "engine/renderer/ClusterCutBound.h"
#include "engine/renderer/ClusterMesh.h"
#include "engine/renderer/DeltaBuffer.h"
#include "engine/renderer/PlacedFront.h"

namespace se {

class ComputeShader;
class GpuMarks;
class Material;
class PlantSway;
class SwayPass;
struct SwayingPlants;
class Shader;
struct TextureMaterial;
class VertexArray;
struct ModelVertex;

class ClusterRenderer {
   public:
    // One material of one mesh, in one look: one indirect draw a pass.
    struct Bucket {
        int                              Mesh = -1;
        std::shared_ptr<Material>        Shading;  // the scene pass's (its shader, its maps)
        std::shared_ptr<TextureMaterial> Look;
        glm::vec3                        Emissive{0.0f};  // as SceneRenderer::Submit takes them
        float                            EmissiveFactor = 0.0f;
        bool                             ReceiveShadows = true;
    };
    // How a copy is drawn, all of its mesh's materials alike (SceneRenderer::Submit's arguments).
    struct Look {
        std::shared_ptr<Material>        Shading;
        std::shared_ptr<TextureMaterial> Texture;
        glm::vec3                        Emissive{0.0f};
        float                            EmissiveFactor = 0.0f;
        bool                             ReceiveShadows = true;
    };
    // What the last Select chose (ReadStats: read back from the GPU).
    struct Stats {
        uint32_t Copies = 0;            // placed
        uint32_t SkinnedCopies = 0;     // ... of them skinned (PlaceSkinned)
        uint64_t Tested = 0;            // clusters of the copies placed
        uint64_t FullTriangles = 0;     // the copies' triangles, every one whole
        uint32_t Clusters = 0, Triangles = 0;              // the camera's list
        uint32_t ShadowClusters = 0, ShadowTriangles = 0;  // the shadows' list
        bool     Overflow = false;      // a list was longer than it had room for (some clusters not drawn)
        uint32_t FrontClusters = 0, FrontTriangles = 0;  // of the camera's, those in front of the last frame's finished depth (0: not culled so)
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
    // `lightUVs`: each vertex's place in the baked light's map, or null for none. `skin`: each vertex's four
    // bones (a byte each, the first in the lowest) and their weights (a byte each, summing to 255;
    // all 0: the vertex follows no bone), or null for a mesh that is not skinned. `follows`: the same of a
    // voxel, which keeps what it covers in `skin` (PlantBones::Pack; read of voxels alone). Returns its
    // number, -1 if it has nothing to draw.
    int Add(const ModelVertex* vertices, size_t vertexCount, const ClusterMesh& mesh, const std::vector<std::shared_ptr<Material>>& shading,
            const std::vector<std::shared_ptr<TextureMaterial>>& looks, const glm::vec2* lightUVs = nullptr, const glm::uvec2* skin = nullptr,
            const uint32_t* follows = nullptr);
    void Clear();  // every mesh gone (their numbers no longer mean anything)
    uint32_t Generation() const { return generation_; }  // one more at each Clear
    // Mesh `mesh` gone: its lists let go; the other meshes keep their numbers. This frame's copies
    // go too (call it before any is placed). What it held of the buffers is closed up only once an
    // eighth of them is of meshes gone: closing them up sends all of them to the GPU again.
    void Remove(int mesh);
    void Remove(const std::vector<int>& meshes);  // many at once (one pass over everything)
    // A copy of `mesh` drawn this frame, with the materials Add was given or in `look`.
    void   Place(int mesh, const glm::mat4& world, bool castsShadows = true);
    void   Place(int mesh, const glm::mat4& world, bool castsShadows, const Look& look);
    // A pose for skinned copies this frame: each bone's matrix from the bind pose to the pose, in the
    // mesh's space (as the skinned shader's uBoneMatrices). Returns what PlaceSkinned takes (never 0).
    uint32_t PushBones(const glm::mat4* bones, size_t boneCount);
    // A copy of a skinned mesh posed by `bones` (PushBones: one pose for all of a model's meshes),
    // kept within `worldSphere`.
    void   PlaceSkinned(int mesh, const glm::mat4& world, uint32_t bones, const glm::vec4& worldSphere, bool castsShadows, const Look& look);
    // A copy whose bones move it by no more than `reach` metres in the world (a plant in the wind): culled cluster by
    // cluster, as one that stands still. kMostReach at most, or it is placed as PlaceSkinned does.
    static constexpr float kMostReach = 255.0f / 32.0f;
    // `bones` is PushSway's: the plant's pose in the wind, worked out on the GPU.
    uint32_t PushSway(const std::shared_ptr<PlantSway>& plant, const glm::mat4& world);
    void   PlaceSwaying(int mesh, const glm::mat4& world, uint32_t bones, float reach, bool castsShadows, const Look& look);
    size_t Copies() const { return front_.Open() ? front_.Last().copies : copies_.size(); }
    size_t Bones() const;  // the poses' matrices this frame (PushBones)
    size_t Meshes() const { return meshes_.size() - deadMeshes_; }  // added and not removed
    size_t Vertices() const { return vertices_.size(); }
    void   BeginScene();  // the last frame's copies go

    // Chooses, on the GPU, what is drawn this frame: after every copy is placed, before any pass.
    // `shadowReach`: how far from the eye a cluster can still cast a shadow that is drawn.
    void Select(const glm::mat4& view, const glm::mat4& projection, float viewportHeight, float shadowReach);
    // The material lists with copies this frame, and what each is. Plain lists that look the same
    // are one (groupOf_), whatever their meshes and tints: a level cut into pieces is a draw a material.
    const std::vector<int>& Lists() const { return drawnBuckets_; }
    const Bucket&           GetBucket(int b) const { return buckets_[static_cast<size_t>(b)]; }
    // A sphere around this frame's copies in list `b` (each pass leaves out a list none of whose
    // copies it can see).
    glm::vec4 ListSphere(int b) const;
    // The clusters a list is given room for that has room for `had`: half as much again, so that it is not made anew for
    // each mesh that comes, but not past what is drawn merged (kIndexRoom, kViewRoom) unless it needs that much.
    static size_t ListRoom(size_t needed, size_t had, size_t limit);
    // Draws list `bucket` with `shader` (bound, its pass's uniforms set): the shadows' clusters or the camera's.
    void Draw(Shader& shader, int bucket, bool shadow);
    // What one shadow map can hold of the lists `merged` says yes to (one entry a list): culled on the
    // GPU cluster by cluster against `planes` (inside: dot(xyz, p) + w >= 0) and drawn by DrawView
    // with one command, where Draw takes one a list. CullView goes before the map's draws; -1 when
    // it cannot (off, too many views this frame or for so large a scene: ViewsFor): Draw each list.
    void SetMerged(const std::vector<uint32_t>& merged);
    // viewProjection and size: the map's, for the triangles that touch none of its texels.
    // sun: for a map of the sun's, what stands surely out of it left out too. sunTiles: the cascade
    // whose read tiles sun_census.comp told (bound at 7), what shades none of them left out; -1: none told.
    int  CullView(const glm::vec4 planes[6], const glm::mat4& viewProjection, int size, const class SunReach* sun = nullptr, int sunTiles = -1);
    void DrawView(Shader& shader, int view);
    // The shadows' clusters chosen anew for one of the sun's cascades: from here to EndSun, CullView and CullLists cull
    // these. An error may cover a texel of the map (`texel`, metres) where that is more than the eye would see of it.
    // Still: the copies that have stood where they are for kStillFrames, judged by the texel alone (the choice stays the
    // same wherever the eye goes: SceneRenderer's sun cache keeps them). Moving: the others. False: there are none.
    enum class Casters { All, Still, Moving };
    static constexpr uint32_t kStillFrames = 30;
    static constexpr int      kSunCascades = 6;  // (CASCADE_COUNT)
    // A copy that sways stands still for the cascades of which it moves no further than half a texel.
    bool ChooseForSun(int cascade, const glm::vec4 planes[6], float texel, Casters which = Casters::All);
    // Whether the copies that stand still can be drawn apart from the others (after SetMerged). SE_CLUSTER_SUN_CACHE=0: no.
    bool KeepsStill() const;
    // The most clusters Still would choose, and whether the lists hold them (if not, they do from the next frame on).
    uint32_t StillIn(int cascade, const glm::vec4 planes[6], float texel) const;
    // Whether plants sway too far to stand still for a cascade: all its frames then cost, cache or not.
    bool SwaysIn(int cascade) const { return swayingCasters_[cascade] > 0; }
    bool     RoomForStill(uint32_t clusters);
    struct StillCopy {
        uint64_t  mesh;  // with its materials
        uint32_t  cascades;  // those it stands still for, a bit each
        glm::mat4 world;
        glm::vec4 sphere;
    };
    // The sides of a texel of each cascade (m), before Select: the last frame's will do.
    void SetSunTexels(const std::array<float, kSunCascades>& texels) { sunTexels_ = texels; }
    uint64_t StillVersion() const { return stillVersion_; }  // another where StillCopies may give others
    void StillCopies(std::vector<StillCopy>& out) const;  // those that cast shadows
    void EndSun() { shadowFrom_ = 1; }
    // What a report's frame and the next one drew into each cascade, added up (RequestReport).
    struct SunStats {
        float    Texel    = 0.0f;                   // metres; 0: not drawn that frame
        uint32_t Chosen   = 0, ChosenTriangles = 0;  // in the cascade's sides
        uint32_t Solid    = 0;                      // clusters drawn, of the merged lists
        uint32_t Cutout   = 0, CutoutTriangles = 0;  // ... and of the others
    };
    bool TakeSunReport(SunStats (&out)[4]);
    // The lists CullView's view does not hold (`all`: every list), culled as it culls: from here to EndLists the
    // shadows' Draw draws only what is left of them. False: not culled (the whole lists are drawn).
    bool CullLists(const glm::vec4 planes[6], const glm::mat4& viewProjection, const class SunReach* sun, int sunTiles, bool all);
    void EndLists() { culledLists_ = false; }
    // A projection x view's six planes, as CullView takes them.
    static void ViewPlanes(const glm::mat4& viewProjection, glm::vec4 out[6]);
    // Hidden clusters left out, in two phases (cluster_occlude.comp; Nanite's way). Off with
    // SE_CLUSTER_OCCLUSION=0. After Select, with the projection x view the G-buffer is drawn with:
    // OccludeFirst, the G-buffer's draws, OccludeSecond (its depth so far), the cluster lists drawn
    // into it once more, OccludeScene. What Draw draws of the camera's clusters changes at each:
    // those that stood in front of the last frame's depth; the others that show after all; those
    // in front of the finished depth. False: nothing is culled (Draw draws the whole list).
    bool OccludeFirst(const glm::mat4& viewProjection, int width, int height);
    void OccludeSecond(uint32_t depth, int width, int height);
    // `leftOut`: lists the scene pass will not draw (SceneRenderer::KeepsSurface). SceneNeedsAll: it draws them after all.
    void OccludeScene(uint32_t depth, int width, int height, const std::vector<int>& leftOut = {});
    void SceneNeedsAll();
    // Where the time of these is told, step by step (GpuMarks); null: nowhere.
    void SetMarks(GpuMarks* marks) { marks_ = marks; }
    // The G-buffer's draws of the camera's lists: those Merges says yes to are all drawn by one
    // DrawMerged, each surface's colour and glow (uBaseColor, uMirror, uBaked, the glow) read from a
    // table in place of the shader's uniforms. Surfaces: the table brought up to date, once a frame.
    void Surfaces();
    bool Merges(int list) const { return indexed_[0].merged && indexed_[0].of == camera_ && tints_[static_cast<size_t>(list)].w == 1.0f; }
    void DrawMerged(Shader& shader);
    // `count` glDrawElementsIndirect commands, each with a box in the world (centre, half size: two
    // vec4) in `boxes`: no instances for those behind the depth OccludeSecond was given.
    void OccludeFigures(uint32_t commands, uint32_t boxes, int count);
    // A vertex array that stands for a list in a submission (it draws nothing of its own).
    const std::shared_ptr<VertexArray>& Stub();

    // The geometry on the GPU, for passes that read it themselves (the GI's voxels): the buffers of
    // the meshes' vertices (three vec4 each: position and u, normal and v, tangent), indices (into
    // the vertices), clusters (as cluster_select.comp reads them) and this frame's copies (a
    // matrix; first cluster, clusters, bones << 1 | shadow, first list; a sphere), in the order
    // they were placed.
    struct GpuBuffers {
        uint32_t Vertices = 0, Indices = 0, Clusters = 0, Copies = 0;
    };
    GpuBuffers Buffers() const { return {vertexBuf_, indexBuf_, clusterBuf_, copyBuf_.Id()}; }
    // The clusters that stand at this detail for this frame's copies that are not skinned, and
    // whose sphere reaches the box lo..hi: (copy, cluster) pairs.
    void   ClustersIn(const glm::vec3& lo, const glm::vec3& hi, const ClusterDetail& detail, std::vector<glm::uvec2>& out) const;
    // The copy placed last moves: ClustersIn leaves it out, till the next BeginScene.
    // What was placed between the two, as it is: PlaceAgain places it in another frame (StillParts.h). None of it skinned.
    struct Placed;
    Placed BeginPlaced();
    void   EndPlaced(Placed& placed) const;
    void   PlaceAgain(const Placed& placed);
    void LastMoves() { if (Copies() > 0) moving_.push_back(static_cast<uint32_t>(copies_.size() - 1)); }
    size_t BucketCount() const { return buckets_.size(); }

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
    // Start and end distance from the closest point of the bounding sphere, minimum
    // radius in metres and allowed error multiplier. A multiplier of one disables it.
    void SetDistanceLod(glm::vec4 camera, glm::vec4 shadow);
    glm::vec4 CameraLod() const { return cameraLod_; }
    glm::vec4 ShadowLod() const { return shadowLod_; }
    // The levels stay as they are chosen now, wherever the eye goes (to look at them from near).
    static bool& Frozen();
    // The debug view, as Nanite's: each drawn triangle (1), cluster (2) or group (3) a flat colour
    // of its own, or each level a colour of a ramp (4: level 0 blue, then cyan, green, yellow,
    // red), or voxels orange and triangles grey (5); 0 off. SE_CLUSTER_VIEW sets it at the start. In the scene pass (model.frag).
    enum ViewMode { kViewOff, kViewTriangles, kViewClusters, kViewGroups, kViewLevels, kViewVoxels, kViewModes };
    static int&        View();
    static const char* ViewName(int mode);
    static constexpr size_t kIndexRoom = 49152;              // clusters a list has room for whatever is seen
    static constexpr size_t kMostIndices = size_t(20) << 20;  // made on the GPU for the triangles that show (80 MB): lists past that are drawn without
    static constexpr int    kViews    = 48;     // shadow maps culled a frame
    static constexpr size_t kViewRoom = 65536;  // clusters a shadow list may have room for and still be culled for all of them
    // Past that, as many maps as these pairs hold (8 bytes each), the sun's four before any lamp's;
    // fewer than those: none are culled so.
    static constexpr size_t kViewPairs = size_t(8) << 20;
    static constexpr int    kSunViews  = 4;
    static bool             BigViews();
    static int              ViewsFor(size_t room);  // maps culled a frame with a shadow list of `room` clusters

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
        glm::uvec4 mesh;  // first cluster, clusters, reach in 32nds of a metre << 24 | (first bone + 1) << 1 | casts shadows, first list
        glm::vec4  sphere;
    };
   public:
    struct Placed {
        struct List {
            uint32_t  first = 0, count = 0;  // the lists of its look
            glm::vec3 lo{0.0f}, hi{0.0f};    // round its copies
        };
        std::vector<GpuCopy>                    copies;  // (poses from 0)
        std::vector<std::pair<uint32_t, float>> swayed;  // (copies from 0)
        std::shared_ptr<const SwayingPlants>    plants;
        std::vector<List>                       lists;
        size_t                                  firstCopy = 0, firstSwayed = 0, firstPlant = 0, firstBone = 0;
        uint64_t                                tested = 0, triangles = 0, leaves = 0, serial = 0;  // (the last: another for each EndPlaced)
    };

   private:
    struct GpuExtra {  // a vertex's place in the baked light's map (negative: none), its bones and weights
        glm::vec2  lightUV;
        glm::uvec2 skin;
    };
    struct MeshInfo {
        bool      voxels = false;  // its coarser levels (LeafVoxels.h)
        bool      simplified = false;  // has coarser levels of triangles
        uint32_t  firstCluster = 0, clusterCount = 0, firstBucket = 0, bucketCount = 0, leafClusters = 0;
        uint32_t  firstVertex = 0, vertexCount = 0, firstIndex = 0, indexCount = 0;
        uint64_t  triangles = 0;
        glm::vec4 sphere{0.0f};  // around all of it, in its own space
        bool      dead = false;  // Removed
        ClusterCutBound most{};
    };
    // A mesh's material lists for one look: mesh, shading, texture, emissive, factor, receives shadows.
    using LookKey = std::tuple<int, const void*, const void*, float, float, float, float, bool>;
    struct List {  // one of the two each frame: what the camera sees, what casts shadows
        uint32_t visible = 0, buckets = 0, commands = 0, draws = 0;  // GL buffers
        size_t   capacity = 0, bucketCapacity = 0;
    };
    // A buffer that grows at its end: how much of it the GPU has, and has room for (bytes).
    struct Sent {
        size_t bytes = 0, room = 0;
    };
    void CountStill(bool other, size_t same);  // other: than the last frame's copies
    void Upload();
    void UploadEnd(uint32_t& buffer, Sent& sent, const void* data, size_t bytes);
    void Compact();  // the meshes gone taken out of the buffers and the lists
    uint32_t LookLists(int mesh, const Look& look);  // its first list for `look`, made the first time
    void UseLists(uint32_t first, uint32_t count, const glm::vec3& lo, const glm::vec3& hi);  // drawn this frame, with copies between the two
    void PlaceAt(int mesh, uint32_t firstBucket, const glm::mat4& world, bool castsShadows, uint32_t bones = 0, const glm::vec4* sphere = nullptr);
    void Grow(List& list, size_t capacity, size_t limit);
    // What this frame's copies can have drawn at most: for the camera, and for the shadows.
    struct Room {
        size_t camera = 0, shadows = 0;
        void   operator+=(const Room& o) { camera += o.camera, shadows += o.shadows; }
    };
    struct RoomScale {
        float camera, shadow, nearPlane;
    };
    Room RoomOf(size_t from, size_t to, const glm::mat4& view, const RoomScale& by, const glm::vec4 planes[6]) const;  // of these copies
    Room RoomNeeded(const glm::mat4& view, float cameraScale, float shadowScale, float nearPlane, const glm::vec4 planes[6]) const;
    void BindViewCull(const glm::vec4 planes[6], const glm::mat4& viewProjection, const class SunReach* sun, int sunTiles);
    void Run(List& list, bool shadow, const glm::mat4& view, float lodScale, float nearPlane, const glm::vec4* planes, const glm::vec3& eye, float reach);
    struct Chosen {  // what clusters are chosen by: the camera, an error's pixels at a metre, how far from the eye they may be (0: any)
        glm::mat4 view{1.0f};
        glm::vec3 eye{0.0f};
        float     scale = 0.0f, nearPlane = 0.0f, reach = 0.0f;
    };
    void SelectClusters(List& list, bool shadow, const Chosen& from, const glm::vec4* planes, float leastDepth, Casters which = Casters::All);  // steps 0 and 1

    // A mesh's clusters by what their group became, the coarsest first; round all the spheres their errors are judged from.
    static glm::vec4 CoarseFirst(const ClusterMesh& mesh, std::vector<uint32_t>& order);

    std::vector<GpuVertex>  vertices_;
    std::vector<GpuExtra>   extras_;  // one a vertex
    std::vector<glm::mat4>  bones_;   // this frame's skinned copies', one after the other
    std::vector<uint32_t>   indices_;
    std::vector<GpuCluster> clusters_;
    mutable ClusterCuts     cuts_;  // of clusters_, for ClustersIn
    std::vector<MeshInfo>   meshes_;
    std::vector<Bucket>     buckets_;
    std::vector<GpuCopy>    copies_;
    std::vector<uint32_t> moving_;  // the copies that move, in order (LastMoves)
    // The copies that moved since the last frame (cluster_fetch.glsl's seClusterMoved): for each copy
    // 0 or which + 1; where those were, and their bones then.
    struct GpuWas {
        glm::mat4  world;
        glm::uvec4 bones;
    };
    MotionTracker          motion_;
    std::vector<uint32_t>  movedAt_;
    std::vector<GpuWas>    moved_;
    std::unique_ptr<SwayPass> sway_;
    // The front (PlacedFront.h): the first blocks placed, that the lists hold as the last Select left them.
    PlacedFront            front_;
    size_t                 frontCopies_ = 0;  // its copies, as they were at the last Select
    size_t                 frontPlants_ = 0;
    bool                   selected_    = false;                // since BeginScene
    size_t                 posesTold_ = 0, posesFrom_ = 0;      // of swayed_, those that know where sway_'s poses begin, and where
    size_t                 movedHeld_ = 0;                      // of movedAt_ and moved_, the front that stays as it is
    void                   CloseFront();  // before anything that is not of it
    size_t                 KeepFront();   // at a Select: how many copies are as they were
    void                   TellPoses();
    size_t                    boneRoom_ = 0, lastBoneRoom_ = 0;
    void SendBones();
    bool                   movedAny_ = false;  // moved_ holds some of this frame
    DeltaBuffer            movedAtBuf_, movedBuf_;
    uint32_t               lastBoneBuf_ = 0;
    void                   FindMoved(bool other, size_t same);
    size_t                 FillMoved(size_t from, size_t to);  // how many of these copies moved
    std::vector<uint8_t>    bucketUsed_;
    std::vector<glm::vec3>  bucketLo_, bucketHi_;  // this frame's copies' spheres, list by list
    std::vector<int>        drawnBuckets_;
    // The list each list is drawn in: the first with the same look, or itself (glass, what is cut
    // out: culled list by list by the passes). Off past kViewRoom clusters, where the shadow maps
    // still cull list by list.
    using GroupKey = std::tuple<const void*, const void*, const void*, float, float, float, float, bool>;  // (its shading, material and baked light, its glow, shadows)
    std::map<GroupKey, uint32_t> groups_;
    std::vector<uint32_t>        groupOf_, sentGroups_;
    std::vector<glm::vec4>       tints_, sentTints_;  // each list's TextureMaterial::Tint
    uint32_t                     groupBuf_ = 0, tintBuf_ = 0;
    bool                         grouping_ = true;
    void                         Group();  // the lists added since the last time
    void                         Regroup() { groups_.clear(), groupOf_.clear(), tints_.clear(); Group(); }
    std::map<LookKey, uint32_t> looks_;  // a look's lists, after the mesh's own
    size_t                  deadMeshes_ = 0, deadVertices_ = 0, deadBuckets_ = 0;
    Sent                    sentVertices_, sentExtras_, sentIndices_, sentClusters_;
    uint32_t                generation_ = 0;
    bool                    dirty_ = false, reportAsked_ = false, reportReady_ = false;
    Stats                   report_;
    uint32_t                vertexBuf_ = 0, extraBuf_ = 0, indexBuf_ = 0, clusterBuf_ = 0, boneBuf_ = 0;
    DeltaBuffer             copyBuf_;
    // The camera's, the shadows'; then the camera's clusters the first phase, the second and the
    // scene pass draw (OccludeFirst).
    enum { kFirst = 2, kSecond, kScene, kCulled, kSun, kLists };  // (kCulled: CullLists'; kSun: ChooseForSun's)
    List                    lists_[kLists];
    bool                    culledLists_ = false;  // the shadows' Draw draws CullLists' lists
    struct Eye {  // what the levels are chosen from
        glm::mat4 view{1.0f}, projection{1.0f};
        float     height = 0.0f;
    };
    Eye                     levelsFrom_;  // the camera, or where it was when Frozen
    bool                    wasFrozen_  = false;
    int                     shadowFrom_ = 1;  // the list the shadow maps are culled from
    bool                    shadowChosen_ = true;  // lists_[1] is this frame's
    void                    ChooseForShadows();  // ... made so: the sun's maps have lists of their own, so often nothing asks
    Chosen                  chosen_;
    glm::vec4               cameraLod_{0, 1, 0, 1}, shadowLod_{0, 1, 0, 1};
    void                    TellSun(uint32_t from, size_t at, uint32_t& first, uint32_t* second);
    std::vector<uint32_t>   stillFlags_;  // a copy: a bit for each cascade whose cache keeps it
    std::vector<uint32_t>   stillSent_;   // ... as the GPU reads them: a cascade's (StillRow apart), 1 or 0 a copy
    std::vector<std::pair<uint32_t, float>> swayed_;  // the copies that sway and how far, m
    std::array<float, kSunCascades>    sunTexels_{};
    std::array<uint32_t, kSunCascades> movingCasters_{}, swayingCasters_{};  // (the second: of the first, those that only sway)
    DeltaBuffer             stillBuf_;
    uint64_t                stillVersion_ = 0;
    struct StillCasters {
        std::array<uint32_t, kSunCascades> moving{}, swaying{};
        void operator+=(const StillCasters& o) { for (int c = 0; c < kSunCascades; ++c) moving[c] += o.moving[c], swaying[c] += o.swaying[c]; }
    };
    StillCasters            CountStillIn(size_t from, size_t to);  // of these copies, their flags with it
    // Of the front, the copies whose flags cannot change: what they came to, for these texels and this many copies a row.
    SettledFront                    settled_{kStillFrames + 1};
    size_t                          stillHeld_ = 0, stillRowWas_ = 0;
    StillCasters                    stillCasters_;
    std::array<float, kSunCascades> stillTexels_{};
    size_t                  StillRow() const { return (copies_.size() + 63) / 64 * 64; }  // (256 bytes: a buffer's part starts at a multiple of it)
    size_t                  stillRoom_ = 0;  // clusters RoomForStill asked for
    int                     sunCascade_ = -1;  // being drawn
    int                     sunAsked_ = 0;  // frames still to be told
    bool                    sunReady_ = false;
    SunStats                sunStats_[kSunCascades];
    int                     camera_ = 0;  // which of them the camera's passes draw now
    uint64_t                tested_ = 0, fullTriangles_ = 0, leafTotal_ = 0;
    uint32_t                skinnedCopies_ = 0;

   public:
    uint32_t SkinnedCopies() const { return skinnedCopies_; }  // placed copies that move with bones

   private:
    struct Indexed;
    void DrawFrom(Shader& shader, uint32_t draws, uint32_t commands, int list, bool shadow, const Indexed* indexed, int command = -1);
    void Finish(List& list);  // its draws made from its clusters (cluster_select.comp, steps 2 and 3)
    void Occlude(int list, int phase);
    // Clusters drawn by an index buffer made for them (cluster_index.comp): the camera's list being
    // drawn, and the shadow map's view last culled. Off with SE_CLUSTER_INDEXED=0.
    struct Indexed {
        uint32_t index = 0, commands = 0, vao = 0, masks = 0;
        size_t   room = 0, clusters = 0, lists = 0;  // indices, clusters, lists there is room for
        int      of = -1;  // the list, or the view, it was made for this frame
        bool     merged = false;  // its one-sided lists in one command (Merges)
        bool     partial = false;  // some of its clusters may have no indices: their lists' own commands draw them
    };
    Indexed                        indexed_[2];  // the camera's, the shadow maps'
    glm::vec2                      size_{0.0f};
    std::shared_ptr<ComputeShader> index_;
    // behind: 1: what the last frame's depth hides is left out, and looked at again by AddLate; 2: what this frame's does.
    void Index(int which, int of, const glm::mat4& viewProjection, const glm::vec2& size, int behind);
    void MakeIndexed(Indexed& x, size_t clusters, size_t lists);
    bool MakeIndexShader();
    void BindIndexing(const glm::mat4& viewProjection, const glm::vec2& size, uint32_t depth);
    void AddLate(const List& list);
    void KeepDepth(uint32_t depth, int width, int height);
    GpuMarks*             marks_ = nullptr;
    void                  Mark(const char* name);
    std::vector<uint32_t> leftOut_;  // OccludeScene's, a flag a list; empty: none
    uint32_t   leftOutBuf_ = 0;
    uint32_t   lateBuf_ = 0, wasDepth_ = 0, isDepth_ = 0;  // the clusters AddLate looks at; the last frame's depth, this frame's
    glm::ivec2 wasDepthSize_{0};
    bool       lateReady_ = false;
    struct Surface {
        glm::vec4 base;  // its colour, how much of a mirror it is
        glm::vec4 glow;  // its light, 1: baked
        bool operator==(const Surface& o) const { return base == o.base && glow == o.glow; }
    };
    std::vector<Surface> surfaces_, sentSurfaces_;
    uint32_t             surfaceBuf_ = 0;
    void BuildFurthest(uint32_t depth, int width, int height);
    struct GpuBox {  // what a cluster of a plant at rest lies in, and the bones it follows (BonesIn)
        glm::vec3 centre;
        uint32_t  bones0;
        glm::vec3 half;
        uint32_t  bones1;
    };
    struct VoxelSource {  // what Add was given, with the voxels after the triangles' vertices
        const ModelVertex* vertices;
        const glm::vec2*   covers01;  // LeafVoxels::PackCover, its first half as floats
        const glm::uvec2*  covers23;
        const uint32_t*    follows;
    };
    void AddTriangles(const uint32_t* corners, uint32_t count, uint32_t baseVertex);
    void AddVoxels(const VoxelSource& from, const ClusterMeshCluster& c, const uint32_t* corners);
    template <typename Each>
    void ForVoxels(const GpuCluster& cluster, const Each& each) const;
    glm::uvec2                     BonesIn(const GpuCluster& cluster) const;
    std::vector<GpuBox>            boxes_;
    Sent                           sentBoxes_;
    uint32_t                       boxBuf_ = 0, seenBuf_ = 0, furthest_ = 0;
    size_t                         seenRoom_ = 0;
    glm::ivec2                     furthestSize_{0};
    int                            furthestLevels_ = 0;
    glm::mat4                      furthestViewProj_{1.0f}, viewProj_{1.0f};
    std::shared_ptr<ComputeShader> occlude_, depth_, figures_;
    uint32_t              mergedBuf_ = 0, viewCommands_ = 0, viewDraws_ = 0;
    std::vector<uint32_t> merged_;
    size_t                viewRoom_ = 0;
    int                   viewCount_ = 0;  // how many of viewRoom_ there is room for
    // A scene with more shadow clusters than views can be culled for: the sun's maps alone are, from lists with room for
    // what one of them holds.
    bool                  sunOnly_ = false;
    size_t                sunRoom_ = kViewRoom;
    void                  MakeViews(size_t room);
    bool                  RoomForSun(size_t clusters);  // the room made if need be; false: more than there may be
    uint32_t              MostIn(const glm::vec4 planes[6], float texel, int still) const;  // the most clusters a cascade would choose; still: of those that stand still for it (-1: of all)
    uint32_t              MostOf(size_t first, size_t last, const glm::vec4 planes[6], float texel, int still) const;  // ... of these copies
    int                   sunViews_ = 0;  // of the sun, among views_
    int                   views_    = -1;  // culled this frame; -1: none may be (no Select yet, or too large a scene)
    std::shared_ptr<ComputeShader> cullView_;
    std::shared_ptr<ComputeShader> select_;
    std::shared_ptr<VertexArray>   stub_;
};

}  // namespace se
