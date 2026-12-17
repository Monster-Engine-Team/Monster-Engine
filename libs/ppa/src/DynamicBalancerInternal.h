#pragma once

#include "ppa/BehaviorTasks.h"
#include "ppa/CharacterState.h"
#include "ppa/EffectorDrive.h"
#include "ppa/InverseKinematics.h"
#include "ppa/LimbArbitrator.h"
#include "ppa/MathTypes.h"
#include "ppa/PhysicsAdapter.h"
#include "ppa/RigDefinition.h"

#include <array>

namespace ppa
{
namespace detail
{

// -----------------------------------------------------------------------------
// Exact 3-Stage Dynamic Balancer Data Packets (100% standalone, pure math)
// -----------------------------------------------------------------------------

enum class BalancerObstacleState : int
{
    Normal = 0,
    Impact = 1,
    LeanAgainst = 2,
    LeanAgainstStable = 3,
    Slump = 4,
    GlancingSpin = 5,
    Rebound = 6,
    Trip = 7,
    Drape = 8,
    DrapeForward = 9,
    DrapeGlancingSpin = 10,
    Draped = 11,
    End = 12
};

enum class StepFootChoice : int
{
    NotStepping = 0,
    LeftStep = 1,
    RightStep = 2
};

struct BalancerReadOnlyPacket
{
    Vec3 upReal{0.0f, 0.0f, 1.0f};
    Vec3 upLeaned{0.0f, 0.0f, 1.0f};
    Vec3 leanHipUp{0.0f, 0.0f, 1.0f};

    Vec3 leftFootProbeHitPos{};
    Vec3 leftFootProbeNormal{0.0f, 0.0f, 1.0f};
    Vec3 leftFootHitPosVel{};
    Vec3 rightFootProbeHitPos{};
    Vec3 rightFootProbeNormal{0.0f, 0.0f, 1.0f};
    Vec3 rightFootHitPosVel{};

    Vec3 leftToRightHip{};

    Vec3 pos1stContact{};
    Vec3 normal1stContact{};
    float sideOfPlane = 0.0f;

    Vec3 obstacleCorners[4]{};

    float timeStep = 1.0f / 60.0f;
    float timeTakenForStep = 0.3f;
    float changeStepTime = -1.5f;

    float fullLegLength = 0.88f;
    float hipWidth = 0.11f;

    float legStraightness = 0.99f;
    float legSeparation = 0.23f;
    float footTurnOut = 0.0f;
    float hipYaw = 0.0f;
    float defaultHipPitch = 0.0f;

    float extraFeetApart = 0.0f;
    float lateralStepOffset = 0.149f;
    float hipTwistOffset = 0.0f;
    float hipLean1Offset = 1.0f;
    float hipLean2Offset = 1.0f;

    float giveUpThreshold = 0.6f;
    float balanceTime = 0.2f;
    float balanceTimeHip = 0.3f;
    float dragReduction = 1.0f;
    float stepDecisionThreshold = 0.0f;
    float ankleEquilibrium = 0.0f;
    float stepHeight = 0.1f;
    float legsApartRestep = 0.2f;
    float legsTogetherRestep = 1.0f;
    float legsApartMax = 2.0f;
    float stepClampScale = 1.0f;
    float randomUnit = 0.5f;
    float useComDirTurnVelThresh = 0.0f;
    float avoidFootWidth = 0.1f;
    float avoidFeedback = 0.6f;
    float exclusionZone = 0.0f;
    BalancerObstacleState obstacleState = BalancerObstacleState::Normal;

    bool taperKneeStrength = true;
    bool probeHitLeft = false;
    bool probeHitRight = false;
    bool stagger = false;
    bool fallToKnees = false;
    bool teeter = false;
    bool plantLeg = false;
    bool airborneStep = true;
    bool impactOccurred = false;
    bool flatterStaticFeet = false;
    bool flatterSwingFeet = false;
    bool movingFloor = false;
    bool avoidObstacle = false;
    bool avoidLeg = false;
    bool stepUp = true;
    bool pushOff = true;
    bool torsoCanonicalAxes = true;
    bool legCanonicalAxes = true;

    void LevelReal(Vec3& v, float height = 0.0f) const
    {
        const float dot = upReal.Dot(v);
        v += upReal * (height - dot);
    }

    float HorizDistReal(const Vec3& a, const Vec3& b) const
    {
        Vec3 diff = b - a;
        diff -= upReal * upReal.Dot(diff);
        return diff.Length();
    }

    void Level(Vec3& v, float height = 0.0f) const
    {
        const float dot = upLeaned.Dot(v);
        v += upLeaned * (height - dot);
    }

    float HorizDist(const Vec3& a, const Vec3& b) const
    {
        Vec3 diff = b - a;
        diff -= upLeaned * upLeaned.Dot(diff);
        return diff.Length();
    }
};

struct BalancerBodyPacket
{
    Vec3 comPos{};
    Vec3 comVel{};
    Vec3 lvlComVelRelative{};
    Vec3 comAngVel{};
    // Canonical CoM frame: right = body right, forward = body up, up = body back
    Mat34 comFrame = Mat34::Identity();

