#include "engine/animation/SkinnedMesh.h"

#include <glad/glad.h>
#include <meshoptimizer.h>

#include <utility>

#include "engine/Log.h"
#include "engine/animation/SkinnedVertexFormat.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/AutoLod.h"
#include "engine/renderer/MeshLod.h"
#include "engine/renderer/TextureMaterial.h"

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

void SkinnedMesh::Create(const SkinnedSubMeshData& loaded) {
    name_ = loaded.Name;
    
    if (loaded.Vertices.empty() || loaded.Indices.empty()) {
        SE_LOG_WARN("SkinnedMesh::Create: Empty data for '{}'", name_);
        return;
    }
    const SkinnedSubMeshData data = JoinSameVertices(loaded);
    
    SkinnedVertexFormat        format;
    const std::vector<uint8_t> vertices = PackSkinnedVertices(data.Vertices, SkinnedVertexFormat::CompactEnabled(), format);

    // Create VAO
    glGenVertexArrays(1, &vaoId_);
    glGenBuffers(1, &vboId_);
    glGenBuffers(1, &eboId_);
    
    glBindVertexArray(vaoId_);
    
    // VBO
    glBindBuffer(GL_ARRAY_BUFFER, vboId_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size()), vertices.data(), GL_STATIC_DRAW);
    
    // EBO
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, eboId_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, data.Indices.size() * sizeof(uint32_t), data.Indices.data(), GL_STATIC_DRAW);
    
    format.SetAttributes();
    glBindVertexArray(0);
    
    indexCount_ = static_cast<uint32_t>(data.Indices.size());
    clusterSource_.reset();
    if (AutoClusters::SkinnedEnabled()) {
        clusterSource_           = std::make_shared<SkinnedClusterSource>();
        clusterSource_->vertices = data.Vertices;
        clusterSource_->indices  = data.Indices;
    }

    // The coarser levels: the same vertices (so the same skinning), fewer triangles each.
    FreeLods();
    for (const MeshLodLevel& level : AutoLod::SkinnedLevels(data)) {
        const SkinnedMeshLevel made = MakeLevel(vboId_, format, level);
        lodVaos_.push_back(made.vao);
        lodEbos_.push_back(made.ebo);
        lodCounts_.push_back(made.count);
        lodErrors_.push_back(level.Error);
    }
    for (const MeshLodLevel& level : AutoLod::CasterLevels(data)) casters_.push_back(MakeLevel(vboId_, format, level));

    SE_LOG_INFO("SkinnedMesh::Create: '{}' - {} vertices, {} indices", name_, data.Vertices.size(), indexCount_);
}

const SkinnedMeshLevel* SkinnedMesh::Caster(float error) const {
    const SkinnedMeshLevel* pick = nullptr;
    for (const SkinnedMeshLevel& level : casters_)
        if (level.error <= error) pick = &level;
    return pick;
}

void SkinnedMesh::Draw() const {
    if (vaoId_ == 0 || indexCount_ == 0) return;
    
    glBindVertexArray(vaoId_);
    glDrawElements(GL_TRIANGLES, indexCount_, GL_UNSIGNED_INT, nullptr);
    glBindVertexArray(0);
}

void SkinnedMesh::Draw(int level) const {
    if (level <= 0 || level >= LodCount()) return Draw();
    glBindVertexArray(lodVaos_[static_cast<size_t>(level - 1)]);
    glDrawElements(GL_TRIANGLES, lodCounts_[static_cast<size_t>(level - 1)], GL_UNSIGNED_INT, nullptr);
    glBindVertexArray(0);
}

void SkinnedMesh::FreeLods() {
    if (!lodVaos_.empty()) glDeleteVertexArrays(static_cast<GLsizei>(lodVaos_.size()), lodVaos_.data());
    if (!lodEbos_.empty()) glDeleteBuffers(static_cast<GLsizei>(lodEbos_.size()), lodEbos_.data());
    for (const SkinnedMeshLevel& caster : casters_) glDeleteVertexArrays(1, &caster.vao), glDeleteBuffers(1, &caster.ebo);
    casters_.clear();
    lodVaos_.clear();
    lodEbos_.clear();
    lodCounts_.clear();
    lodErrors_.assign(1, 0.0f);
}

SkinnedMesh::~SkinnedMesh() {
    FreeLods();
    if (vaoId_) glDeleteVertexArrays(1, &vaoId_);
    if (vboId_) glDeleteBuffers(1, &vboId_);
    if (eboId_) glDeleteBuffers(1, &eboId_);
}

SkinnedMesh::SkinnedMesh(SkinnedMesh&& other) noexcept
    : name_(std::move(other.name_)),
      vaoId_(other.vaoId_),
      vboId_(other.vboId_),
      eboId_(other.eboId_),
      material_(std::move(other.material_)),
      indexCount_(other.indexCount_),
      lodVaos_(std::move(other.lodVaos_)),
      lodEbos_(std::move(other.lodEbos_)),
      lodCounts_(std::move(other.lodCounts_)),
      lodErrors_(std::move(other.lodErrors_)),
      casters_(std::exchange(other.casters_, {})),
      clusterSource_(std::move(other.clusterSource_)) {
    other.vaoId_ = 0;
    other.vboId_ = 0;
    other.eboId_ = 0;
    other.indexCount_ = 0;
    other.lodVaos_.clear(), other.lodEbos_.clear(), other.lodCounts_.clear();
    other.lodErrors_.assign(1, 0.0f);
}

SkinnedMesh& SkinnedMesh::operator=(SkinnedMesh&& other) noexcept {
    if (this != &other) {
        if (vaoId_) glDeleteVertexArrays(1, &vaoId_);
        if (vboId_) glDeleteBuffers(1, &vboId_);
        if (eboId_) glDeleteBuffers(1, &eboId_);
        FreeLods();
        
        name_ = std::move(other.name_);
        vaoId_ = other.vaoId_;
        vboId_ = other.vboId_;
        eboId_ = other.eboId_;
        material_ = std::move(other.material_);
        indexCount_ = other.indexCount_;
        lodVaos_    = std::move(other.lodVaos_);
        lodEbos_    = std::move(other.lodEbos_);
        lodCounts_  = std::move(other.lodCounts_);
        lodErrors_  = std::move(other.lodErrors_);
        casters_    = std::exchange(other.casters_, {});
        clusterSource_ = std::move(other.clusterSource_);
        
        other.vaoId_ = 0;
        other.vboId_ = 0;
        other.eboId_ = 0;
        other.indexCount_ = 0;
        other.lodVaos_.clear(), other.lodEbos_.clear(), other.lodCounts_.clear();
        other.lodErrors_.assign(1, 0.0f);
    }
    return *this;
}

}  // namespace se
