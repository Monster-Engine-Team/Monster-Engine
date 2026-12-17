#pragma once

#include "ppa/CharacterState.h"
#include "ppa/EffectorDrive.h"
#include "ppa/LimbArbitrator.h"
#include "ppa/PhysicsAdapter.h"
#include "ppa/RigDefinition.h"

#include <array>
#include <cstdint>
#include <memory>

namespace ppa
{

// The 12 principal procedural physics behaviors + RelaxAll utility.
enum class BehaviorId : int
{
    DynamicBalancer = 0,   // 3-stage PelvisControl + FootPlacement + BalanceSolve
    BodyBalance = 1,       // Upper-body counter-swing arms, spine lean/twist, head stabilization
    CatchFall = 2,         // Predictive floor reach IK, wrist alignment, head tuck protection
    BallisticReaction = 3, // Hit impulse equalization, shock spin, ReachForWound IK, stagger
    BraceForImpact = 4,    // Threat TTI estimation, torso turn, protective arm guard
    StaggerFall = 5,       // Degraded balance: no ankle PID, wide irregular steps, fall lean
    HighFall = 6,          // Airborne orientation control, flailing limbs, landing transition
    ArmWindmill = 7,       // Circular arm counter-torque generating restorative angular momentum
    HeadLook = 8,          // Distributed neck/head/spine gaze IK
    SpineTwist = 9,        // Smooth yaw distribution across Spine0..3 + Neck
    PointArm = 10,         // 2-bone arm IK + clavicle assist + wrist aim
    ActivePose = 11,       // Drives joints toward incoming kinematic animation pose
    StayUpright = 12,      // Gentle pelvis upright torque & linear velocity damping
    RelaxAll = 13,         // Disables all muscles (passive limp ragdoll baseline for A/B tests)
    Count = 14
};

const char* BehaviorIdToString(BehaviorId id);

// -----------------------------------------------------------------------------
// Strongly-typed parameter structs for each behavior
// -----------------------------------------------------------------------------

struct DynamicBalancerParams
{
    bool start = true;

    // Timing & Capture-Point prediction (exact standard adult defaults)
    float balanceTime = 0.2f;          // Capture-point lookahead time (s)
    float balanceTimeHip = 0.3f;       // Hip PID derivative lookahead (s)
    float stepHeight = 0.1f;           // Maximum swing foot clearance arc (m)
    float stepDecisionThreshold = 0.0f;// Extra padding on support polygon test (m)
    float stepClampScale = 1.0f;       // Hip reach clamping scale
    float dragReduction = 1.0f;        // Swing-phase leg inertia compensation

    // Leg separation & anti-crossing
    float extraFeetApart = 0.0f;
    float legsApartRestep = 0.2f;
    float legsTogetherRestep = 1.0f;
    float legsApartMax = 2.0f;
    float lateralStepOffset = 0.149f;
    bool avoidLegCrossing = false;
    bool alwaysStepWithFarthest = false;

    // Muscle tuning (natural frequency & damping ratio)
    float legStiffness = 12.0f;
    float legDamping = 1.0f;
    float ankleStiffness = 12.0f;
    float ankleDamping = 1.0f;
    bool taperKneeStrength = true;

    // Posture, lean, and turn controls
    float hipPitchOffset = 0.0f;
    float hipRollOffset = 0.0f;
    float hipYawOffset = 0.0f;
    float crouchAmount = 0.0f;
    bool staggerMode = false;
    bool plantStanceLeg = false;
    bool useCustomTurnDir = false;
    Vec3 customTurnDir{0.0f, 1.0f, 0.0f};
    bool useVelocityTurn = true;
    float maxTurnAngleRad = 0.6f;

    // Failure detection thresholds
    int maxSteps = 100;
    float maxBalanceTime = 50.0f;
    float failMinPelvisHeight = 0.5f;
    float failMaxLeanDot = 0.32f;     // cos(~71 deg)
    float failAirborneTime = 0.75f;
    bool autoTriggerCatchFallOnFail = false;
};

struct BodyBalanceParams
{
    bool start = true;
    bool autoActivateBalancer = true;
    bool autoCatchFallOnFail = true;

