#pragma once

#include "ppa/BehaviorTasks.h"
#include "DynamicBalancerInternal.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace ppa
{

namespace detail
{

enum class ClavicleMatchMode : int
{
    None = 0,
    Proportional = 1,
    UsingTwist = 2
};

enum class ThreatZone : int
{
    ToLeft = 0,
    ToRight = 1,
    ToFront = 2,
    ToRear = 3
};

struct CatchFallArmState
{
    bool isLeft = true;
    float armStrength = 1.0f;
    float onBackRandomL1 = -0.2f;
    float onBackRandomL2 = 0.25f;
    float maxElbowAngleRandom = 1.0f;
    float timeToImpact = 1.0f;
    bool liftArm = false;
    float liftArmTime = 0.0f;
    Vec3 floorVel{};
};

struct WoundReachState
{
    bool isLeft = true;
    float direction = 1.0f;
    int woundPart = -1;
    Vec3 offset{};
    Vec3 normal{};
    float dist2Target = 1.0f;
};

// Shared exact 2D convex hull test for predicted moving-obstacle impact zone
inline float EvaluateConvexHull2DSignedDist(
    const Vec3* points,
    int count,
    const Vec3& testPoint,
    const Vec3& upAxis)
{
    if (count < 3)
        return 1.0f;

    // Build orthonormal tangent frame on the ground plane
    Vec3 ref = (std::fabs(upAxis.x) < 0.9f) ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
    Vec3 ax = (ref - upAxis * ref.Dot(upAxis)).Normalized({1.0f, 0.0f, 0.0f});
    Vec3 ay = upAxis.Cross(ax).Normalized({0.0f, 1.0f, 0.0f});

    struct P2 { float x, y; };
    std::array<P2, 16> pts{};
    const int n = std::min(count, 16);
    for (int i = 0; i < n; ++i)
    {
        pts[i] = { points[i].Dot(ax), points[i].Dot(ay) };
    }

    // Andrew's monotone chain convex hull (CCW)
    std::sort(pts.begin(), pts.begin() + n, [](const P2& a, const P2& b) {
        return (a.x < b.x) || (a.x == b.x && a.y < b.y);
    });
    auto cross2 = [](const P2& o, const P2& a, const P2& b) {
        return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
    };
    std::array<P2, 32> hull{};
    int k = 0;
    for (int i = 0; i < n; ++i)
    {
        while (k >= 2 && cross2(hull[k - 2], hull[k - 1], pts[i]) <= 0.0f) --k;
        hull[k++] = pts[i];
    }
    const int lowerCount = k + 1;
    for (int i = n - 2; i >= 0; --i)
    {
        while (k >= lowerCount && cross2(hull[k - 2], hull[k - 1], pts[i]) <= 0.0f) --k;
        hull[k++] = pts[i];
    }
    if (k > 1) --k;
    if (k < 3)
        return 1.0f;

    const P2 q{ testPoint.Dot(ax), testPoint.Dot(ay) };
    // Signed distance to CCW polygon: negative inside, positive outside
    float maxEdgeSigned = -1.0e9f;
    float minSqDist = 1.0e9f;
    for (int i = 0; i < k; ++i)
    {
        const P2& a = hull[i];
        const P2& b = hull[(i + 1) % k];
        const float ex = b.x - a.x;
        const float ey = b.y - a.y;
        const float len = std::sqrt(ex * ex + ey * ey);
        if (len < 1.0e-6f)
            continue;
        // Outward normal for CCW edge (a -> b) is (ey, -ex) / len
        const float signedD = ((q.x - a.x) * ey - (q.y - a.y) * ex) / len;
        maxEdgeSigned = std::max(maxEdgeSigned, signedD);

        const float t = Clamp(((q.x - a.x) * ex + (q.y - a.y) * ey) / (len * len), 0.0f, 1.0f);
        const float px = a.x + ex * t;
        const float py = a.y + ey * t;
        const float d2 = (q.x - px) * (q.x - px) + (q.y - py) * (q.y - py);
        minSqDist = std::min(minSqDist, d2);
    }
    const float dist = std::sqrt(std::max(0.0f, minSqDist));
    return (maxEdgeSigned <= 0.0f) ? -dist : dist;
}

inline Mat34 AdaptTorsoToCanonical(const Mat34& tm, bool torsoCanonical)
{
    if (torsoCanonical)
        return tm;
    // Z-up torso (right=+X, fwd=+Y, up=+Z) -> canonical (right=up, fwd=left, up=back)
    return Mat34::FromBasisPos(tm.up, -tm.right, -tm.forward, tm.pos);
}

inline Vec3 GetPartUpCanonical(const Mat34& tm, bool canonical)
{
    return canonical ? tm.right : tm.up;
}

inline Vec3 GetPartLeftCanonical(const Mat34& tm, bool canonical)
{
    return canonical ? tm.forward : -tm.right;
}

inline Vec3 GetPartBackCanonical(const Mat34& tm, bool canonical)
{
    return canonical ? tm.up : -tm.forward;
}

inline Vec3 GetHeadSideCanonical(const Mat34& tm, bool canonical)
{
    return canonical ? tm.right : tm.right;
}

inline Vec3 GetHeadUpCanonical(const Mat34& tm, bool canonical)
{
    return canonical ? tm.forward : tm.up;
}

inline Vec3 GetHeadBackCanonical(const Mat34& tm, bool canonical)
{
    return canonical ? tm.up : -tm.forward;
}

inline Vec3 GetFootUpCanonical(const Mat34& tm, bool legCanonical)
{
    return legCanonical ? tm.forward : tm.up;
}

inline Vec3 GetFootBackCanonical(const Mat34& tm, bool legCanonical)
{
    return legCanonical ? tm.up : -tm.forward;
}

inline bool HasExternalContactMask(
    const std::array<BodyPartState, kBodyPartCount>& parts,
    uint32_t partBitMask)
{
    for (int i = 0; i < kBodyPartCount; ++i)
    {
        if ((partBitMask & (1u << static_cast<uint32_t>(i))) != 0 && parts[i].HasExternalContact())
            return true;
    }
    return false;
}

constexpr uint32_t PartBit(BodyPartId id) { return 1u << static_cast<uint32_t>(id); }

constexpr uint32_t kPartMaskUpperBody =
    PartBit(BodyPartId::Spine0) | PartBit(BodyPartId::Spine1) |
    PartBit(BodyPartId::Spine2) | PartBit(BodyPartId::Spine3) |
    PartBit(BodyPartId::LeftClavicle) | PartBit(BodyPartId::LeftUpperArm) |
    PartBit(BodyPartId::LeftForearm) | PartBit(BodyPartId::LeftHand) |
    PartBit(BodyPartId::RightClavicle) | PartBit(BodyPartId::RightUpperArm) |
    PartBit(BodyPartId::RightForearm) | PartBit(BodyPartId::RightHand) |
    PartBit(BodyPartId::Neck) | PartBit(BodyPartId::Head);

constexpr uint32_t kPartMaskLeftArm =
    PartBit(BodyPartId::LeftClavicle) | PartBit(BodyPartId::LeftUpperArm) |
    PartBit(BodyPartId::LeftForearm) | PartBit(BodyPartId::LeftHand);

constexpr uint32_t kPartMaskRightArm =
    PartBit(BodyPartId::RightClavicle) | PartBit(BodyPartId::RightUpperArm) |
    PartBit(BodyPartId::RightForearm) | PartBit(BodyPartId::RightHand);

constexpr uint32_t kPartMaskNonFootShin =
    PartBit(BodyPartId::Pelvis) | PartBit(BodyPartId::LeftThigh) | PartBit(BodyPartId::RightThigh) |
    kPartMaskUpperBody;

// Exact arm IK + clavicle + wrist solver matching the reference limb pipeline
struct ExactArmIkOptions
{
    bool isLeft = true;
    Vec3 targetWorld{};
    float twist = 0.0f;
    float dragReduction = 0.0f;
    bool useTargetVel = false;
    Vec3 targetVel{};
    bool advancedIk = false;
    float straightness = 0.4f;
    float maxSpeed = 200.0f;
    float maxReachDistance = -1.0f;
    bool clampElbowMax = false;
    float maxElbowAngle = 3.0f;
    ClavicleMatchMode clavicleMode = ClavicleMatchMode::UsingTwist;
    bool solveWrist = false;
    Vec3 wristTarget{};
    Vec3 wristNormal{};
    bool wristUseActualAngles = false;
    float wristTwistLimit = 2.4f;
    float muscleStrengthOverride = -1.0f;
    float muscleDampingOverride = -1.0f;
};

void ApplyExactArmIk(
    const ExactArmIkOptions& opt,
    const RigDefinition& rig,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const EffectorController& effectors,
    const Mat34& elbowRestMat,
    LimbRequest& req);

// Exact anti-spin around world vertical axis (pelvis + spine0..3 counter-torque)
void ApplyAntiSpinAroundVerticalAxis(
    float zAxisSpinReduction,
    const WholeBodyMetrics& metrics,
    IPhysicsAdapter& physics);

// Exact threat brace decision, hand selection, and two-arm brace placement
void DecideToBrace(
    float dt,
    const Vec3& target,
    const Vec3& targetVel,
    const Vec3& chestPos,
    const Vec3& comPos,
    const Vec3& comVel,
    const Vec3& bodyBack,
    const Vec3& upAxis,
    float braceDistance,
    float targetPredictionTime,
    float minBraceTime,
    float timeToBackwardsBrace,
    float& distanceToTarget,
    float& braceTime,
    float& backwardsBraceTimer,
    bool& shouldBrace,
    bool& doBrace,
    const bool* overrideBraceDecision,
    bool allowTimedBrace);

void DecideBraceHands(
    float dt,
    const Vec3& target,
    bool doBrace,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const Vec3& upAxis,
    bool torsoCanonical,
    bool& braceLeft,
    bool& braceRight,
    float& braceTime,
    float& handsDelay,
    float handsDelayMin,
    float handsDelayMax,
    bool& delayLeftHand,
    float& leftHandSeparation,
    float& rightHandSeparation,
    FastRng& rng);

void SolveArmsBrace(
    const Vec3& target,
    const Vec3& targetVel,
    float reachAbsorptionTime,
    float braceDistance,
    float armStiffness,
    bool braceLeft,
    bool braceRight,
    float leftHandSeparation,
    float rightHandSeparation,
    const RigDefinition& rig,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const EffectorController& effectors,
    const WholeBodyMetrics& metrics,
    const Mat34& leftElbowRestMat,
    const Mat34& rightElbowRestMat,
    bool torsoCanonical,
    LimbRequest& req,
    Vec3& outLeftHandPos,
    Vec3& outRightHandPos);

} // namespace detail

// =============================================================================
// ProceduralCharacter::Impl — Complete 1:1 runtime state for all behaviors
// =============================================================================
struct ProceduralCharacter::Impl
{
    // Initial bind-pose cache (captured once on first Step)
    bool initialPoseCaptured = false;
    bool torsoCanonicalAxes = true;
    bool legCanonicalAxes = true;
    std::array<Mat34, kBodyPartCount> initialPartTransforms{};
    Mat34 initialComCanon = Mat34::Identity(); // right=bodyRight, forward=bodyUp, up=bodyBack
    Mat34 leftKneeRestMat = Mat34::Identity();
    Mat34 rightKneeRestMat = Mat34::Identity();
    Mat34 leftElbowRestMat = Mat34::Identity();
    Mat34 rightElbowRestMat = Mat34::Identity();
    Mat34 canonicalComFrame = Mat34::Identity();

    detail::FastRng rng{};

    // Foot slip twist compensation state
    float fscLeftTwist = 0.0f;
    float fscRightTwist = 0.0f;
    bool footLOrientInit = false;
    bool footROrientInit = false;
    bool prevLeftFootExt = false;
    bool prevRightFootExt = false;
    float footSlipMult = 1.0f;

    // Leg self-collision toggle tracking
    bool legSelfCollisionDisabled = false;

    // Behavior 1: DynamicBalancer
    detail::DynamicBalancerEngine balancer{};
    DynamicBalancerParams balancerParams{};
    bool balancerPendingActivate = false;

    // Behavior 2: BodyBalance
    bool bodyBalanceActive = false;
    BodyBalanceParams bodyBalance{};
    bool bbAnglesInitialized = false;
    float bbOldqSom = 0.0f;
    float bbOldqTilt = 0.0f;
    float bbOldqTwist = 0.0f;
    float bbArmsOutTimer = 1.1f;
    float bbBendElbowsTimer = 0.0f;
    float bbMaxLean2OnPush = 0.4f;
    detail::StepFootChoice bbLastFootState = detail::StepFootChoice::NotStepping;
    int bbTurnStepCount = 4;
    bool bbTurnLeft = true;
    float bbLookAtTimer = 0.0f;
    float bbLookAtRandom = 0.5f;
    bool bbLookInVelDir = false;
    float bbTurnTimer = 0.0f;
    float bbRandomTurn = 0.5f;
    float bbBendTimer = 0.0f;
    bool bbFalling = false;

    // Behavior 3: CatchFall
    bool catchFallActive = false;
    CatchFallParams catchFall{};
    float catchFallTimer = 0.0f;
    float cfBodyStrength = 1.0f;
    float cfArmLength = 0.6f;
    float cfReachLength = 0.6f;
    float cfProbeLength = 0.7f;
    float cfKneeBendL = 0.15f;
    float cfKneeBendR = 0.15f;
    float cfRandomSpineL2 = 0.0f;
    float cfFloorTime = -0.1f;
    float cfRestart = 2.0f;
    float cfOnFloorTimer = 0.0f;
    float cfUpwardsness = 0.0f;
    float cfForwardsAmount = 0.0f;
    float cfFallVelocityMag = 0.0f;
    Vec3 cfFallDirection{};
    bool cfHeadAvoidActive = false;
    bool cfOnGround = false;
    detail::CatchFallArmState cfLeftArm{};
    detail::CatchFallArmState cfRightArm{};

    // Behavior 4: BallisticReaction (Shot + ReachForWound)
    bool ballisticActive = false;
    BallisticReactionParams ballistic{};
    float shotTime = 0.0f;
    float shotHitTime = 0.0f;
    float shotHitTimeLeft = 10.0f;
    float shotHitTimeRight = 10.0f;
    float shotControlStiffnessTime = 0.0f;
    float shotControlStiffnessScale = 0.01f;
    float shotUpperBodyStiffness = 1.0f;
    float shotLowerBodyStiffness = 1.0f;
    float shotExagLean1 = 0.0f;
    float shotExagLean2 = 0.0f;
    float shotExagTwist = 0.0f;
    float shotHitPointRight = 0.0f;
    float shotVelForwards = 0.0f;
    Vec3 shotHitPointLocal{};
    Vec3 shotHitNormalLocal{0.0f, 0.0f, -1.0f};
    Vec3 shotHitPointWorld{};
    float shotTorqueSpin = 0.0f;
    float shotTorqueSpinTime = -1.0f;
    bool shotFalling = false;
    bool shotJustWhenFallenEntered = false;
    bool shotImpulseApplied = false;
    bool shotHeadLookAtWound = false;
    bool shotReachLeftEnabled = false;
    bool shotReachRightEnabled = false;
    bool shotNewReachL = false;
    bool shotNewReachR = false;
    int shotWoundLPart = -1;
    int shotWoundRPart = -1;
    Vec3 shotWoundLOffset{};
    Vec3 shotWoundROffset{};
    Vec3 shotWoundLNormal{};
    Vec3 shotWoundRNormal{};
    detail::WoundReachState shotReachLeft{};
    detail::WoundReachState shotReachRight{};

    // Behavior 5: BraceForImpact
    bool braceActive = false;
    BraceForImpactParams brace{};
    float braceTimer = 0.0f;
    float braceDistanceToTarget = 100.0f;
    float braceTime = -100.0f;
    float braceBackwardsTimer = 0.0f;
    float braceSpineLean1 = 0.0f;
    float braceSpineLean2 = 0.0f;
    float braceKneeBend = 0.0f;
    float braceKneeBendTarget = 0.06f;
    float braceSpineShape = 0.0f;
    float braceSpineBendMult = 0.35f;
    float braceHandsDelay = 0.0f;
    float braceLeftHandSep = 0.28f;
    float braceRightHandSep = 0.28f;
    float braceToggleHeadLookTimer = 0.0f;
    float braceLegStiffOld = 12.0f;
    bool braceDelayLeftHand = false;
    bool braceDoBrace = false;
    bool braceShouldBrace = false;
    bool braceLeft = false;
    bool braceRight = false;
    bool braceLookAtHands = false;
    bool braceBalanceFailHandled = false;
    detail::ThreatZone braceZone = detail::ThreatZone::ToFront;
    Vec3 braceMoveAwayDir{};
    Vec3 braceTarget{};
    Vec3 braceTargetVel{};
    Vec3 braceLeftHandPos{};
    Vec3 braceRightHandPos{};
    Vec3 braceCorners[4]{};

    // Behavior 6: StaggerFall
    bool staggerActive = false;
    StaggerFallParams stagger{};
    float staggerTimer = 0.0f;
    int staggerNumSteps = 0;
    detail::StepFootChoice staggerLastFootState = detail::StepFootChoice::NotStepping;
    float staggerLeftToeTimer = -1.0f;
    float staggerRightToeTimer = -1.0f;
    bool staggerFallHandled = false;

    // Behavior 7: HighFall
    bool highFallActive = false;
    HighFallParams highFall{};
    float highFallTimer = 0.0f;

    // Behavior 8: ArmWindmill
    bool windmillActive = false;
    ArmWindmillParams windmill{};
    float windmillPhase = 0.0f;

    // Behavior 9: HeadLook (explicit user task + persistent hysteresis/headOffset state)
    bool headLookActive = false;
    HeadLookParams headLook{};
    float hlHeadOffset = 0.28f;
    float hlTwistHysteresis = 0.0f;
    bool hlCanLook = false;
    bool hlOffsetCaptured = false;

    // Behavior 10: SpineTwist (explicit user task + live doingTwist/twist query for CatchFall/Brace)
    bool spineTwistActive = false;
    SpineTwistParams spineTwist{};
    bool stDoingTwist = false;
    float stLastTwist = 0.0f;

    // Behavior 11: PointArm
    bool pointArmActive = false;
    PointArmParams pointArm{};

    // Behavior 12: ActivePose
    bool activePoseActive = false;
    ActivePoseParams activePose{};

    // Behavior 13: StayUpright
    bool stayUprightActive = false;
    StayUprightParams stayUpright{};

    // Behavior 14: RelaxAll
    bool relaxAllActive = false;
    RelaxAllParams relaxAll{};
};

} // namespace ppa
