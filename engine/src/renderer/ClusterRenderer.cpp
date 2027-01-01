#include "engine/renderer/ClusterRenderer.h"
#include "engine/perf/FrameLog.h"
#include "engine/renderer/LeafVoxels.h"
#include "engine/renderer/SunReach.h"

#include <algorithm>
#include <numeric>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include <glad/glad.h>

#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/CascadedShadowMap.h"
#include "engine/renderer/PlantBones.h"
#include "SwayPass.h"
#include "engine/core/Parallel.h"
#include "engine/core/Time.h"

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"
#include "engine/renderer/VoxelRecord.h"
#include "engine/resources/ModelData.h"

namespace se {

namespace {

// Binding points of the storage buffers (shaders/include/cluster_fetch.glsl, core/cluster_select.comp).
// (The bones' is the selection's kVisible: the selection never reads them, the draws never kVisible.)
// A copy's mesh.z, as cluster_fetch.glsl takes it apart (seBones, seLoose).
constexpr uint32_t kReachShift = 24;
uint32_t           BonesOf(uint32_t z) { return z >> 1 & 0x7FFFFFu; }
bool               Loose(uint32_t z) { return BonesOf(z) != 0 && z >> kReachShift == 0; }  // its bones may take it anywhere
enum : GLuint { kVisible = 0, kBones = 0, kBuckets = 1, kCommands = 2, kExtras = 3, kMovedAt = 1, kMoved = 2, kLastBones = 10, kGroups = 10, kTints = 10, kVertices = 11, kIndices = 12, kClusters = 13, kCopies = 14, kDraws = 15, kSurfaces = 5 };

constexpr size_t   kCopiesARun  = 2048;             // the least a core is given of the loops over the copies
constexpr uint32_t kGroupSize   = 64;               // cluster_select.comp's local size
constexpr uint32_t kMaxGroups   = 65535;            // a dispatch's, in x
constexpr size_t   kMaxCapacity = size_t(4) << 20;  // (copy, cluster) pairs a list holds at most

void Fill(GLuint& buf, const void* data, size_t bytes, GLenum usage) {
    if (!buf) glGenBuffers(1, &buf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
    if (bytes == 0) glBufferData(GL_SHADER_STORAGE_BUFFER, 16, nullptr, usage);
    else glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), data, usage);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

// The view's six planes (inside: dot(xyz, p) + w >= 0), from its projection x view.
void Planes(const glm::mat4& m, glm::vec4 out[6]) {
    auto row = [&](int i) { return glm::vec4(m[0][i], m[1][i], m[2][i], m[3][i]); };
    out[0] = row(3) + row(0), out[1] = row(3) - row(0);
    out[2] = row(3) + row(1), out[3] = row(3) - row(1);
    out[4] = row(3) + row(2), out[5] = row(3) - row(2);
    for (int i = 0; i < 6; ++i) out[i] /= std::max(glm::length(glm::vec3(out[i])), 1e-20f);
}

float MaxScale(const glm::mat4& m) {
    return std::max(glm::length(glm::vec3(m[0])), std::max(glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2]))));
}

}  // namespace

// SE_CLUSTER_MERGE=0: a draw a list and a pass, as before lists were drawn together (to compare).
static bool MergeOn() {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLUSTER_MERGE");
        return !v || v[0] != '0';
    }();
    return on;
}

// SE_CLUSTER_SEEN=0: triangles behind what is drawn already are drawn too, where their cluster is not wholly behind it (to compare).
static bool SeenOn() {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLUSTER_SEEN");
        return !v || v[0] != '0';
    }();
    return on;
}

ClusterRenderer::ClusterRenderer() : sway_(std::make_unique<SwayPass>()) {}

ClusterRenderer::~ClusterRenderer() {
    GLuint bufs[] = {vertexBuf_, extraBuf_, indexBuf_, clusterBuf_, boneBuf_, lastBoneBuf_, mergedBuf_, groupBuf_, tintBuf_, viewCommands_, viewDraws_, boxBuf_, seenBuf_};
    for (GLuint b : bufs)
        if (b) glDeleteBuffers(1, &b);
    for (const List& l : lists_)
        for (GLuint b : {l.visible, l.buckets, l.commands, l.draws})
            if (b) glDeleteBuffers(1, &b);
    if (furthest_) glDeleteTextures(1, &furthest_);
    if (wasDepth_) glDeleteTextures(1, &wasDepth_);
    if (lateBuf_) glDeleteBuffers(1, &lateBuf_);
    if (leftOutBuf_) glDeleteBuffers(1, &leftOutBuf_);
    if (surfaceBuf_) glDeleteBuffers(1, &surfaceBuf_);
    for (const Indexed& x : indexed_) {
        if (x.vao) glDeleteVertexArrays(1, &x.vao);
        if (x.index) glDeleteBuffers(1, &x.index);
        if (x.commands) glDeleteBuffers(1, &x.commands);
        if (x.masks) glDeleteBuffers(1, &x.masks);
    }
}

bool ClusterRenderer::Enabled() {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLUSTERS");
        return !(v && std::strcmp(v, "0") == 0);
    }();
    return on;
}

// How many times the error of a surface what is cut out may show in the lamps' shadows: a leaf's shadow falls among a crown's,
// on something else than the leaf. SE_CLUSTER_LEAF_SHADOW: another (1: no coarser than the rest).
static float CutoutShadowError() {
    static const float times = [] {
        const char* v = std::getenv("SE_CLUSTER_LEAF_SHADOW");
        return v && v[0] ? std::max(static_cast<float>(std::atof(v)), 1.0f) : 2.0f;
    }();
    return times;
}

// How many texels of a sun cascade an error may cover. SE_CLUSTER_SUN_TEXELS: another (0: as the eye sees it, in every cascade).
static float SunTexels() {
    static const float texels = [] {
        const char* v = std::getenv("SE_CLUSTER_SUN_TEXELS");
        return v && v[0] ? std::max(static_cast<float>(std::atof(v)), 0.0f) : 1.0f;
    }();
    return texels;
}

// SE_CLUSTER_CULL_LISTS=0: the shadows' lists drawn whole (to compare).
static bool CullListsOn() {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLUSTER_CULL_LISTS");
        return !v || v[0] != '0';
    }();
    return on;
}

float& ClusterRenderer::Pixels() {
    static float pixels = 1.0f;
    return pixels;
}

void ClusterRenderer::SetDistanceLod(glm::vec4 camera, glm::vec4 shadow) {
    const auto valid = [](glm::vec4 v) {
        return v.x >= 0.f && v.x < v.y && v.y <= 1.e6f && v.z >= 0.f && v.z <= 1.e6f && v.w >= 1.f && v.w <= 4.f
                   ? v : glm::vec4(0, 1, 0, 1);
    };
    cameraLod_ = valid(camera);
    shadowLod_ = valid(shadow);
}

bool& ClusterRenderer::Frozen() {
    static bool frozen = false;
    return frozen;
}

// How many times the error of a triangle a voxel's may be: it covers what the leaves do, however large.
static float VoxelError() { return std::max(LeafVoxels::Pixels(), 1e-3f) / std::max(ClusterRenderer::Pixels(), 1e-3f); }

// ... and how many times that again in the sun's maps, where only its outline shows, through a filter some texels wide
// (docs/renderer/LeafVoxels.md has the errors measured): more in the first three maps than further off, where whole crowns are seen.
// SE_SUN_VOXELS: another, in all of them.
static float SunVoxels(int cascade) {
    static const float asked = [] {
        const char* v = std::getenv("SE_SUN_VOXELS");
        return v && v[0] ? std::max(static_cast<float>(std::atof(v)), 1.0f) : 0.0f;
    }();
    return asked > 0.0f ? asked : cascade < NEAR_CASCADES - 1 ? 3.0f : 2.0f;
}

// The moment of the wind the plants are posed at. SE_WIND_TIME: always that one, in seconds (to compare pictures).
static float WindTime() {
    static const char* held = std::getenv("SE_WIND_TIME");
    return held && held[0] ? static_cast<float>(std::atof(held)) : Time::GetTime();
}

// ... and the least of a mesh's: what the most clusters drawn of it are counted by.
static float LeastError(bool voxels, bool simplified) { return !voxels ? 1.0f : simplified ? std::min(VoxelError(), 1.0f) : VoxelError(); }

int& ClusterRenderer::View() {
    static int mode = [] {
        const char* v = std::getenv("SE_CLUSTER_VIEW");
        if (!v || !v[0]) return 0;
        for (int m = 0; m < kViewModes; ++m)
            if (std::strcmp(v, ViewName(m)) == 0) return m;
        return std::clamp(std::atoi(v), 0, kViewModes - 1);
    }();
    return mode;
}

const char* ClusterRenderer::ViewName(int mode) {
    static const char* const names[kViewModes] = {"off", "triangles", "clusters", "groups", "levels", "voxels"};
    return mode >= 0 && mode < kViewModes ? names[mode] : "off";
}

// Room for `more`, by half as much again: a reserve of just what one mesh needs copies all the others for each
// (two thousand meshes stopped a level's first frame for half a minute).
template <class T>
static void MakeRoom(std::vector<T>& v, size_t more) {
    if (v.size() + more > v.capacity()) v.reserve(std::max(v.size() + more, v.capacity() + v.capacity() / 2));
}

// A cluster's words in the index buffer: its corners' vertices, and for each corner the first that is the same one, two a word.
void ClusterRenderer::AddTriangles(const uint32_t* corners, uint32_t count, uint32_t baseVertex) {
    static thread_local std::unordered_map<uint32_t, uint32_t> firstAt;
    firstAt.clear();
    for (uint32_t k = 0; k < count; ++k) indices_.push_back(baseVertex + corners[k]);
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t same = firstAt.emplace(corners[k], k).first->second;
        if ((k & 1u) == 0u) indices_.push_back(same);
        else indices_.back() |= same << 16;
    }
}

// ... and of voxels: how many are of one triangle, then those, then the others (seVoxelAt in cluster_fetch.glsl).
void ClusterRenderer::AddVoxels(const VoxelSource& from, const ClusterMeshCluster& c, const uint32_t* corners) {
    static thread_local std::vector<uint32_t> single, several;
    single.clear(), several.clear();
    for (uint32_t k = 0, to = 0; k < 3 * c.TriangleCount; k = to) {
        for (to = k + 3; to < 3 * c.TriangleCount && corners[to] == corners[k];) to += 3;
        (to - k == 3 ? single : several).push_back(corners[k]);
    }
    indices_.push_back(static_cast<uint32_t>(single.size()));
    for (const std::vector<uint32_t>* some : {&single, &several})
        for (const uint32_t i : *some) {
            const ModelVertex& v = from.vertices[i];
            VoxelRecord        r;
            r.Position = v.Position, r.Normal = v.Normal, r.Tangent = v.Tangent, r.TexCoord = v.TexCoord;
            r.Side  = glm::dot(glm::cross(v.Normal, v.Tangent), v.Bitangent) < 0.0f ? -1.0f : 1.0f;
            r.Cover = glm::uvec4(glm::floatBitsToUint(from.covers01[i]), from.covers23[i]);
            r.Bones = from.follows ? from.follows[i] : 0u;
            for (const uint32_t word : r.Pack(c.Bounds, c.LodError)) indices_.push_back(word);
        }
}

