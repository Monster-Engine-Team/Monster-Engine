#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/resources/ModelData.h"

namespace se {

struct TextureMaterial;
class MaterialInstance;
struct SkinnedClusterSource;

// The mesh with vertices alike in everything made one. A model file may hold three for each triangle:
// each is then skinned again for every one of them, and no coarser level can be made (nothing joins them).
SkinnedSubMeshData JoinSameVertices(const SkinnedSubMeshData& mesh);

// A coarser list of triangles over a skinned mesh's vertices.
struct SkinnedMeshLevel {
    uint32_t vao   = 0;
    uint32_t ebo   = 0;
    uint32_t count = 0;     // indices
    float    error = 0.0f;  // how far it strays from the mesh, in the mesh's units
};

// A submesh with bone influences for skeletal animation
class SkinnedMesh {
public:
    SkinnedMesh() = default;
    ~SkinnedMesh();
    
    SkinnedMesh(const SkinnedMesh&) = delete;
    SkinnedMesh& operator=(const SkinnedMesh&) = delete;
    SkinnedMesh(SkinnedMesh&& other) noexcept;
    SkinnedMesh& operator=(SkinnedMesh&& other) noexcept;
    
    void Create(const SkinnedSubMeshData& data);
    void Draw() const;
    // Coarser levels (MeshLod over the bind pose: shorter index lists over the same vertices, so
    // they are skinned with them). Level 0 is the mesh whole; LodErrors()[i] is how far level i
    // strays from it, in the mesh's units (level 0: none). Made when the mesh is created, unless
    // it is too small to gain anything or AutoLod is off.
    void                      Draw(int level) const;
    int                       LodCount() const { return static_cast<int>(lodErrors_.size()); }  // level 0 included
    const std::vector<float>& LodErrors() const { return lodErrors_; }
    uint32_t                  GetIndexCount(int level) const { return level <= 0 || level >= LodCount() ? indexCount_ : lodCounts_[static_cast<size_t>(level - 1)]; }
    uint32_t                  GetVaoId(int level) const { return level <= 0 || level >= LodCount() ? vaoId_ : lodVaos_[static_cast<size_t>(level - 1)]; }
    
    // The coarsest level made for shadow maps (AutoLod::CasterLevels) that strays no more than `error`
    // of the mesh's units; null where only the mesh itself will do.
    const SkinnedMeshLevel* Caster(float error) const;

    // Legacy TextureMaterial support (backward compat)
    void SetMaterial(std::shared_ptr<TextureMaterial> material) { material_ = material; }
    std::shared_ptr<TextureMaterial> GetMaterial() const { return material_; }
    bool HasMaterial() const { return material_ != nullptr; }
    
    // New MaterialInstance support
    void SetMaterialInstance(MaterialInstance* matInstance) { materialInstance_ = matInstance; }
    MaterialInstance* GetMaterialInstance() const { return materialInstance_; }
    bool HasMaterialInstance() const { return materialInstance_ != nullptr; }
    
    const std::string& GetName() const { return name_; }
    // Its bind pose for cluster geometry (AutoClusters::PlaceSkinned): kept when it is made while
    // AutoClusters::SkinnedEnabled(), else null.
    const std::shared_ptr<SkinnedClusterSource>& ClusterSource() const { return clusterSource_; }
    uint32_t GetIndexCount() const { return indexCount_; }
    uint32_t GetVaoId() const { return vaoId_; }
    
private:
    std::string name_;
    uint32_t vaoId_ = 0;
    uint32_t vboId_ = 0;
    uint32_t eboId_ = 0;
    std::shared_ptr<TextureMaterial> material_;
    MaterialInstance* materialInstance_ = nullptr;
    uint32_t indexCount_ = 0;
    // One vertex array and index buffer a coarser level, over vboId_.
    std::vector<uint32_t> lodVaos_, lodEbos_, lodCounts_;
    std::vector<float>    lodErrors_{0.0f};
    std::vector<SkinnedMeshLevel> casters_;
    std::shared_ptr<SkinnedClusterSource> clusterSource_;
    void                  FreeLods();
};

}  // namespace se
