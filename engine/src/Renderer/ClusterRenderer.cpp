#include "engine/renderer/ClusterRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <glad/glad.h>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/ModelData.h"

namespace se {

namespace {

// Binding points of the storage buffers (shaders/include/cluster_fetch.glsl, core/cluster_select.comp).
enum : GLuint { kVisible = 0, kBuckets = 1, kCommands = 2, kVertices = 11, kIndices = 12, kClusters = 13, kCopies = 14, kDraws = 15 };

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

ClusterRenderer::ClusterRenderer() = default;

ClusterRenderer::~ClusterRenderer() {
    GLuint bufs[] = {vertexBuf_, indexBuf_, clusterBuf_, copyBuf_, lists_[0].visible, lists_[0].buckets, lists_[0].commands, lists_[0].draws,
                     lists_[1].visible, lists_[1].buckets, lists_[1].commands, lists_[1].draws};
    for (GLuint b : bufs)
        if (b) glDeleteBuffers(1, &b);
}

bool ClusterRenderer::Enabled() {
    static const bool on = [] {
        const char* v = std::getenv("SE_CLUSTERS");
        return !(v && std::strcmp(v, "0") == 0);
    }();
    return on;
}

float& ClusterRenderer::Pixels() {
    static float pixels = 1.0f;
    return pixels;
}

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
    static const char* const names[kViewModes] = {"off", "triangles", "clusters", "groups", "levels"};
    return mode >= 0 && mode < kViewModes ? names[mode] : "off";
}

int ClusterRenderer::Add(const ModelVertex* vertices, size_t vertexCount, const ClusterMesh& mesh, const std::vector<std::shared_ptr<Material>>& shading,
                         const std::vector<std::shared_ptr<TextureMaterial>>& looks) {
    if (!vertices || vertexCount == 0 || mesh.Empty() || shading.empty()) return -1;
    MeshInfo info;
    info.firstCluster = static_cast<uint32_t>(clusters_.size());
    info.clusterCount = static_cast<uint32_t>(mesh.Clusters.size());
    info.firstBucket  = static_cast<uint32_t>(buckets_.size());
    for (const ClusterMeshCluster& c : mesh.Clusters) info.bucketCount = std::max(info.bucketCount, c.Material + 1);
    if (info.firstBucket + info.bucketCount >= (1u << 20)) {
        SE_LOG_ERROR("[clusters] more than a million material lists");
        return -1;
    }
    const uint32_t baseVertex = static_cast<uint32_t>(vertices_.size()), baseIndex = static_cast<uint32_t>(indices_.size());
    vertices_.reserve(vertices_.size() + vertexCount);
    for (size_t i = 0; i < vertexCount; ++i) {
        const ModelVertex& v    = vertices[i];
        const float        side = glm::dot(glm::cross(v.Normal, v.Tangent), v.Bitangent) < 0.0f ? -1.0f : 1.0f;
        vertices_.push_back({glm::vec4(v.Position, v.TexCoord.x), glm::vec4(v.Normal, v.TexCoord.y), glm::vec4(v.Tangent, side)});
    }
    indices_.reserve(indices_.size() + mesh.Indices.size());
    for (uint32_t i : mesh.Indices) indices_.push_back(baseVertex + i);
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const ClusterMeshCluster& c : mesh.Clusters) {
        const ClusterMeshGroup& g = mesh.Groups[c.Group];
        GpuCluster              gc;
        gc.bounds         = c.Bounds;
        gc.lodBounds      = c.LodBounds;
        gc.groupLodBounds = g.LodBounds;
        gc.errors         = {c.LodError, g.ParentError};
        gc.firstIndex     = baseIndex + c.FirstIndex;
        gc.packed         = (c.TriangleCount << 24) | (std::min(c.Level, 15u) << 20) | (info.firstBucket + c.Material);
        clusters_.push_back(gc);
        if (c.Level == 0) {
            ++info.leafClusters;
            info.triangles += c.TriangleCount;
            lo = glm::min(lo, glm::vec3(c.Bounds) - c.Bounds.w), hi = glm::max(hi, glm::vec3(c.Bounds) + c.Bounds.w);
        }
    }
    const glm::vec3 centre = 0.5f * (lo + hi);
    float           radius = 0.0f;
    for (const ClusterMeshCluster& c : mesh.Clusters)
        if (c.Level == 0) radius = std::max(radius, glm::length(glm::vec3(c.Bounds) - centre) + c.Bounds.w);
    info.sphere = glm::vec4(centre, radius);
    for (uint32_t m = 0; m < info.bucketCount; ++m) {
        Bucket b;
        b.Mesh    = static_cast<int>(meshes_.size());
        b.Shading = shading[std::min<size_t>(m, shading.size() - 1)];
        b.Look    = looks.empty() ? nullptr : looks[std::min<size_t>(m, looks.size() - 1)];
        buckets_.push_back(std::move(b));
    }
    bucketUsed_.resize(buckets_.size(), 0);
    meshes_.push_back(info);
    dirty_ = true;
    return static_cast<int>(meshes_.size() - 1);
}

