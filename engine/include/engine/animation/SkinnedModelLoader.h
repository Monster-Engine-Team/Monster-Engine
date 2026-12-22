#pragma once

#include <memory>
#include <string>

#include "engine/resources/ModelData.h"

namespace se {

// Loads models with skeleton data for animation
class SkinnedModelLoader {
public:
    // everyJoint: joints below the first bone that carry no skin are bones too (twist bones nobody
    // painted, sockets). Off, only what a vertex follows is.
    static std::unique_ptr<SkinnedModelData> Load(const std::string& path, bool everyJoint = false);
    
private:
    static void ProcessNode(const void* node, const void* scene, SkinnedModelData& data, const std::string& directory);
    static void ProcessMesh(const void* mesh, const void* scene, SkinnedModelData& data);
    static void ExtractBones(const void* mesh, SkinnedModelData& data, std::vector<SkinnedVertex>& vertices);
    static void AddEmptyJoints(const void* scene, SkinnedModelData& data);
    static void ProcessBoneHierarchy(const void* node, SkinnedModelData& data, int parentIndex);
    static void ProcessMaterial(const void* material, SkinnedModelData& data, const std::string& directory);
};

}  // namespace se