int ClusterRenderer::Add(const ModelVertex* vertices, size_t vertexCount, const ClusterMesh& mesh, const std::vector<std::shared_ptr<Material>>& shading,
                         const std::vector<std::shared_ptr<TextureMaterial>>& looks, const glm::vec2* lightUVs, const glm::uvec2* skin,
                         const uint32_t* follows) {
    if (!vertices || vertexCount == 0 || mesh.Empty() || shading.empty()) return -1;
    MeshInfo info;
    info.firstCluster = static_cast<uint32_t>(clusters_.size());
    info.clusterCount = static_cast<uint32_t>(mesh.Clusters.size());
    info.firstBucket  = static_cast<uint32_t>(buckets_.size());
    for (const ClusterMeshCluster& c : mesh.Clusters) info.bucketCount = std::max(info.bucketCount, c.Material + 1);
    if (info.bucketCount >= (1u << 20)) {
        SE_LOG_ERROR("[clusters] a mesh of more than a million materials");
        return -1;
    }
    const bool covered = lightUVs && skin;
    if (!covered && std::any_of(mesh.Clusters.begin(), mesh.Clusters.end(), [](const ClusterMeshCluster& c) { return c.Voxels != 0; })) {
        SE_LOG_ERROR("[clusters] a mesh of voxels without what they cover");
        return -1;
    }
    const uint32_t baseVertex = static_cast<uint32_t>(vertices_.size());
    // The voxels stand after the triangles' vertices, and are kept as records in the index buffer.
    for (const ClusterMeshCluster& c : mesh.Clusters)
        for (uint32_t i = c.FirstIndex; c.Voxels != 0 && i < c.FirstIndex + 3 * c.TriangleCount; i += 3) vertexCount = std::min<size_t>(vertexCount, mesh.Indices[i]);
    const VoxelSource voxels{vertices, lightUVs, skin, follows};
    info.firstVertex = baseVertex, info.vertexCount = static_cast<uint32_t>(vertexCount);
    info.firstIndex = static_cast<uint32_t>(indices_.size());
    MakeRoom(vertices_, vertexCount);
    MakeRoom(extras_, vertexCount);
    for (size_t i = 0; i < vertexCount; ++i) {
        const ModelVertex& v    = vertices[i];
        const float        side = glm::dot(glm::cross(v.Normal, v.Tangent), v.Bitangent) < 0.0f ? -1.0f : 1.0f;
        vertices_.push_back({glm::vec4(v.Position, v.TexCoord.x), glm::vec4(v.Normal, v.TexCoord.y), glm::vec4(v.Tangent, side)});
        extras_.push_back({lightUVs ? lightUVs[i] : glm::vec2(-1.0f), skin ? skin[i] : glm::uvec2(0u)});
    }
    MakeRoom(indices_, mesh.Indices.size() * 3 / 2);
    glm::vec3 lo(1e30f), hi(-1e30f);
    std::vector<uint32_t> order;
    const glm::vec4       judged = CoarseFirst(mesh, order);
    for (const uint32_t k : order) {
        const ClusterMeshCluster& c = mesh.Clusters[k];
        const ClusterMeshGroup&   g = mesh.Groups[c.Group];
        GpuCluster                gc;
        gc.bounds         = c.Bounds;
        gc.lodBounds      = c.LodBounds;
        gc.groupLodBounds = g.ParentError >= ClusterMesh::kRootError ? judged : g.LodBounds;
        gc.errors         = {c.Voxels ? -c.LodError : c.LodError, g.ParentVoxels ? -g.ParentError : g.ParentError};  // (negative: voxels)
        info.voxels       = info.voxels || c.Voxels != 0;
        info.simplified   = info.simplified || (c.Voxels == 0 && c.LodError > 0.0f);
        gc.firstIndex     = static_cast<uint32_t>(indices_.size());
        if (c.Voxels != 0) AddVoxels(voxels, c, mesh.Indices.data() + c.FirstIndex);
        else AddTriangles(mesh.Indices.data() + c.FirstIndex, 3 * c.TriangleCount, baseVertex);
        gc.packed         = (c.TriangleCount << 24) | (std::min(c.Level, 15u) << 20) | c.Material;
        clusters_.push_back(gc);
        if (c.Level == 0) {
            ++info.leafClusters;
            info.triangles += c.TriangleCount;
            lo = glm::min(lo, glm::vec3(c.Bounds) - c.Bounds.w), hi = glm::max(hi, glm::vec3(c.Bounds) + c.Bounds.w);
        }
    }
    info.indexCount = static_cast<uint32_t>(indices_.size()) - info.firstIndex;
    const glm::vec3 centre = 0.5f * (lo + hi);
    float           radius = 0.0f;
    for (const ClusterMeshCluster& c : mesh.Clusters)
        if (c.Level == 0) radius = std::max(radius, glm::length(glm::vec3(c.Bounds) - centre) + c.Bounds.w);
    info.sphere = glm::vec4(centre, radius);
    info.most   = ClusterCutBound(mesh);
    for (uint32_t m = 0; m < info.bucketCount; ++m) {
        Bucket b;
        b.Mesh    = static_cast<int>(meshes_.size());
        b.Shading = shading[std::min<size_t>(m, shading.size() - 1)];
        b.Look    = looks.empty() ? nullptr : looks[std::min<size_t>(m, looks.size() - 1)];
        buckets_.push_back(std::move(b));
    }
    bucketUsed_.resize(buckets_.size(), 0);
    bucketLo_.resize(buckets_.size()), bucketHi_.resize(buckets_.size());
    meshes_.push_back(info);
    Group();
    dirty_ = true;
    return static_cast<int>(meshes_.size() - 1);
}

glm::vec4 ClusterRenderer::CoarseFirst(const ClusterMesh& mesh, std::vector<uint32_t>& order) {
    constexpr float kVoxelError = 4.0f;  // a voxel is let cover as many pixels as this error of a triangle, for the order alone (seWorthLooking)
    const auto became = [&](uint32_t k) {
        const ClusterMeshGroup& g = mesh.Groups[mesh.Clusters[k].Group];
        return g.ParentVoxels ? g.ParentError / kVoxelError : g.ParentError;
    };
    order.resize(mesh.Clusters.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return became(a) > became(b); });
    glm::vec4 all = mesh.Groups[mesh.Clusters[order[0]].Group].LodBounds;
    for (const ClusterMeshGroup& g : mesh.Groups) all.w = std::max(all.w, glm::length(glm::vec3(g.LodBounds) - glm::vec3(all)) + g.LodBounds.w);
    for (const ClusterMeshCluster& c : mesh.Clusters) all.w = std::max(all.w, glm::length(glm::vec3(c.LodBounds) - glm::vec3(all)) + c.LodBounds.w);
    return all;
}

void ClusterRenderer::Clear() {
    BeginScene();
    boxes_.clear();
    vertices_.clear(), extras_.clear(), indices_.clear(), clusters_.clear(), meshes_.clear(), buckets_.clear(), bucketUsed_.clear();
    bucketLo_.clear(), bucketHi_.clear(), looks_.clear(), cuts_.Clear();
    Regroup();
    deadMeshes_ = deadVertices_ = deadBuckets_ = 0;
    sentVertices_.bytes = sentExtras_.bytes = sentIndices_.bytes = sentClusters_.bytes = sentBoxes_.bytes = 0;
    ++generation_;
    dirty_      = true;
}

void ClusterRenderer::Remove(int mesh) { Remove(std::vector<int>{mesh}); }

void ClusterRenderer::Remove(const std::vector<int>& gone) {
    std::vector<uint8_t> drop(meshes_.size(), 0);
    bool                 any = false;
    for (int m : gone)
        if (m >= 0 && static_cast<size_t>(m) < meshes_.size() && !meshes_[static_cast<size_t>(m)].dead) drop[static_cast<size_t>(m)] = 1, any = true;
    if (!any) return;
    BeginScene();
    for (size_t id = 0; id < meshes_.size(); ++id) {
        if (!drop[id]) continue;
        MeshInfo& m = meshes_[id];
        deadVertices_ += m.vertexCount;
        m.dead = true;
        ++deadMeshes_;
    }
    for (Bucket& b : buckets_) {
        if (b.Mesh < 0 || static_cast<size_t>(b.Mesh) >= drop.size() || !drop[static_cast<size_t>(b.Mesh)]) continue;
        b = Bucket{};  // (its material and textures let go at once)
        b.Mesh = -1;
        ++deadBuckets_;
    }
    for (auto it = looks_.begin(); it != looks_.end();) {
        const int m = std::get<0>(it->first);
        if (m >= 0 && static_cast<size_t>(m) < drop.size() && drop[static_cast<size_t>(m)]) it = looks_.erase(it);
        else ++it;
    }
    if (deadVertices_ * 8 > vertices_.size() || deadBuckets_ * 8 > buckets_.size() + 1024) Compact();
    Regroup();
}

void ClusterRenderer::Group() {
    for (size_t b = groupOf_.size(); b < buckets_.size(); ++b) {
        const Bucket&          k    = buckets_[b];
        const TextureMaterial* look = k.Look.get();
        uint32_t               list = static_cast<uint32_t>(b);
        if (grouping_ && k.Mesh >= 0 && !(look && (look->Cutout() || look->Glass > 0.0f || look->Shading == TextureMaterial::kShadingImpostor || look->Shading == TextureMaterial::kShadingWater)))
            list = groups_.try_emplace(GroupKey{k.Shading.get(), look && look->TintOf && !look->Packed ? look->TintOf.get() : look, look ? look->Baked.get() : nullptr, k.Emissive.x, k.Emissive.y, k.Emissive.z, k.EmissiveFactor, k.ReceiveShadows}, list).first->second;
        groupOf_.push_back(list);
        // Positive values cull back faces. A packed surface needs its own maps in the G-buffer.
        const bool oneSided = !look || !(look->Cutout() || look->TwoSided || look->Glass > 0.0f || look->Shading == TextureMaterial::kShadingImpostor || look->Shading == TextureMaterial::kShadingWater ||
                                     look->Shading == TextureMaterial::kShadingFoliage);
        const float solid = look && look->Packed && !look->Baked && look->Shading == 0 ? 2.0f : 1.0f;
        tints_.emplace_back(look ? look->Tint : glm::vec3(1.0f), oneSided ? solid : look->Cutout() ? -1.0f : 0.0f);
    }
}

void ClusterRenderer::Compact() {
    // The meshes kept, in the order they were added (their vertices, indices and clusters lie in
    // that order), each moved down over what went before it.
    std::vector<GpuVertex>  vertices;
    std::vector<GpuExtra>   extras;
    std::vector<uint32_t>   indices;
    std::vector<GpuCluster> clusters;
    vertices.reserve(vertices_.size()), extras.reserve(extras_.size()), indices.reserve(indices_.size()), clusters.reserve(clusters_.size());
    for (size_t id = 0; id < meshes_.size(); ++id) {
        MeshInfo& m = meshes_[id];
        if (m.dead) {
            m      = MeshInfo{};
            m.dead = true;
            continue;
        }
        const uint32_t v0 = static_cast<uint32_t>(vertices.size()), i0 = static_cast<uint32_t>(indices.size()), c0 = static_cast<uint32_t>(clusters.size());
        vertices.insert(vertices.end(), vertices_.begin() + m.firstVertex, vertices_.begin() + m.firstVertex + m.vertexCount);
        extras.insert(extras.end(), extras_.begin() + m.firstVertex, extras_.begin() + m.firstVertex + m.vertexCount);
        indices.insert(indices.end(), indices_.begin() + m.firstIndex, indices_.begin() + m.firstIndex + m.indexCount);
        for (uint32_t c = 0; c < m.clusterCount; ++c) {
            GpuCluster gc = clusters_[m.firstCluster + c];
            gc.firstIndex = gc.firstIndex - m.firstIndex + i0;
            if (gc.errors.x >= 0.0f)
                for (uint32_t k = 0; k < 3 * (gc.packed >> 24); ++k) indices[gc.firstIndex + k] += v0 - m.firstVertex;
            clusters.push_back(gc);
        }
        m.firstVertex = v0, m.firstIndex = i0, m.firstCluster = c0;
    }
    vertices_ = std::move(vertices), extras_ = std::move(extras), indices_ = std::move(indices), clusters_ = std::move(clusters);
    boxes_.clear(), cuts_.Clear();
    // Their lists: those of the meshes gone go, the others close up (a mesh's, or a look's, stay together).
    std::vector<uint32_t> remap(buckets_.size(), 0);
    std::vector<Bucket>   buckets;
    for (size_t b = 0; b < buckets_.size(); ++b) {
        if (buckets_[b].Mesh < 0) continue;
        remap[b] = static_cast<uint32_t>(buckets.size());
        buckets.push_back(std::move(buckets_[b]));
    }
    buckets_ = std::move(buckets);
    for (MeshInfo& m : meshes_)
        if (!m.dead && m.bucketCount > 0) m.firstBucket = remap[m.firstBucket];
    for (auto& [key, first] : looks_) first = remap[first];
    deadVertices_ = deadBuckets_ = 0;
    sentVertices_.bytes = sentExtras_.bytes = sentIndices_.bytes = sentClusters_.bytes = sentBoxes_.bytes = 0;
    bucketUsed_.assign(buckets_.size(), 0);
    bucketLo_.assign(buckets_.size(), glm::vec3(0.0f)), bucketHi_.assign(buckets_.size(), glm::vec3(0.0f));
    dirty_ = true;
}

