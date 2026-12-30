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
    uint32_t ebo   = 0;     // 32-bit indices
    uint32_t count = 0;     // ... how many
    float    error = 0.0f;  // how far it strays from the mesh, in the mesh's units
};

// What a submesh is on the graphics card. Never changed once made, so every model of the same submesh draws from one
// (a crowd of one body holds it once): Of finds it by its contents. SE_SHARE_SKINS=0: one for each model.
class SkinnedGeometry {
public:
    static std::shared_ptr<const SkinnedGeometry> Of(const SkinnedSubMeshData& data);
    explicit SkinnedGeometry(const SkinnedSubMeshData& data);
    ~SkinnedGeometry();
    SkinnedGeometry(const SkinnedGeometry&) = delete;
    SkinnedGeometry& operator=(const SkinnedGeometry&) = delete;

    std::vector<SkinnedMeshLevel> levels;       // the mesh whole first
    std::vector<float>            errors;       // ... each one's
    std::vector<SkinnedMeshLevel> casters;      // made for shadow maps
    std::shared_ptr<SkinnedClusterSource> clusterSource;
    float                         uvPerUnit = 0.0f;  // of its maps (UvDensity.h), in the bind pose

private:
    uint32_t vbo_ = 0;
};

// A submesh with bone influences for skeletal animation
class SkinnedMesh {
public:
    SkinnedMesh() = default;
    SkinnedMesh(const SkinnedMesh&) = delete;
    SkinnedMesh& operator=(const SkinnedMesh&) = delete;
    SkinnedMesh(SkinnedMesh&&) noexcept = default;
    SkinnedMesh& operator=(SkinnedMesh&&) noexcept = default;
    
    void Create(const SkinnedSubMeshData& data);
    void Draw() const;
    // Coarser levels (MeshLod over the bind pose: shorter index lists over the same vertices, so
    // they are skinned with them). Level 0 is the mesh whole; LodErrors()[i] is how far level i
    // strays from it, in the mesh's units (level 0: none). Made when the mesh is created, unless
    // it is too small to gain anything or AutoLod is off.
    void                      Draw(int level) const;
    int                       LodCount() const { return static_cast<int>(geometry_->errors.size()); }  // level 0 included
    const std::vector<float>& LodErrors() const { return geometry_->errors; }
    uint32_t                  GetIndexCount(int level) const { return Level(level).count; }
    uint32_t                  GetVaoId(int level) const { return Level(level).vao; }
    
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
    const std::shared_ptr<SkinnedClusterSource>& ClusterSource() const { return geometry_->clusterSource; }
    float    UvPerUnit() const { return geometry_->uvPerUnit; }
    uint32_t GetIndexCount() const { return Level(0).count; }
    uint32_t GetVaoId() const { return Level(0).vao; }
    
private:
    static const std::shared_ptr<const SkinnedGeometry>& Nothing();  // no triangles, one level
    const SkinnedMeshLevel& Level(int level) const { return geometry_->levels[level > 0 && level < LodCount() ? static_cast<size_t>(level) : 0]; }

    std::string name_;
    std::shared_ptr<const SkinnedGeometry> geometry_ = Nothing();
    std::shared_ptr<TextureMaterial> material_;
    MaterialInstance* materialInstance_ = nullptr;
};

}  // namespace se
