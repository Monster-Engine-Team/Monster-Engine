#pragma once

#include "ppa/EffectorDrive.h"
#include "ppa/RigDefinition.h"

#include <array>
#include <cstdint>

namespace ppa
{

// Behavior priority tiers (higher value wins per-limb/per-joint conflicts).
enum class TaskPriority : int
{
    Background = 0,     // Relax / Idle
    ActivePose = 10,    // Incoming animation pose tracking
    Posture = 20,       // StayUpright / SpineTwist
    Balance = 30,       // DynamicBalancer / BodyBalance / StaggerFall
    Gaze = 40,          // HeadLook
    ArmAction = 50,     // ArmWindmill / PointArm
    Defensive = 60,     // BraceForImpact / HighFall / CatchFall
    Reflex = 70         // BallisticReaction (ReachForWound / Shock)
};

// Partial goal for a single joint emitted by a behavior task.
struct JointGoal
{
    bool setAngles = false;
    bool setLean1 = false;
    bool setLean2 = false;
    bool setTwist = false;
    bool setVelocities = false;
    bool setStiffness = false;
    bool setMuscle = false;
    bool setMuscleStrengthOnly = false;
    bool setMuscleDampingOnly = false;
    bool setMuscleStiffnessOnly = false;
    bool setStiffnessScaling = false;
    bool setForceCaps = false;
    bool setOpposeGravity = false;
    bool setActive = false;

    bool active = true;
    float lean1 = 0.0f;
    float lean2 = 0.0f;
    float twist = 0.0f;

    float lean1Vel = 0.0f;
    float lean2Vel = 0.0f;
    float twistVel = 0.0f;

    float naturalFreq = 10.0f;
    float dampingRatio = 1.0f;
    float muscleStrength = 100.0f;
    float muscleDamping = 20.0f;
    float muscleStiffness = -1.0f; // < 0 keeps rig default

    float strengthScale = 1.0f;
    float dampingScale = 1.0f;
    float muscleStiffnessScale = 1.0f;

    float leanForceCap = 300.0f;
    float twistForceCap = 300.0f;
    float opposeGravity = 0.0f;
};

// A prioritized packet emitted by a behavior for one or more limbs/joints.
struct LimbRequest
{
    int behaviorId = -1;
    TaskPriority priority = TaskPriority::Background;
    int subPriority = 0; // Fine ordering within the same TaskPriority band (-8..+7)
    JointMask mask = 0;
    float blendWeight = 1.0f; // 1.0 = full override, (0,1) = blend over lower-priority target
    std::array<JointGoal, kJointCount> goals{};

    void SetJointTarget3Dof(JointId id, float l1, float l2, float tw)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setAngles = true;
        goals[idx].setLean1 = true;
        goals[idx].setLean2 = true;
        goals[idx].setTwist = true;
        goals[idx].lean1 = l1;
        goals[idx].lean2 = l2;
        goals[idx].twist = tw;
    }

    void SetJointTarget3Dof(JointId id, const SwingTwistAngles& a)
    {
        SetJointTarget3Dof(id, a.lean1, a.lean2, a.twist);
    }