void ClusterRenderer::Place(int mesh, const glm::mat4& world, bool castsShadows) {
    if (mesh < 0 || static_cast<size_t>(mesh) >= meshes_.size() || meshes_[static_cast<size_t>(mesh)].dead) return;
    PlaceAt(mesh, meshes_[static_cast<size_t>(mesh)].firstBucket, world, castsShadows);
}

void ClusterRenderer::Place(int mesh, const glm::mat4& world, bool castsShadows, const Look& look) {
    if (mesh < 0 || static_cast<size_t>(mesh) >= meshes_.size() || meshes_[static_cast<size_t>(mesh)].dead || !look.Shading) return;
    PlaceAt(mesh, LookLists(mesh, look), world, castsShadows);
}

uint32_t ClusterRenderer::PushBones(const glm::mat4* bones, size_t boneCount) {
    const uint32_t first = static_cast<uint32_t>(bones_.size());
    if (bones && boneCount > 0) bones_.insert(bones_.end(), bones, bones + boneCount);
    else bones_.emplace_back(1.0f);
    return first + 1u;
}

uint32_t ClusterRenderer::PushSway(const std::shared_ptr<PlantSway>& plant, const glm::mat4& world) {
    CloseFront();
    return sway_->Add(plant, world) + 1u;
}

size_t ClusterRenderer::Bones() const { return bones_.size() + sway_->Bones(); }

// The poses: the last frame's are kept as they are on the GPU, this frame's sent (bones_) and worked out (sway_) into the other buffer.
void ClusterRenderer::SendBones() {
    std::swap(boneBuf_, lastBoneBuf_), std::swap(boneRoom_, lastBoneRoom_);
    const size_t all = std::max<size_t>(Bones(), 1);  // (a buffer even with no skinned copy: the draws' shaders declare it)
    if (!boneBuf_ || boneRoom_ < all) {
        boneRoom_ = all + all / 4;
        Fill(boneBuf_, nullptr, boneRoom_ * sizeof(glm::mat4), GL_DYNAMIC_COPY);
    }
    if (!bones_.empty()) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, boneBuf_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bones_.size() * sizeof(glm::mat4)), bones_.data());
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    sway_->Run(boneBuf_, static_cast<uint32_t>(bones_.size()), WindTime(), frontPlants_);
}

void ClusterRenderer::PlaceSkinned(int mesh, const glm::mat4& world, uint32_t bones, const glm::vec4& worldSphere, bool castsShadows, const Look& look) {
    if (mesh < 0 || static_cast<size_t>(mesh) >= meshes_.size() || meshes_[static_cast<size_t>(mesh)].dead || !look.Shading || bones == 0) return;
    PlaceAt(mesh, LookLists(mesh, look), world, castsShadows, bones, &worldSphere);
    ++skinnedCopies_;
}

void ClusterRenderer::PlaceSwaying(int mesh, const glm::mat4& world, uint32_t bones, float reach, bool castsShadows, const Look& look) {
    if (mesh < 0 || static_cast<size_t>(mesh) >= meshes_.size() || meshes_[static_cast<size_t>(mesh)].dead || !look.Shading || bones == 0) return;
    const MeshInfo& m = meshes_[static_cast<size_t>(mesh)];
    const glm::vec4 around(glm::vec3(world * glm::vec4(glm::vec3(m.sphere), 1.0f)), m.sphere.w * MaxScale(world) + reach);
    PlaceAt(mesh, LookLists(mesh, look), world, castsShadows, bones, &around);
    if (reach <= kMostReach) copies_.back().mesh.z |= std::max(static_cast<uint32_t>(std::ceil(reach * 32.0f)), 1u) << kReachShift;
    swayed_.emplace_back(static_cast<uint32_t>(copies_.size() - 1), reach);
    ++skinnedCopies_;
}

uint32_t ClusterRenderer::LookLists(int mesh, const Look& look) {
    const MeshInfo& m = meshes_[static_cast<size_t>(mesh)];
    const LookKey   key{mesh, look.Shading.get(), look.Texture.get(), look.Emissive.x, look.Emissive.y, look.Emissive.z, look.EmissiveFactor, look.ReceiveShadows};
    auto            it = looks_.find(key);
    if (it == looks_.end()) {
        // This mesh's lists for this look, made the first time it is placed with it.
        const uint32_t first = static_cast<uint32_t>(buckets_.size());
        for (uint32_t k = 0; k < m.bucketCount; ++k) {
            Bucket b;
            b.Mesh           = mesh;
            b.Shading        = look.Shading;
            b.Look           = look.Texture;
            b.Emissive       = look.Emissive;
            b.EmissiveFactor = look.EmissiveFactor;
            b.ReceiveShadows = look.ReceiveShadows;
            buckets_.push_back(std::move(b));
        }
        bucketUsed_.resize(buckets_.size(), 0);
        bucketLo_.resize(buckets_.size()), bucketHi_.resize(buckets_.size());
        Group();
        it = looks_.emplace(key, first).first;
    }
    return it->second;
}

void ClusterRenderer::PlaceAt(int mesh, uint32_t firstBucket, const glm::mat4& world, bool castsShadows, uint32_t bones, const glm::vec4* sphere) {
    const MeshInfo& m = meshes_[static_cast<size_t>(mesh)];
    GpuCopy         c;
    c.world  = world;
    c.mesh   = glm::uvec4(m.firstCluster, m.clusterCount, (castsShadows ? 1u : 0u) | (bones << 1), firstBucket);
    c.sphere = sphere ? *sphere : glm::vec4(glm::vec3(world * glm::vec4(glm::vec3(m.sphere), 1.0f)), m.sphere.w * MaxScale(world));
    CloseFront();
    copies_.push_back(c);
    tested_ += m.clusterCount;
    fullTriangles_ += m.triangles;
    leafTotal_ += m.leafClusters;
    UseLists(firstBucket, m.bucketCount, glm::vec3(c.sphere) - c.sphere.w, glm::vec3(c.sphere) + c.sphere.w);
}

ClusterRenderer::Placed ClusterRenderer::BeginPlaced() {
    CloseFront();
    Placed p;
    p.firstCopy = copies_.size(), p.firstSwayed = swayed_.size(), p.firstPlant = sway_->Plants(), p.firstBone = sway_->Bones();
    return p;
}

void ClusterRenderer::EndPlaced(Placed& p) const {
    const uint32_t firstBone = static_cast<uint32_t>(p.firstBone);
    p.copies.assign(copies_.begin() + static_cast<std::ptrdiff_t>(p.firstCopy), copies_.end());
    p.swayed.assign(swayed_.begin() + static_cast<std::ptrdiff_t>(p.firstSwayed), swayed_.end());
    p.plants = std::make_shared<const SwayingPlants>(sway_->Since(p.firstPlant, p.firstBone));
    for (auto& [copy, reach] : p.swayed) {
        copy -= static_cast<uint32_t>(p.firstCopy);
        p.copies[copy].mesh.z -= firstBone << 1;
    }
    for (const GpuCopy& c : p.copies) {
        const MeshInfo& m = meshes_[static_cast<size_t>(buckets_[c.mesh.w].Mesh)];
        p.tested += m.clusterCount, p.triangles += m.triangles, p.leaves += m.leafClusters;
        const glm::vec3 lo = glm::vec3(c.sphere) - c.sphere.w, hi = glm::vec3(c.sphere) + c.sphere.w;
        auto            it = std::find_if(p.lists.begin(), p.lists.end(), [&](const Placed::List& l) { return l.first == c.mesh.w; });
        if (it == p.lists.end()) p.lists.push_back({c.mesh.w, m.bucketCount, lo, hi});
        else it->lo = glm::min(it->lo, lo), it->hi = glm::max(it->hi, hi);
    }
    static uint64_t serial = 0;
    p.serial               = ++serial;
}

void ClusterRenderer::PlaceAgain(const Placed& p) {
    if (!front_.Next(p.serial)) {
        CloseFront();
        const uint32_t first = static_cast<uint32_t>(copies_.size()), firstBone = static_cast<uint32_t>(sway_->Bones());
        copies_.insert(copies_.end(), p.copies.begin(), p.copies.end());
        for (const auto& [copy, reach] : p.swayed) {
            copies_[first + copy].mesh.z += firstBone << 1;
            swayed_.emplace_back(first + copy, reach);
        }
        sway_->AddAgain(*p.plants);
        static const bool on = [] {
            const char* v = std::getenv("SE_STILL_FRONT");
            return !v || v[0] != '0';
        }();
        if (on) front_.Add(first, {p.serial, copies_.size(), swayed_.size(), sway_->Plants(), sway_->Bones()});
    }
    skinnedCopies_ += static_cast<uint32_t>(p.swayed.size());
    tested_ += p.tested, fullTriangles_ += p.triangles, leafTotal_ += p.leaves;
    for (const Placed::List& l : p.lists) UseLists(l.first, l.count, l.lo, l.hi);
}

void ClusterRenderer::UseLists(uint32_t first, uint32_t count, const glm::vec3& lo, const glm::vec3& hi) {
    for (uint32_t own = first; own < first + count; ++own) {
        const uint32_t b = groupOf_[own];
        if (!bucketUsed_[b]) {
            bucketUsed_[b] = 1;
            drawnBuckets_.push_back(static_cast<int>(b));
            bucketLo_[b] = lo, bucketHi_[b] = hi;
        } else {
            bucketLo_[b] = glm::min(bucketLo_[b], lo), bucketHi_[b] = glm::max(bucketHi_[b], hi);
        }
    }
}

void ClusterRenderer::ClustersIn(const glm::vec3& lo, const glm::vec3& hi, const ClusterDetail& detail, std::vector<glm::uvec2>& out) const {
    out.clear();
    auto apart = [&](const glm::vec3& c, float r) { return glm::any(glm::lessThan(c + r, lo)) || glm::any(glm::greaterThan(c - r, hi)); };
    size_t moves = 0;
    for (size_t i = 0; i < Copies(); ++i) {
        const GpuCopy& c = copies_[i];
        if (moves < moving_.size() && moving_[moves] == i) {
            ++moves;
            continue;
        }
        if (Loose(c.mesh.z) || apart(glm::vec3(c.sphere), c.sphere.w)) continue;  // skinned: where it is depends on the pose
        const float scale = MaxScale(c.world);
        for (const uint32_t k : cuts_.Of(c.mesh.x, c.mesh.y, scale, detail, [&](uint32_t at) { return clusters_[at].errors; })) {
            const GpuCluster& g = clusters_[k];
            if (!apart(glm::vec3(c.world * glm::vec4(glm::vec3(g.bounds), 1.0f)), g.bounds.w * scale)) out.emplace_back(static_cast<uint32_t>(i), k);
        }
    }
}

glm::vec4 ClusterRenderer::ListSphere(int b) const {
    if (b < 0 || static_cast<size_t>(b) >= bucketLo_.size()) return glm::vec4(0.0f, 0.0f, 0.0f, 1e6f);
    const glm::vec3 lo = bucketLo_[static_cast<size_t>(b)], hi = bucketHi_[static_cast<size_t>(b)];
    return glm::vec4(0.5f * (lo + hi), 0.5f * glm::length(hi - lo));
}

void ClusterRenderer::CloseFront() {
    if (!front_.Open()) return;
    front_.Close();
    const PlacedFront::End end = front_.Last();
    copies_.resize(end.copies), swayed_.resize(end.swayed);
    sway_->Begin(end.plants, end.bones);
    posesTold_ = std::min(posesTold_, end.swayed);
    // (With frames that chose nothing between, the least of them: what is on the card is the last Select's.)
    frontCopies_ = selected_ ? end.copies : std::min(frontCopies_, end.copies);
    frontPlants_ = selected_ ? end.plants : std::min(frontPlants_, end.plants);
    selected_    = false;
}