    float bodyStiffness = 10.0f;
    float bodyDamping = 1.0f;
    float armStiffness = 9.0f;
    float armDamping = 0.7f;
    float spineStiffness = 10.0f;
    float spineDamping = 1.0f;
    float headStiffness = 11.0f;

    float armSwingGain = 1.0f;        // Global multiplier over shoulder/elbow/arms-out gains
    float shoulderGain = 1.0f;        // Shoulder lean1 opposite-leg swing gain
    float elbowGain = 0.9f;           // Elbow opposite-leg swing gain
    float spineVelocityLean = 0.25f;  // Legacy field preserved for API compatibility
    float spineTwistGain = 0.35f;

    bool armsOutOnPush = true;
    float armsOutOnPushMultiplier = 1.0f;
    float armsOutOnPushTimeout = 1.1f;
    float returningToBalanceArmsOut = 0.0f;
    float armsOutStraightenElbows = 0.0f;
    float armsOutMinLean2 = -9.9f;

    float somersaultAngle = 1.0f;
    float somersaultAngleThreshold = 0.25f;
    float sideSomersaultAngle = 1.0f;
    float sideSomersaultAngleThreshold = 0.25f;
    float somersaultAngVel = 4.0f;
    float somersaultAngVelThreshold = 1.2f;
    float twistAngVel = 1.0f;
    float twistAngVelThreshold = 3.0f;
    float sideSomersaultAngVel = 4.0f;
    float sideSomersaultAngVelThreshold = 1.2f;

    float elbowAngleOnContact = 1.9f;
    float bendElbowsTime = 0.3f;
    float bendElbowsGait = 0.7f;
    float hipL2ArmL2 = 0.3f;
    float shoulderL2 = 0.5f;
    float shoulderL1 = 0.0f;
    float shoulderTwist = -0.35f;

    bool backwardsArms = false;
    bool backwardsAutoTurn = false;
    bool blendToZeroPose = false;
    bool useBodyTurn = false;

    bool useHeadLook = false;
    Vec3 headLookTarget{};
    bool hasExplicitLookTarget = false;
    float headLookAtVelProb = -1.0f;
};

struct CatchFallParams
{
    bool start = true;
    float torsoStiffness = 9.0f;
    float legStiffness = 6.0f;
    float armStiffness = 15.0f;
    float armDamping = 1.0f;
    float forwardMaxArmDistance = 0.62f; // Optional reach cap (ignored when reachLengthMultiplier > 0 uses rig arm length)
    float forwardMaxArmOffset = 0.35f;   // Forward shoulder probe shift along bodyUp
    float backwardsMinArmOffset = -0.25f;// Backward shoulder probe shift along bodyUp
    float probeLookaheadTime = 1.0f;     // Ballistic fall-direction prediction horizon (s)
    float headTuckAmount = 0.45f;        // Fallback chin-tuck scale when head look disabled
    float zAxisSpinReduction = 0.0f;     // Vertical-axis spin damping juice [0..1]
    float extraSit = 1.0f;               // Extra torso/hip flexion during backward catch [0..1]
    float armReduceSpeed = 2.5f;         // Arm compliance ramp rate after contact (1/s)
    float stoppedStrengthDecay = 5.0f;   // Whole-body relaxation rate once stopped (1/s)
    float reachLengthMultiplier = 1.0f;
    bool useHeadLook = true;
    bool handsAndKnees = false;
    bool alignWristsToFloor = true;
    JointMask excludeMask = 0;           // Optional joint/limb mask excluded (e.g., wound-reaching arm)
};

struct BallisticReactionParams
{
    bool start = true;
    BodyPartId hitPart = BodyPartId::Spine2;
    Vec3 hitPointLocal{};             // Hit offset in hitPart local frame (when localHitPointInfo=true)
    Vec3 hitPointWorld{};             // Hit position in world space (when localHitPointInfo=false)
    bool localHitPointInfo = true;
    Vec3 hitNormalWorld{0.0f, -1.0f, 0.0f};
    Vec3 bulletVelWorld{};
    Vec3 hitImpulseWorld{};           // Applied shock impulse (optional if physics already applied)
    bool applyImpulseToPhysics = false;

