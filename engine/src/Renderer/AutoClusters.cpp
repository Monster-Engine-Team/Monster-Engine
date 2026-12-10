#include "engine/renderer/AutoClusters.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "engine/Shader.h"
#include "engine/core/ThreadPool.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/Material.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/ModelData.h"

namespace se {

namespace {

bool& EnabledFlag() {
    static bool on = [] {
        const char* e = std::getenv("SE_AUTO_CLUSTERS");
        return !(e && e[0] == '0') && ClusterRenderer::Enabled();
    }();
    return on;
}

bool Logging() {
    static const bool on = [] {
        const char* e = std::getenv("SE_AUTO_CLUSTER_LOG");
        return e && e[0] == '1';
    }();
    return on;
}

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// The meshes whose VertexArray went, with the ClusterRenderer generation their number belongs to.
std::mutex&                               ForgottenLock() { static std::mutex m; return m; }
std::vector<std::pair<int, uint32_t>>&    Forgotten() { static std::vector<std::pair<int, uint32_t>> v; return v; }

// Where model.vert reads each of a vertex's attributes from: location 0 the position, 1 the
// normal, 2 the uv, 3 the tangent, 4 the bitangent, 5 the lightmap's uv.
constexpr int kLocations = 6;
constexpr ShaderDataType kTypes[kLocations] = {ShaderDataType::Float3, ShaderDataType::Float3, ShaderDataType::Float2,
                                               ShaderDataType::Float3, ShaderDataType::Float3, ShaderDataType::Float2};
struct Source {
    const uint8_t* bytes  = nullptr;
    uint32_t       stride = 0;
};

}  // namespace

const char* AutoClusterStats::ReasonName(int reason) {
    static const char* const names[kReasons] = {"no indices", "changes (dynamic)", "laid out otherwise", "instanced", "too small",
                                                "no copy of its vertices", "nothing built", "a coarser level", "drawn as glass, water, card or foliage"};
    return reason >= 0 && reason < kReasons ? names[reason] : "?";
}

AutoClusters::AutoClusters() {
    // Two builders: the game's own threads keep the rest. SE_AUTO_CLUSTER_THREADS: other.
    size_t threads = 2;
    if (const char* e = std::getenv("SE_AUTO_CLUSTER_THREADS"); e && e[0]) threads = static_cast<size_t>(std::max(1, std::atoi(e)));
    pool_ = std::make_unique<ThreadPool>(threads);
}

AutoClusters::~AutoClusters() {
    for (Job& j : jobs_)
        if (j.result.valid()) j.result.wait();
    pool_.reset();
}

bool AutoClusters::Enabled() { return EnabledFlag(); }
void AutoClusters::SetEnabled(bool on) { EnabledFlag() = on && ClusterRenderer::Enabled(); }

uint32_t& AutoClusters::MinTriangles() {
    static uint32_t n = [] {
        const char* e = std::getenv("SE_AUTO_CLUSTER_MIN");
        return e && e[0] ? static_cast<uint32_t>(std::max(1, std::atoi(e))) : 1u;
    }();
    return n;
}

bool AutoClusters::Wanted(const VertexArray& mesh) { return Enabled() && mesh.Cluster().state != VertexArray::ClusterSlot::kRefused; }

void AutoClusters::Forget(int mesh, uint32_t generation) {
    std::lock_guard<std::mutex> g(ForgottenLock());
    Forgotten().emplace_back(mesh, generation);
}

void AutoClusters::Refuse(VertexArray& mesh, AutoClusterStats::Reason why, uint64_t triangles) {
    mesh.Cluster().state = VertexArray::ClusterSlot::kRefused;
    mesh.Cluster().mesh  = -1;
    ++stats_.Refused;
    ++stats_.RefusedBy[why];
    if (Logging()) std::printf("## auto clusters: refused a mesh of %llu triangles: %s\n", static_cast<unsigned long long>(triangles), AutoClusterStats::ReasonName(why));
}

bool AutoClusters::LookFits(const ClusterRenderer::Look& look) {
    if (!look.Shading) return false;
    if (const TextureMaterial* t = look.Texture.get()) {
        if (t->Glass > 0.0f) return false;
        if (t->Shading == TextureMaterial::kShadingWater || t->Shading == TextureMaterial::kShadingImpostor || t->Shading == TextureMaterial::kShadingFoliage) return false;
    }
    const std::shared_ptr<Shader> shader = look.Shading->GetShader();
    if (!shader) return false;
    auto it = readsClusters_.find(shader.get());
    if (it == readsClusters_.end()) it = readsClusters_.emplace(shader.get(), shader->getUniformLocation("uClusters") >= 0).first;
    return it->second;
}

bool AutoClusters::Place(ClusterRenderer& clusters, const std::shared_ptr<VertexArray>& mesh, const ClusterRenderer::Look& look, const glm::mat4& world,
                         bool castsShadows) {
    if (!Enabled() || !mesh) return false;
    VertexArray::ClusterSlot& slot = mesh->Cluster();
    if (slot.state == VertexArray::ClusterSlot::kRefused) {
        ++stats_.Declined;
        return false;
    }
    if (!LookFits(look)) {
        // Never drawn as cluster geometry the first time it is seen: never made it (the whole mesh
        // would otherwise be drawn for nothing, not its coarser levels).
        if (slot.state == VertexArray::ClusterSlot::kUnseen)
            Refuse(*mesh, AutoClusterStats::kLook, mesh->GetIndexBuffer() ? mesh->GetIndexBuffer()->GetCount() / 3 : 0);
        ++stats_.Declined;
        return false;
    }
    if (slot.state == VertexArray::ClusterSlot::kUnseen) Start(mesh, look.Shading);
    if (slot.state != VertexArray::ClusterSlot::kReady) {
        ++stats_.Declined;
        return false;
    }
    if (slot.generation != clusters.Generation()) {  // (the ClusterRenderer was cleared under it)
        Refuse(*mesh, AutoClusterStats::kNoCopy, 0);
        ++stats_.Declined;
        return false;
    }
    clusters.Place(slot.mesh, world, castsShadows, look);
    ++stats_.Placed;
    return true;
}

void AutoClusters::Start(const std::shared_ptr<VertexArray>& mesh, const std::shared_ptr<Material>& shading) {
    VertexArray& va  = *mesh;
    const auto&  ib  = va.GetIndexBuffer();
    const uint64_t tris = ib ? ib->GetCount() / 3 : 0;
    if (!ib || ib->GetCount() < 3) return Refuse(va, AutoClusterStats::kNoIndices, tris);
    if (va.GetInstanceBuffer()) return Refuse(va, AutoClusterStats::kInstanced, tris);
    if (tris < MinTriangles()) return Refuse(va, AutoClusterStats::kSmall, tris);
    // Each location's source, buffer by buffer in the order they were added (as VertexArray gives
    // them their locations).
    Source   at[kLocations];
    uint32_t vertexCount = 0, location = 0;
    for (const auto& vb : va.GetVertexBuffers()) {
        if (!vb) continue;
        if (vb->IsDynamic()) return Refuse(va, AutoClusterStats::kDynamic, tris);
        const std::vector<uint8_t>* bytes = vb->CpuCopy();
        if (!bytes) return Refuse(va, AutoClusterStats::kNoCopy, tris);
        const BufferLayout& layout = vb->GetLayout();
        const uint32_t      stride = layout.GetStride();
        if (stride == 0) return Refuse(va, AutoClusterStats::kLayout, tris);
        const uint32_t count = static_cast<uint32_t>(bytes->size() / stride);
        if (vertexCount != 0 && count != vertexCount) return Refuse(va, AutoClusterStats::kLayout, tris);
        vertexCount = count;
        for (const BufferElement& e : layout.GetElements()) {
            if (location >= static_cast<uint32_t>(kLocations) || e.Type != kTypes[location] || e.InstanceDivisor != 0) return Refuse(va, AutoClusterStats::kLayout, tris);
            at[location] = {bytes->data() + e.Offset, stride};
            ++location;
        }
    }
    if (!at[0].bytes || vertexCount < 3) return Refuse(va, AutoClusterStats::kLayout, tris);
    const std::vector<uint32_t>* indices = ib->CpuCopy();
    if (!indices) return Refuse(va, AutoClusterStats::kNoCopy, tris);
    for (uint32_t i : *indices)
        if (i >= vertexCount) return Refuse(va, AutoClusterStats::kLayout, tris);

    // The vertices as model.vert would read them (what a location has not: the attribute's own
    // default, 0, as GL gives a shader for an attribute not enabled).
    auto vertices = std::make_shared<std::vector<ModelVertex>>(vertexCount);
    auto lightUVs = std::make_shared<std::vector<glm::vec2>>(at[5].bytes ? vertexCount : 0);
    auto read     = [&](int loc, uint32_t v, float* out, int n) {
        if (at[loc].bytes) std::memcpy(out, at[loc].bytes + static_cast<size_t>(v) * at[loc].stride, sizeof(float) * static_cast<size_t>(n));
        else std::fill(out, out + n, 0.0f);
    };
    for (uint32_t v = 0; v < vertexCount; ++v) {
        ModelVertex& x = (*vertices)[v];
        read(0, v, &x.Position.x, 3);
        read(1, v, &x.Normal.x, 3);
        read(2, v, &x.TexCoord.x, 2);
        read(3, v, &x.Tangent.x, 3);
        read(4, v, &x.Bitangent.x, 3);
        if (at[5].bytes) read(5, v, &(*lightUVs)[v].x, 2);
    }
    auto copy = std::make_shared<std::vector<uint32_t>>(*indices);
    va.Cluster().state = VertexArray::ClusterSlot::kBuilding;
    ++stats_.Building;
    Job job;
    job.array     = mesh;
    job.shading   = shading;
    job.triangles = tris;
    job.result    = pool_->Submit([vertices, lightUVs, copy]() {
        const double     t0 = Now();
        ClusterMeshInput in;
        in.Positions      = &(*vertices)[0].Position.x;
        in.VertexCount    = vertices->size();
        in.PositionStride = sizeof(ModelVertex);
        in.Indices        = copy->data();
        in.IndexCount     = copy->size();
        in.Normals        = &(*vertices)[0].Normal.x;
        in.NormalStride   = sizeof(ModelVertex);
        in.UVs            = &(*vertices)[0].TexCoord.x;
        in.UVStride       = sizeof(ModelVertex);
        Built b;
        b.mesh     = ClusterMesh::Build(in);
        b.vertices = std::move(*vertices);
        b.lightUVs = std::move(*lightUVs);
        b.ms       = (Now() - t0) * 1000.0;
        return b;
    });
    jobs_.push_back(std::move(job));
}

void AutoClusters::HandOver(ClusterRenderer& clusters, bool all) {
    // What is done goes over in one go: each hand-over uploads the cluster buffers again, so they go
    // at most four times a second while the builds come in, and at once when none is left.
    bool anyLeft = false, anyDone = false;
    for (Job& j : jobs_) {
        const bool done = j.result.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        anyDone = anyDone || done;
        anyLeft = anyLeft || !done;
    }
    if (!anyDone || (!all && anyLeft && Now() - lastHandOver_ < 0.25)) return;
    lastHandOver_ = Now();
    for (size_t i = 0; i < jobs_.size();) {
        Job& j = jobs_[i];
        if (j.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++i;
            continue;
        }
        Built                        b  = j.result.get();
        std::shared_ptr<VertexArray> va = j.array.lock();
        --stats_.Building;
        if (va && va->Cluster().state == VertexArray::ClusterSlot::kBuilding) {
            const int id = b.mesh.Empty() ? -1
                                          : clusters.Add(b.vertices.data(), b.vertices.size(), b.mesh, {j.shading}, {},
                                                         b.lightUVs.empty() ? nullptr : b.lightUVs.data());
            if (id < 0) {
                Refuse(*va, AutoClusterStats::kEmpty, j.triangles);
            } else {
                va->Cluster().state      = VertexArray::ClusterSlot::kReady;
                va->Cluster().mesh       = id;
                va->Cluster().generation = clusters.Generation();
                ++stats_.Ready;
                stats_.Triangles += j.triangles;
                // The copies of its buffers are no longer needed (a buffer shared with a mesh that is
                // not yet made leaves that one drawn as it is).
                for (const auto& vb : va->GetVertexBuffers())
                    if (vb) vb->ReleaseCpuCopy();
                va->GetIndexBuffer()->ReleaseCpuCopy();
                if (Logging())
                    std::printf("## auto clusters: made a mesh of %llu triangles into %zu clusters, %zu levels, in %.1f ms%s\n",
                                static_cast<unsigned long long>(j.triangles), b.mesh.Clusters.size(), b.mesh.Levels.size(), b.ms, b.lightUVs.empty() ? "" : " (lightmapped)");
            }
        }
        jobs_.erase(jobs_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void AutoClusters::Update(ClusterRenderer& clusters) {
    stats_.Placed = stats_.Declined = 0;
    std::vector<std::pair<int, uint32_t>> gone;
    {
        std::lock_guard<std::mutex> g(ForgottenLock());
        gone.swap(Forgotten());
    }
    if (!gone.empty()) {
        std::vector<int> ids;
        for (const auto& [id, generation] : gone)
            if (generation == clusters.Generation()) ids.push_back(id);
        if (!ids.empty()) {
            clusters.Remove(ids);
            stats_.Ready = stats_.Ready > ids.size() ? stats_.Ready - static_cast<uint32_t>(ids.size()) : 0;
        }
    }
    if (!jobs_.empty()) HandOver(clusters, false);
}

void AutoClusters::Finish(ClusterRenderer& clusters) {
    for (Job& j : jobs_)
        if (j.result.valid()) j.result.wait();
    HandOver(clusters, true);
}

}  // namespace se