void ClusterRenderer::Clear() {
    BeginScene();
    vertices_.clear(), indices_.clear(), clusters_.clear(), meshes_.clear(), buckets_.clear(), bucketUsed_.clear();
    dirty_ = true;
}

void ClusterRenderer::Place(int mesh, const glm::mat4& world, bool castsShadows) {
    if (mesh < 0 || static_cast<size_t>(mesh) >= meshes_.size()) return;
    const MeshInfo& m = meshes_[static_cast<size_t>(mesh)];
    GpuCopy         c;
    c.world  = world;
    c.mesh   = glm::uvec4(m.firstCluster, m.clusterCount, castsShadows ? 1u : 0u, static_cast<uint32_t>(mesh));
    c.sphere = glm::vec4(glm::vec3(world * glm::vec4(glm::vec3(m.sphere), 1.0f)), m.sphere.w * MaxScale(world));
    copies_.push_back(c);
    tested_ += m.clusterCount;
    fullTriangles_ += m.triangles;
    leafTotal_ += m.leafClusters;
    for (uint32_t b = m.firstBucket; b < m.firstBucket + m.bucketCount; ++b)
        if (!bucketUsed_[b]) {
            bucketUsed_[b] = 1;
            drawnBuckets_.push_back(static_cast<int>(b));
        }
}

void ClusterRenderer::BeginScene() {
    copies_.clear();
    for (int b : drawnBuckets_) bucketUsed_[static_cast<size_t>(b)] = 0;
    drawnBuckets_.clear();
    tested_ = fullTriangles_ = leafTotal_ = 0;
}

const std::shared_ptr<VertexArray>& ClusterRenderer::Stub() {
    if (!stub_) {
        static const uint32_t none[3] = {0, 0, 0};
        stub_                         = std::make_shared<VertexArray>();
        stub_->SetIndexBuffer(std::make_shared<IndexBuffer>(none, 3u));
    }
    return stub_;
}

void ClusterRenderer::Upload() {
    if (!dirty_) return;
    Fill(vertexBuf_, vertices_.data(), vertices_.size() * sizeof(GpuVertex), GL_STATIC_DRAW);
    Fill(indexBuf_, indices_.data(), indices_.size() * sizeof(uint32_t), GL_STATIC_DRAW);
    Fill(clusterBuf_, clusters_.data(), clusters_.size() * sizeof(GpuCluster), GL_STATIC_DRAW);
    dirty_ = false;
}

void ClusterRenderer::Grow(List& list, size_t capacity, size_t limit) {
    const size_t buckets = std::max<size_t>(buckets_.size(), 1);
    if (list.visible && list.capacity >= capacity && list.bucketCapacity >= buckets) return;
    list.capacity       = std::max(capacity, list.capacity + list.capacity / 2);
    list.capacity       = std::min(std::max<size_t>(list.capacity, 1024), limit);
    list.bucketCapacity = std::max(buckets, list.bucketCapacity);
    Fill(list.visible, nullptr, 16 + 8 * list.capacity, GL_DYNAMIC_COPY);
    Fill(list.buckets, nullptr, 8 * list.bucketCapacity, GL_DYNAMIC_COPY);
    Fill(list.commands, nullptr, 16 * list.bucketCapacity, GL_DYNAMIC_COPY);
    Fill(list.draws, nullptr, 4 * (list.bucketCapacity + 2 * list.capacity), GL_DYNAMIC_COPY);
}