size_t ClusterRenderer::KeepFront() {
    CloseFront();
    const bool moved = posesFrom_ != bones_.size();
    selected_        = true;
    return moved ? 0 : frontCopies_;
}

// The poses of sway_ come after bones_ in the buffer.
void ClusterRenderer::TellPoses() {
    const uint32_t from = static_cast<uint32_t>(bones_.size()), by = from - static_cast<uint32_t>(posesFrom_);
    for (size_t k = by == 0 ? posesTold_ : 0; k < swayed_.size(); ++k) copies_[swayed_[k].first].mesh.z += (k < posesTold_ ? by : from) << 1;
    posesTold_ = swayed_.size(), posesFrom_ = from;
}

void ClusterRenderer::BeginScene() {
    CloseFront();
    front_.Begin();
    if (!front_.Open()) {
        copies_.clear(), swayed_.clear();
        sway_->Begin();
        posesTold_ = frontCopies_ = frontPlants_ = 0;
    }
    moving_.clear();
    bones_.clear();
    skinnedCopies_ = 0;
    for (int b : drawnBuckets_) bucketUsed_[static_cast<size_t>(b)] = 0;
    drawnBuckets_.clear();
    tested_ = fullTriangles_ = leafTotal_ = 0;
    views_ = -1, camera_ = 0;
    if (const bool group = MergeOn() && lists_[1].capacity <= kViewRoom; group != grouping_) grouping_ = group, Regroup();
}

const std::shared_ptr<VertexArray>& ClusterRenderer::Stub() {
    if (!stub_) {
        static const uint32_t none[3] = {0, 0, 0};
        stub_                         = std::make_shared<VertexArray>();
        stub_->SetIndexBuffer(std::make_shared<IndexBuffer>(none, 3u));
    }
    return stub_;
}

// `each` with the words of every voxel of a cluster of them; of triangles, nothing.
template <typename Each>
void ClusterRenderer::ForVoxels(const GpuCluster& cluster, const Each& each) const {
    if (cluster.errors.x >= 0.0f) return;
    const uint32_t* at = &indices_[cluster.firstIndex];
    const uint32_t  single = at[0], voxels = single + (static_cast<uint32_t>(cluster.packed >> 24) - single) / LeafVoxels::kBoxTriangles;
    for (uint32_t k = 0; k < voxels; ++k) each(at + 1 + VoxelRecord::kWords * k);
}

// The bones a cluster of a plant follows, a byte each, the first again in the bytes left over; all ones: more than eight.
glm::uvec2 ClusterRenderer::BonesIn(const GpuCluster& cluster) const {
    constexpr size_t           kMost = 8;
    std::array<uint8_t, kMost> found{};
    size_t                     count = 0;
    const auto                 add   = [&](uint32_t bone) {
        const auto end = found.begin() + std::min(count, kMost);
        if (std::find(found.begin(), end, static_cast<uint8_t>(bone)) != end) return;
        if (count < kMost) found[count] = static_cast<uint8_t>(bone);
        ++count;
    };
    const uint32_t from = cluster.firstIndex, corners = 3u * (cluster.packed >> 24);
    ForVoxels(cluster, [&](const uint32_t* words) {
        const uint32_t packed = VoxelRecord::BonesOf(words);
        if (PlantBones::WeightOf(packed) > 0.0f) add(PlantBones::BoneOf(packed));
        if (PlantBones::WeightOf(packed) < 1.0f) add(PlantBones::ParentOf(packed));
    });
    for (uint32_t i = from; cluster.errors.x >= 0.0f && i < from + corners && count <= kMost; ++i) {
        const glm::uvec2 skin = extras_[indices_[i]].skin;
        for (int k = 0; k < 4; ++k)
            if ((skin.y >> 8 * k & 0xFFu) != 0) add(skin.x >> 8 * k & 0xFFu);
    }
    if (count > kMost) return glm::uvec2(0xFFFFFFFFu);
    glm::uvec2 packed(0u);
    for (size_t k = 0; k < kMost; ++k) packed[static_cast<int>(k / 4)] |= static_cast<uint32_t>(found[k < count ? k : 0]) << 8 * (k % 4);
    return packed;
}

void ClusterRenderer::Upload() {
    if (!dirty_) return;
    for (size_t c = boxes_.size(); c < clusters_.size(); ++c) {
        glm::vec3      lo(1e30f), hi(-1e30f);
        const uint32_t from = clusters_[c].firstIndex, corners = 3u * (clusters_[c].packed >> 24);
        const auto     hold = [&](const glm::vec3& p) { lo = glm::min(lo, p), hi = glm::max(hi, p); };
        ForVoxels(clusters_[c], [&](const uint32_t* words) { hold(VoxelRecord::PositionOf(words, clusters_[c].bounds)); });
        for (uint32_t i = from; clusters_[c].errors.x >= 0.0f && i < from + corners; ++i) hold(glm::vec3(vertices_[indices_[i]].posU));
        const glm::uvec2 bones = BonesIn(clusters_[c]);
        boxes_.push_back({0.5f * (lo + hi), bones.x, 0.5f * (hi - lo) + std::max(-clusters_[c].errors.x, 0.0f), bones.y});  // (a voxel reaches past its middle)
    }
    UploadEnd(boxBuf_, sentBoxes_, boxes_.data(), boxes_.size() * sizeof(GpuBox));
    UploadEnd(vertexBuf_, sentVertices_, vertices_.data(), vertices_.size() * sizeof(GpuVertex));
    UploadEnd(extraBuf_, sentExtras_, extras_.data(), extras_.size() * sizeof(GpuExtra));
    UploadEnd(indexBuf_, sentIndices_, indices_.data(), indices_.size() * sizeof(uint32_t));
    UploadEnd(clusterBuf_, sentClusters_, clusters_.data(), clusters_.size() * sizeof(GpuCluster));
    dirty_ = false;
}

// What was added since the last time, after what the GPU has; all of it, with room to grow, when it
// does not fit or was closed up.
void ClusterRenderer::UploadEnd(uint32_t& buffer, Sent& sent, const void* data, size_t bytes) {
    if (!buffer || sent.bytes == 0 || bytes > sent.room) {
        sent.room = bytes + std::max<size_t>(bytes / 16, size_t(1) << 20);
        Fill(buffer, nullptr, sent.room, GL_STATIC_DRAW);
        sent.bytes = 0;
    }
    if (bytes > sent.bytes) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(sent.bytes), static_cast<GLsizeiptr>(bytes - sent.bytes), static_cast<const uint8_t*>(data) + sent.bytes);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    sent.bytes = bytes;
}

size_t ClusterRenderer::ListRoom(size_t needed, size_t had, size_t limit) {
    const size_t room = std::min(std::max({needed, had + had / 2, size_t(1024)}), limit);
    for (const size_t most : {kIndexRoom, kViewRoom})
        if (needed <= most) return std::min(room, most);
    return room;
}

void ClusterRenderer::Grow(List& list, size_t capacity, size_t limit) {
    const size_t buckets = std::max<size_t>(buckets_.size(), 1);
    if (list.visible && list.capacity >= capacity && list.bucketCapacity >= buckets) return;
    list.capacity       = ListRoom(capacity, list.capacity, limit);
    list.bucketCapacity = std::max(buckets + 256, list.bucketCapacity);  // (a list more each time something new is seen: not all four made again for each)
    Fill(list.visible, nullptr, 16 + 8 * list.capacity, GL_DYNAMIC_COPY);
    Fill(list.buckets, nullptr, 8 * list.bucketCapacity, GL_DYNAMIC_COPY);
    Fill(list.commands, nullptr, 16 * list.bucketCapacity, GL_DYNAMIC_COPY);
    Fill(list.draws, nullptr, 4 * (list.bucketCapacity + 2 * list.capacity), GL_DYNAMIC_COPY);
}

ClusterRenderer::Room ClusterRenderer::RoomNeeded(const glm::mat4& view, float cameraScale, float shadowScale, float nearPlane, const glm::vec4 planes[6]) const {
    if (leafTotal_ <= kIndexRoom) return {leafTotal_, leafTotal_};  // (small enough whatever is seen of it)
    return SumRuns<Room>(copies_.size(), kCopiesARun, [&](size_t from, size_t to) { return RoomOf(from, to, view, {cameraScale, shadowScale, nearPlane}, planes); });
}

ClusterRenderer::Room ClusterRenderer::RoomOf(size_t from, size_t to, const glm::mat4& view, const RoomScale& by, const glm::vec4 planes[6]) const {
    constexpr float kSlack = 0.01f;  // metres: a copy at the edge of the view counts as in it
    const auto [cameraScale, shadowScale, nearPlane] = by;
    Room            room;
    size_t          at = 0;  // (the copies come mesh after mesh: the last one's is most often the next one's)
    for (size_t k = from; k < to; ++k) {
        const GpuCopy& c = copies_[k];
        while (meshes_[at].dead || meshes_[at].firstCluster != c.mesh.x) at = at + 1 < meshes_.size() ? at + 1 : 0;
        const MeshInfo& m    = meshes_[at];
        bool            seen = true;
        for (int i = 0; i < 6 && seen; ++i) seen = glm::dot(glm::vec3(planes[i]), glm::vec3(c.sphere)) + planes[i].w >= -c.sphere.w - kSlack;
        const bool casts = (c.mesh.z & 1u) != 0;
        if (Loose(c.mesh.z)) {  // (skinned: the errors' spheres go with the pose)
            room.camera += seen ? m.leafClusters : 0, room.shadows += casts ? m.leafClusters : 0;
            continue;
        }
        const glm::vec3 s(glm::length(glm::vec3(c.world[0])), glm::length(glm::vec3(c.world[1])), glm::length(glm::vec3(c.world[2])));
        const float     least = std::min(s.x, std::min(s.y, s.z)), radius = m.most.Sphere().w * std::max(s.x, std::max(s.y, s.z));
        const glm::vec3 centre   = glm::vec3(view * (c.world * glm::vec4(glm::vec3(m.most.Sphere()), 1.0f)));
        const float     furthest = std::max(glm::length(centre) + radius, nearPlane), error = LeastError(m.voxels, m.simplified);
        if (seen) room.camera += m.most.Most(ClusterMesh::EdgeDepth(centre, radius, nearPlane) * error, furthest * error * cameraLod_.w, cameraScale * least);
        if (casts) room.shadows += m.most.Most(ClusterMesh::EyeDistance(centre, radius, nearPlane) * error, furthest * std::max(CutoutShadowError(), error) * shadowLod_.w, shadowScale * least);
    }
    return room;
}

ClusterRenderer::StillCasters ClusterRenderer::CountStillIn(size_t first, size_t last) {
    constexpr uint32_t kAll = (1u << kSunCascades) - 1u;
    const size_t       row  = StillRow();
    return SumRuns<StillCasters>(last - first, kCopiesARun, [&](size_t from, size_t to) {
        StillCasters sum;
        from += first, to += first;
        auto sways = std::ranges::lower_bound(swayed_, static_cast<uint32_t>(from), {}, &std::pair<uint32_t, float>::first);
        for (size_t i = from; i < to; ++i) {
            const bool casts = (copies_[i].mesh.z & 1u) != 0;
            uint32_t   flags = BonesOf(copies_[i].mesh.z) == 0 ? kAll : 0u;  // (else its limbs may move where it stands)
            if (sways != swayed_.end() && sways->first == i) {
                for (int c = 0; c < kSunCascades; ++c) {
                    const bool still = sways->second <= 0.5f * sunTexels_[c];
                    flags |= still ? 1u << c : 0u;
                    sum.swaying[c] += !still && casts;
                }
                ++sways;
            }
            if (motion_.StoodFor(i) < kStillFrames) flags = 0u;
            stillFlags_[i] = flags;
            for (int c = 0; c < kSunCascades; ++c) {
                const uint32_t still = flags >> c & 1u;
                stillSent_[c * row + i] = still;
                sum.moving[c] += casts && still == 0;
            }
        }
        return sum;
    });
}