    Vec3 floorVelocity{};
    Vec3 floorAcceleration{};

    PartKinematics leftHand{};
    PartKinematics rightHand{};

    JointSnapshot3Dof leftHip{};
    PartKinematics leftThigh{};
    JointSnapshot1Dof leftKnee{};
    PartKinematics leftShin{};
    JointSnapshot3Dof leftAnkle{};
    PartKinematics leftFoot{};
    Mat34 leftKneeRestMat = Mat34::Identity();

    JointSnapshot3Dof rightHip{};
    PartKinematics rightThigh{};
    JointSnapshot1Dof rightKnee{};
    PartKinematics rightShin{};
    JointSnapshot3Dof rightAnkle{};
    PartKinematics rightFoot{};
    Mat34 rightKneeRestMat = Mat34::Identity();

    JointSnapshot3Dof spine0{};
    PartKinematics pelvis{};

    bool leftFootCollided = false;
    bool leftFootCollidedLast = false;
    bool rightFootCollided = false;
    bool rightFootCollidedLast = false;
    bool leftHandCollided = false;
    bool rightHandCollided = false;

    float newWaistHeight = 0.9f;
};

struct BalancerFootState
{
    Vec3 leftFootPos{};
    Vec3 rightFootPos{};
    Vec3 centreOfFeet{};

    Vec3 stepFootStart{};
    Vec3 oldDesiredPos{};
    Vec3 oldFootPos{};

    float groundHeightLeft = 0.0f;
    float groundHeightRight = 0.0f;
    float leftDistance = 0.0f;
    float rightDistance = 0.0f;
    float forceStepExtraHeight = 0.07f;

    int maxSteps = 100;
    int numOfSteps4Max = -1;
    int numOfSteps = -1;
    int numOfStepsAtForceStep = -3;
    int forceStep = 0; // 0=none, 1=left, 2=right

    StepFootChoice footChoice = StepFootChoice::NotStepping;

    bool forceBalance = false;
    bool dontChangeStep = false;
    bool stepWithBoth = false;
    bool newStep = true;
    bool stepIfInSupport = true;
    bool alwaysStepWithFarthest = false;

    bool leftFootBalance = false;
    bool rightFootBalance = false;
    bool leftGround = false;
    bool achievedGoal = false;
    bool isInsideSupport = true;
    bool isInsideSupportHonest = true;

    void RecalculateCentreOfFeet()
    {
        centreOfFeet = (leftFootPos + rightFootPos) * 0.5f;
    }
};

struct BalancerPelvisState
{
    Vec3 pelvisSway{};
    Vec3 customTurnDir{};
    Vec3 centreOfFeet{};

    float hipPitch = 0.0f;
    float hipRoll = 0.0f;
    float hipYaw = 0.0f;

    float totalForwards = 0.0f;
    float totalRight = 0.0f;

    float twistLeft = 0.0f;
    float twistRight = 0.0f;
    float waistHeight = 100.0f;

    float hipRollCalc = 0.0f;
    float ankleLean = 0.0f;

    bool leftFootBalance = false;
    bool rightFootBalance = false;
    bool useCustomTurnDir = false;
};

// Pure stage functions (1-to-1 exact equations)
void SolvePelvisControl(
    const BalancerReadOnlyPacket& ro,
    const BalancerBodyPacket& body,
    BalancerPelvisState& pelvis);

void SelectStepFoot(
    const BalancerReadOnlyPacket& ro,
    const BalancerBodyPacket& body,
    BalancerFootState& foot);

void SolveFootPlacement(
    const BalancerReadOnlyPacket& ro,
    const BalancerBodyPacket& body,
    BalancerFootState& foot);

void SolveBalanceLegs(
    const BalancerReadOnlyPacket& ro,
    const BalancerFootState& foot,
    const BalancerPelvisState& pelvis,
    BalancerBodyPacket& body);

// Deterministic linear congruential RNG for reproducible foot tie-breaking
struct FastRng
{
    uint32_t state = 0x12345678u;
    float NextFloat01()
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>((state >> 8) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    }
    float NextRanged(float lo, float hi)
    {
        return lo + (hi - lo) * NextFloat01();
    }
};

// Helper to populate a JointSnapshot3Dof / JointSnapshot1Dof from rig + live state + actuator
JointSnapshot3Dof MakeSnapshot3Dof(
    const JointSpec& spec,
    const JointState& state,
    const JointActuatorState& actuator);

JointSnapshot1Dof MakeSnapshot1Dof(
    const JointSpec& spec,
    const JointState& state,
    const JointActuatorState& actuator);

// Stateful dynamic balancer coordinator
struct DynamicBalancerEngine
{
    bool active = false;
    bool initialized = false;
    bool failed = false;
    bool firstTick = true;
    bool rampDownBegun = false;
    BalanceFailReason failReason = BalanceFailReason::None;

