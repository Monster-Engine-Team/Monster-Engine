#include "engine/animation/BoneMatrices.h"

#include "engine/utils/MatrixProduct.h"

namespace se {

// Translation * rotation * scale, written out: the products with the zeros and ones left out.
glm::mat4 BoneLocal(const glm::vec3& position, const glm::quat& rotation, const glm::vec3& scale) {
    const glm::mat3 turn = glm::mat3_cast(rotation);
    return glm::mat4(glm::vec4(turn[0] * scale.x, 0.0f), glm::vec4(turn[1] * scale.y, 0.0f), glm::vec4(turn[2] * scale.z, 0.0f), glm::vec4(position, 1.0f));
}

void BoneMatrices::SetBones(const std::vector<BoneInfo>& bones) {
    std::vector<std::vector<int>> children(bones.size());
    order_.clear();
    for (size_t i = 0; i < bones.size(); ++i) {
        const int parent = bones[i].ParentIndex;
        if (parent < 0) order_.push_back(static_cast<int>(i));
        else if (parent < static_cast<int>(bones.size())) children[static_cast<size_t>(parent)].push_back(static_cast<int>(i));
    }
    for (size_t i = 0; i < order_.size(); ++i) {  // (grows as it goes)
        const auto& next = children[static_cast<size_t>(order_[i])];
        order_.insert(order_.end(), next.begin(), next.end());
    }
    global_.resize(bones.size());
}

void BoneMatrices::Chain(const SkinnedModelData& model, const std::vector<glm::mat4>& local, std::vector<glm::mat4>& skin) {
    for (const int b : order_) {
        const auto      i    = static_cast<size_t>(b);
        const BoneInfo& bone = model.Bones[i];
        global_[i]           = bone.ParentIndex < 0 ? local[i] : Product(global_[static_cast<size_t>(bone.ParentIndex)], local[i]);
        skin[i]              = Product(Product(model.GlobalInverseTransform, global_[i]), bone.OffsetMatrix);
    }
}

}  // namespace se