void ClusterRenderer::CountStill(bool other, size_t same) {
    const size_t row = StillRow(), settled = settled_.Next(same);
    const bool   held = settled == stillHeld_ && row == stillRowWas_ && sunTexels_ == stillTexels_;
    stillFlags_.resize(copies_.size()), stillSent_.resize(kSunCascades * row);
    if (!held) {
        stillHeld_ = settled, stillRowWas_ = row, stillTexels_ = sunTexels_;
        stillCasters_ = CountStillIn(0, settled);
    }
    StillCasters all = stillCasters_;
    all += CountStillIn(settled, copies_.size());
    movingCasters_ = all.moving, swayingCasters_ = all.swaying;
    const DeltaBuffer::Same kept{.first = held ? settled * sizeof(uint32_t) : 0, .row = row * sizeof(uint32_t)};
    if (stillBuf_.Send(stillSent_.data(), stillSent_.size() * sizeof(uint32_t), kept) || other) ++stillVersion_;
}

void ClusterRenderer::FindMoved(bool other, size_t same) {
    motion_.Begin(copies_.size(), same);
    ForRuns(copies_.size() - same, kCopiesARun, [&](size_t from, size_t to) {
        for (size_t i = same + from; i < same + to; ++i) motion_.Set(i, static_cast<uint64_t>(copies_[i].mesh.x) << 32 | copies_[i].mesh.w, copies_[i].world, BonesOf(copies_[i].mesh.z));
    });
    motion_.Match();
    CountStill(other, same);
    // (An entry a copy, those that did not move left as they were: every core fills its own, and what is sent stays in place.)
    const size_t held = std::min(std::exchange(movedHeld_, 0), same);
    movedAny_         = motion_.MovedCount() > 0 || skinnedCopies_ > 0;
    if (!movedAny_) return;
    movedAt_.resize(copies_.size()), moved_.resize(copies_.size());
    const size_t moved = SumRuns<size_t>(copies_.size() - held, kCopiesARun, [&](size_t from, size_t to) { return FillMoved(held + from, held + to); });
    movedAny_          = moved > 0 || (!swayed_.empty() && swayed_.front().first < held);
    if (!movedAny_) return;
    movedHeld_ = same;  // (these were where they are: what is said of them holds while they are of the front)
    movedAtBuf_.Send(movedAt_.data(), movedAt_.size() * sizeof(uint32_t), {.first = held * sizeof(uint32_t)});
    movedBuf_.Send(moved_.data(), moved_.size() * sizeof(GpuWas), {.first = held * sizeof(GpuWas)});
}

size_t ClusterRenderer::FillMoved(size_t from, size_t to) {
    size_t moved = 0;
    for (size_t i = from; i < to; ++i) {
        movedAt_[i]   = 0u;
        const int was = motion_.Was(i);
        if (was < 0) continue;
        // (A skinned copy that stands where it stood may have moved its limbs.)
        const uint32_t bones = motion_.LastTag(was);
        if ((BonesOf(copies_[i].mesh.z) != 0) != (bones != 0) || (!motion_.Moved(i) && bones == 0)) continue;
        moved_[i]   = {motion_.LastWorld(was), glm::uvec4(bones, 0u, 0u, 0u)};
        movedAt_[i] = static_cast<uint32_t>(i + 1);
        ++moved;
    }
    return moved;
}

void ClusterRenderer::Select(const glm::mat4& view, const glm::mat4& projection, float viewportHeight, float shadowReach) {
    if (std::getenv("TEMP_COUNT") && lists_[0].visible) {
        static int seen = 0;
        if (const char* to = std::getenv("TEMP_DUMP"); to && ++seen == std::atoi(std::getenv("TEMP_AT"))) {
            uint32_t head[4];
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, lists_[0].visible);
            glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof head, head);
            std::vector<glm::uvec2> pairs(std::min<size_t>(head[0], lists_[0].capacity));
            glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 16, static_cast<GLsizeiptr>(pairs.size() * 8), pairs.data());
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
            const auto put = [&](const char* n, const void* d, size_t b) { if (FILE* f = std::fopen((std::string(to) + n).c_str(), "wb")) std::fwrite(d, 1, b, f), std::fclose(f); };
            put(".pairs", pairs.data(), pairs.size() * 8), put(".clusters", clusters_.data(), clusters_.size() * sizeof(GpuCluster)), put(".copies", copies_.data(), copies_.size() * sizeof(GpuCopy));
            const glm::vec4 by(chosen_.scale, chosen_.nearPlane, VoxelError(), CutoutShadowError());
            put(".view", &chosen_.view, 64), put(".by", &by, 16);
        }
        const Stats s = ReadStats();
        for (const auto& [n, v] : {std::pair<const char*, double>{"T copies", s.Copies}, {"T tested", double(s.Tested)}, {"T clusters", s.Clusters}, {"T triangles", s.Triangles}, {"T shadow clusters", s.ShadowClusters}, {"T shadow triangles", s.ShadowTriangles}}) perf::FrameLog::Get().Note(n, v);
    }
    CloseFront();
    if (copies_.empty() || !Enabled()) return;
    if (!select_) {
        select_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/cluster_select.comp"));
        select_->SetLabel("cluster_select.comp");
        if (!select_->IsValid()) SE_LOG_ERROR("[clusters] cluster_select.comp did not build: nothing will be drawn");
    }
    if (!select_->IsValid()) return;
    Upload();
    const size_t same = KeepFront();
    TellPoses();
    const bool other = copyBuf_.Send(copies_.data(), copies_.size() * sizeof(GpuCopy), {.first = same * sizeof(GpuCopy)});
    FindMoved(other, same);
    SendBones();
    Mark("plants: poses");
    // A copy's cut holds no more clusters than its mesh's level 0 (each level has fewer than the one
    // below). SE_CLUSTER_CAPACITY: fewer (a test of a list too short).
    static const size_t cap = [] {
        const char* v = std::getenv("SE_CLUSTER_CAPACITY");
        return v && v[0] ? static_cast<size_t>(std::max(std::atoll(v), 1LL)) : kMaxCapacity;
    }();
    if (groupOf_ != sentGroups_) {
        sentGroups_ = groupOf_;
        Fill(groupBuf_, sentGroups_.data(), sentGroups_.size() * sizeof(uint32_t), GL_DYNAMIC_DRAW);
    }
    if (tints_ != sentTints_) {
        sentTints_ = tints_;
        Fill(tintBuf_, sentTints_.data(), sentTints_.size() * sizeof(glm::vec4), GL_DYNAMIC_DRAW);
    }
    sunCascade_  = -1;
    if (sunAsked_ > 0 && --sunAsked_ == 0) sunReady_ = true;
    camera_      = 0;
    shadowFrom_  = 1;
    culledLists_ = false;
    indexed_[0].of = indexed_[1].of = -1;

    if (!Frozen() || !wasFrozen_) levelsFrom_ = {view, projection, viewportHeight};
    wasFrozen_ = Frozen();
    const float lodScale  = 0.5f * levelsFrom_.projection[1][1] * levelsFrom_.height / std::max(Pixels(), 1e-3f);
    const float nearPlane = levelsFrom_.projection[3][2] / (levelsFrom_.projection[2][2] - 1.0f);
    glm::vec4   planes[6];
    Planes(projection * view, planes);
    const glm::vec3 eye = glm::vec3(glm::inverse(view)[3]);
    // SE_CLUSTER_SHADOW_PIXELS: the shadows' clusters chosen for another error (a test: what of a
    // difference between two levels is the shadows').
    static const float shadowPixels = [] {
        const char* v = std::getenv("SE_CLUSTER_SHADOW_PIXELS");
        return v && v[0] ? static_cast<float>(std::atof(v)) : 0.0f;
    }();
    const float shadowScale = shadowPixels > 0.0f ? lodScale * std::max(Pixels(), 1e-3f) / shadowPixels : lodScale;
    Room        room        = RoomNeeded(levelsFrom_.view, lodScale, shadowScale, nearPlane, planes);
    room.shadows            = std::max(room.shadows, stillRoom_);
    for (int l = 0; l < kCulled; ++l) Grow(lists_[l], std::min(l == 1 ? room.shadows : room.camera, cap), cap);
    // (Past what views can be culled for, the sun's lists hold what one of its maps does, not the whole scene: RoomForSun.)
    const bool   whole = ViewsFor(lists_[1].capacity) > 0 || !BigViews();
    const size_t most  = whole ? cap : std::min(cap, kViewPairs / kSunViews);
    for (int l : {kCulled, kSun}) Grow(lists_[l], std::min(whole ? room.shadows : std::min(room.shadows, sunRoom_), most), most);
    Run(lists_[0], false, levelsFrom_.view, lodScale, nearPlane, planes, eye, 0.0f);
    Mark("clusters: chosen for the camera");
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    chosen_       = {levelsFrom_.view, eye, shadowScale, nearPlane, shadowReach};
    shadowChosen_ = false;
    static const bool always = [] {
        const char* v = std::getenv("SE_CLUSTER_SHADOWS_ASKED");
        return v && v[0] == '0';
    }();
    if (always) ChooseForShadows();
    if (reportAsked_) {
        reportAsked_ = false;
        report_      = ReadStats();
        const auto cpu = CpuSelect(view, projection, viewportHeight);
        report_.CpuClusters = cpu.first, report_.CpuTriangles = cpu.second;
        reportReady_ = true;
        sunAsked_    = 2;  // (frames: the far cascades are drawn in turns)
        for (SunStats& s : sunStats_) s = {};
    }
}

bool ClusterRenderer::TakeReport(Stats& out) {
    if (!reportReady_) return false;
    reportReady_ = false;
    out          = report_;
    return true;
}

void ClusterRenderer::ChooseForShadows() {
    if (shadowChosen_ || !lists_[1].visible) return;
    shadowChosen_ = true;
    Run(lists_[1], true, chosen_.view, chosen_.scale, chosen_.nearPlane, nullptr, chosen_.eye, chosen_.reach);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
}

void ClusterRenderer::Run(List& list, bool shadow, const glm::mat4& view, float lodScale, float nearPlane, const glm::vec4* planes, const glm::vec3& eye, float reach) {
    SelectClusters(list, shadow, {view, eye, lodScale, nearPlane, reach}, planes, 0.0f);
    Finish(list);
}

void ClusterRenderer::SelectClusters(List& list, bool shadow, const Chosen& from, const glm::vec4* planes, float leastDepth, Casters which) {
    ComputeShader& cs = *select_;
    cs.Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kVisible, list.visible);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBuckets, list.buckets);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCommands, list.commands);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kVertices, vertexBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kIndices, indexBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kClusters, clusterBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCopies, copyBuf_.Id());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kDraws, list.draws);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kGroups, groupBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, tintBuf_);
    const size_t row = StillRow() * sizeof(uint32_t);
    glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 5, stillBuf_.Id(), static_cast<GLintptr>(which == Casters::All ? 0 : sunCascade_ * row), static_cast<GLsizeiptr>(row));
    cs.SetInt("uStillOnly", static_cast<int>(which));
    const int buckets = static_cast<int>(buckets_.size());
    cs.SetFloat("uVoxelError", VoxelError() * (shadow && leastDepth > 0.0f ? SunVoxels(sunCascade_) : 1.0f));
    cs.SetFloat("uCutoutError", shadow && leastDepth <= 0.0f ? CutoutShadowError() : 1.0f);  // (in the sun's maps, leaves at the texel's error too: thinner crowns let light through)
    cs.SetInt("uBuckets", buckets);
    cs.SetInt("uCapacity", static_cast<int>(list.capacity));
    cs.SetMat4("uView", from.view);
    cs.SetFloat("uLodScale", from.scale);
    cs.SetVec4("uDistanceLod", shadow ? shadowLod_ : cameraLod_);
    cs.SetFloat("uNear", from.nearPlane);
    cs.SetFloat("uLeastDepth", leastDepth);
    cs.SetInt("uCull", planes ? 1 : 0);
    for (int i = 0; i < 6; ++i) cs.SetVec4("uPlanes[" + std::to_string(i) + "]", planes ? planes[i] : glm::vec4(0.0f));
    cs.SetVec3("uEye", from.eye);
    cs.SetFloat("uReach", from.reach);
    cs.SetInt("uShadow", shadow ? 1 : 0);

    // (SE_CLUSTER_SKIP_FINE=0: every cluster of every copy in view, for checks.)
    static const bool skipFine = [] { const char* v = std::getenv("SE_CLUSTER_SKIP_FINE"); return !(v && v[0] == '0'); }();
    cs.SetInt("uSkipFine", skipFine ? 1 : 0);
    cs.SetInt("uStep", 0);
    cs.Dispatch((static_cast<uint32_t>(buckets) + kGroupSize - 1) / kGroupSize, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    cs.SetInt("uStep", 1);
    for (size_t base = 0; base < copies_.size(); base += kMaxGroups) {
        cs.SetInt("uCopyBase", static_cast<int>(base));
        cs.Dispatch(static_cast<uint32_t>(std::min<size_t>(kMaxGroups, copies_.size() - base)), 1, 1);
    }
}