    float bodyStiffness = 11.0f;
    float armStiffness = 10.0f;
    float spineDamping = 1.0f;
    float neckStiffness = 14.0f;
    float neckDamping = 1.0f;

    float initialWeaknessDuration = 0.4f;  // Ramp duration (looseness recovery window)
    float initialWeaknessZeroDuration = 0.0f;
    float initialWeaknessScale = 0.42f;    // Strength multiplier at t=0 (set 1.0 for pure muscleStiffness looseness)
    float recoveryTime = 1.2f;
    float loosenessAmount = 1.0f;
    float kMultOnLoose = 0.0f;
    float kMult4Legs = 0.3f;
    float minLegsLooseness = 0.1f;
    float minArmsLooseness = 0.1f;
    bool stableHandsAndNeck = false;

    float exagDuration = 0.0f;
    float exagMag = 1.0f;
    float exagTwistMag = 0.5f;
    float exagSmooth2Zero = 0.0f;
    float exagZeroTime = 0.0f;
    float cpainSmooth2Time = 0.2f;
    float cpainDuration = 0.0f;
    float cpainMag = 1.0f;
    float cpainTwistMag = 0.5f;
    float cpainSmooth2Zero = 1.5f;

    float shockSpinTorque = 35.0f;
    bool addShockSpin = false;
    float shockSpinMin = 100.0f;
    float shockSpinMax = 200.0f;
    float shockSpinDecayMult = 3.0f;
    float shockSpinScalePerComponent = 0.5f;
    float shockSpinMaxTwistVel = 5.0f;
    float shockSpinLiftForceMult = 0.0f;

    bool reachForWound = true;
    bool autoSelectReachArms = false; // If true, selects reach arm(s) from lateral hit side automatically
    bool reachWithLeftArm = false;
    bool reachWithRightArm = true;
    float reachStiffness = 12.0f;
    float timeBeforeReachForWound = 0.2f;
    float grabHoldTime = 3.0f;
    float alwaysReachTime = 0.6f;

    bool lookAtWound = true;
    Vec3 headLookPosWorld{};
    bool hasHeadLookPos = false;
    bool enableBraceArms = true;
    bool triggerStagger = true;
    bool autoCatchFallOnFail = true;
    float spineFlailGain = 0.5f;
};

struct BraceForImpactParams
{
    bool start = true;
    Vec3 threatPosWorld{};
    Vec3 threatVelWorld{};
    Vec3 threatHalfExtents{0.26f, 0.26f, 0.26f};
    bool hasThreatBounds = false;
    Vec3 lookPosWorld{};
    bool hasExplicitLookPos = false;

    float braceDistance = 0.65f;
    float targetPredictionTime = 0.45f;
    float reachAbsorptionTime = 0.15f;
    float minBraceTime = 0.3f;
    float timeToBackwardsBrace = 1.0f;
    float handsDelayMin = 0.1f;
    float handsDelayMax = 0.3f;

    float bodyStiffness = 12.0f;
    float armStiffness = 12.0f;
    float legStiffness = 12.0f;
    float turnAwayBlend = 0.45f;

    bool useBodyBalanceArmsWhenIdle = false;
    bool useNewBracePrediction = true;
    bool moveAway = false;
    float moveAwayAmount = 0.1f;
    float moveAwayLean = 0.05f;
    float moveSideways = 0.3f;
    bool lookAtThreat = true;
    bool autoCatchFallOnFail = true;
};

struct StaggerFallParams
{
    bool start = true;
    float bodyStiffness = 8.5f;
    float armStiffness = 9.0f;
    float armDamping = 1.0f;
    float spineDamping = 1.0f;
    float legStiffness = 9.5f;
    float spineStiffnessEnd = 4.0f;
    float armStiffnessEnd = 4.0f;
    float lowerBodyStiffnessEnd = 5.0f;
    float timeStartEnd = 0.5f;
    float rampTimeToEndValues = 2.0f;
    float perStepReduction = 0.5f;
    int stepsTillStartEnd = 2;