void ClusterRenderer::Select(const glm::mat4& view, const glm::mat4& projection, float viewportHeight, float shadowReach) {
    if (copies_.empty() || !Enabled()) return;
    if (!select_) {
        select_ = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/cluster_select.comp"));
        if (!select_->IsValid()) SE_LOG_ERROR("[clusters] cluster_select.comp did not build: nothing will be drawn");
    }
    if (!select_->IsValid()) return;
    Upload();
    Fill(copyBuf_, copies_.data(), copies_.size() * sizeof(GpuCopy), GL_STREAM_DRAW);
    // A copy's cut holds no more clusters than its mesh's level 0 (each level has fewer than the one
    // below). SE_CLUSTER_CAPACITY: fewer (a test of a list too short).
    static const size_t cap = [] {
        const char* v = std::getenv("SE_CLUSTER_CAPACITY");
        return v && v[0] ? static_cast<size_t>(std::max(std::atoll(v), 1LL)) : kMaxCapacity;
    }();
    for (List& l : lists_) Grow(l, std::min<size_t>(leafTotal_, cap), cap);

    const float lodScale  = 0.5f * projection[1][1] * viewportHeight / std::max(Pixels(), 1e-3f);
    const float nearPlane = projection[3][2] / (projection[2][2] - 1.0f);
    glm::vec4   planes[6];
    Planes(projection * view, planes);
    const glm::vec3 eye = glm::vec3(glm::inverse(view)[3]);
    Run(lists_[0], false, view, lodScale, nearPlane, planes, eye, 0.0f);
    // SE_CLUSTER_SHADOW_PIXELS: the shadows' clusters chosen for another error (a test: what of a
    // difference between two levels is the shadows').
    static const float shadowPixels = [] {
        const char* v = std::getenv("SE_CLUSTER_SHADOW_PIXELS");
        return v && v[0] ? static_cast<float>(std::atof(v)) : 0.0f;
    }();
    const float shadowScale = shadowPixels > 0.0f ? lodScale * std::max(Pixels(), 1e-3f) / shadowPixels : lodScale;
    Run(lists_[1], true, view, shadowScale, nearPlane, nullptr, eye, shadowReach);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    if (reportAsked_) {
        reportAsked_ = false;
        report_      = ReadStats();
        const auto cpu = CpuSelect(view, projection, viewportHeight);
        report_.CpuClusters = cpu.first, report_.CpuTriangles = cpu.second;
        reportReady_ = true;
    }
}

bool ClusterRenderer::TakeReport(Stats& out) {
    if (!reportReady_) return false;
    reportReady_ = false;
    out          = report_;
    return true;
}

