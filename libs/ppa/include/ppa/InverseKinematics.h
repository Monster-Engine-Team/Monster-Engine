#pragma once

#include "ppa/MathTypes.h"
#include "ppa/PhysicsAdapter.h"
#include "ppa/RigDefinition.h"

#include <array>

namespace ppa
{

// -----------------------------------------------------------------------------
// Self-contained kinematic snapshots used by the exact matrix-frame limb IK
// and 3-stage balance solver.
// -----------------------------------------------------------------------------

struct PartKinematics
{
    Mat34 transform = Mat34::Identity();
    Vec3 linearVel{};
    Vec3 angularVel{};
};

struct JointSnapshot3Dof
{
    Mat34 frameParent = Mat34::Identity(); // Joint parent-side limit frame in world space
    Mat34 frameChild = Mat34::Identity();  // Joint child-side limit frame in world space
    Vec3 anchorPos{};

    float muscleDamping = 20.0f;
    float muscleStrength = 100.0f;

    float twistExtent = 0.5f;
    float lean1Extent = 0.5f;
    float lean2Extent = 0.5f;
    float midLean1 = 0.0f;
    float midLean2 = 0.0f;
    float midTwist = 0.0f;

    bool reverseLean1 = false;
    bool reverseLean2 = false;
    bool reverseTwist = false;

    float desiredLean1 = 0.0f;
    float desiredLean2 = 0.0f;
    float desiredTwist = 0.0f;

    float actualLean1 = 0.0f;
    float actualLean2 = 0.0f;
    float actualTwist = 0.0f;

    void BlendDesiredWithActual(float blend)
    {
        desiredLean1 = actualLean1 * (1.0f - blend) + desiredLean1 * blend;
        desiredLean2 = actualLean2 * (1.0f - blend) + desiredLean2 * blend;
        desiredTwist = actualTwist * (1.0f - blend) + desiredTwist * blend;
    }

    void GetLimitOvershoot(float& outLean1, float& outLean2) const
    {
        const float l1 = (desiredLean1 - midLean1) / std::max(kFloatEps, lean1Extent);
        const float l2 = (desiredLean2 - midLean2) / std::max(kFloatEps, lean2Extent);
        const float mag = SafeSqrt(l1 * l1 + l2 * l2);
        const float scale = std::max(0.0f, mag - 1.0f) / (mag + kFloatEps);
        outLean1 = (desiredLean1 - midLean1) * scale;
        outLean2 = (desiredLean2 - midLean2) * scale;
    }
};

struct JointSnapshot1Dof
{
    Mat34 frameParent = Mat34::Identity(); // Hinge parent-side frame in world space (up = hinge axis)
    Mat34 frameChild = Mat34::Identity();  // Hinge child-side frame in world space
    Vec3 anchorPos{};

    float muscleDamping = 20.0f;
    float muscleStrength = 100.0f;

    float extent = 1.0f;
    float midAngle = 0.0f;

    float desiredAngle = 0.0f;
    float actualAngle = 0.0f;

    void BlendDesiredWithActual(float blend)
    {
        desiredAngle = actualAngle * (1.0f - blend) + desiredAngle * blend;
    }
};

struct LimbIkParams
{
    const JointSnapshot3Dof* rootJoint = nullptr;
    const JointSnapshot1Dof* hingeJoint = nullptr;
    const PartKinematics* rootPart = nullptr;
    const PartKinematics* endPart = nullptr;

    // Rest transform of hinge frameParent expressed in rootJoint frameChild space.
    const Mat34* restHingeInRootChild = nullptr;

    const Vec3* target = nullptr;
    const Vec3* targetVelocity = nullptr;
    const Vec3* poleDirection = nullptr;
    const Vec3* effectorOffset = nullptr;

    float dragReduction = 0.0f;
    float twist = 0.0f;
    float sideDirection = 1.0f;  // +1 left, -1 right
    float hingeDirection = -1.0f; // -1 leg knee, +1 arm elbow
    float blend = 1.0f;
    float maxSpeed = 200.0f;
    float straightness = 0.0f;
    float maxReachDistance = -1.0f;