    float stepTimeBias = 0.32f;       // Delayed capture-point timing creates stumbling steps
    float leanForwardBias = 0.25f;
    float leanInDirRate = 1.5f;
    float leanInDirMaxF = 0.2f;
    float leanInDirMaxB = 0.2f;
    float leanHipsMaxF = 0.15f;
    float leanHipsMaxB = 0.15f;
    float hipBendMult = 1.0f;
    float spineBendMult = 0.2f;
    float lean2MultF = 0.5f;
    float lean2MultB = 0.5f;
    float staggerStepProb = 0.2f;
    float pushOffDist = 0.2f;
    float maxPushoffVel = 20.4f;
    int maxStaggerSteps = 6;
    bool upperBodyReaction = true;
    bool alwaysBendForwards = false;
    bool triggerCatchFallOnFail = true;
};

struct HighFallParams
{
    bool start = true;
    float bodyStiffness = 9.5f;
    float armWindmillSpeed = 6.5f;
    float legPedalSpeed = 5.5f;
    float orientToVelocityGain = 1.0f;
    float prepareLandingHeight = 2.0f; // Switch to landing tuck / CatchFall below this height
    bool autoTriggerCatchFall = true;
};

struct ArmWindmillParams
{
    bool start = true;
    bool useLeftArm = true;
    bool useRightArm = true;
    float leftRadius = 0.34f;
    float rightRadius = 0.34f;
    float angularSpeed = 6.0f;        // rad/s
    float armStiffness = 11.0f;
    float armDamping = 0.9f;
    bool adaptiveDirection = true;    // Automatically spins arms to counter torso pitch velocity
};

struct HeadLookParams
{
    bool start = true;
    Vec3 targetWorld{};
    Vec3 targetVelWorld{};
    float stiffness = 11.0f;
    float damping = 1.0f;
    float spineContribution = 0.25f;
    bool alwaysLook = true;
    bool eyesHorizontal = true;
    bool alwaysEyesHorizontal = false;
    bool twistSpine = false;
    bool keepHeadAwayFromGround = false;
    Vec3 groundNormal{0.0f, 0.0f, 1.0f};
};

struct SpineTwistParams
{
    bool start = true;
    Vec3 targetWorld{};
    Vec3 targetVelWorld{};
    float stiffness = 10.5f;
    float damping = 1.0f;
    float maxTotalYawRad = 1.15f;
    float offsetRad = 0.0f;
    bool includeNeck = true;
    bool twistClavicles = false;
    bool alwaysTwist = false;
};

struct PointArmParams
{
    bool start = true;
    bool useLeftArm = false;
    bool useRightArm = true;
    Vec3 targetWorld{};
    float armStiffness = 12.0f;
    float armDamping = 1.0f;
    float clavicleBlend = 0.55f;
    float elbowTwist = 0.0f;
    bool pointHandAtTarget = true;
};

struct ActivePoseParams
{
    bool start = true;
    JointMask mask = kMaskAll;
    float stiffness = 11.0f;
    float damping = 1.0f;
    float gravityCompensation = 1.0f;
    bool useVelocityFeedforward = true;
};

struct StayUprightParams
{
    bool start = true;
    float torqueStrength = 120.0f;     // N*m per rad of pelvis tilt
    float torqueDamping = 25.0f;       // N*m per rad/s
    float maxTorque = 180.0f;
    bool applyToSpineAlso = false;
};

struct RelaxAllParams
{
    bool start = true;
    float residualDamping = 0.25f;
};

// -----------------------------------------------------------------------------
// Main Character Facade
// -----------------------------------------------------------------------------

class ProceduralCharacter
{
public:
    explicit ProceduralCharacter(const RigDefinition& rig = HumanoidRigPreset::CreateStandardAdult());
    ~ProceduralCharacter();

    ProceduralCharacter(const ProceduralCharacter&) = delete;
    ProceduralCharacter& operator=(const ProceduralCharacter&) = delete;