bool ClusterRenderer::KeepsStill() const {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLUSTER_SUN_CACHE");
        return !v || v[0] != '0';
    }();
    return on && views_ >= 0 && SunTexels() > 0.0f && CullListsOn();
}

uint32_t ClusterRenderer::StillIn(int cascade, const glm::vec4 planes[6], float texel) const { return MostIn(planes, texel, cascade); }

uint32_t ClusterRenderer::MostIn(const glm::vec4 planes[6], float texel, int still) const {
    return SumRuns<uint32_t>(copies_.size(), kCopiesARun, [&](size_t from, size_t to) { return MostOf(from, to, planes, texel, still); });
}

uint32_t ClusterRenderer::MostOf(size_t first, size_t last, const glm::vec4 planes[6], float texel, int still) const {
    const float error = SunTexels() * texel;  // metres
    uint32_t    most  = 0;
    size_t      at    = 0;  // (as in RoomNeeded)
    for (size_t k = first; k < last; ++k) {
        const GpuCopy& c = copies_[k];
        while (meshes_[at].dead || meshes_[at].firstCluster != c.mesh.x) at = at + 1 < meshes_.size() ? at + 1 : 0;
        if ((c.mesh.z & 1u) == 0 || (still >= 0 && (stillFlags_[k] >> still & 1u) == 0)) continue;
        bool in = true;
        for (int i = 0; i < 6 && in; ++i) in = glm::dot(glm::vec3(planes[i]), glm::vec3(c.sphere)) + planes[i].w >= -c.sphere.w;
        if (!in) continue;
        const MeshInfo& m = meshes_[at];
        if (still < 0 && Loose(c.mesh.z)) {
            most += m.leafClusters;
            continue;
        }
        const glm::vec3 s(glm::length(glm::vec3(c.world[0])), glm::length(glm::vec3(c.world[1])), glm::length(glm::vec3(c.world[2])));
        const float     least = std::min(s.x, std::min(s.y, s.z));
        float           from = error, to = error;  // where the eye would see more of an error than the map does, its distance tells the level
        if (still < 0) {
            const glm::vec3 centre = glm::vec3(chosen_.view * (c.world * glm::vec4(glm::vec3(m.most.Sphere()), 1.0f)));
            const float     radius = m.most.Sphere().w * std::max(s.x, std::max(s.y, s.z));
            from = std::max(from, ClusterMesh::EyeDistance(centre, radius, chosen_.nearPlane) / chosen_.scale);
            to   = std::max(to, (glm::length(centre) + radius) / chosen_.scale);
        }
        const float own = LeastError(m.voxels, m.simplified);
        most += std::min(m.most.Most(from * own, to * own, least) + 1, m.leafClusters);  // (one more: the shader multiplies in another order)
    }
    return most;
}

bool ClusterRenderer::RoomForStill(uint32_t clusters) {
    if (sunOnly_) return RoomForSun(clusters);
    stillRoom_ = std::max<size_t>(stillRoom_, clusters);
    return clusters <= std::min(lists_[kSun].capacity, viewRoom_);
}

void ClusterRenderer::StillCopies(std::vector<StillCopy>& out) const {
    out.clear();
    for (size_t i = 0; i < copies_.size(); ++i) {
        const GpuCopy& c = copies_[i];
        if (stillFlags_[i] != 0 && (c.mesh.z & 1u) != 0) out.push_back({static_cast<uint64_t>(c.mesh.x) << 32 | c.mesh.w, stillFlags_[i], c.world, c.sphere});
    }
}

bool ClusterRenderer::RoomForSun(size_t clusters) {
    if (clusters <= viewRoom_) return true;
    const size_t room = std::min(clusters + clusters / 4, kViewPairs / kSunViews);
    if (clusters > room) return false;
    sunRoom_ = room;
    for (int l : {kCulled, kSun}) Grow(lists_[l], room, room);
    MakeViews(lists_[kSun].capacity);
    return true;
}

bool ClusterRenderer::ChooseForSun(int cascade, const glm::vec4 planes[6], float texel, Casters which) {
    shadowFrom_ = 1;
    sunCascade_ = cascade;
    if (views_ < 0 || SunTexels() <= 0.0f) return true;
    if ((which == Casters::Moving && movingCasters_[cascade] == 0) || (which == Casters::Still && StillIn(cascade, planes, texel) == 0)) return false;
    if (sunOnly_ && which != Casters::Still && !RoomForSun(MostIn(planes, texel, -1))) return true;
    SelectClusters(lists_[kSun], true, chosen_, planes, SunTexels() * texel * chosen_.scale, which);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    shadowFrom_ = kSun;
    SunStats& told = sunStats_[cascade];
    if (sunAsked_ > 0) told.Texel = texel;
    TellSun(lists_[kSun].visible, 0, told.Chosen, &told.ChosenTriangles);
    return true;
}

// A report's frame: two counts of `from`, `at` bytes in (waits for the GPU).
void ClusterRenderer::TellSun(uint32_t from, size_t at, uint32_t& first, uint32_t* second) {
    if (sunAsked_ == 0 || sunCascade_ < 0) return;
    uint32_t n[2] = {0, 0};
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, from);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(at), sizeof n, n);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    first += n[0];
    if (second) *second += n[1];
}

bool ClusterRenderer::TakeSunReport(SunStats (&out)[4]) {
    if (!sunReady_) return false;
    sunReady_ = false;
    std::copy_n(std::begin(sunStats_), 4, std::begin(out));  // (the near ones)
    return true;
}