    float timer = 0.0f;
    float balanceTimeAtRampDownStart = 50.0f;
    float balanceInstability = 0.0f;
    float giveUpHeight = 0.5f;
    float backwardsLeanCutoff = 1.1f;
    float stepHeightInc4Step = 0.1f;
    float minKneeAngle = -0.5f;
    float kneeStrength = 1.0f;
    float leftLegStiffness = 12.0f;
    float rightLegStiffness = 12.0f;
    float leftLegSwingDamping = 1.0f;
    float rightLegSwingDamping = 1.0f;
    float opposeGravityLegs = 1.0f;
    float opposeGravityAnkles = 1.0f;
    float legStraightnessModifier = 0.0f;
    float hipPitch = 0.0f;
    float hipRoll = 0.0f;
    float hipYaw = 0.0f;
    bool useCustomTurnDir = false;
    Vec3 customTurnDir{};

    // Auto-lean direction & force support (used by BodyBalance / BraceForImpact / StaggerFall)
    bool autoLeanActive = false;
    Vec3 autoLeanDir{};
    float autoLeanAmount = 0.0f;
    bool autoLeanHipsActive = false;
    Vec3 autoLeanHipsDir{};
    float autoLeanHipsAmount = 0.0f;
    bool autoLeanForceActive = false;
    Vec3 autoLeanForceDir{};
    float autoLeanForceAmount = 0.0f;
    int autoLeanForceBodyPart = 8; // Spine1

    // Runtime behavior overrides (preserve caller overrides without being clobbered each tick)
    bool hasCustomLegStiffness = false;
    bool hasCustomStagger = false;
    bool customStagger = false;
    bool hasCustomPlantLeg = false;
    bool customPlantLeg = false;
    bool hasCustomBalanceTime = false;
    float customBalanceTime = 0.2f;
    bool balanceIndefinitely = false;

    void ForceFail()
    {
        if (!failed)
        {
            failed = true;
            active = false;
            failReason = BalanceFailReason::ForcedFailure;
        }
    }

    // Measured character config (computed on activation from initial pose)
    float cfgLegSeparation = 0.23f;
    float cfgLegStraightness = 0.99f;
    float cfgFootTurnOut = 0.0f;
    float cfgHipYaw = 0.0f;
    float cfgDefaultHipPitch = 0.0f;

    // Collision history (for collided / collidedLast semantics)
    bool prevLeftFootCollided = false;
    bool prevRightFootCollided = false;

    BalancerReadOnlyPacket ro{};
    BalancerBodyPacket body{};
    BalancerFootState footState{};
    BalancerPelvisState pelvisState{};
    FastRng rng{};

    void Reset();

    void Activate(
        const DynamicBalancerParams& params,
        const RigDefinition& rig,
        const std::array<BodyPartState, kBodyPartCount>& parts,
        const std::array<Mat34, kBodyPartCount>& initialPartTransforms,
        const std::array<JointState, kJointCount>& joints,
        const Mat34& leftKneeRestMat,
        const Mat34& rightKneeRestMat,
        const WholeBodyMetrics& metrics,
        const Mat34& canonicalComFrame,
        const Vec3& floorVel,
        EffectorController& effectors);

    void Step(
        const DynamicBalancerParams& params,
        const RigDefinition& rig,
        const std::array<BodyPartState, kBodyPartCount>& parts,
        const std::array<JointState, kJointCount>& joints,
        const Mat34& leftKneeRestMat,
        const Mat34& rightKneeRestMat,
        const WholeBodyMetrics& metrics,
        const Mat34& canonicalComFrame,
        const Vec3& floorVel,
        bool staggerBehaviorActive,
        float dt,
        IPhysicsAdapter& physics,
        EffectorController& effectors,
        PostureConfig& postureConfig,
        LimbArbitrator& arbitrator,
        DiagnosticSnapshot& diag,
        bool& outStepIncremented,
        bool& outJustFailed);

    void CalibrateLowerBodyEffectors(
        const DynamicBalancerParams& params,
        LimbArbitrator& arbitrator,
        int behaviorId,
        int priority);

private:
    void PopulateBodyPacket(
        const RigDefinition& rig,
        const std::array<BodyPartState, kBodyPartCount>& parts,
        const std::array<JointState, kJointCount>& joints,
        const Mat34& leftKneeRestMat,
        const Mat34& rightKneeRestMat,
        const WholeBodyMetrics& metrics,
        const Mat34& canonicalComFrame,
        const Vec3& floorVel,
        const EffectorController& effectors);

    void ProbeUnevenTerrain(
        const std::array<BodyPartState, kBodyPartCount>& parts,
        const std::array<JointState, kJointCount>& joints,
        const WholeBodyMetrics& metrics,
        IPhysicsAdapter& physics);

    bool UpdateBalanceStatus(
        const DynamicBalancerParams& params,
        const std::array<BodyPartState, kBodyPartCount>& parts,
        const std::array<JointState, kJointCount>& joints,
        const WholeBodyMetrics& metrics,
        bool staggerBehaviorActive);
};

} // namespace detail
} // namespace ppa