    bool useTargetVelocity = false;
    bool twistIsFixed = false;
    bool advancedIk = false;
};

struct LimbIkResult
{
    JointSnapshot3Dof rootJoint{};
    JointSnapshot1Dof hingeJoint{};
    Vec3 stabilizedTarget{};
};

// Exact analytical matrix-frame 2-bone limb IK solver:
//   - Root linear & angular velocity drag compensation (StabilizeTargetForRootMotion)
//   - Straight-path speed limiting & blend extrapolation (advancedIk)
//   - Exact bone length and non-coplanar hinge offset compensation
//   - Shortest-arc or pole-vector 3-DOF twist-swing extraction in joint limit space
//   - Twist-limit re-solve and elliptical swing overshoot hinge relief
void SolveLimbIK(LimbIkParams& input, LimbIkResult& output);

// Reconstructs world-space hinge (knee/elbow) position from desired 3-DOF root joint angles.
void ComputeLimbHingeWorldPos(
    Vec3& outHingeWorld,
    const JointSnapshot3Dof& rootJoint,
    const JointSnapshot1Dof& hingeJoint,
    float sideDirection);

// Computes sagittal ankle pitch angle so the foot aligns horizontally beneath the solved knee.
float ComputeAnklePitchForKnee(
    const Vec3& kneePos,
    const Vec3& targetPos,
    const JointSnapshot1Dof& kneeJoint,
    const Vec3& upAxis);

// Analytical wrist surface-normal IK (orienting palm flat against a floor or obstacle surface).
float SolveWristSurfaceIK(
    const Vec3& target,
    const Vec3& normal,
    const Vec3& elbowPos,
    const JointSnapshot3Dof& shoulder,
    JointSnapshot3Dof& wrist,
    float sideDirection,
    bool useActualAngles = false,
    float twistLimit = 2.4f);

// Matches swing-leg ankle lean1 to ground plane with shin angular-velocity anticipation.
void MatchFootToGroundPitch(
    const PartKinematics& shin,
    JointSnapshot3Dof& ankle,
    const Vec3& upAxis,
    bool staggerMode,
    bool canonicalShinAxes = true);

// Exact clavicle-to-shoulder matching helpers (proportional, joint-budget, and twist overflow).
void MatchClavicleToShoulder(
    const JointSpec& clavicleSpec,
    const JointSpec& shoulderSpec,
    float shoulderDesiredLean1,
    float shoulderDesiredLean2,
    float& outClavicleLean1,
    float& outClavicleLean2);

void MatchClavicleToShoulderUsingTwist(
    const JointSpec& shoulderSpec,
    float shoulderDesiredLean1,
    bool& outSetTwist,
    float& outClavicleTwist);

// Neck ground-avoidance reflex: drives lower & upper neck away from impact/floor direction.
void ComputeKeepHeadAwayFromGround(
    const Mat34& neckTransform,
    const Vec3& avoidDirection,
    float leanAmount,
    bool canonicalTorsoAxes,
    float& outLean1,
    float& outLean2);

// Velocity + angular-velocity target lead prediction (used by HeadLook & SpineTwist).
Vec3 ComputeLeadTargetPosition(
    const Vec3& targetPos,
    const Vec3& targetVel,
    const Vec3& sourcePos,
    const Vec3& sourceVel,
    const Vec3& sourceAngVel,
    float deltaTime);

// Limit-weighted distribution of an aggregate neck rotation angle across lower & upper neck.
void DistributeNeckAngles(
    float angle,
    float lowerMin,
    float lowerMax,
    float upperMin,
    float upperMax,
    float& outLower,
    float& outUpper);

// Relative kinetic energy per kilogram across all body parts (linear + rotational).
float ComputeKineticEnergyPerKg(
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const Vec3& floorVel);

// -----------------------------------------------------------------------------
// Convenience high-level IK helpers (kept for standalone/Bullet users & tests)
// -----------------------------------------------------------------------------

struct TwoBoneIkInput
{
    Vec3 rootJointWorldPos{};
    Mat34 rootParentWorldTransform = Mat34::Identity();
    Vec3 currentEndWorldPos{};
    Vec3 currentEndWorldVel{};

    Vec3 targetWorldPos{};
    Vec3 targetWorldVel{};
    bool useTargetVelocity = false;

    float upperSegmentLength = 0.42f;
    float lowerSegmentLength = 0.44f;

    float hingeSign = -1.0f;
    float sideSign = 1.0f;
    float desiredTwist = 0.0f;

    bool advancedSwingMode = false;
    float dragReduction = 0.0f;
    float straightness = 0.4f;
    float maxEndSpeed = 5.0f;
    float rootMuscleStrength = 144.0f;
    float rootMuscleDamping = 24.0f;
    Vec3 rootParentAngVel{};
    Vec3 rootParentLinVel{};

    SwingTwistAngles currentRootAngles{};
    float currentHingeAngle = 0.0f;
    bool hasCurrentAngles = false;

    Vec3 poleHintWorld{};
    bool hasPoleHint = false;

    float minBendAngle = 0.03f;
    float maxReachScale = 0.995f;
};

struct TwoBoneIkOutput
{
    SwingTwistAngles rootAngles{};
    float hingeAngle = 0.0f;
    bool targetClamped = false;
};

TwoBoneIkOutput SolveTwoBoneLimbIK(
    const TwoBoneIkInput& input,
    const JointSpec& rootJointSpec,
    const JointSpec& hingeJointSpec);

SwingTwistAngles SolveClavicleAssist(
    const Mat34& upperSpineWorld,
    const Vec3& shoulderWorldPos,
    const Vec3& targetWorldPos,
    float sideSign,
    float blend = 0.55f);

SwingTwistAngles SolveAnkleAlignment(
    const Mat34& shinWorld,
    const Vec3& desiredGroundNormal,
    const Vec3& desiredForwardHint,
    float lean1Offset = 0.0f,
    float lean2Offset = 0.0f);

SwingTwistAngles SolveWristSurfaceAlignment(
    const Mat34& forearmWorld,
    const Vec3& surfaceNormal,
    const Vec3& fingersDirHint);

struct HeadLookSolution
{
    SwingTwistAngles upperNeck{};
    SwingTwistAngles lowerNeck{};
    SwingTwistAngles upperSpine{};
    float yawErrorRad = 0.0f;
    float pitchErrorRad = 0.0f;
};

HeadLookSolution SolveHeadLook(
    const Mat34& upperSpineWorld,
    const Vec3& headWorldPos,
    const Vec3& lookTargetWorld,
    const Vec3& upAxis,
    float spineContribution = 0.25f);

} // namespace ppa
