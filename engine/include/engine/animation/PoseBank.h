#pragma once
/**
 * PoseBank.h - a crowd's poses, each worked out once
 *
 * A clip's frames at a fixed rate, each made the first time a figure is on it and kept: every
 * figure on the same frame is handed the same bone matrices (AnimatorComponent::sharedPose), so
 * a crowd costs the poses it shows, not one a figure. One bank for each skeleton.
 */

#include <functional>
#include <glm.hpp>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace se {

class AnimationClip;
class Animator;

class PoseBank {
public:
    using Matrices = std::shared_ptr<const std::vector<glm::mat4>>;
    // Writes the bone matrices of the clip at `time` (seconds).
    using Maker = std::function<void(float time, std::vector<glm::mat4>& out)>;

    explicit PoseBank(float framesPerSecond = 30.0f);

    // The pose of `clip` (any address that stands for it) at `time` seconds, looped over
    // `duration`: the frame of the bank it falls on, made with `make` if it is not kept yet.
    Matrices At(const void* clip, float duration, float time, const Maker& make);
    // The same for an engine clip, posed with `animator` (one kept for this: it is left on the clip).
    Matrices At(Animator& animator, const std::shared_ptr<AnimationClip>& clip, float time);

    float  Rate() const { return rate_; }
    size_t Size() const { return kept_.size(); }  // poses made so far
    void   Clear() { kept_.clear(); }             // (a clip changed or let go)

private:
    float                                      rate_;
    std::map<std::pair<const void*, int>, Matrices> kept_;
};

}  // namespace se
