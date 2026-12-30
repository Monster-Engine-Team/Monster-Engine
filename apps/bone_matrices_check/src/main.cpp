// bone_matrices_check: BoneMatrices gives, number for number, what glm's products give going down the skeleton bone by bone,
// wherever a bone's parent stands in the list. Prints what one skeleton takes.
#include <chrono>
#include <cstdio>
#include <numeric>
#include <random>

#include <gtc/matrix_transform.hpp>
#include <gtx/quaternion.hpp>

#include "engine/animation/BoneMatrices.h"

namespace {

struct Turned {
    glm::vec3 position, scale;
    glm::quat rotation;
};

struct Skeleton {
    se::SkinnedModelData model;
    std::vector<Turned>  pose;
};

Skeleton Make(int bones, std::mt19937& dice) {
    const auto any  = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(dice); };
    const auto turn = [&] { return glm::normalize(glm::quat(any(-1, 1), any(-1, 1), any(-1, 1), any(-1, 1))); };
    std::vector<int> place(static_cast<size_t>(bones));
    std::iota(place.begin(), place.end(), 0);
    std::shuffle(place.begin(), place.end(), dice);
    Skeleton s;
    s.model.Bones.resize(place.size()), s.pose.resize(place.size());
    s.model.GlobalInverseTransform = glm::rotate(glm::mat4(1.0f), any(-3, 3), glm::vec3(0.6f, 0.0f, 0.8f));
    for (int i = 0; i < bones; ++i) {
        const auto at   = static_cast<size_t>(place[static_cast<size_t>(i)]);
        auto&      bone = s.model.Bones[at];
        bone.ParentIndex  = i < 2 ? -1 : place[static_cast<size_t>(any(0.0f, 0.999f) * static_cast<float>(i))];
        bone.OffsetMatrix = glm::translate(glm::toMat4(turn()), glm::vec3(any(-1, 1), any(-1, 1), any(-1, 1)));
        s.pose[at]        = {{any(-1, 1), any(-1, 1), any(-1, 1)}, {any(0.8f, 1.2f), any(0.8f, 1.2f), any(0.8f, 1.2f)}, turn()};
    }
    return s;
}

void Down(const Skeleton& s, int bone, const glm::mat4& parent, std::vector<glm::mat4>& skin) {
    const auto      b      = static_cast<size_t>(bone);
    const Turned&   t      = s.pose[b];
    const glm::mat4 local  = glm::translate(glm::mat4(1.0f), t.position) * glm::toMat4(t.rotation) * glm::scale(glm::mat4(1.0f), t.scale);
    const glm::mat4 global = parent * local;
    skin[b]                = s.model.GlobalInverseTransform * global * s.model.Bones[b].OffsetMatrix;
    for (size_t i = 0; i < s.model.Bones.size(); ++i)
        if (s.model.Bones[i].ParentIndex == bone) Down(s, static_cast<int>(i), global, skin);
}

void ByGlm(const Skeleton& s, std::vector<glm::mat4>& skin) {
    for (size_t i = 0; i < s.model.Bones.size(); ++i)
        if (s.model.Bones[i].ParentIndex < 0) Down(s, static_cast<int>(i), glm::mat4(1.0f), skin);
}

void ByEngine(const Skeleton& s, se::BoneMatrices& matrices, std::vector<glm::mat4>& local, std::vector<glm::mat4>& skin) {
    for (size_t i = 0; i < s.pose.size(); ++i) local[i] = se::BoneLocal(s.pose[i].position, s.pose[i].rotation, s.pose[i].scale);
    matrices.Chain(s.model, local, skin);
}

template <class Work>
double Microseconds(int times, Work work) {
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < times; ++i) work();
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / times;
}

}  // namespace

int main() {
    std::mt19937 dice(7);
    int          wrong = 0;
    for (const int bones : {2, 3, 65, 180, 330}) {
        const Skeleton         s = Make(bones, dice);
        std::vector<glm::mat4> want(s.pose.size()), local(s.pose.size()), got(s.pose.size());
        se::BoneMatrices       matrices;
        matrices.SetBones(s.model.Bones);
        const double before = Microseconds(200, [&] { ByGlm(s, want); }), after = Microseconds(200, [&] { ByEngine(s, matrices, local, got); });
        const bool   same = want == got;
        wrong += same ? 0 : 1;
        std::printf("%s %3d bones: %7.1f us by glm, %5.1f us now\n", same ? "ok  " : "FAIL", bones, before, after);
    }
    return wrong;
}
