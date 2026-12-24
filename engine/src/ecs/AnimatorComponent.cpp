#include "engine/ecs/AnimatorComponent.h"

#include "engine/Log.h"
#include "engine/animation/AnimationManager.h"
#include "engine/animation/graph/GraphAsset.h"

namespace se {

bool AnimatorComponent::PlayClip(const std::string& path, bool loopAnim) {
    auto clip = AnimationManager::Load(path);
    if (!clip) {
        SE_LOG_ERROR("AnimatorComponent: Failed to load animation from '{}'", path);
        return false;
    }
    
    Play(clip, loopAnim);
    return true;
}

bool AnimatorComponent::CrossfadeToClip(const std::string& path, float duration, bool loopAnim) {
    auto clip = AnimationManager::Load(path);
    if (!clip) {
        SE_LOG_ERROR("AnimatorComponent: Failed to load animation from '{}'", path);
        return false;
    }
    
    CrossfadeTo(clip, duration, loopAnim);
    return true;
}

bool AnimatorComponent::PlayGraph(const std::string& path) {
    if (!animator) return false;
    anim::GraphAsset asset;
    std::string      error;
    if (!anim::GraphAsset::Load(std::u8string(path.begin(), path.end()), asset, &error)) {
        SE_LOG_ERROR("AnimatorComponent: {}", error);
        return false;
    }
    graph   = anim::BuildGraph(asset, modelData.get());
    playing = true;
    UpdateGraph(0.0f);
    return true;
}

void AnimatorComponent::UpdateGraph(float deltaTime) {
    anim::Pose pose(modelData.get());
    graph->Update(deltaTime);
    graph->Evaluate(pose);
    animator->ApplyPose(pose);
}

}  // namespace se
