#include "engine/animation/SkinnedMesh.h"

#include <glad/glad.h>
#include <meshoptimizer.h>

#include <utility>

#include "engine/Log.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/AutoLod.h"
#include "engine/renderer/MeshLod.h"
#include "engine/renderer/TextureMaterial.h"

namespace se {

// Vertex layout for skinned mesh:
// Position (3) + Normal (3) + TexCoord (2) + Tangent (3) + Bitangent (3) + BoneIds (4i) + BoneWeights (4f) = 22 floats + 4 ints
struct SkinnedVertexGPU {
    glm::vec3 Position;
    glm::vec3 Normal;
    glm::vec2 TexCoord;
    glm::vec3 Tangent;
    glm::vec3 Bitangent;
    int BoneIds[4];
    float BoneWeights[4];
};

namespace {
// The attributes of the bound vertex buffer, into the bound vertex array.
void SetVertexAttributes() {
    constexpr GLsizei stride = sizeof(SkinnedVertexGPU);
    
    // Position (location 0)
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(SkinnedVertexGPU, Position));
    
    // Normal (location 1)
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(SkinnedVertexGPU, Normal));
    
    // TexCoord (location 2)
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(SkinnedVertexGPU, TexCoord));
    
    // Tangent (location 3)
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(SkinnedVertexGPU, Tangent));
    
    // Bitangent (location 4)
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(SkinnedVertexGPU, Bitangent));
    
    // BoneIds (location 5) - integer attribute
    glEnableVertexAttribArray(5);
    glVertexAttribIPointer(5, 4, GL_INT, stride, (void*)offsetof(SkinnedVertexGPU, BoneIds));
    
    // BoneWeights (location 6)
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, stride, (void*)offsetof(SkinnedVertexGPU, BoneWeights));
}

// A level of detail over the vertices in `vbo`: its own list of triangles.
SkinnedMeshLevel MakeLevel(uint32_t vbo, const MeshLodLevel& level) {
    SkinnedMeshLevel made{.count = static_cast<uint32_t>(level.Indices.size()), .error = level.Error};
    glGenVertexArrays(1, &made.vao);
    glGenBuffers(1, &made.ebo);
    glBindVertexArray(made.vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, made.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(level.Indices.size() * sizeof(uint32_t)), level.Indices.data(), GL_STATIC_DRAW);
    SetVertexAttributes();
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
    
    // Convert to GPU format
    std::vector<SkinnedVertexGPU> gpuVertices;
    gpuVertices.reserve(data.Vertices.size());
    
    for (const auto& v : data.Vertices) {
        SkinnedVertexGPU gpuV;
        gpuV.Position = v.Position;
        gpuV.Normal = v.Normal;
        gpuV.TexCoord = v.TexCoord;
        gpuV.Tangent = v.Tangent;
        gpuV.Bitangent = v.Bitangent;
        for (int i = 0; i < 4; ++i) {
            gpuV.BoneIds[i] = v.BoneIds[i];
            gpuV.BoneWeights[i] = v.BoneWeights[i];
        }
        gpuVertices.push_back(gpuV);
    }
    
    // Create VAO
    glGenVertexArrays(1, &vaoId_);
    glGenBuffers(1, &vboId_);
    glGenBuffers(1, &eboId_);
    
    glBindVertexArray(vaoId_);
    
    // VBO
    glBindBuffer(GL_ARRAY_BUFFER, vboId_);
    glBufferData(GL_ARRAY_BUFFER, gpuVertices.size() * sizeof(SkinnedVertexGPU), gpuVertices.data(), GL_STATIC_DRAW);
    
    // EBO
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, eboId_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, data.Indices.size() * sizeof(uint32_t), data.Indices.data(), GL_STATIC_DRAW);
    
    SetVertexAttributes();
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
        const SkinnedMeshLevel made = MakeLevel(vboId_, level);
        lodVaos_.push_back(made.vao);
        lodEbos_.push_back(made.ebo);
        lodCounts_.push_back(made.count);
        lodErrors_.push_back(level.Error);
    }
    for (const MeshLodLevel& level : AutoLod::CasterLevels(data)) casters_.push_back(MakeLevel(vboId_, level));

    SE_LOG_INFO("SkinnedMesh::Create: '{}' - {} vertices, {} indices", name_, gpuVertices.size(), indexCount_);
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