    void SetJointLean1(JointId id, float l1)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setLean1 = true;
        goals[idx].lean1 = l1;
    }

    void SetJointLean2(JointId id, float l2)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setLean2 = true;
        goals[idx].lean2 = l2;
    }

    void SetJointTwist(JointId id, float tw)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setTwist = true;
        goals[idx].twist = tw;
    }

    void SetJointTarget1Dof(JointId id, float angle)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setAngles = true;
        goals[idx].setLean1 = true;
        goals[idx].lean1 = angle;
    }

    void SetJointStiffness(JointId id, float naturalFreq, float dampingRatio = 1.0f, float muscleStiff = -1.0f)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setStiffness = true;
        goals[idx].setMuscle = false;
        goals[idx].naturalFreq = naturalFreq;
        goals[idx].dampingRatio = dampingRatio;
        goals[idx].muscleStiffness = muscleStiff;
    }

    void SetJointMuscle(JointId id, float strength, float damping, float muscleStiff = -1.0f)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setMuscle = true;
        goals[idx].setStiffness = false;
        goals[idx].setMuscleStrengthOnly = false;
        goals[idx].setMuscleDampingOnly = false;
        goals[idx].muscleStrength = strength;
        goals[idx].muscleDamping = damping;
        goals[idx].muscleStiffness = muscleStiff;
    }

    void SetJointMuscleStrength(JointId id, float strength)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setMuscleStrengthOnly = true;
        goals[idx].muscleStrength = strength;
    }

    void SetJointMuscleDamping(JointId id, float damping)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setMuscleDampingOnly = true;
        goals[idx].muscleDamping = damping;
    }

    void SetJointMuscleStiffness(JointId id, float muscleStiff)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setMuscleStiffnessOnly = true;
        goals[idx].muscleStiffness = muscleStiff;
    }

    void SetMaskStiffnessScaling(JointMask targetMask, float strScale, float dampScale, float mStiffScale)
    {
        mask |= targetMask;
        for (int i = 0; i < kJointCount; ++i)
        {
            if (targetMask & (1u << static_cast<uint32_t>(i)))
            {
                goals[i].setStiffnessScaling = true;
                goals[i].strengthScale = strScale;
                goals[i].dampingScale = dampScale;
                goals[i].muscleStiffnessScale = mStiffScale;
            }
        }
    }

    void SetJointOpposeGravity(JointId id, float opposeGravity)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setOpposeGravity = true;
        goals[idx].opposeGravity = opposeGravity;
    }

    void SetJointActive(JointId id, bool isActive)
    {
        const int idx = static_cast<int>(id);
        mask |= JointBit(id);
        goals[idx].setActive = true;
        goals[idx].active = isActive;
    }

    void SetMaskStiffness(JointMask targetMask, float naturalFreq, float dampingRatio = 1.0f, float muscleStiff = -1.0f)
    {
        mask |= targetMask;
        for (int i = 0; i < kJointCount; ++i)
        {
            if (targetMask & (1u << static_cast<uint32_t>(i)))
            {
                goals[i].setStiffness = true;
                goals[i].setMuscle = false;
                goals[i].naturalFreq = naturalFreq;
                goals[i].dampingRatio = dampingRatio;
                goals[i].muscleStiffness = muscleStiff;
            }
        }
    }

    void SetMaskOpposeGravity(JointMask targetMask, float opposeGravity)
    {
        mask |= targetMask;
        for (int i = 0; i < kJointCount; ++i)
        {
            if (targetMask & (1u << static_cast<uint32_t>(i)))
            {
                goals[i].setOpposeGravity = true;
                goals[i].opposeGravity = opposeGravity;
            }
        }
    }

    void SetMaskActive(JointMask targetMask, bool isActive)
    {
        mask |= targetMask;
        for (int i = 0; i < kJointCount; ++i)
        {
            if (targetMask & (1u << static_cast<uint32_t>(i)))
            {
                goals[i].setActive = true;
                goals[i].active = isActive;
            }
        }
    }
};

// Resolves all submitted LimbRequests per joint in ascending priority order,
// supporting both clean override and partial weight blending, while tracking
// which behavior owns each of the 5 logical limbs for diagnostics.
class LimbArbitrator
{
public:
    static constexpr int kMaxRequestsPerTick = 32;

    void BeginTick();
    bool Submit(const LimbRequest& request);

    void Resolve(const RigDefinition& rig, EffectorController& effectors);

    int GetLimbOwnerBehavior(LimbId limb) const { return limbOwnerBehavior_[static_cast<int>(limb)]; }
    int GetJointOwnerBehavior(JointId joint) const { return jointOwnerBehavior_[static_cast<int>(joint)]; }
    int GetSubmittedCount() const { return requestCount_; }

private:
    std::array<LimbRequest, kMaxRequestsPerTick> requests_{};
    int requestCount_ = 0;
    std::array<int, kLimbCount> limbOwnerBehavior_{-1, -1, -1, -1, -1};
    std::array<int, kJointCount> jointOwnerBehavior_{};
};

} // namespace ppa