void ClusterRenderer::Finish(List& list) {
    ComputeShader& cs = *select_;
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    cs.SetInt("uStep", 2);
    cs.Dispatch(1, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    cs.SetInt("uStep", 3);
    cs.Dispatch(static_cast<uint32_t>((list.capacity + kGroupSize - 1) / kGroupSize), 1, 1);
}

// The clusters the camera's list holds that cluster_occlude.comp keeps, into lists_[to] and its draws.
void ClusterRenderer::Occlude(int to, int phase) {
    List& list = lists_[to];
    auto  bind = [&](GLuint at, uint32_t buffer) { glBindBufferBase(GL_SHADER_STORAGE_BUFFER, at, buffer); };
    const int buckets = static_cast<int>(buckets_.size());
    select_->Bind();
    bind(kVisible, list.visible), bind(kBuckets, list.buckets), bind(kCommands, list.commands), bind(kDraws, list.draws), bind(kGroups, groupBuf_);
    bind(kClusters, clusterBuf_), bind(kCopies, copyBuf_.Id());
    select_->SetInt("uBuckets", buckets);
    select_->SetInt("uCapacity", static_cast<int>(list.capacity));
    select_->SetInt("uStep", 0);
    select_->Dispatch((static_cast<uint32_t>(buckets) + kGroupSize - 1) / kGroupSize, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

    occlude_->Bind();
    bind(0, lists_[0].visible), bind(1, list.buckets), bind(2, list.visible), bind(4, seenBuf_), bind(5, boxBuf_), bind(8, boneBuf_);
    occlude_->SetInt("uPhase", phase);
    occlude_->SetInt("uCapacity", static_cast<int>(lists_[0].capacity));
    occlude_->SetInt("uKnown", furthest_ != 0 && furthestLevels_ > 0 ? 1 : 0);
    occlude_->SetInt("uLevels", furthestLevels_);
    occlude_->SetMat4("uViewProj", furthestViewProj_);
    occlude_->SetMat4("uNow", viewProj_);
    const bool leaves = phase == 2 && !leftOut_.empty();
    occlude_->SetInt("uLeaveOut", leaves ? 1 : 0);
    if (leaves) bind(6, leftOutBuf_);
    occlude_->SetInt("uFurthest", 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, furthest_);
    occlude_->Dispatch(static_cast<uint32_t>((lists_[0].capacity + kGroupSize - 1) / kGroupSize), 1, 1);
    const bool late = phase == 1 && lateReady_;
    Mark("hidden clusters: test");
    if (late) AddLate(list), Mark("hidden triangles: test again");

    select_->Bind();
    bind(kVisible, list.visible), bind(kBuckets, list.buckets), bind(kCommands, list.commands);
    if (late) bind(6, lateBuf_), bind(kGroups, groupBuf_), bind(kDraws, list.draws);
    Finish(list);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    Mark("hidden clusters: lists");
    const bool was = furthest_ != 0 && furthestLevels_ > 0 && wasDepth_ != 0 && wasDepthSize_ == glm::ivec2(size_);
    Index(0, to, viewProj_, size_, !SeenOn() ? 0 : phase > 0 ? 2 : was ? 1 : 0);
    camera_ = to;
}

void ClusterRenderer::BuildFurthest(uint32_t depth, int width, int height) {
    auto below = [](int n) { int p = 1; while (2 * p <= n) p *= 2; return p; };
    const glm::ivec2 size(below(width), below(height));
    if (size != furthestSize_ || !furthest_) {
        if (furthest_) glDeleteTextures(1, &furthest_);
        furthestSize_ = size, furthestLevels_ = 1;
        while ((std::max(size.x, size.y) >> furthestLevels_) > 0) ++furthestLevels_;
        glGenTextures(1, &furthest_);
        glBindTexture(GL_TEXTURE_2D, furthest_);
        glTexStorage2D(GL_TEXTURE_2D, furthestLevels_, GL_R32F, size.x, size.y);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    depth_->Bind();
    depth_->SetInt("uFrom", 0);
    glActiveTexture(GL_TEXTURE0);
    for (int level = 0; level < furthestLevels_; ++level) {
        glBindTexture(GL_TEXTURE_2D, level == 0 ? depth : furthest_);
        glBindImageTexture(0, furthest_, level, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
        depth_->SetInt("uFromLevel", level - 1);
        const glm::ivec2 at = glm::max(size >> level, glm::ivec2(1));
        depth_->Dispatch(static_cast<uint32_t>((at.x + 7) / 8), static_cast<uint32_t>((at.y + 7) / 8), 1);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    furthestViewProj_ = viewProj_;
}

bool ClusterRenderer::OccludeFirst(const glm::mat4& viewProjection, int width, int height) {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLUSTER_OCCLUSION");
        return !v || v[0] != '0';
    }();
    if (copies_.empty() || !Enabled() || !select_ || !select_->IsValid() || !lists_[0].visible) return false;
    viewProj_ = viewProjection, size_ = glm::vec2(static_cast<float>(width), static_cast<float>(height));
    if (!on) {
        Index(0, 0, viewProj_, size_, 0);
        return false;
    }
    if (!occlude_) {
        occlude_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/cluster_occlude.comp"));
        depth_   = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/cluster_depth.comp"));
        occlude_->SetLabel("cluster_occlude.comp"), depth_->SetLabel("cluster_depth.comp");
        if (!occlude_->IsValid() || !depth_->IsValid()) SE_LOG_ERROR("[clusters] the occlusion's shaders did not build: hidden clusters are drawn");
    }
    if (!occlude_->IsValid() || !depth_->IsValid()) return false;
    if (seenRoom_ < lists_[0].capacity) {
        seenRoom_ = lists_[0].capacity;
        Fill(seenBuf_, nullptr, seenRoom_ * sizeof(uint32_t), GL_DYNAMIC_COPY);
        Fill(lateBuf_, nullptr, (4 + 6 * seenRoom_) * sizeof(uint32_t), GL_DYNAMIC_COPY);
    }
    Occlude(kFirst, 0);
    return true;
}

void ClusterRenderer::OccludeSecond(uint32_t depth, int width, int height) {
    BuildFurthest(depth, width, height);
    Mark("depth pyramid");
    isDepth_ = depth;
    Occlude(kSecond, 1);
}

void ClusterRenderer::OccludeFigures(uint32_t commands, uint32_t boxes, int count) {
    if (!figures_) {
        figures_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/figure_occlude.comp"));
        figures_->SetLabel("figure_occlude.comp");
        if (!figures_->IsValid()) SE_LOG_ERROR("[clusters] figure_occlude.comp did not build: hidden characters are drawn");
    }
    if (count <= 0 || !figures_->IsValid()) return;
    figures_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, commands);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, boxes);
    figures_->SetInt("uFigures", count);
    figures_->SetInt("uLevels", furthestLevels_);
    figures_->SetMat4("uViewProj", furthestViewProj_);
    figures_->SetInt("uFurthest", 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, furthest_);
    figures_->Dispatch((static_cast<uint32_t>(count) + kGroupSize - 1) / kGroupSize, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
}
void ClusterRenderer::OccludeScene(uint32_t depth, int width, int height, const std::vector<int>& leftOut) {
    BuildFurthest(depth, width, height);
    Mark("depth pyramid");
    isDepth_ = depth;
    leftOut_.assign(leftOut.empty() ? 0 : buckets_.size(), 0u);
    for (const int list : leftOut)
        if (list >= 0 && static_cast<size_t>(list) < leftOut_.size()) leftOut_[static_cast<size_t>(list)] = 1u;
    if (!leftOut_.empty()) Fill(leftOutBuf_, leftOut_.data(), leftOut_.size() * sizeof(uint32_t), GL_STREAM_DRAW);
    Occlude(kScene, 2);
    KeepDepth(depth, width, height);
    Mark("depth kept");
}

void ClusterRenderer::SceneNeedsAll() {
    if (leftOut_.empty() || camera_ != kScene) return;
    leftOut_.clear();
    Occlude(kScene, 2);
}

void ClusterRenderer::ViewPlanes(const glm::mat4& viewProjection, glm::vec4 out[6]) { Planes(viewProjection, out); }

// SE_CLUSTER_BIG_VIEWS=0: none past kViewRoom (to compare).
bool ClusterRenderer::BigViews() {
    static const bool big = [] {
        const char* v = std::getenv("SE_CLUSTER_BIG_VIEWS");
        return !v || v[0] != '0';
    }();
    return big;
}

int ClusterRenderer::ViewsFor(size_t room) {
    if (room <= kViewRoom) return kViews;
    const int views = static_cast<int>(std::min<size_t>(kViewPairs / room, kViews));
    return BigViews() && views >= kSunViews ? views : 0;
}

void ClusterRenderer::SetMerged(const std::vector<uint32_t>& merged) {
    views_            = -1;
    size_t room       = lists_[1].capacity;
    sunOnly_          = BigViews() && ViewsFor(room) == 0;
    if (sunOnly_) room = lists_[kSun].capacity;
    if (!MergeOn() || copies_.empty() || room == 0 || ViewsFor(room) == 0 || merged.empty()) return;
    if (!cullView_) {
        cullView_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/cluster_view.comp"));
        cullView_->SetLabel("cluster_view.comp");
        if (!cullView_->IsValid()) SE_LOG_ERROR("[clusters] cluster_view.comp did not build: shadows drawn list by list");
    }
    if (!cullView_->IsValid()) return;
    static thread_local std::vector<uint32_t> all;  // (every list, by the one it is drawn in)
    all.assign(merged.size(), 0u);
    for (size_t b = 0; b < all.size(); ++b) all[b] = merged[groupOf_[b]];
    if (all != merged_) {
        merged_ = all;
        Fill(mergedBuf_, merged_.data(), merged_.size() * sizeof(uint32_t), GL_DYNAMIC_DRAW);
    }
    sunViews_ = 0;
    MakeViews(room);
}

void ClusterRenderer::MakeViews(size_t room) {
    if (room != viewRoom_) {
        viewRoom_ = room, viewCount_ = ViewsFor(room);
        Fill(viewDraws_, nullptr, sizeof(uint32_t) * (viewCount_ + 2 * room * viewCount_), GL_DYNAMIC_COPY);
        Fill(viewCommands_, nullptr, 16 * kViews, GL_DYNAMIC_COPY);
    }
    views_ = 0;
    cullView_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCommands, viewCommands_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kDraws, viewDraws_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kVisible, lists_[1].visible);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBuckets, mergedBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kClusters, clusterBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCopies, copyBuf_.Id());
    cullView_->SetInt("uStep", 0);
    cullView_->SetInt("uViews", viewCount_);
    cullView_->SetInt("uRoom", static_cast<int>(viewRoom_));
    cullView_->Dispatch((kViews + kGroupSize - 1) / kGroupSize, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
}

void ClusterRenderer::Mark(const char* name) {
    if (marks_) marks_->Mark(name);
}

// The buffers list or view `which` is indexed with, as large as `clusters` and `lists` ask for.
void ClusterRenderer::MakeIndexed(Indexed& x, size_t clusters, size_t lists) {
    const size_t indices = std::min(clusters * 384, kMostIndices);
    if (x.room < indices) x.room = indices, Fill(x.index, nullptr, indices * sizeof(uint32_t), GL_DYNAMIC_COPY);
    if (x.clusters < clusters) x.clusters = clusters, Fill(x.masks, nullptr, clusters * 16, GL_DYNAMIC_COPY);
    if (x.lists < lists + 1) x.lists = lists + 256, Fill(x.commands, nullptr, (4 + 5 * x.lists) * sizeof(uint32_t), GL_DYNAMIC_COPY);
    if (!x.vao) glGenVertexArrays(1, &x.vao);
}

bool ClusterRenderer::MakeIndexShader() {
    if (!index_) {
        index_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/cluster_index.comp"));
        index_->SetLabel("cluster_index.comp");
        if (!index_->IsValid()) SE_LOG_ERROR("[clusters] cluster_index.comp did not build: clusters drawn without indices");
    }
    return index_->IsValid();
}

// What cluster_index.comp reads of the clusters, and the depth it tests them against (0: none).
void ClusterRenderer::BindIndexing(const glm::mat4& viewProjection, const glm::vec2& size, uint32_t depth) {
    auto bind = [](GLuint at, uint32_t buffer) { glBindBufferBase(GL_SHADER_STORAGE_BUFFER, at, buffer); };
    index_->Bind();
    bind(6, lateBuf_), bind(8, boneBuf_), bind(9, extraBuf_), bind(kGroups, groupBuf_), bind(kVertices, vertexBuf_), bind(kIndices, indexBuf_), bind(kClusters, clusterBuf_), bind(kCopies, copyBuf_.Id());
    index_->SetMat4("uPicture", viewProjection);
    index_->SetVec2("uSize", size);
    index_->SetInt("uDepth", 1);
    index_->SetInt("uFurthest", 0);
    index_->SetInt("uLevels", furthestLevels_);
    index_->SetMat4("uViewProj", furthestViewProj_);
    if (depth == 0) return;
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, depth);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, furthest_);
}

// The depth is drawn into next: nothing may read it by what is left bound.
static void LeaveDepth() {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
}

// The index buffer the camera's list `of`, or the shadow maps' view `of`, is drawn with from here on.
void ClusterRenderer::Index(int which, int of, const glm::mat4& viewProjection, const glm::vec2& size, int behind) {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLUSTER_INDEXED");
        return !v || v[0] != '0';
    }();
    Indexed& x = indexed_[which];
    x.of       = -1;
    const size_t holds = which == 1 ? viewRoom_ : lists_[of].capacity, lists = which == 1 ? 0 : buckets_.size();
    if (!on || View() != 0 || holds == 0 || size.x <= 0.0f || !MakeIndexShader()) return;  // (the debug view tells triangles by their corners)
    MakeIndexed(x, holds, std::max<size_t>(lists, 1));
    x.merged  = which == 0 && (of == kFirst || of == kSecond);
    x.partial = holds * 384 > x.room;
    auto bind = [](GLuint at, uint32_t buffer) { glBindBufferBase(GL_SHADER_STORAGE_BUFFER, at, buffer); };
    BindIndexing(viewProjection, size, behind == 1 ? wasDepth_ : behind == 2 ? isDepth_ : 0);
    bind(0, x.commands), bind(2, which == 1 ? viewCommands_ : lists_[of].commands), bind(3, tintBuf_), bind(4, x.index), bind(5, x.masks);
    bind(kDraws, which == 1 ? viewDraws_ : lists_[of].draws);
    index_->SetInt("uLists", static_cast<int>(lists));
    index_->SetInt("uView", of);
    index_->SetInt("uBase", which == 1 ? static_cast<int>(viewCount_ + 2 * viewRoom_ * static_cast<size_t>(of)) : static_cast<int>(lists));
    index_->SetInt("uBackCull", which == 0 ? 1 : 0);  // (a lamp's and the sun's maps hold both sides)
    index_->SetInt("uMerged", x.merged ? 1 : 0);
    index_->SetInt("uRoom", static_cast<int>(x.room));
    index_->SetInt("uBehind", behind);
    for (int step = 0; step < 4; ++step) {
        index_->SetInt("uStep", step);
        if (step & 1) {
            glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, x.commands);
            glDispatchComputeIndirect(0);
            glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
        } else {
            index_->Dispatch(step == 0 ? static_cast<uint32_t>((lists + 1 + kGroupSize - 1) / kGroupSize) : 1, 1, 1);
        }
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT | GL_ELEMENT_ARRAY_BARRIER_BIT);
        if (which == 0 && (step & 1)) Mark(step == 1 ? "hidden triangles: test" : "hidden triangles: indices");
    }
    LeaveDepth();
    lateReady_ = behind == 1;
    x.of = of;
}

// Of the clusters drawn first, those of which a triangle the last frame's depth hid shows now: into `list` with those not drawn yet.
void ClusterRenderer::AddLate(const List& list) {
    BindIndexing(viewProj_, size_, isDepth_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, list.buckets);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, list.visible);
    index_->SetInt("uBehind", 2);
    index_->SetInt("uStep", 4);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, lateBuf_);
    glDispatchComputeIndirect(0);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    LeaveDepth();
    lateReady_ = false;
}

// The finished depth, kept whole for the next frame to test against.
void ClusterRenderer::KeepDepth(uint32_t depth, int width, int height) {
    if (glm::ivec2(width, height) != wasDepthSize_) {
        if (wasDepth_) glDeleteTextures(1, &wasDepth_);
        wasDepthSize_ = {width, height};
        glGenTextures(1, &wasDepth_);
        glBindTexture(GL_TEXTURE_2D, wasDepth_);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, width, height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    depth_->Bind();
    depth_->SetInt("uFrom", 0);
    depth_->SetInt("uFromLevel", -1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, depth);
    glBindImageTexture(0, wasDepth_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
    depth_->Dispatch(static_cast<uint32_t>((width + 7) / 8), static_cast<uint32_t>((height + 7) / 8), 1);
    glBindTexture(GL_TEXTURE_2D, 0);  // (it is drawn into next: not read by what is left bound)
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

void ClusterRenderer::BindViewCull(const glm::vec4 planes[6], const glm::mat4& viewProjection, const SunReach* sun, int sunTiles) {
    if (shadowFrom_ == 1) ChooseForShadows();
    static const char* const names[6] = {"uPlanes[0]", "uPlanes[1]", "uPlanes[2]", "uPlanes[3]", "uPlanes[4]", "uPlanes[5]"};
    cullView_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kVisible, lists_[shadowFrom_].visible);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBuckets, mergedBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCommands, viewCommands_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kClusters, clusterBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCopies, copyBuf_.Id());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kDraws, viewDraws_);
    if (sun) sun->Bind(*cullView_);
    else cullView_->SetInt("uSunReachOn", 0);
    cullView_->SetInt("uSunTiles", sunTiles);
    if (sunTiles >= 0) cullView_->SetMat4("uSunMatrix", viewProjection);
    for (int i = 0; i < 6; ++i) cullView_->SetVec4(names[i], planes[i]);
}

