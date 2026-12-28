#include "engine/animation/graph/ClipNode.h"
#include "engine/animation/advanced/Pose.h"

#include <cmath>

namespace se {
namespace anim {

ClipNode::ClipNode(std::shared_ptr<AnimationClip> clip, bool loop)
    : clip_(clip), loop_(loop) {
}

ClipNode::ClipNode(const std::string& name, std::shared_ptr<AnimationClip> clip, bool loop)
    : name_(name), clip_(clip), loop_(loop) {
}

void ClipNode::Evaluate(const AnimationContext& ctx, Pose& outPose) {
    if (!clip_ || !ctx.skeleton) {
        return;
    }
    
    // Advance time
    float deltaTime = ctx.deltaTime * playbackSpeed_;
    currentTime_ += deltaTime;
    played_ += deltaTime;
    
    float duration = clip_->GetDurationInSeconds();
    if (duration <= 0.0f) {
        return;
    }
    
    // Handle looping
    if (currentTime_ >= duration) {
        if (loop_) {
            currentTime_ = std::fmod(currentTime_, duration);
            finished_ = false;
        } else {
            currentTime_ = duration;
            finished_ = true;
        }
    }
    
    // Sample pose from clip. (At its very end SetFromClip would begin again.)
    const float time = finished_ ? std::nextafter(duration, 0.0f) : currentTime_;
    outPose.SetFromClip(clip_.get(), time, ctx.skeleton);
}

void ClipNode::Reset() {
    currentTime_ = 0.0f;
    played_ = 0.0f;
    finished_ = false;
}

float ClipNode::GetProgress() const {
    const float duration = clip_ ? clip_->GetDurationInSeconds() : 0.0f;
    return duration > 0.0f ? played_ / duration : 1.0f;
}

float ClipNode::GetNormalizedTime() const {
    if (!clip_) return 0.0f;
    float duration = clip_->GetDurationInSeconds();
    if (duration <= 0.0f) return 0.0f;
    return currentTime_ / duration;
}

}  // namespace anim
}  // namespace se
