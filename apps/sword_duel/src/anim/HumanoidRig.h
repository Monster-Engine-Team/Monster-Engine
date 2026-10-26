#pragma once
/**
 * HumanoidRig - Procedural pose solver on top of an engine skinned skeleton.
 *
 * The rig reads the bind pose straight from the bone offset matrices (so it does not
 * depend on how the FBX hierarchy was imported), re-expresses it in character space
 * (+Y up, +Z forward, feet on y = 0, metres) and then builds every frame from targets:
 *   - pelvis offset/rotation and a rotation distributed along the spine and neck,
 *   - two-bone IK for both arms with a grip frame for each hand (sword or free hand),
 *   - two-bone IK for both legs with foot orientation and toe bend,
 *   - finger curl for fists around the hilt.
 * The result is pushed to the engine Animator through anim::Pose.
 *
 * Works with UE5 mannequin names (pelvis, spine_01, upperarm_l ...) and Mixamo names
 * (mixamorig:Hips, LeftArm ...).
 */

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "../core/DuelMath.h"

namespace se {
struct SkinnedModelData;
class Animator;
}  // namespace se

namespace SwordDuel {

enum Side : int { kLeftSide = 0, kRightSide = 1 };

struct HandTarget {
    glm::vec3 grip{0.0f};      // centre of the fist
    glm::vec3 across{kUp};     // pinky -> index axis (the blade leaves the fist along this axis)
    glm::vec3 knuckles{kFwd};  // direction the knuckles face (the sword edge)
    glm::vec3 pole{0.0f, -1.0f, 0.0f};  // where the elbow should point
    float     curl = 1.0f;     // 0 = open hand, 1 = closed fist
};

struct FootTarget {
    glm::vec3 ankle{0.0f};
    glm::vec3 toeDir{kFwd};
    glm::vec3 up{kUp};
    glm::vec3 pole{kFwd};      // where the knee should point
    float     toeBend = 0.0f;  // degrees, positive lifts the toes relative to the foot
};

struct RigPose {
    glm::vec3  pelvisOffset{0.0f};
    glm::quat  pelvisRot{1.0f, 0.0f, 0.0f, 0.0f};
    glm::quat  spineRot{1.0f, 0.0f, 0.0f, 0.0f};  // relative to pelvis, spread along the spine
    glm::quat  neckRot{1.0f, 0.0f, 0.0f, 0.0f};   // relative to chest, spread along neck + head
    glm::quat  clavicleRot[2] = {glm::quat(1, 0, 0, 0), glm::quat(1, 0, 0, 0)};
    HandTarget hands[2];
    FootTarget feet[2];
};

// Joint positions used by the ragdoll (character space).
enum RagdollJoint : int {
    kRjPelvis = 0,
    kRjChest,
    kRjHead,
    kRjShoulderL,
    kRjShoulderR,
    kRjElbowL,
    kRjElbowR,
    kRjWristL,
    kRjWristR,
    kRjHipL,
    kRjHipR,
    kRjKneeL,
    kRjKneeR,
    kRjAnkleL,
    kRjAnkleR,
    kRjToeL,
    kRjToeR,
    kRjCount
};
using RagdollPoints = std::array<glm::vec3, kRjCount>;

class HumanoidRig {
   public:
    bool Build(const se::SkinnedModelData& data, float targetHeight);
    bool IsValid() const { return valid_; }

    void Solve(const RigPose& pose);
    void SolveFromRagdoll(const RagdollPoints& points, float handCurl);
    void WriteTo(se::Animator& animator) const;

    // Character-space queries (valid after a solve).
    glm::vec3 BonePos(int bone) const { return pos_[bone]; }
    glm::quat BoneRot(int bone) const { return rot_[bone]; }
    glm::mat4 BoneMatrix(int bone) const {
        glm::mat4 m = glm::toMat4(rot_[bone]);
        m[3]        = glm::vec4(pos_[bone], 1.0f);
        return m;
    }
    glm::mat4 BindMatrix(int bone) const {
        glm::mat4 m = glm::toMat4(bones_[bone].bindRot);
        m[3]        = glm::vec4(bones_[bone].bindPos, 1.0f);
        return m;
    }
    glm::mat4 SwordMatrix(Side side) const;  // X = blade x edge, Y = blade, Z = edge
    glm::vec3 GripPoint(Side side) const;
    RagdollPoints CurrentRagdollPoints() const;
    RagdollPoints BindRagdollPoints() const;