int ClusterRenderer::CullView(const glm::vec4 planes[6], const glm::mat4& viewProjection, int size, const SunReach* sun, int sunTiles) {
    const bool ofSun = sun || sunTiles >= 0;
    if (ofSun && sunViews_ < kSunViews) ++sunViews_;
    if (views_ < 0 || (sunOnly_ && shadowFrom_ == 1) || views_ + (viewCount_ < kViews ? kSunViews - sunViews_ : 0) >= viewCount_) return -1;
    BindViewCull(planes, viewProjection, sun, sunTiles);
    cullView_->SetInt("uStep", 1);
    cullView_->SetInt("uView", views_);
    cullView_->Dispatch(static_cast<uint32_t>((viewRoom_ + kGroupSize - 1) / kGroupSize), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    if (shadowFrom_ == kSun) TellSun(viewCommands_, 16 * static_cast<size_t>(views_) + 4, sunStats_[std::max(sunCascade_, 0)].Solid, nullptr);
    Index(1, views_, viewProjection, glm::vec2(static_cast<float>(size)), 0);
    return views_++;
}

bool ClusterRenderer::CullLists(const glm::vec4 planes[6], const glm::mat4& viewProjection, const SunReach* sun, int sunTiles, bool all) {
    culledLists_ = false;
    if (!CullListsOn() || views_ < 0 || (sunOnly_ && shadowFrom_ == 1)) return false;
    List& list = lists_[kCulled];
    auto  bind = [&](GLuint at, uint32_t buffer) { glBindBufferBase(GL_SHADER_STORAGE_BUFFER, at, buffer); };
    auto  bindList = [&] { bind(kVisible, list.visible), bind(kBuckets, list.buckets), bind(kCommands, list.commands), bind(kDraws, list.draws), bind(kGroups, groupBuf_); };
    const int buckets = static_cast<int>(buckets_.size());
    select_->Bind();
    bindList();
    select_->SetInt("uBuckets", buckets);
    select_->SetInt("uCapacity", static_cast<int>(list.capacity));
    select_->SetInt("uStep", 0);
    select_->Dispatch((static_cast<uint32_t>(buckets) + kGroupSize - 1) / kGroupSize, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

    BindViewCull(planes, viewProjection, sun, sunTiles);
    bind(4, list.visible), bind(5, list.buckets), bind(6, groupBuf_);
    cullView_->SetInt("uStep", 2);
    cullView_->SetInt("uAll", all ? 1 : 0);
    cullView_->Dispatch(static_cast<uint32_t>((lists_[shadowFrom_].capacity + kGroupSize - 1) / kGroupSize), 1, 1);

    TellSun(list.visible, 0, sunStats_[std::max(sunCascade_, 0)].Cutout, &sunStats_[std::max(sunCascade_, 0)].CutoutTriangles);
    select_->Bind();
    bindList();
    bind(kClusters, clusterBuf_), bind(kCopies, copyBuf_.Id());
    Finish(list);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    culledLists_ = true;
    return true;
}

void ClusterRenderer::DrawView(Shader& shader, int view) {
    if (view < 0 || view >= kViews) return;
    const Indexed* indexed = indexed_[1].of == view ? &indexed_[1] : nullptr;
    DrawFrom(shader, viewDraws_, viewCommands_, view, true, indexed);
    if (indexed && indexed->partial) DrawFrom(shader, viewDraws_, viewCommands_, view, true, nullptr);
}

void ClusterRenderer::Draw(Shader& shader, int bucket, bool shadow) {
    const List& list = lists_[!shadow ? camera_ : culledLists_ ? static_cast<int>(kCulled) : 1];
    if (!list.commands || bucket < 0 || static_cast<size_t>(bucket) >= list.bucketCapacity || copies_.empty() || !Enabled()) return;
    if (shadow && !culledLists_ && !shadowChosen_) ChooseForShadows(), shader.bind();
    const Indexed* indexed = !shadow && indexed_[0].of == camera_ ? &indexed_[0] : nullptr;
    DrawFrom(shader, list.draws, list.commands, bucket, shadow, indexed);
    if (indexed && indexed->partial) DrawFrom(shader, list.draws, list.commands, bucket, shadow, nullptr);
}

// Draws the clusters `draws` lists for `list`, with that list's command in `commands`.
void ClusterRenderer::Surfaces() {
    surfaces_.resize(buckets_.size());
    for (size_t b = 0; b < buckets_.size(); ++b) {
        const Bucket&          k = buckets_[b];
        const TextureMaterial* m = k.Look.get();
        // (As SceneRenderer::RenderGBufferPass sets them for a draw.)
        const glm::vec4 base      = !m || m->HasAlbedo() ? glm::vec4(1.0f) : m->BaseColor;
        const float     metallic  = !m || m->HasMetallic() || m->Packed ? 0.0f : m->MetallicFactor;
        const float     roughness = !m || m->HasRoughness() || m->Packed ? 1.0f : m->RoughnessFactor;
        surfaces_[b].base = glm::vec4(glm::vec3(base), std::clamp(metallic, 0.0f, 1.0f) * (1.0f - glm::smoothstep(0.1f, 0.5f, roughness)));
        surfaces_[b].glow = glm::vec4(k.Emissive * k.EmissiveFactor, std::clamp(roughness, 0.0f, 1.0f) + (m && m->Baked ? 2.0f : 0.0f));
    }
    if (surfaceBuf_ && surfaces_ == sentSurfaces_) return;
    sentSurfaces_ = surfaces_;
    Fill(surfaceBuf_, surfaces_.data(), surfaces_.size() * sizeof(Surface), GL_DYNAMIC_DRAW);
}

void ClusterRenderer::DrawMerged(Shader& shader) {
    if (!indexed_[0].merged || indexed_[0].of != camera_) return;  // (each list is drawn by itself)
    const List& list = lists_[camera_];
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kSurfaces, surfaceBuf_);
    shader.setInt("uClusterSurface", 1);
    DrawFrom(shader, list.draws, list.commands, 0, false, &indexed_[0], static_cast<int>(buckets_.size()));
    if (indexed_[0].partial)
        for (const int b : drawnBuckets_)
            if (Merges(b)) DrawFrom(shader, list.draws, list.commands, b, false, nullptr);
    shader.setInt("uClusterSurface", 0);
}

void ClusterRenderer::DrawFrom(Shader& shader, uint32_t draws, uint32_t commands, int bucket, bool shadow, const Indexed* indexed, int command) {
    // A shader that does not read cluster_fetch.glsl would draw the stand-in's nothing 128 times a cluster.
    if (shader.getUniformLocation("uClusters") < 0) {
        static bool told = false;
        if (!told) SE_LOG_WARN("[clusters] a pass's shader has no cluster_fetch.glsl: its cluster lists are not drawn");
        told = true;
        return;
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kVertices, vertexBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kExtras, extraBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBones, boneBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kIndices, indexBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kClusters, clusterBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCopies, copyBuf_.Id());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kDraws, draws);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, indexed ? indexed->commands : commands);
    // (Only the G-buffer's shader asks what moved; the bindings 1 and 2 are the selection's too.)
    if (!shadow && shader.getUniformLocation("uClusterMotion") >= 0) {
        shader.setInt("uClusterMotion", movedAny_ ? 1 : 0);
        if (!movedAtBuf_.Id()) movedAtBuf_.Send(nullptr, 0), movedBuf_.Send(nullptr, 0);
        if (!lastBoneBuf_) Fill(lastBoneBuf_, nullptr, sizeof(glm::mat4), GL_DYNAMIC_COPY), lastBoneRoom_ = 1;
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kMovedAt, movedAtBuf_.Id());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kMoved, movedBuf_.Id());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kLastBones, lastBoneBuf_);
    } else if (!shadow) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kTints, tintBuf_);
    }
    shader.setInt("uClusters", indexed ? 2 : 1);
    shader.setInt("uClusterBucket", bucket);
    shader.setInt("uClusterView", View());
    if (indexed) {
        glBindVertexArray(indexed->vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexed->index);
        glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, reinterpret_cast<const void*>((4u + (shadow ? 0u : static_cast<uintptr_t>(command >= 0 ? command : bucket) * 5u)) * 4u));
        glBindVertexArray(0);
    } else {
        Stub()->Bind();
        glDrawArraysIndirect(GL_TRIANGLES, reinterpret_cast<const void*>(static_cast<uintptr_t>(bucket) * 16u));
    }
    shader.setInt("uClusters", 0);
    shader.setInt("uClusterView", 0);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
}

std::pair<uint32_t, uint64_t> ClusterRenderer::CpuSelect(const glm::mat4& view, const glm::mat4& projection, float) const {
    std::pair<uint32_t, uint64_t> out{0, 0};
    if (copies_.empty() || !Enabled()) return out;
    const Eye&  from      = levelsFrom_;
    const float lodScale  = 0.5f * from.projection[1][1] * from.height / std::max(Pixels(), 1e-3f);
    const float nearPlane = from.projection[3][2] / (from.projection[2][2] - 1.0f);
    const auto  covers    = [](float error) { return error < 0.0f ? -error / VoxelError() : error; };
    glm::vec4   planes[6];
    Planes(projection * view, planes);
    auto inView = [&](const glm::vec3& c, float r) {
        for (const glm::vec4& p : planes)
            if (glm::dot(glm::vec3(p), c) + p.w < -r) return false;
        return true;
    };
    for (const GpuCopy& copy : copies_) {
        if (!inView(glm::vec3(copy.sphere), copy.sphere.w)) continue;
        const glm::mat4 mv = from.view * copy.world;
        const glm::vec3 s(glm::length(glm::vec3(copy.world[0])), glm::length(glm::vec3(copy.world[1])), glm::length(glm::vec3(copy.world[2])));
        const float maxS = std::max(s.x, std::max(s.y, s.z));
        float pixel = lodScale * std::min(s.x, std::min(s.y, s.z));
        if (cameraLod_.w > 1.f && copy.sphere.w > cameraLod_.z && !Loose(copy.mesh.z)) {
            const float distance = glm::length(glm::vec3(from.view * glm::vec4(glm::vec3(copy.sphere), 1.f))) - copy.sphere.w;
            pixel /= glm::mix(1.f, cameraLod_.w, glm::smoothstep(cameraLod_.x, cameraLod_.y, distance));
        }
        for (uint32_t k = 0; k < copy.mesh.y; ++k) {
            const GpuCluster& c  = clusters_[copy.mesh.x + k];
            const glm::vec3   gc = glm::vec3(mv * glm::vec4(glm::vec3(c.groupLodBounds), 1.0f));
            if (!(ClusterMesh::EdgeDepth(gc, c.groupLodBounds.w * maxS, nearPlane) <= pixel * covers(c.errors.y))) continue;
            const glm::vec3 oc = glm::vec3(mv * glm::vec4(glm::vec3(c.lodBounds), 1.0f));
            if (!(ClusterMesh::EdgeDepth(oc, c.lodBounds.w * maxS, nearPlane) > pixel * covers(c.errors.x))) continue;
            if (!Loose(copy.mesh.z) && !inView(glm::vec3(copy.world * glm::vec4(glm::vec3(c.bounds), 1.0f)), c.bounds.w * maxS + static_cast<float>(copy.mesh.z >> kReachShift) / 32.0f)) continue;
            ++out.first;
            out.second += c.packed >> 24;
        }
    }
    return out;
}

ClusterRenderer::Stats ClusterRenderer::ReadStats() {
    ChooseForShadows();
    Stats s;
    s.Copies        = static_cast<uint32_t>(copies_.size());
    s.SkinnedCopies = skinnedCopies_;
    s.Tested        = tested_;
    s.FullTriangles = fullTriangles_;
    for (int l = 0; l < 2; ++l) {
        if (!lists_[l].visible) continue;
        uint32_t head[2] = {0, 0};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lists_[l].visible);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof head, head);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        if (head[0] > lists_[l].capacity) s.Overflow = true;
        (l == 0 ? s.Clusters : s.ShadowClusters)   = std::min<uint32_t>(head[0], static_cast<uint32_t>(lists_[l].capacity));
        (l == 0 ? s.Triangles : s.ShadowTriangles) = head[1];
    }
    if (furthestLevels_ > 0 && lists_[kScene].visible) {
        uint32_t head[4] = {};  // (and those the scene pass leaves out: cluster_occlude.comp)
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lists_[kScene].visible);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof head, head);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        s.FrontClusters = head[0] + head[2], s.FrontTriangles = head[1] + head[3];
    }
    return s;
}

}  // namespace se
