#include "engine/animation/SkinnedMesh.h"

#include <glad/glad.h>
#include <meshoptimizer.h>

#include <cstdlib>
#include <unordered_map>

#include "engine/Log.h"
#include "engine/animation/SkinnedVertexFormat.h"
#include "engine/core/DiskCache.h"
#include "engine/core/LoadProfile.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/AutoLod.h"
#include "engine/renderer/MeshLod.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/UvDensity.h"

namespace se {

namespace {
// A level of detail over the vertices in `vbo`: its own list of triangles.
SkinnedMeshLevel MakeLevel(uint32_t vbo, const SkinnedVertexFormat& format, const MeshLodLevel& level) {
    SkinnedMeshLevel made{.count = static_cast<uint32_t>(level.Indices.size()), .error = level.Error};
    glGenVertexArrays(1, &made.vao);
    glGenBuffers(1, &made.ebo);
    glBindVertexArray(made.vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, made.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(level.Indices.size() * sizeof(uint32_t)), level.Indices.data(), GL_STATIC_DRAW);
    format.SetAttributes();
    glBindVertexArray(0);
    return made;
}
}  // namespace

SkinnedSubMeshData JoinSameVertices(const SkinnedSubMeshData& mesh) {
    SkinnedSubMeshData    joined = mesh;
    std::vector<uint32_t> to(mesh.Vertices.size());
    const size_t          count = meshopt_generateVertexRemap(to.data(), mesh.Indices.data(), mesh.Indices.size(), mesh.Vertices.data(), mesh.Vertices.size(), sizeof(SkinnedVertex));
    meshopt_remapVertexBuffer(joined.Vertices.data(), mesh.Vertices.data(), mesh.Vertices.size(), sizeof(SkinnedVertex), to.data());
    meshopt_remapIndexBuffer(joined.Indices.data(), mesh.Indices.data(), mesh.Indices.size(), to.data());
    joined.Vertices.resize(count);
    meshopt_optimizeVertexCache(joined.Indices.data(), joined.Indices.data(), joined.Indices.size(), count);
    return joined;
}

SkinnedGeometry::SkinnedGeometry(const SkinnedSubMeshData& loaded) : levels(1), errors(1, 0.0f) {
    if (loaded.Vertices.empty() || loaded.Indices.empty()) return;
    const SkinnedSubMeshData   data = JoinSameVertices(loaded);
    SkinnedVertexFormat        format;
    const std::vector<uint8_t> vertices = PackSkinnedVertices(data.Vertices, SkinnedVertexFormat::CompactEnabled(), format);
    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size()), vertices.data(), GL_STATIC_DRAW);
    levels[0] = MakeLevel(vbo_, format, {data.Indices, 0.0f});
    uvPerUnit = UvPerUnitOf(data.Indices.size() / 3, [&](size_t k) {
        const SkinnedVertex& v = data.Vertices[data.Indices[k]];
        return UvCorner{v.Position, v.TexCoord};
    });
    if (AutoClusters::SkinnedEnabled()) {
        clusterSource           = std::make_shared<SkinnedClusterSource>();
        clusterSource->vertices = data.Vertices;
        clusterSource->indices  = data.Indices;
    }
    // The coarser levels: the same vertices (so the same skinning), fewer triangles each.
    for (const MeshLodLevel& level : AutoLod::SkinnedLevels(data)) levels.push_back(MakeLevel(vbo_, format, level)), errors.push_back(level.Error);
    for (const MeshLodLevel& level : AutoLod::CasterLevels(data)) casters.push_back(MakeLevel(vbo_, format, level));
    SE_LOG_INFO("SkinnedMesh::Create: '{}' - {} vertices, {} indices", loaded.Name, data.Vertices.size(), data.Indices.size());
}

SkinnedGeometry::~SkinnedGeometry() {
    if (!vbo_) return;
    for (const auto* made : {&levels, &casters})
        for (const SkinnedMeshLevel& level : *made) glDeleteVertexArrays(1, &level.vao), glDeleteBuffers(1, &level.ebo);
    glDeleteBuffers(1, &vbo_);
}

std::shared_ptr<const SkinnedGeometry> SkinnedGeometry::Of(const SkinnedSubMeshData& data) {
    SE_LOAD_SCOPE("SkinnedGeometry::Of");
    static const bool shared = [] {
        const char* v = std::getenv("SE_SHARE_SKINS");
        return !(v && v[0] == '0');
    }();
    if (!shared) return std::make_shared<const SkinnedGeometry>(data);
    static std::unordered_map<uint64_t, std::weak_ptr<const SkinnedGeometry>> made;  // by contents
    std::weak_ptr<const SkinnedGeometry>& known = made[Hasher().Vec(data.Vertices).Vec(data.Indices).Value()];
    if (auto same = known.lock()) return same;
    auto geometry = std::make_shared<const SkinnedGeometry>(data);
    known         = geometry;
    return geometry;
}

const std::shared_ptr<const SkinnedGeometry>& SkinnedMesh::Nothing() {
    static const auto nothing = std::make_shared<const SkinnedGeometry>(SkinnedSubMeshData{});
    return nothing;
}

void SkinnedMesh::Create(const SkinnedSubMeshData& data) {
    name_ = data.Name;
    if (data.Vertices.empty() || data.Indices.empty()) SE_LOG_WARN("SkinnedMesh::Create: Empty data for '{}'", name_);
    geometry_ = SkinnedGeometry::Of(data);
}

const SkinnedMeshLevel* SkinnedMesh::Caster(float error) const {
    const SkinnedMeshLevel* pick = nullptr;
    for (const SkinnedMeshLevel& level : geometry_->casters)
        if (level.error <= error) pick = &level;
    return pick;
}

void SkinnedMesh::Draw() const { Draw(0); }

void SkinnedMesh::Draw(int level) const {
    const SkinnedMeshLevel& drawn = Level(level);
    if (drawn.vao == 0 || drawn.count == 0) return;
    glBindVertexArray(drawn.vao);
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(drawn.count), GL_UNSIGNED_INT, nullptr);
    glBindVertexArray(0);
}

}  // namespace se
