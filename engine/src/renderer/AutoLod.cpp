#include "engine/renderer/AutoLod.h"

#include <algorithm>
#include <cstdlib>

#include "engine/renderer/Buffer.h"
#include "engine/renderer/VertexArray.h"
#include "engine/resources/ModelData.h"

namespace se {

namespace {
bool& EnabledFlag() {
    static bool on = [] {
        const char* e = std::getenv("SE_AUTO_LOD");
        return !(e && e[0] == '0');
    }();
    return on;
}
}  // namespace

bool AutoLod::Enabled() { return EnabledFlag(); }
void AutoLod::SetEnabled(bool on) { EnabledFlag() = on; }

float& AutoLod::Pixels() {
    static float pixels = 1.0f;
    return pixels;
}

float& AutoLod::HandOver() {
    static float seconds = [] {
        const char* e = std::getenv("SE_AUTO_LOD_FADE");
        return e && e[0] == '0' ? 0.0f : 0.35f;
    }();
    return seconds;
}

AutoLodStats& AutoLod::Stats() {
    static AutoLodStats stats;
    return stats;
}

int AutoLod::Attach(const std::shared_ptr<VertexArray>& mesh, const float* positions, size_t vertexCount, size_t stride, const uint32_t* indices,
                    size_t indexCount, const float* normals, size_t normalStride, const AutoLodOptions& options) {
    if (!mesh || !positions || !indices || !Enabled() || indexCount / 3 < options.MinTriangles) return 0;
    MeshLodOptions lod = options.Lod;
    lod.Normals        = normals;
    lod.NormalStride   = normals ? normalStride : 0;
    std::vector<std::shared_ptr<VertexArray>> levels;
    std::vector<float>                        errors{0.0f};  // (this mesh itself, level 0)
    size_t                                    last = indexCount;
    for (const MeshLodLevel& level : MeshLod::Build(positions, vertexCount, stride, indices, indexCount, lod)) {
        // A level is kept where it saves a fifth of the one before; less is a draw call's bookkeeping for nothing.
        if (level.Indices.empty() || level.Indices.size() * 5 > last * 4) continue;
        auto array = std::make_shared<VertexArray>();
        for (const auto& buffer : mesh->GetVertexBuffers()) array->AddVertexBuffer(buffer);
        array->SetIndexBuffer(std::make_shared<IndexBuffer>(level.Indices.data(), static_cast<uint32_t>(level.Indices.size())));
        array->GetIndexBuffer()->ReleaseCpuCopy();  // (a level is never made cluster geometry: the whole mesh is)
        array->Cluster().state = VertexArray::ClusterSlot::kRefused;
        if (mesh->HasLocalBounds()) array->SetLocalBounds(mesh->LocalBoundsMin(), mesh->LocalBoundsMax());
        levels.push_back(std::move(array));
        errors.push_back(level.Error);
        last = level.Indices.size();
    }
    const int made = static_cast<int>(levels.size());
    mesh->SetLods(std::move(levels), std::move(errors));
    return made;
}

const std::shared_ptr<VertexArray>& AutoLod::Pick(const std::shared_ptr<VertexArray>& mesh, float distance, float scale, float fovY, float viewportHeight,
                                                  int* level) {
    if (!mesh || mesh->Lods().empty() || !Enabled()) {
        if (level) *level = 0;
        return mesh;
    }
    // The errors are in the mesh's units: drawn `scale` times as large it is as if seen from that much nearer.
    const int pick = MeshLod::Select(mesh->LodErrors(), std::max(distance, 0.01f) / std::max(scale, 1e-6f), fovY, viewportHeight, Pixels(), level ? *level : -1);
    if (level) *level = pick;
    return pick <= 0 ? mesh : mesh->Lods()[static_cast<size_t>(pick - 1)];
}

std::vector<MeshLodLevel> AutoLod::SkinnedLevels(const SkinnedSubMeshData& mesh, const AutoLodOptions& options) {
    std::vector<MeshLodLevel> kept;
    if (!Enabled() || mesh.Vertices.empty() || mesh.Indices.size() / 3 < options.MinTriangles) return kept;
    // Which bones a vertex follows, as four numbers: each bone has its own direction in them (made
    // from its number), and a vertex is the sum of its bones' by weight. Two vertices that follow
    // the same bones alike are then close; across a joint they are far apart.
    constexpr int      kDims = 4;
    std::vector<float> bones(mesh.Vertices.size() * kDims, 0.0f);
    for (size_t v = 0; v < mesh.Vertices.size(); ++v) {
        for (int i = 0; i < MAX_BONE_INFLUENCE; ++i) {
            const int   id = mesh.Vertices[v].BoneIds[i];
            const float w  = mesh.Vertices[v].BoneWeights[i];
            if (id < 0 || w <= 0.0f) continue;
            uint32_t h = static_cast<uint32_t>(id) * 2654435761u + 0x9e3779b9u;
            for (int k = 0; k < kDims; ++k) {
                h ^= h >> 15, h *= 0x2c1b3c6du, h ^= h >> 12, h *= 0x297a2d39u, h ^= h >> 15;
                bones[v * kDims + static_cast<size_t>(k)] += w * (static_cast<float>(h & 0xffffu) / 32767.5f - 1.0f);
            }
        }
    }
    MeshLodOptions lod = options.Lod;
    lod.Normals        = &mesh.Vertices[0].Normal.x;
    lod.NormalStride   = sizeof(SkinnedVertex);
    lod.Extra          = bones.data();
    lod.ExtraStride    = kDims * sizeof(float);
    lod.ExtraCount     = kDims;
    size_t last        = mesh.Indices.size();
    for (MeshLodLevel& level : MeshLod::Build(&mesh.Vertices[0].Position.x, mesh.Vertices.size(), sizeof(SkinnedVertex), mesh.Indices.data(), mesh.Indices.size(), lod)) {
        if (level.Indices.empty() || level.Indices.size() * 5 > last * 4) continue;
        last = level.Indices.size();
        kept.push_back(std::move(level));
    }
    return kept;
}

float AutoLod::Distance(const VertexArray& mesh, const glm::mat4& world, const glm::vec3& eye, float* scale) {
    const float s = std::max({glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])), glm::length(glm::vec3(world[2]))});
    if (scale) *scale = s;
    if (!mesh.HasLocalBounds()) return std::max(glm::distance(eye, glm::vec3(world[3])) - 0.5f * s, 0.0f);
    const glm::vec3 centre = glm::vec3(world * glm::vec4(0.5f * (mesh.LocalBoundsMin() + mesh.LocalBoundsMax()), 1.0f));
    const float     radius = 0.5f * glm::length(mesh.LocalBoundsMax() - mesh.LocalBoundsMin()) * s;
    return std::max(glm::distance(eye, centre) - radius, 0.0f);
}

}  // namespace se
