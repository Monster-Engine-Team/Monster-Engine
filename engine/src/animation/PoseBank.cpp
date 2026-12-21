#include "engine/animation/PoseBank.h"

#include <algorithm>
#include <cmath>

#include "engine/animation/AnimationClip.h"
#include "engine/animation/Animator.h"

namespace se {

PoseBank::PoseBank(float framesPerSecond) : rate_(std::max(framesPerSecond, 1.0f)) {}

PoseBank::Matrices PoseBank::At(const void* clip, float duration, float time, const Maker& make) {
    const int frames = std::max(1, static_cast<int>(std::lround(duration * rate_)));
    int       frame  = static_cast<int>(std::floor(time * rate_)) % frames;
    if (frame < 0) frame += frames;
    Matrices& kept = kept_[{clip, frame}];
    if (!kept) {
        auto made = std::make_shared<std::vector<glm::mat4>>();
        make(static_cast<float>(frame) / rate_, *made);
        kept = std::move(made);
    }
    return kept;
}

PoseBank::Matrices PoseBank::At(Animator& animator, const std::shared_ptr<AnimationClip>& clip, float time) {
    if (!clip) return nullptr;
    return At(clip.get(), clip->GetDurationInSeconds(), time, [&](float at, std::vector<glm::mat4>& out) {
        animator.Play(clip);
        animator.SetTime(at);
        out = animator.GetBoneMatrices();
    });
}

}  // namespace se