    // Configuration
    const RigDefinition& GetRig() const { return rig_; }
    void SetUpAxis(const Vec3& upAxis);
    Vec3 GetUpAxis() const { return metrics_.upAxis; }

    void SetPostureConfig(const PostureConfig& cfg) { postureConfig_ = cfg; }
    const PostureConfig& GetPostureConfig() const { return postureConfig_; }

    void SetSoftLimitsEnabled(bool enabled);
    void SetJointInjury(JointId joint, float injury01);
    void ClearAllInjuries();

    void SetAnimationPose(const AnimationPoseBuffer& pose) { animPose_ = pose; }
    void SetEventCallback(BehaviorEventCallback callback) { eventCallback_ = std::move(callback); }

    // Behavior activation & stop
    void Configure(const DynamicBalancerParams& params);
    void Configure(const BodyBalanceParams& params);
    void Configure(const CatchFallParams& params);
    void Configure(const BallisticReactionParams& params);
    void Configure(const BraceForImpactParams& params);
    // Live per-tick threat position/velocity update for an already-active BraceForImpact behavior
    // without resetting internal brace/hand-delay timers (mirrors tracking a moving rigid body).
    void UpdateBraceThreat(
        const Vec3& threatPosWorld,
        const Vec3& threatVelWorld,
        const Vec3& threatHalfExtents = {0.26f, 0.26f, 0.26f},
        bool hasThreatBounds = true);
    void Configure(const StaggerFallParams& params);
    void Configure(const HighFallParams& params);
    void Configure(const ArmWindmillParams& params);
    void Configure(const HeadLookParams& params);
    void Configure(const SpineTwistParams& params);
    void Configure(const PointArmParams& params);
    void Configure(const ActivePoseParams& params);
    void Configure(const StayUprightParams& params);
    void Configure(const RelaxAllParams& params);

    void StopBehavior(BehaviorId id);
    void StopAllBehaviors();
    bool IsBehaviorActive(BehaviorId id) const;

    // Main simulation tick (call once per physics substep, typically dt = 1/60s).
    void Step(IPhysicsAdapter& physics, float dt);

    // Read-only state & diagnostics
    const WholeBodyMetrics& GetMetrics() const { return metrics_; }
    const DiagnosticSnapshot& GetDiagnostics() const { return diagnostics_; }
    const EffectorController& GetEffectors() const { return effectors_; }
    const BodyPartState& GetPartState(BodyPartId id) const { return parts_[static_cast<int>(id)]; }
    const JointState& GetJointState(JointId id) const { return joints_[static_cast<int>(id)]; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    RigDefinition rig_;
    EffectorController effectors_;
    std::array<SoftLimit1Dof, 4> softLimits_{};
    ZmpPostureController postureController_;
    PostureConfig postureConfig_{};
    LimbArbitrator arbitrator_;

    std::array<BodyPartState, kBodyPartCount> parts_{};
    std::array<JointState, kJointCount> joints_{};
    WholeBodyMetrics metrics_{};
    AnimationPoseBuffer animPose_{};
    DiagnosticSnapshot diagnostics_{};
    BehaviorEventCallback eventCallback_;

    float simTime_ = 0.0f;
    int tickCount_ = 0;

    void RefreshFromPhysics(IPhysicsAdapter& physics);
    void ComputeWholeBodyMetrics(IPhysicsAdapter& physics);
    void EmitEvent(const BehaviorEvent& ev);

    // Modular behavior step helpers (implemented across BehaviorTasks.cpp & DefensiveBehaviors.cpp)
    void StepHeadLook(float dt, bool internalCall, const HeadLookParams& params, TaskPriority prio, int subPrio);
    void StepSpineTwist(float dt, bool internalCall, const SpineTwistParams& params, TaskPriority prio, int subPrio);
    void StepBodyBalance(IPhysicsAdapter& physics, float dt);
    void StepBraceForImpact(IPhysicsAdapter& physics, float dt);
    void StepCatchFall(IPhysicsAdapter& physics, float dt);
    void StepBallisticReaction(IPhysicsAdapter& physics, float dt);
    void StepStaggerFall(IPhysicsAdapter& physics, float dt);
};

} // namespace ppa