    struct Joints {
        int pelvis = -1, head = -1, chest = -1;
        int clavicle[2] = {-1, -1}, upperArm[2] = {-1, -1}, lowerArm[2] = {-1, -1}, hand[2] = {-1, -1};
        int thigh[2] = {-1, -1}, calf[2] = {-1, -1}, foot[2] = {-1, -1}, ball[2] = {-1, -1};
    };
    const Joints& GetJoints() const { return j_; }

    float AnkleHeight(Side s) const { return ankleHeight_[s]; }
    float BallForward(Side s) const { return ballForward_[s]; }
    float LegLength(Side s) const { return legUpperLen_[s] + legLowerLen_[s]; }
    float ArmLength(Side s) const { return armUpperLen_[s] + armLowerLen_[s]; }
    glm::vec3 BindPos(int bone) const { return bones_[bone].bindPos; }
    float     PelvisHeight() const { return bones_[j_.pelvis].bindPos.y; }
    float     HeadHeight() const { return bones_[j_.head].bindPos.y; }
    float     ShoulderHeight() const { return bones_[j_.upperArm[kRightSide]].bindPos.y; }

   private:
    struct Bone {
        std::string      name;
        int              parent = -1;
        glm::vec3        bindPos{0.0f};
        glm::quat        bindRot{1.0f, 0.0f, 0.0f, 0.0f};
        float            bindScale = 1.0f;
        glm::vec3        localPos{0.0f};
        glm::quat        localRot{1.0f, 0.0f, 0.0f, 0.0f};
        float            localScale = 1.0f;
    };

    struct LimbBind {
        glm::vec3 upperDir{0.0f}, lowerDir{0.0f}, hinge{0.0f};
        glm::vec3 lowerAxisLocal{0.0f};
    };

    struct HandBind {
        glm::vec3 across{0.0f}, fingers{0.0f}, palm{0.0f};
        glm::vec3 gripLocal{0.0f};
        glm::vec3 curlAxis{0.0f};
        glm::vec3 thumbAxis{0.0f};
        std::vector<int>       fingerBones;  // index/middle/ring/pinky phalanges
        std::vector<float>     fingerAngle;  // closed-fist angle per bone (radians)
        std::vector<glm::vec3> fingerAxisLocal;
        std::vector<int>       thumbBones;
        std::vector<glm::vec3> thumbAxisLocal;
    };

    int  FindBone(std::initializer_list<const char*> names) const;
    void ResetOverrides();
    void ForwardKinematics();
    void SolveLimb(int upper, int lower, int end, const LimbBind& bind, const glm::vec3& targetEnd,
                   const glm::vec3& pole, float upperLen, float lowerLen);
    void SetLimbFromPoints(int upper, int lower, const LimbBind& bind, const glm::vec3& a, const glm::vec3& b,
                           const glm::vec3& c, glm::vec3& lastHinge);
    void ApplyFingerCurl(Side side, float curl);
    void SetSpineChain(const glm::quat& pelvisDelta, const glm::quat& chestDelta);

    bool                   valid_ = false;
    std::vector<Bone>      bones_;
    std::vector<int>       order_;
    glm::mat4              invGlobalInverse_{1.0f};
    Joints                 j_;
    std::vector<int>       spineChain_;  // pelvis (exclusive) -> chest (inclusive)
    std::vector<int>       neckChain_;   // above chest -> head (exclusive)

    LimbBind  arm_[2], leg_[2];
    HandBind  handBind_[2];
    float     armUpperLen_[2] = {}, armLowerLen_[2] = {}, legUpperLen_[2] = {}, legLowerLen_[2] = {};
    float     ankleHeight_[2] = {}, ballForward_[2] = {};
    glm::vec3 footToe_[2]{}, footUp_[2]{};
    glm::vec3 toeBendAxisLocal_[2]{};
    glm::vec3 ragdollHinge_[4]{};

    // Working pose (character space).
    std::vector<glm::vec3> pos_;
    std::vector<glm::quat> rot_;
    std::vector<float>     scl_;
    std::vector<uint8_t>   hasRot_, hasPos_;
    std::vector<glm::quat> rotOverride_;
    std::vector<glm::vec3> posOverride_;
    std::vector<glm::quat> localMul_;
};

}  // namespace SwordDuel