void ClusterRenderer::Run(List& list, bool shadow, const glm::mat4& view, float lodScale, float nearPlane, const glm::vec4* planes, const glm::vec3& eye, float reach) {
    ComputeShader& cs = *select_;
    cs.Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kVisible, list.visible);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBuckets, list.buckets);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCommands, list.commands);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kVertices, vertexBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kIndices, indexBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kClusters, clusterBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCopies, copyBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kDraws, list.draws);
    const int buckets = static_cast<int>(buckets_.size());
    cs.SetInt("uBuckets", buckets);
    cs.SetInt("uCapacity", static_cast<int>(list.capacity));
    cs.SetMat4("uView", view);
    cs.SetFloat("uLodScale", lodScale);
    cs.SetFloat("uNear", nearPlane);
    cs.SetInt("uCull", planes ? 1 : 0);
    for (int i = 0; i < 6; ++i) cs.SetVec4("uPlanes[" + std::to_string(i) + "]", planes ? planes[i] : glm::vec4(0.0f));
    cs.SetVec3("uEye", eye);
    cs.SetFloat("uReach", reach);
    cs.SetInt("uShadow", shadow ? 1 : 0);

    cs.SetInt("uStep", 0);
    cs.Dispatch((static_cast<uint32_t>(buckets) + kGroupSize - 1) / kGroupSize, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    cs.SetInt("uStep", 1);
    for (size_t base = 0; base < copies_.size(); base += kMaxGroups) {
        cs.SetInt("uCopyBase", static_cast<int>(base));
        cs.Dispatch(static_cast<uint32_t>(std::min<size_t>(kMaxGroups, copies_.size() - base)), 1, 1);
    }
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    cs.SetInt("uStep", 2);
    cs.Dispatch(1, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    cs.SetInt("uStep", 3);
    cs.Dispatch(static_cast<uint32_t>((list.capacity + kGroupSize - 1) / kGroupSize), 1, 1);
}

void ClusterRenderer::Draw(Shader& shader, int bucket, bool shadow) {
    const List& list = lists_[shadow ? 1 : 0];
    if (!list.commands || bucket < 0 || static_cast<size_t>(bucket) >= list.bucketCapacity || copies_.empty() || !Enabled()) return;
    // A shader that does not read cluster_fetch.glsl would draw the stand-in's nothing 128 times a cluster.
    if (shader.getUniformLocation("uClusters") < 0) {
        static bool told = false;
        if (!told) SE_LOG_WARN("[clusters] a pass's shader has no cluster_fetch.glsl: its cluster lists are not drawn");
        told = true;
        return;
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kVertices, vertexBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kIndices, indexBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kClusters, clusterBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kCopies, copyBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kDraws, list.draws);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, list.commands);
    shader.setInt("uClusters", 1);
    shader.setInt("uClusterBucket", bucket);
    shader.setInt("uClusterView", View());
    Stub()->Bind();
    glDrawArraysIndirect(GL_TRIANGLES, reinterpret_cast<const void*>(static_cast<uintptr_t>(bucket) * 16u));
    shader.setInt("uClusters", 0);
    shader.setInt("uClusterView", 0);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
}

std::pair<uint32_t, uint64_t> ClusterRenderer::CpuSelect(const glm::mat4& view, const glm::mat4& projection, float viewportHeight) const {
    std::pair<uint32_t, uint64_t> out{0, 0};
    if (copies_.empty() || !Enabled()) return out;
    const float lodScale  = 0.5f * projection[1][1] * viewportHeight / std::max(Pixels(), 1e-3f);
    const float nearPlane = projection[3][2] / (projection[2][2] - 1.0f);
    glm::vec4   planes[6];
    Planes(projection * view, planes);
    auto inView = [&](const glm::vec3& c, float r) {
        for (const glm::vec4& p : planes)
            if (glm::dot(glm::vec3(p), c) + p.w < -r) return false;
        return true;
    };
    for (const GpuCopy& copy : copies_) {
        if (!inView(glm::vec3(copy.sphere), copy.sphere.w)) continue;
        const glm::mat4 mv = view * copy.world;
        const glm::vec3 s(glm::length(glm::vec3(copy.world[0])), glm::length(glm::vec3(copy.world[1])), glm::length(glm::vec3(copy.world[2])));
        const float     maxS = std::max(s.x, std::max(s.y, s.z)), pixel = lodScale * std::min(s.x, std::min(s.y, s.z));
        for (uint32_t k = 0; k < copy.mesh.y; ++k) {
            const GpuCluster& c  = clusters_[copy.mesh.x + k];
            const glm::vec3   gc = glm::vec3(mv * glm::vec4(glm::vec3(c.groupLodBounds), 1.0f));
            if (!(ClusterMesh::EdgeDepth(gc, c.groupLodBounds.w * maxS, nearPlane) <= pixel * c.errors.y)) continue;
            const glm::vec3 oc = glm::vec3(mv * glm::vec4(glm::vec3(c.lodBounds), 1.0f));
            if (!(ClusterMesh::EdgeDepth(oc, c.lodBounds.w * maxS, nearPlane) > pixel * c.errors.x)) continue;
            if (!inView(glm::vec3(copy.world * glm::vec4(glm::vec3(c.bounds), 1.0f)), c.bounds.w * maxS)) continue;
            ++out.first;
            out.second += c.packed >> 24;
        }
    }
    return out;
}

ClusterRenderer::Stats ClusterRenderer::ReadStats() {
    Stats s;
    s.Copies        = static_cast<uint32_t>(copies_.size());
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
    return s;
}

}  // namespace se
