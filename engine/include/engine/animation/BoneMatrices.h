#pragma once

#include <glm.hpp>
#include <gtc/quaternion.hpp>
#include <vector>

#include "engine/resources/ModelData.h"

namespace se {

// A bone against its parent: moved, turned and scaled.
glm::mat4 BoneLocal(const glm::vec3& position, const glm::quat& rotation, const glm::vec3& scale);

// From where each bone is against its parent to what the skin's vertices are multiplied by.
class BoneMatrices {
   public:
    void SetBones(const std::vector<BoneInfo>& bones);

    // `skin` is written for every bone SetBones was given; `local` is by bone too.
    void Chain(const SkinnedModelData& model, const std::vector<glm::mat4>& local, std::vector<glm::mat4>& skin);

   private:
    std::vector<int>       order_;  // each bone after its parent
    std::vector<glm::mat4> global_;
};

}  // namespace se
