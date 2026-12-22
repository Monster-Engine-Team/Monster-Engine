#pragma once

#include <memory>
#include <string>
#include <vector>

#include <glm.hpp>

#include "engine/animation/SkinnedModel.h"

namespace se {

// Forward declarations
class SkinnedModelManager;

// Component for entities with a skinned model (for skeletal animation).
// Supports loading models directly via LoadModel() - engine handles everything automatically.
struct SkinnedModelComponent {
    std::shared_ptr<SkinnedModel> model;
    std::string File;  // what the model came from, for scene files (ComponentRegistry)
    bool IsVisible = true;
    bool CastShadows = true;
    bool ReceiveShadows = true;
    // The level each mesh was drawn at last frame (AutoLod: kept until another is clearly right).
    std::vector<int> LodLevels;
    std::vector<int> Commands;  // each mesh's draws this frame (SceneRenderer::AddFigure)
    // While a mesh hands over from one level to another: the level it is leaving (-1: none) and
    // how far the hand-over has got, 0 to 1.
    std::vector<int>   LodFrom;
    std::vector<float> LodShare;
    // Each mesh placed as cluster geometry this frame (AutoClusters::PlaceSkinned): not drawn as before.
    std::vector<uint8_t> AsClusters;
    
    // Transform corrections for imported models (e.g., FBX scale issues)
    glm::vec3 ModelScale{1.0f};
    glm::vec3 ModelOffset{0.0f};
    
    SkinnedModelComponent() = default;
    explicit SkinnedModelComponent(std::shared_ptr<SkinnedModel> m) : model(m) {}
    
    // High-level API: Load model from path, engine manages everything
    bool LoadModel(const std::string& path);
    
    // Configure model transform corrections
    void SetScale(float uniformScale) { ModelScale = glm::vec3(uniformScale); }
    void SetScale(const glm::vec3& scale) { ModelScale = scale; }
    void SetOffset(const glm::vec3& offset) { ModelOffset = offset; }
    
    // Get model data for animation (if skeleton exists)
    std::shared_ptr<SkinnedModelData> GetModelData() const {
        return model ? model->GetModelData() : nullptr;
    }
    
    bool HasSkeleton() const {
        return model && model->HasSkeleton();
    }
    
    bool IsValid() const {
        return model && model->IsValid();
    }
};

}  // namespace se
