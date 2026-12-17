#include "BehaviorInternal.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace ppa
{

namespace
{

Mat34 OrthonormalizeMat34(const Mat34& in)
{
    Mat34 out = in;
    out.up = out.up.Normalized({0.0f, 0.0f, 1.0f});
    out.right = out.forward.Cross(out.up).Normalized({1.0f, 0.0f, 0.0f});
    out.forward = out.up.Cross(out.right).Normalized({0.0f, 1.0f, 0.0f});
    return out;
}

// Synthesize orthonormal joint limit frames when an adapter does not provide explicit ones
// (e.g., StandaloneTestSolver). Real-physics adapters supply exact frames directly.
void SynthesizeFallbackJointFrames(
    const RigDefinition& rig,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    std::array<JointState, kJointCount>& joints)
{
    for (int j = 0; j < kJointCount; ++j)
    {
        if (joints[j].hasJointFrames)
            continue;

        const JointSpec& spec = rig.joints[j];
        const Mat34& parentTm = parts[spec.parentPartIndex].worldTransform;
        const Mat34& childTm = parts[spec.childPartIndex].worldTransform;
        const Vec3 anchor = joints[j].worldAnchor;

        if (spec.dofType == JointDofType::OneDof)
        {
            const Vec3 hLocal = spec.hingeAxisLocal.Normalized({1.0f, 0.0f, 0.0f});
            Vec3 refLocal = (std::fabs(hLocal.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
            Vec3 rLocal = (refLocal - hLocal * refLocal.Dot(hLocal)).Normalized({0.0f, 1.0f, 0.0f});
            Vec3 fLocal = hLocal.Cross(rLocal).Normalized({0.0f, 0.0f, 1.0f});

            joints[j].jointFrameParent = Mat34::FromBasisPos(
                parentTm.TransformVector(rLocal),
                parentTm.TransformVector(fLocal),
                parentTm.TransformVector(hLocal),
                anchor);
            joints[j].jointFrameChild = Mat34::FromBasisPos(
                childTm.TransformVector(rLocal),
                childTm.TransformVector(fLocal),
                childTm.TransformVector(hLocal),
                anchor);
            joints[j].hasJointFrames = true;
            continue;
        }

        const Vec3 restBone =
            rig.parts[spec.childPartIndex].restOffsetFromPelvis - spec.restAnchorFromPelvis;
        Vec3 boneLocal = restBone.Normalized({0.0f, 0.0f, -1.0f});

        if (j == static_cast<int>(JointId::LeftHip) || j == static_cast<int>(JointId::RightHip))
            boneLocal = {0.0f, 0.0f, -1.0f};
        else if (j >= static_cast<int>(JointId::Spine0) && j <= static_cast<int>(JointId::Spine3))
            boneLocal = {0.0f, 0.0f, 1.0f};
        else if (j == static_cast<int>(JointId::LowerNeck) || j == static_cast<int>(JointId::UpperNeck))
            boneLocal = {0.0f, 0.0f, 1.0f};

        Vec3 fwdHint = {0.0f, 1.0f, 0.0f};
        if (std::fabs(boneLocal.Dot(fwdHint)) > 0.95f)
            fwdHint = {0.0f, 0.0f, 1.0f};

        const Vec3 rZero = (fwdHint - boneLocal * fwdHint.Dot(boneLocal)).Normalized({0.0f, 1.0f, 0.0f});
        const Vec3 fZero = boneLocal.Cross(rZero).Normalized({1.0f, 0.0f, 0.0f});
        const Mat34 zeroBasis = Mat34::FromBasisPos(rZero, fZero, boneLocal, Vec3::Zero());

        const Quat qMid = DriveTwistSwingToQuat({spec.MidTwist(), spec.MidLean1(), spec.MidLean2()});
        const Mat34 parentBasis = zeroBasis.Multiply(Mat34::FromQuatPos(qMid, Vec3::Zero()));

        joints[j].jointFrameParent = Mat34::FromBasisPos(
            parentTm.TransformVector(parentBasis.right),
            parentTm.TransformVector(parentBasis.forward),
            parentTm.TransformVector(parentBasis.up),
            anchor);
        joints[j].jointFrameChild = Mat34::FromBasisPos(
            childTm.TransformVector(zeroBasis.right),
            childTm.TransformVector(zeroBasis.forward),
            childTm.TransformVector(zeroBasis.up),
            anchor);
        joints[j].hasJointFrames = true;
    }
}

} // namespace

const char* BehaviorIdToString(BehaviorId id)
{
    switch (id)
    {
    case BehaviorId::DynamicBalancer:   return "DynamicBalancer";
    case BehaviorId::BodyBalance:       return "BodyBalance";
    case BehaviorId::CatchFall:         return "CatchFall";
    case BehaviorId::BallisticReaction: return "BallisticReaction";
    case BehaviorId::BraceForImpact:    return "BraceForImpact";
    case BehaviorId::StaggerFall:       return "StaggerFall";
    case BehaviorId::HighFall:          return "HighFall";
    case BehaviorId::ArmWindmill:       return "ArmWindmill";
    case BehaviorId::HeadLook:          return "HeadLook";
    case BehaviorId::SpineTwist:        return "SpineTwist";
    case BehaviorId::PointArm:          return "PointArm";
    case BehaviorId::ActivePose:        return "ActivePose";
    case BehaviorId::StayUpright:       return "StayUpright";
    case BehaviorId::RelaxAll:          return "RelaxAll";
    default:                            return "None";
    }
}

std::string DiagnosticSnapshot::CsvHeader()
{
    return "tick,time,com_x,com_y,com_z,vel_x,vel_y,vel_z,cp_x,cp_y,support_margin,"
           "pelvis_h,head_h,upright_dot,step_phase,fail_reason,steps,l_ground,r_ground,"
           "hip_roll_pid,ankle_lean_pid,grav_comp_torque,soft_limit_torque,clamped_joints,"
           "own_spine,own_larm,own_rarm,own_lleg,own_rleg";
}

std::string DiagnosticSnapshot::ToCsvRow() const
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(4)
        << tickIndex << ','
        << simulationTime << ','
        << comPos.x << ',' << comPos.y << ',' << comPos.z << ','
        << comVel.x << ',' << comVel.y << ',' << comVel.z << ','
        << capturePoint.x << ',' << capturePoint.y << ','
        << supportMargin << ','
        << pelvisHeight << ','
        << headHeight << ','
        << uprightDot << ','
        << static_cast<int>(stepPhase) << ','
        << static_cast<int>(failReason) << ','
        << totalStepsTaken << ','
        << (leftFootGrounded ? 1 : 0) << ','
        << (rightFootGrounded ? 1 : 0) << ','
        << hipRollPidOutput << ','
        << ankleLeanPidOutput << ','
        << gravityCompTorqueSum << ','
        << softLimitTorqueSum << ','
        << clampedJointCount << ','
        << limbOwnerBehavior[0] << ','
        << limbOwnerBehavior[1] << ','
        << limbOwnerBehavior[2] << ','
        << limbOwnerBehavior[3] << ','
        << limbOwnerBehavior[4];
    return oss.str();
}

// =============================================================================
// ProceduralCharacter Construction & Basic Setters
// =============================================================================

ProceduralCharacter::ProceduralCharacter(const RigDefinition& rig)
    : impl_(std::make_unique<Impl>()), rig_(rig)
{
    effectors_.Initialize(rig_);

    softLimits_[0].Configure(JointId::LeftKnee, rig_, 20.0f, 1.0f, 0.12f, true);
    softLimits_[1].Configure(JointId::RightKnee, rig_, 20.0f, 1.0f, 0.12f, true);
    softLimits_[2].Configure(JointId::LeftElbow, rig_, 18.0f, 1.0f, 0.12f, true);
    softLimits_[3].Configure(JointId::RightElbow, rig_, 18.0f, 1.0f, 0.12f, true);

    metrics_.upAxis = Vec3::UnitZ();
    metrics_.totalMass = rig_.totalMass;
}

ProceduralCharacter::~ProceduralCharacter() = default;

void ProceduralCharacter::SetUpAxis(const Vec3& upAxis)
{
    metrics_.upAxis = upAxis.Normalized(Vec3::UnitZ());
}

void ProceduralCharacter::SetSoftLimitsEnabled(bool enabled)
{
    for (SoftLimit1Dof& sl : softLimits_)
        sl.SetEnabled(enabled);
}

void ProceduralCharacter::SetJointInjury(JointId joint, float injury01)
{
    effectors_.Actuator(joint).injuryAmount = Clamp(injury01, 0.0f, 1.0f);
}

void ProceduralCharacter::ClearAllInjuries()
{
    for (int i = 0; i < kJointCount; ++i)
        effectors_.ActuatorByIndex(i).injuryAmount = 0.0f;
}

void ProceduralCharacter::EmitEvent(const BehaviorEvent& ev)
{
    if (eventCallback_)
        eventCallback_(ev);
}

// =============================================================================
// Behavior Configuration API
// =============================================================================

void ProceduralCharacter::Configure(const DynamicBalancerParams& params)
{
    impl_->balancerParams = params;
    if (params.start)
    {
        if (!impl_->balancer.active || impl_->balancer.failed)
        {
            impl_->balancer.Reset();
            impl_->balancer.active = true;
            impl_->balancerPendingActivate = true;
            impl_->relaxAllActive = false;
            impl_->footLOrientInit = false;
            impl_->footROrientInit = false;
            EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::DynamicBalancer), 0, 0.0f, {}});
        }
    }
    else
    {
        StopBehavior(BehaviorId::DynamicBalancer);
    }
}

void ProceduralCharacter::Configure(const BodyBalanceParams& params)
{
    const bool wasActive = impl_->bodyBalanceActive;
    impl_->bodyBalance = params;
    impl_->bodyBalanceActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        if (!wasActive)
        {
            impl_->bbAnglesInitialized = false;
            impl_->bbArmsOutTimer = params.armsOutOnPushTimeout;
            impl_->bbBendElbowsTimer = 0.0f;
            impl_->bbMaxLean2OnPush = impl_->rng.NextRanged(0.0f, 0.8f);
            impl_->bbLastFootState = detail::StepFootChoice::NotStepping;
            impl_->bbTurnStepCount = 4;
            impl_->bbTurnLeft = true;
            impl_->bbLookAtRandom = impl_->rng.NextRanged(0.0f, 1.0f);
            impl_->bbLookAtTimer = 0.0f;
            impl_->bbLookInVelDir = false;
            impl_->bbRandomTurn = impl_->rng.NextFloat01();
            impl_->bbTurnTimer = 0.0f;
            impl_->bbBendTimer = 0.0f;
            impl_->bbFalling = false;
        }
        if (params.autoActivateBalancer && (!impl_->balancer.active || impl_->balancer.failed))
        {
            DynamicBalancerParams bal = impl_->balancerParams;
            bal.start = true;
            bal.legStiffness = 12.0f;
            Configure(bal);
        }
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::BodyBalance), 0, 0.0f, {}});
    }
}

void ProceduralCharacter::Configure(const CatchFallParams& params)
{
    const bool wasActive = impl_->catchFallActive;
    impl_->catchFall = params;
    impl_->catchFallActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        if (!wasActive)
        {
            impl_->catchFallTimer = 0.0f;
            impl_->cfBodyStrength = 1.0f;
            impl_->cfFloorTime = -0.1f;
            impl_->cfRestart = 2.0f;
            impl_->cfOnFloorTimer = 0.0f;
            impl_->cfUpwardsness = 0.0f;
            impl_->cfForwardsAmount = 0.0f;
            impl_->cfFallVelocityMag = 0.0f;
            impl_->cfFallDirection = Vec3::Zero();
            impl_->cfHeadAvoidActive = false;
            impl_->cfOnGround = false;

            if (params.handsAndKnees)
            {
                impl_->cfKneeBendL = impl_->rng.NextRanged(0.1f, 0.7f);
                impl_->cfKneeBendR = impl_->rng.NextRanged(0.1f, 0.7f);
            }
            else
            {
                impl_->cfKneeBendL = impl_->rng.NextRanged(0.0f, 0.3f);
                impl_->cfKneeBendR = impl_->rng.NextRanged(0.0f, 0.3f);
            }
            impl_->cfRandomSpineL2 = impl_->rng.NextRanged(-0.1f, 0.1f);

            // Exact left arm physical length if pose captured, else standard 0.628m
            if (impl_->initialPoseCaptured)
            {
                const Vec3 sh = joints_[static_cast<int>(JointId::LeftShoulder)].worldAnchor;
                const Vec3 el = joints_[static_cast<int>(JointId::LeftElbow)].worldAnchor;
                const Vec3 wr = joints_[static_cast<int>(JointId::LeftWrist)].worldAnchor;
                const Vec3 hd = parts_[static_cast<int>(BodyPartId::LeftHand)].worldTransform.pos;
                impl_->cfArmLength = (el - sh).Length() + (el - wr).Length() + (hd - wr).Length();
            }
            else
            {
                impl_->cfArmLength = 0.628f;
            }
            const float mult = (params.reachLengthMultiplier > 1.0e-6f) ? params.reachLengthMultiplier : 1.0f;
            impl_->cfReachLength = impl_->cfArmLength * mult;
            impl_->cfProbeLength = impl_->cfReachLength + 0.1f;

            auto initArm = [&](detail::CatchFallArmState& st, bool left) {
                st = detail::CatchFallArmState{};
                st.isLeft = left;
                st.armStrength = 1.0f;
                st.onBackRandomL1 = impl_->rng.NextRanged(-0.4f, 0.0f);
                st.onBackRandomL2 = impl_->rng.NextRanged(0.0f, 0.5f);
                st.maxElbowAngleRandom = impl_->rng.NextRanged(0.7f, 1.3f);
            };
            initArm(impl_->cfLeftArm, true);
            initArm(impl_->cfRightArm, false);

            impl_->hlTwistHysteresis = 0.0f;
            impl_->stDoingTwist = true;
            impl_->stLastTwist = 0.0f;
        }
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::CatchFall), 0, 0.0f, {}});
    }
}

void ProceduralCharacter::Configure(const BallisticReactionParams& params)
{
    impl_->ballistic = params;
    impl_->ballisticActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        impl_->shotTime = 0.0f;
        impl_->shotHitTime = 0.0f;
        impl_->shotControlStiffnessTime = 0.0f;
        impl_->shotControlStiffnessScale = 0.01f;
        impl_->shotUpperBodyStiffness = 1.0f;
        impl_->shotLowerBodyStiffness = 1.0f;
        impl_->shotFalling = false;
        impl_->shotJustWhenFallenEntered = false;
        impl_->shotImpulseApplied = false;
        impl_->shotReachLeftEnabled = false;
        impl_->shotReachRightEnabled = false;
        impl_->shotNewReachL = false;
        impl_->shotNewReachR = false;
        impl_->shotWoundLPart = -1;
        impl_->shotWoundRPart = -1;
        impl_->shotHitTimeLeft = params.grabHoldTime + params.timeBeforeReachForWound + 0.1f;
        impl_->shotHitTimeRight = params.grabHoldTime + params.timeBeforeReachForWound + 0.1f;
        impl_->shotTorqueSpin = 0.0f;
        impl_->shotTorqueSpinTime = -1.0f;

        if (!impl_->balancer.active || impl_->balancer.failed)
        {
            DynamicBalancerParams bal = impl_->balancerParams;
            bal.start = true;
            bal.legStiffness = 12.0f;
            Configure(bal);
        }
        if (params.triggerStagger && !impl_->staggerActive)
        {
            StaggerFallParams stag{};
            stag.start = true;
            Configure(stag);
        }
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::BallisticReaction), static_cast<int>(params.hitPart), 0.0f, {}});
    }
}

void ProceduralCharacter::Configure(const BraceForImpactParams& params)
{
    const bool wasActive = impl_->braceActive;
    impl_->brace = params;
    impl_->braceActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        if (!wasActive)
        {
            impl_->braceTimer = 0.0f;
            impl_->braceTarget = params.threatPosWorld;
            impl_->braceTargetVel = params.threatVelWorld;
            impl_->braceDoBrace = false;
            impl_->braceShouldBrace = false;
            impl_->braceTime = -100.0f;
            impl_->braceLookAtHands = false;
            impl_->braceSpineLean1 = 0.0f;
            impl_->braceSpineLean2 = 0.0f;
            impl_->braceDistanceToTarget = 100.0f;
            impl_->braceToggleHeadLookTimer = 0.0f;
            impl_->braceLeftHandPos = Vec3::Zero();
            impl_->braceRightHandPos = Vec3::Zero();
            impl_->braceBackwardsTimer = 0.0f;
            impl_->braceLegStiffOld = params.legStiffness;
            impl_->braceBalanceFailHandled = false;
            impl_->braceLeft = false;
            impl_->braceRight = false;
            impl_->braceKneeBend = 0.0f;
            impl_->braceDelayLeftHand = false;
            impl_->braceHandsDelay = 0.0f;
            impl_->braceZone = detail::ThreatZone::ToFront;
            impl_->braceMoveAwayDir = Vec3::Zero();

            // Exact reference adult hand separation & bend randomization
            impl_->braceLeftHandSep = impl_->rng.NextRanged(0.17f, 0.40f);
            impl_->braceRightHandSep = impl_->rng.NextRanged(0.17f, 0.40f);
            impl_->braceKneeBendTarget = impl_->rng.NextRanged(0.02f, 0.10f);
            impl_->braceSpineShape = impl_->rng.NextRanged(-0.5f, 0.5f);
            impl_->braceSpineBendMult = (impl_->braceKneeBendTarget < 0.05f)
                ? impl_->rng.NextRanged(0.2f, 0.35f)
                : impl_->rng.NextRanged(0.2f, 0.6f);

            if (!impl_->balancer.active || impl_->balancer.failed)
            {
                DynamicBalancerParams bal = impl_->balancerParams;
                bal.start = true;
                bal.legStiffness = params.legStiffness;
                Configure(bal);
            }
            impl_->balancer.hasCustomLegStiffness = true;
            impl_->balancer.leftLegStiffness = params.legStiffness;
            impl_->balancer.rightLegStiffness = params.legStiffness;
            impl_->balancer.opposeGravityAnkles = 1.0f;
            impl_->balancer.opposeGravityLegs = 1.0f;
        }
        else
        {
            // New threat launched while BraceForImpact is already active: retarget cleanly
            impl_->braceTarget = params.threatPosWorld;
            impl_->braceTargetVel = params.threatVelWorld;
            impl_->braceBackwardsTimer = 0.0f;
            impl_->braceBalanceFailHandled = false;
        }
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::BraceForImpact), 0, 0.0f, params.threatPosWorld});
    }
    else if (wasActive)
    {
        impl_->balancer.useCustomTurnDir = false;
        impl_->balancer.legStraightnessModifier = 0.0f;
        impl_->balancer.autoLeanActive = false;
        impl_->balancer.autoLeanForceActive = false;
    }
}

void ProceduralCharacter::UpdateBraceThreat(
    const Vec3& threatPosWorld,
    const Vec3& threatVelWorld,
    const Vec3& threatHalfExtents,
    bool hasThreatBounds)
{
    impl_->brace.threatPosWorld = threatPosWorld;
    impl_->brace.threatVelWorld = threatVelWorld;
    impl_->brace.threatHalfExtents = threatHalfExtents;
    impl_->brace.hasThreatBounds = hasThreatBounds;
}

void ProceduralCharacter::Configure(const StaggerFallParams& params)
{
    const bool wasActive = impl_->staggerActive;
    impl_->stagger = params;
    impl_->staggerActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        if (!wasActive)
        {
            impl_->staggerTimer = 0.0f;
            impl_->staggerNumSteps = 0;
            impl_->staggerLastFootState = detail::StepFootChoice::NotStepping;
            impl_->staggerLeftToeTimer = -1.0f;
            impl_->staggerRightToeTimer = -1.0f;
            impl_->staggerFallHandled = false;
        }
        DynamicBalancerParams bal = impl_->balancerParams;
        bal.start = true;
        bal.staggerMode = true;
        bal.balanceTime = params.stepTimeBias;
        bal.legStiffness = params.legStiffness;
        bal.maxSteps = params.maxStaggerSteps;
        bal.autoTriggerCatchFallOnFail = params.triggerCatchFallOnFail;
        Configure(bal);
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::StaggerFall), 0, 0.0f, {}});
    }
    else if (wasActive)
    {
        impl_->balancer.hasCustomStagger = false;
        impl_->balancer.hasCustomPlantLeg = false;
        impl_->balancer.hasCustomBalanceTime = false;
        impl_->balancer.autoLeanActive = false;
        impl_->balancer.autoLeanHipsActive = false;
    }
}

void ProceduralCharacter::Configure(const HighFallParams& params)
{
    impl_->highFall = params;
    impl_->highFallActive = params.start;
    if (params.start)
    {
        impl_->highFallTimer = 0.0f;
        impl_->relaxAllActive = false;
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::HighFall), 0, 0.0f, {}});
    }
}

void ProceduralCharacter::Configure(const ArmWindmillParams& params)
{
    impl_->windmill = params;
    impl_->windmillActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::ArmWindmill), 0, 0.0f, {}});
    }
}

void ProceduralCharacter::Configure(const HeadLookParams& params)
{
    const bool wasActive = impl_->headLookActive;
    impl_->headLook = params;
    impl_->headLookActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        if (!wasActive)
        {
            impl_->hlTwistHysteresis = 0.0f;
            impl_->hlCanLook = false;
            impl_->hlOffsetCaptured = false;
        }
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::HeadLook), 0, 0.0f, params.targetWorld});
    }
}

void ProceduralCharacter::Configure(const SpineTwistParams& params)
{
    const bool wasActive = impl_->spineTwistActive;
    impl_->spineTwist = params;
    impl_->spineTwistActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        if (!wasActive)
        {
            impl_->stDoingTwist = true;
            impl_->stLastTwist = 0.0f;
        }
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::SpineTwist), 0, 0.0f, params.targetWorld});
    }
}

void ProceduralCharacter::Configure(const PointArmParams& params)
{
    impl_->pointArm = params;
    impl_->pointArmActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::PointArm), 0, 0.0f, params.targetWorld});
    }
}

void ProceduralCharacter::Configure(const ActivePoseParams& params)
{
    impl_->activePose = params;
    impl_->activePoseActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::ActivePose), 0, 0.0f, {}});
    }
}

void ProceduralCharacter::Configure(const StayUprightParams& params)
{
    impl_->stayUpright = params;
    impl_->stayUprightActive = params.start;
    if (params.start)
    {
        impl_->relaxAllActive = false;
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::StayUpright), 0, 0.0f, {}});
    }
}

void ProceduralCharacter::Configure(const RelaxAllParams& params)
{
    impl_->relaxAll = params;
    if (params.start)
    {
        StopAllBehaviors();
        impl_->relaxAllActive = true;
        EmitEvent({BehaviorEventType::BehaviorStarted, static_cast<int>(BehaviorId::RelaxAll), 0, 0.0f, {}});
    }
    else
    {
        impl_->relaxAllActive = false;
    }
}

void ProceduralCharacter::StopBehavior(BehaviorId id)
{
    switch (id)
    {
    case BehaviorId::DynamicBalancer:
        impl_->balancer.active = false;
        impl_->balancerPendingActivate = false;
        break;
    case BehaviorId::BodyBalance:       impl_->bodyBalanceActive = false; break;
    case BehaviorId::CatchFall:         impl_->catchFallActive = false; break;
    case BehaviorId::BallisticReaction: impl_->ballisticActive = false; break;
    case BehaviorId::BraceForImpact:    impl_->braceActive = false; break;
    case BehaviorId::StaggerFall:       impl_->staggerActive = false; break;
    case BehaviorId::HighFall:          impl_->highFallActive = false; break;
    case BehaviorId::ArmWindmill:       impl_->windmillActive = false; break;
    case BehaviorId::HeadLook:          impl_->headLookActive = false; break;
    case BehaviorId::SpineTwist:        impl_->spineTwistActive = false; break;
    case BehaviorId::PointArm:          impl_->pointArmActive = false; break;
    case BehaviorId::ActivePose:        impl_->activePoseActive = false; break;
    case BehaviorId::StayUpright:       impl_->stayUprightActive = false; break;
    case BehaviorId::RelaxAll:          impl_->relaxAllActive = false; break;
    default: break;
    }
}

void ProceduralCharacter::StopAllBehaviors()
{
    for (int i = 0; i < static_cast<int>(BehaviorId::Count); ++i)
        StopBehavior(static_cast<BehaviorId>(i));
    postureConfig_.overrideFootSupport = false;
    postureConfig_.leftHandGrounded = false;
    postureConfig_.rightHandGrounded = false;
    effectors_.ResetToDefaults(rig_);
}

bool ProceduralCharacter::IsBehaviorActive(BehaviorId id) const
{
    switch (id)
    {
    case BehaviorId::DynamicBalancer:   return impl_->balancer.active;
    case BehaviorId::BodyBalance:       return impl_->bodyBalanceActive;
    case BehaviorId::CatchFall:         return impl_->catchFallActive;
    case BehaviorId::BallisticReaction: return impl_->ballisticActive;
    case BehaviorId::BraceForImpact:    return impl_->braceActive;
    case BehaviorId::StaggerFall:       return impl_->staggerActive;
    case BehaviorId::HighFall:          return impl_->highFallActive;
    case BehaviorId::ArmWindmill:       return impl_->windmillActive;
    case BehaviorId::HeadLook:          return impl_->headLookActive;
    case BehaviorId::SpineTwist:        return impl_->spineTwistActive;
    case BehaviorId::PointArm:          return impl_->pointArmActive;
    case BehaviorId::ActivePose:        return impl_->activePoseActive;
    case BehaviorId::StayUpright:       return impl_->stayUprightActive;
    case BehaviorId::RelaxAll:          return impl_->relaxAllActive;
    default:                            return false;
    }
}

// =============================================================================
// Whole-Body Physics State Refresh & Metrics
// =============================================================================

void ProceduralCharacter::RefreshFromPhysics(IPhysicsAdapter& physics)
{
    for (int i = 0; i < kBodyPartCount; ++i)
    {
        parts_[i] = physics.GetPartState(i);
        if (parts_[i].mass <= kEpsilon)
            parts_[i].mass = rig_.parts[i].mass;
    }
    for (int j = 0; j < kJointCount; ++j)
    {
        joints_[j] = physics.GetJointState(j);
    }

    SynthesizeFallbackJointFrames(rig_, parts_, joints_);

    if (!impl_->initialPoseCaptured)
    {
        for (int i = 0; i < kBodyPartCount; ++i)
            impl_->initialPartTransforms[i] = parts_[i].worldTransform;

        const Vec3 up = metrics_.upAxis;
        impl_->torsoCanonicalAxes =
            std::fabs(impl_->initialPartTransforms[static_cast<int>(BodyPartId::Pelvis)].right.Dot(up)) >
            std::fabs(impl_->initialPartTransforms[static_cast<int>(BodyPartId::Pelvis)].up.Dot(up));
        impl_->legCanonicalAxes =
            std::fabs(impl_->initialPartTransforms[static_cast<int>(BodyPartId::LeftShin)].forward.Dot(up)) >=
            std::fabs(impl_->initialPartTransforms[static_cast<int>(BodyPartId::LeftShin)].up.Dot(up));

        const Vec3 initBodyUp =
            (parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos -
             parts_[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos).Normalized(up);
        Vec3 initBodyRight =
            joints_[static_cast<int>(JointId::RightHip)].worldAnchor -
            joints_[static_cast<int>(JointId::LeftHip)].worldAnchor;
        initBodyRight -= initBodyUp * initBodyRight.Dot(initBodyUp);
        initBodyRight = initBodyRight.Normalized({1.0f, 0.0f, 0.0f});
        const Vec3 initBodyBack = initBodyRight.Cross(initBodyUp).Normalized({0.0f, -1.0f, 0.0f});
        impl_->initialComCanon = OrthonormalizeMat34(
            Mat34::FromBasisPos(initBodyRight, initBodyUp, initBodyBack, Vec3::Zero()));

        impl_->leftKneeRestMat = joints_[static_cast<int>(JointId::LeftKnee)].jointFrameParent
            .ExpressInFrame(joints_[static_cast<int>(JointId::LeftHip)].jointFrameChild);
        impl_->rightKneeRestMat = joints_[static_cast<int>(JointId::RightKnee)].jointFrameParent
            .ExpressInFrame(joints_[static_cast<int>(JointId::RightHip)].jointFrameChild);
        impl_->leftElbowRestMat = joints_[static_cast<int>(JointId::LeftElbow)].jointFrameParent
            .ExpressInFrame(joints_[static_cast<int>(JointId::LeftShoulder)].jointFrameChild);
        impl_->rightElbowRestMat = joints_[static_cast<int>(JointId::RightElbow)].jointFrameParent
            .ExpressInFrame(joints_[static_cast<int>(JointId::RightShoulder)].jointFrameChild);

        impl_->initialPoseCaptured = true;
    }
}

void ProceduralCharacter::ComputeWholeBodyMetrics(IPhysicsAdapter& physics)
{
    const Vec3 up = metrics_.upAxis;
    float massSum = 0.0f;
    Vec3 comSum{};
    Vec3 velSum{};
    Vec3 angVelSum{};
    Vec3 axis0{};
    Vec3 axis1{};
    Vec3 axis2{};

    for (int i = 0; i < kBodyPartCount; ++i)
    {
        const float m = std::max(0.05f, parts_[i].mass);
        massSum += m;
        comSum += parts_[i].worldTransform.pos * m;
        velSum += parts_[i].linearVelocity * m;
        angVelSum += parts_[i].angularVelocity * m;

        const Mat34 deltaRot = parts_[i].worldTransform.Multiply(
            impl_->initialPartTransforms[i].Transposed3x3());
        axis0 += deltaRot.right * m;
        axis1 += deltaRot.forward * m;
        axis2 += deltaRot.up * m;
    }

    const float invMass = 1.0f / std::max(kEpsilon, massSum);
    metrics_.totalMass = massSum;
    metrics_.comPos = comSum * invMass;
    metrics_.comVel = velSum * invMass;
    metrics_.comVelRelative = metrics_.comVel - physics.GetFloorVelocity();
    metrics_.comAngVel = angVelSum * invMass;

    Vec3 angMom{};
    for (int i = 0; i < kBodyPartCount; ++i)
    {
        const float m = std::max(0.05f, parts_[i].mass);
        const Vec3 r = parts_[i].worldTransform.pos - metrics_.comPos;
        const Vec3 relV = parts_[i].linearVelocity - metrics_.comVel;
        angMom += r.Cross(relV * m);
    }
    metrics_.angularMomentum = angMom;

    const Mat34 deltaCom = OrthonormalizeMat34(Mat34::FromBasisPos(
        axis0.Normalized({1.0f, 0.0f, 0.0f}),
        axis1.Normalized({0.0f, 1.0f, 0.0f}),
        axis2.Normalized({0.0f, 0.0f, 1.0f}),
        Vec3::Zero()));

    impl_->canonicalComFrame = OrthonormalizeMat34(deltaCom.Multiply(impl_->initialComCanon));
    impl_->canonicalComFrame.pos = metrics_.comPos;

    metrics_.comFrame = Mat34::FromBasisPos(
        impl_->canonicalComFrame.right,
        -impl_->canonicalComFrame.up,
        impl_->canonicalComFrame.forward,
        metrics_.comPos);

    metrics_.leftFootGrounded = parts_[static_cast<int>(BodyPartId::LeftFoot)].HasExternalContact();
    metrics_.rightFootGrounded = parts_[static_cast<int>(BodyPartId::RightFoot)].HasExternalContact();
    metrics_.leftHandGrounded = parts_[static_cast<int>(BodyPartId::LeftHand)].HasExternalContact();
    metrics_.rightHandGrounded = parts_[static_cast<int>(BodyPartId::RightHand)].HasExternalContact();

    const Vec3 pelvisPos = parts_[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos;
    const Vec3 headPos = parts_[static_cast<int>(BodyPartId::Head)].worldTransform.pos;
    const RayProbeHit pelvisProbe = physics.CastEnvironmentRay(pelvisPos + up * 0.2f, pelvisPos - up * 6.0f);
    const float groundH = pelvisProbe.hit ? pelvisProbe.hitPosition.Dot(up) : 0.0f;

    metrics_.pelvisHeightAboveGround = pelvisPos.Dot(up) - groundH;
    metrics_.headHeightAboveGround = headPos.Dot(up) - groundH;

    const Vec3 torsoAxis = (parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos - pelvisPos).Normalized(up);
    metrics_.uprightDot = torsoAxis.Dot(up);

    const Mat34* lf = metrics_.leftFootGrounded ? &parts_[static_cast<int>(BodyPartId::LeftFoot)].worldTransform : nullptr;
    const Mat34* rf = metrics_.rightFootGrounded ? &parts_[static_cast<int>(BodyPartId::RightFoot)].worldTransform : nullptr;
    metrics_.supportMargin = EvaluateSupportPolygon(
        metrics_.comPos,
        lf, rf,
        &parts_[static_cast<int>(BodyPartId::LeftHand)].worldTransform, false,
        &parts_[static_cast<int>(BodyPartId::RightHand)].worldTransform, false,
        rig_.footHalfWidth,
        rig_.footHalfLength,
        up,
        &metrics_.zmpPoint);

    const float lookahead = impl_->balancer.active ? impl_->balancerParams.balanceTime : 0.2f;
    metrics_.capturePoint = LevelVector(metrics_.comPos + metrics_.comVelRelative * lookahead, up, groundH);
}

// =============================================================================
// Exact 1:1 HeadLook (offset -0.238196, viewAngle PI/3, eyesHorizontal, hysteresis)
// =============================================================================

void ProceduralCharacter::StepHeadLook(
    float /*dt*/,
    bool /*internalCall*/,
    const HeadLookParams& p,
    TaskPriority prio,
    int subPrio)
{
    const Vec3 up = metrics_.upAxis;
    const BodyPartState& spine3 = parts_[static_cast<int>(BodyPartId::Spine3)];
    const BodyPartState& head = parts_[static_cast<int>(BodyPartId::Head)];
    const BodyPartState& neck = parts_[static_cast<int>(BodyPartId::Neck)];

    if (!impl_->hlOffsetCaptured)
    {
        impl_->hlHeadOffset = (head.worldTransform.pos - spine3.worldTransform.pos).Length();
        if (impl_->hlHeadOffset < 0.05f)
            impl_->hlHeadOffset = 0.28f;
        impl_->hlOffsetCaptured = true;
    }

    const JointSpec& nlSpec = rig_.GetJoint(JointId::LowerNeck);
    const JointSpec& nuSpec = rig_.GetJoint(JointId::UpperNeck);

    const float nStrength = std::max(1.0f, 0.5f * (
        effectors_.Actuator(JointId::LowerNeck).muscleStrength +
        effectors_.Actuator(JointId::UpperNeck).muscleStrength));
    const float nDamping = 0.25f * (
        effectors_.Actuator(JointId::LowerNeck).muscleDamping +
        effectors_.Actuator(JointId::UpperNeck).muscleDamping);

    Vec3 spine3Up = detail::GetPartUpCanonical(spine3.worldTransform, impl_->torsoCanonicalAxes);
    Vec3 spine3Left = detail::GetPartLeftCanonical(spine3.worldTransform, impl_->torsoCanonicalAxes);
    Vec3 spine3Back = detail::GetPartBackCanonical(spine3.worldTransform, impl_->torsoCanonicalAxes);
    const Vec3 posFrame = spine3.worldTransform.pos;

    // Remove lean1 anatomical offset of neck/head relative to spine3
    constexpr float kNeckOffset = -0.23819628357887f;
    const Quat qOff = Quat::FromRotationVector(spine3Left * kNeckOffset);
    spine3Up = qOff.Rotate(spine3Up);
    spine3Back = qOff.Rotate(spine3Back);

    const Vec3 headPos = spine3.worldTransform.pos + spine3Up * impl_->hlHeadOffset;

    const Vec3 posTarget = ComputeLeadTargetPosition(
        p.targetWorld, p.targetVelWorld,
        posFrame, spine3.linearVelocity, spine3.angularVelocity,
        nDamping / nStrength);

    const Vec3 dirTarget = (posTarget - posFrame).Normalized(-spine3Back);

    constexpr float kViewAngle = kPi / 3.0f;
    const float dotX = dirTarget.Dot(spine3Up);
    const float angle = (dotX > 0.0f)
        ? ((0.5f * kPi - kViewAngle) * dotX + kViewAngle)
        : ((kViewAngle - 0.5f * kPi) * dotX + kViewAngle);
    impl_->hlCanLook = (dirTarget.Dot(spine3Back) < std::cos(angle));

    LimbRequest req{};
    req.behaviorId = static_cast<int>(BehaviorId::HeadLook);
    req.priority = prio;
    req.subPriority = subPrio;
    req.SetMaskActive(kMaskHead, true);
    req.SetMaskStiffness(kMaskHead, p.stiffness, p.damping);

    if (impl_->hlCanLook || p.alwaysLook)
    {
        Vec3 headBackDesired = (-(posTarget - headPos)).Normalized(spine3Back);

        // Clamp excessive twist and spill excess into Spine2/Spine3
        float spineTwist = 0.0f;
        Vec3 headBackProj = spine3Up.Cross(headBackDesired).Cross(spine3Up).Normalized(spine3Back);
        const float twistAngle = SafeAcos(spine3Back.Dot(headBackProj));
        const float maxTwist = (nlSpec.maxTwist + nuSpec.maxTwist) * 1.2f;
        if (twistAngle > maxTwist)
        {
            spineTwist = maxTwist - twistAngle;
            if (spine3Left.Dot(headBackProj) < 0.0f)
                spineTwist = -spineTwist;
            headBackDesired = Quat::FromRotationVector(spine3Up * (-spineTwist)).Rotate(headBackDesired);
        }

        Vec3 headRightDesired{};
        const float dotVertical = spine3Up.Dot(up);
        if (p.eyesHorizontal && (dotVertical * dotVertical > 0.25f || p.alwaysEyesHorizontal))
        {
            headRightDesired = LevelVector(
                detail::GetHeadSideCanonical(head.worldTransform, impl_->torsoCanonicalAxes), up, 0.0f);
            const float vertical = std::fabs(headBackDesired.Dot(up));
            if (vertical < 0.9f)
            {
                const Vec3 headUpAxis = detail::GetHeadUpCanonical(head.worldTransform, impl_->torsoCanonicalAxes);
                const float upright = (headUpAxis.Dot(up) > 0.0f) ? 1.0f : -1.0f;
                headRightDesired = (up * upright).Cross(headBackDesired);
            }
        }
        else
        {
            headRightDesired = spine3Up.Cross(headBackDesired);
        }
        headRightDesired = headRightDesired.Normalized(-spine3Left);
        const Vec3 headUpDesired = headBackDesired.Cross(headRightDesired).Normalized(spine3Up);

        // Remove swing to isolate pure neck twist
        const float theta = SafeAcos(headUpDesired.Dot(spine3Up));
        const Vec3 rotAxis = headUpDesired.Cross(spine3Up).Normalized(spine3Left);
        const Vec3 projBack = Quat::FromRotationVector(rotAxis * theta).Rotate(headBackDesired).Normalized(spine3Back);

        float hysteresis = (dirTarget.Dot(spine3Back) > 0.0f) ? 0.3f : 0.0f;
        float sign = 1.0f;
        float dot = dirTarget.Dot(spine3Left);
        if (dot < impl_->hlTwistHysteresis)
        {
            sign = -1.0f;
            impl_->hlTwistHysteresis = hysteresis;
        }
        else
        {
            impl_->hlTwistHysteresis = -hysteresis;
        }
        const float twistCalc = SafeAcos(projBack.Dot(spine3Back)) * sign;

        // Lean1: project headUpDesired onto spine3 (back, up) plane
        Vec3 projUp = -(headUpDesired.Cross(spine3Left).Cross(spine3Left));
        projUp = projUp.Normalized(spine3Up);
        sign = (-spine3Back.Dot(projUp) < 0.0f) ? -1.0f : 1.0f;
        const float lean1Calc = SafeAcos(projUp.Dot(spine3Up)) * sign;

        // Lean2: project headUpDesired onto spine3 (left, up) plane
        projUp = -(headUpDesired.Cross(spine3Back).Cross(spine3Back));
        projUp = projUp.Normalized(spine3Up);
        sign = (spine3Left.Dot(projUp) < 0.0f) ? -1.0f : 1.0f;
        const float lean2Calc = SafeAcos(projUp.Dot(spine3Up)) * sign;

        if (p.twistSpine)
        {
            const JointSpec& sp2Spec = rig_.GetJoint(JointId::Spine2);
            const JointSpec& sp3Spec = rig_.GetJoint(JointId::Spine3);
            const float sp3Tw = Clamp(
                0.65f * spineTwist + effectors_.Actuator(JointId::Spine3).desiredTwist,
                1.35f * sp3Spec.minTwist, 1.35f * sp3Spec.maxTwist);
            const float sp2Tw = Clamp(
                0.35f * spineTwist + effectors_.Actuator(JointId::Spine2).desiredTwist,
                1.35f * sp2Spec.minTwist, 1.35f * sp2Spec.maxTwist);
            req.SetJointTwist(JointId::Spine3, sp3Tw);
            req.SetJointTwist(JointId::Spine2, sp2Tw);
        }

        float nlTw = 0.0f, nuTw = 0.0f;
        float nlL1 = 0.0f, nuL1 = 0.0f;
        float nlL2 = 0.0f, nuL2 = 0.0f;
        DistributeNeckAngles(twistCalc, nlSpec.minTwist, nlSpec.maxTwist, nuSpec.minTwist, nuSpec.maxTwist, nlTw, nuTw);
        DistributeNeckAngles(lean1Calc, nlSpec.minLean1, nlSpec.maxLean1, nuSpec.minLean1, nuSpec.maxLean1, nlL1, nuL1);
        DistributeNeckAngles(lean2Calc, nlSpec.minLean2, nlSpec.maxLean2, nuSpec.minLean2, nuSpec.maxLean2, nlL2, nuL2);

        req.SetJointTarget3Dof(JointId::LowerNeck, Clamp(nlL1, -9.0f, 9.0f), Clamp(nlL2, -9.0f, 9.0f), Clamp(nlTw, -9.0f, 9.0f));
        req.SetJointTarget3Dof(JointId::UpperNeck, Clamp(nuL1, -9.0f, 9.0f), Clamp(nuL2, -9.0f, 9.0f), Clamp(nuTw, -9.0f, 9.0f));
    }

    if (p.keepHeadAwayFromGround)
    {
        float nl1 = 0.0f, nl2 = 0.0f;
        ComputeKeepHeadAwayFromGround(neck.worldTransform, p.groundNormal, 1.0f, impl_->torsoCanonicalAxes, nl1, nl2);
        req.SetJointLean1(JointId::LowerNeck, nl1);
        req.SetJointLean2(JointId::LowerNeck, nl2);
        req.SetJointLean1(JointId::UpperNeck, nl1);
        req.SetJointLean2(JointId::UpperNeck, nl2);
    }

    arbitrator_.Submit(req);
}

// =============================================================================
// Exact 1:1 SpineTwist (pelvis base frame, 0.35 excess, upright attenuation)
// =============================================================================

void ProceduralCharacter::StepSpineTwist(
    float /*dt*/,
    bool internalCall,
    const SpineTwistParams& p,
    TaskPriority prio,
    int subPrio)
{
    const Vec3 up = metrics_.upAxis;
    const BodyPartState& pelvis = parts_[static_cast<int>(BodyPartId::Pelvis)];
    Mat34 tmBaseFrame = detail::AdaptTorsoToCanonical(pelvis.worldTransform, impl_->torsoCanonicalAxes);

    if (std::fabs(p.offsetRad) > kFloatEps)
    {
        const Mat34 offMat = Mat34::FromEulerXYZ(p.offsetRad, 0.0f, 0.0f);
        tmBaseFrame = offMat.Compose3x3After(tmBaseFrame);
    }

    const Vec3 posBase = tmBaseFrame.pos;
    const Vec3 posTarget = ComputeLeadTargetPosition(
        p.targetWorld, p.targetVelWorld,
        posBase, pelvis.linearVelocity, Vec3::Zero(), 0.1f);

    Vec3 dirTarget = (posTarget - posBase).Normalized(-tmBaseFrame.up);
    dirTarget = tmBaseFrame.InverseTransformVector(dirTarget);

    impl_->stLastTwist = std::atan2(dirTarget.y, -dirTarget.z);
    float twist = impl_->stLastTwist;

    constexpr float kSpineTwistExcess = 0.35f;
    const JointSpec& sp0 = rig_.GetJoint(JointId::Spine0);
    const JointSpec& sp1 = rig_.GetJoint(JointId::Spine1);
    const JointSpec& sp2 = rig_.GetJoint(JointId::Spine2);
    const JointSpec& sp3 = rig_.GetJoint(JointId::Spine3);

    const float sp0Min = (1.0f + kSpineTwistExcess) * sp0.minTwist;
    const float sp0Max = (1.0f + kSpineTwistExcess) * sp0.maxTwist;
    const float sp1Min = (1.0f + kSpineTwistExcess) * sp1.minTwist;
    const float sp1Max = (1.0f + kSpineTwistExcess) * sp1.maxTwist;
    const float sp2Min = (1.0f + kSpineTwistExcess) * sp2.minTwist;
    const float sp2Max = (1.0f + kSpineTwistExcess) * sp2.maxTwist;
    const float sp3Min = (1.0f + kSpineTwistExcess) * sp3.minTwist;
    const float sp3Max = (1.0f + kSpineTwistExcess) * sp3.maxTwist;

    const float spTwistMin = sp0Min + sp1Min + sp2Min + sp3Min;
    const float spTwistMax = sp0Max + sp1Max + sp2Max + sp3Max;
    const float spInvMin = 1.0f / std::min(-kFloatEps, spTwistMin);
    const float spInvMax = 1.0f / std::max(kFloatEps, spTwistMax);

    if ((twist < kPi * 0.8f && twist > -kPi * 0.8f) || p.alwaysTwist)
    {
        impl_->stDoingTwist = true;
        twist *= std::fabs(impl_->canonicalComFrame.forward.Dot(up));
        twist = Clamp(twist, spTwistMin, spTwistMax);

        const float w0 = SelectNonNeg(twist, sp0Max * spInvMax, sp0Min * spInvMin);
        const float w1 = SelectNonNeg(twist, sp1Max * spInvMax, sp1Min * spInvMin);
        const float w2 = SelectNonNeg(twist, sp2Max * spInvMax, sp2Min * spInvMin);
        const float w3 = SelectNonNeg(twist, sp3Max * spInvMax, sp3Min * spInvMin);

        LimbRequest req{};
        req.behaviorId = static_cast<int>(BehaviorId::SpineTwist);
        req.priority = prio;
        req.subPriority = subPrio;
        req.SetJointTwist(JointId::Spine0, w0 * twist);
        req.SetJointTwist(JointId::Spine1, w1 * twist);
        req.SetJointTwist(JointId::Spine2, w2 * twist);
        req.SetJointTwist(JointId::Spine3, w3 * twist);
        if (!internalCall)
        {
            req.SetMaskActive(kMaskSpineOnly, true);
            req.SetMaskStiffness(kMaskSpineOnly, p.stiffness, p.damping);
        }
        if (p.twistClavicles)
        {
            req.SetJointTwist(JointId::RightClavicle, twist);
            req.SetJointTwist(JointId::LeftClavicle, -twist);
        }
        arbitrator_.Submit(req);
    }
    else
    {
        impl_->stDoingTwist = false;
    }
}

// =============================================================================
// Exact 1:1 BodyBalance (opposeGravity=0 on arms/Spine3, KE motionMultiplier,
//   exact elbow/clavicle/spine gains, armsOutOnPush, bendElbowsTimer, falling)
// =============================================================================

void ProceduralCharacter::StepBodyBalance(IPhysicsAdapter& physics, float dt)
{
    const BodyBalanceParams& p = impl_->bodyBalance;
    const Vec3 up = metrics_.upAxis;
    const Vec3 floorVel = physics.GetFloorVelocity();

    const bool charFalling = impl_->balancer.failed;
    if (charFalling)
    {
        impl_->bbFalling = true;
        if (!impl_->ballisticActive && p.autoCatchFallOnFail)
        {
            if (!impl_->catchFallActive)
            {
                CatchFallParams cf{};
                cf.start = true;
                constexpr float kDefaultBodyStiff = 9.0f;
                cf.legStiffness = p.armStiffness * 5.5f / kDefaultBodyStiff;
                cf.torsoStiffness = p.armStiffness * 10.0f / kDefaultBodyStiff;
                cf.armStiffness = p.armStiffness * 15.0f / kDefaultBodyStiff;
                Configure(cf);
            }
        }
        return;
    }

    const Vec3 bodyRight = impl_->canonicalComFrame.right;
    const Vec3 bodyUp = impl_->canonicalComFrame.forward;
    const Vec3 bodyBack = impl_->canonicalComFrame.up;

    bool movingBackwards = false;
    if (p.backwardsAutoTurn || p.backwardsArms)
    {
        const Vec3 comVelLvl = LevelVector(metrics_.comVel, up, 0.0f).Normalized();
        const Vec3 backLvl = LevelVector(bodyBack, up, 0.0f).Normalized();
        movingBackwards = (comVelLvl.Dot(backLvl) > 0.5f);
    }

    const detail::StepFootChoice curFoot = impl_->balancer.footState.footChoice;
    if (curFoot != detail::StepFootChoice::NotStepping && impl_->bbLastFootState != curFoot)
    {
        impl_->bbLastFootState = curFoot;
        impl_->bbMaxLean2OnPush = impl_->rng.NextRanged(0.0f, 0.8f);
        if (movingBackwards)
            impl_->bbTurnStepCount -= 1;
    }

    const float averageSpeed = std::sqrt(2.0f * ComputeKineticEnergyPerKg(parts_, floorVel)) * 0.5f;
    const float motionMultiplier = Clamp(2.0f * averageSpeed, 0.001f, 1.0f);

    // Optional BodyBalance HeadLook sub-task
    if (p.useHeadLook && !impl_->headLookActive && !impl_->braceActive && !impl_->catchFallActive)
    {
        HeadLookParams hl{};
        hl.start = true;
        hl.targetWorld = p.hasExplicitLookTarget
            ? p.headLookTarget
            : (parts_[static_cast<int>(BodyPartId::Head)].worldTransform.pos - bodyBack * 3.0f);
        hl.targetVelWorld = Vec3::Zero();
        hl.stiffness = p.spineStiffness + 1.0f;
        hl.damping = 1.0f;
        hl.alwaysLook = true;

        if (curFoot != detail::StepFootChoice::NotStepping)
        {
            impl_->bbLookAtTimer -= dt;
            if (impl_->bbLookAtTimer < 0.0f)
            {
                impl_->bbLookAtTimer = impl_->rng.NextRanged(0.2f, 0.40f);
                const float prob = (p.headLookAtVelProb < -0.001f) ? impl_->bbLookAtRandom : p.headLookAtVelProb;
                impl_->bbLookInVelDir = (prob > impl_->rng.NextRanged(0.0f, 1.0f));
            }
            if (impl_->bbLookInVelDir)
            {
                hl.targetWorld = parts_[static_cast<int>(BodyPartId::Head)].worldTransform.pos +
                                 metrics_.comVelRelative.Normalized(-bodyBack);
                hl.targetVelWorld = parts_[static_cast<int>(BodyPartId::Spine3)].linearVelocity;
            }
        }
        else
        {
            impl_->bbLookAtTimer = 0.0f;
        }
        StepHeadLook(dt, true, hl, TaskPriority::Reflex, 3);
    }

    // Body turn control (only if BraceForImpact is not steering customTurnDir)
    if (!impl_->braceActive)
    {
        impl_->balancer.useCustomTurnDir = false;
        impl_->balancer.customTurnDir = Vec3::Zero();
        if (p.useBodyTurn && motionMultiplier >= 0.3f)
        {
            impl_->bbTurnTimer -= dt;
            if (impl_->bbTurnTimer < 0.0f)
            {
                impl_->bbTurnTimer = impl_->rng.NextRanged(0.4f, 1.0f);
                impl_->bbRandomTurn = impl_->rng.NextFloat01();
            }
            if (impl_->bbRandomTurn <= 0.5f && metrics_.comVelRelative.LengthSq() > 0.04f)
            {
                impl_->balancer.useCustomTurnDir = true;
                impl_->balancer.customTurnDir = metrics_.comVelRelative.Normalized();
            }
        }
    }

    // Orientation angles from CoM frame
    const Vec3 bodyUpCrossUp = bodyUp.Cross(up);
    const float forwardOrBack = -2.0f * std::sin(bodyUpCrossUp.Dot(bodyRight));
    const float leftOrRight = 2.0f * std::sin(bodyUpCrossUp.Dot(bodyBack));

    // Spine2 Euler angular rates (exact reference BodyBalance computation)
    const Mat34& sp2Tm = parts_[static_cast<int>(BodyPartId::Spine2)].worldTransform;
    const Vec3 angBodyUp = detail::GetPartUpCanonical(sp2Tm, impl_->torsoCanonicalAxes);
    const Vec3 angBodyRight = -detail::GetPartLeftCanonical(sp2Tm, impl_->torsoCanonicalAxes);
    const Vec3 angBodyBack = detail::GetPartBackCanonical(sp2Tm, impl_->torsoCanonicalAxes);

    float qSom = 0.0f, qTilt = 0.0f, qTwist = 0.0f;
    if (up.y > 0.9f)
    {
        qSom = SafeAsin(angBodyBack.y);
        const float c2 = std::cos(qSom);
        const float safeC2 = (std::fabs(c2) > 1.0e-4f) ? c2 : (c2 >= 0.0f ? 1.0e-4f : -1.0e-4f);
        qTilt = SafeAsin(-angBodyRight.y / safeC2);
        qTwist = SafeAsin(-angBodyBack.z / safeC2);
    }
    else
    {
        qSom = SafeAsin(angBodyBack.z);
        const float c2 = std::cos(qSom);
        const float safeC2 = (std::fabs(c2) > 1.0e-4f) ? c2 : (c2 >= 0.0f ? 1.0e-4f : -1.0e-4f);
        qTilt = SafeAsin(-angBodyRight.z / safeC2);
        qTwist = SafeAsin(-angBodyBack.y / safeC2);
    }

    if (!impl_->bbAnglesInitialized)
    {
        impl_->bbOldqSom = qSom;
        impl_->bbOldqTilt = qTilt;
        impl_->bbOldqTwist = qTwist;
        impl_->bbAnglesInitialized = true;
    }

    const float wTilt = -(qTilt - impl_->bbOldqTilt) / dt;
    const float wSom = -(qSom - impl_->bbOldqSom) / dt;
    const float wTwist = -(qTwist - impl_->bbOldqTwist) / dt;
    impl_->bbOldqTilt = qTilt;
    impl_->bbOldqSom = qSom;
    impl_->bbOldqTwist = qTwist;

    const float angleX = Clamp(std::fabs(forwardOrBack), p.somersaultAngleThreshold, 0.8f) - p.somersaultAngleThreshold;
    const float angleZ = Clamp(std::fabs(leftOrRight), p.sideSomersaultAngleThreshold, 0.8f) - p.sideSomersaultAngleThreshold;

    const float turnOnSom = (wSom * forwardOrBack < 0.0f) ? p.returningToBalanceArmsOut : 1.0f;
    const float turnOnTilt = (wTilt * leftOrRight < 0.0f) ? 1.0f : p.returningToBalanceArmsOut;

    const float angVelSom = Clamp(std::fabs(wSom), p.somersaultAngVelThreshold, 7.0f) - p.somersaultAngVelThreshold;
    const float angVelTwist = Clamp(std::fabs(wTwist), p.twistAngVelThreshold, 7.0f) - p.twistAngVelThreshold;
    const float angVelTilt = Clamp(std::fabs(wTilt), p.sideSomersaultAngVelThreshold, 7.0f) - p.sideSomersaultAngVelThreshold;

    const float swingGain = Clamp(p.armSwingGain, 0.0f, 2.0f);
    float add2Lean2 = 0.0f;
    add2Lean2 -= p.somersaultAngle * angleX * turnOnSom;
    add2Lean2 -= p.sideSomersaultAngle * angleZ * turnOnTilt;
    add2Lean2 -= p.somersaultAngVel * angVelSom * turnOnSom;
    add2Lean2 -= p.twistAngVel * angVelTwist;
    add2Lean2 -= p.sideSomersaultAngVel * angVelTilt * turnOnTilt;
    add2Lean2 *= swingGain;

    float armsOutOnPushMult = 0.0f;
    if (impl_->bbArmsOutTimer > 0.0f)
    {
        impl_->bbArmsOutTimer -= dt;
        armsOutOnPushMult = p.armsOutOnPushMultiplier * swingGain;
    }

    if (impl_->bbBendElbowsTimer > 0.0f)
        impl_->bbBendElbowsTimer -= dt;
    if (detail::HasExternalContactMask(parts_, detail::kPartMaskUpperBody))
        impl_->bbBendElbowsTimer = p.bendElbowsTime;

    // Spine S-shaped lean1 + hip-split twist (Spine0.lean2 preserved for DynamicBalancer)
    const float lHipActualL1 = joints_[static_cast<int>(JointId::LeftHip)].lean1;
    const float rHipActualL1 = joints_[static_cast<int>(JointId::RightHip)].lean1;
    const float lHipActualL2 = joints_[static_cast<int>(JointId::LeftHip)].lean2;
    const float rHipActualL2 = joints_[static_cast<int>(JointId::RightHip)].lean2;
    const float lHipDesiredL1 = impl_->balancer.active ? impl_->balancer.body.leftHip.desiredLean1 : lHipActualL1;
    const float rHipDesiredL1 = impl_->balancer.active ? impl_->balancer.body.rightHip.desiredLean1 : rHipActualL1;
    const float lHipDesiredL2 = impl_->balancer.active ? impl_->balancer.body.leftHip.desiredLean2 : lHipActualL2;
    const float rHipDesiredL2 = impl_->balancer.active ? impl_->balancer.body.rightHip.desiredLean2 : rHipActualL2;

    float spineTwist = (lHipActualL1 - rHipActualL1) + 0.15f * (lHipDesiredL1 - rHipDesiredL1);
    spineTwist = Clamp(spineTwist, -0.8f, 0.8f);

    float sp0L1 = -0.07f;
    float sp1L1 =  0.25f;
    float sp2L1 = -0.07f;
    float sp3L1 =  0.07f;
    float sp0Tw = movingBackwards ? 0.0f : (0.35f * spineTwist);
    float sp1Tw = movingBackwards ? 0.0f : (0.30f * spineTwist);
    float sp2Tw = movingBackwards ? 0.0f : (0.20f * spineTwist);
    float sp3Tw = movingBackwards ? 0.0f : (0.15f * spineTwist);

    const float blendFactor = 0.2f + (1.0f - motionMultiplier) * 0.8f;

    // Opposite-leg arm swing & arms-out-on-push
    constexpr float kA = 0.6f;
    constexpr float kFudge1 = 1.2f;
    constexpr float kFudge2 = 1.1f;
    constexpr float kArmsOutThresh = 0.03f;

    const float bendElbowsGait = (movingBackwards && p.backwardsArms) ? 1.5f : p.bendElbowsGait;
    const float shoulderGain = p.shoulderGain * swingGain;
    const float elbowGain = p.elbowGain * swingGain;
    const bool anyFootGrounded = metrics_.leftFootGrounded || metrics_.rightFootGrounded;

    float lClavL2 = -0.4f;
    float rClavL2 = -0.4f;
    float lShL1 = 0.0f, lShL2 = p.shoulderL2, lShTw = 0.0f, lElb = 0.4f;
    float rShL1 = 0.0f, rShL2 = p.shoulderL2, rShTw = 0.0f, rElb = 0.4f;
    float add2SideL = 0.0f;
    float add2SideR = 0.0f;

    if (anyFootGrounded)
    {
        // Left Arm driven by Right Hip
        float angleDelta = rHipDesiredL1 - kFudge1 * rHipActualL1 - kA * (kFudge2 * rHipActualL1 - lHipActualL1);
        if (shoulderGain > 0.1f)
            angleDelta += p.shoulderL1 / shoulderGain;
        lShL1 = Clamp(joints_[static_cast<int>(JointId::LeftShoulder)].lean1 + shoulderGain * angleDelta, -9.99f, 9.99f);
        lShTw = p.shoulderTwist;

        const float elbDeltaL = rHipDesiredL1 - rHipActualL1;
        lElb = joints_[static_cast<int>(JointId::LeftElbow)].lean1 + elbowGain * elbDeltaL;
        if (p.armsOutOnPush)
            lElb += p.armsOutStraightenElbows * (add2Lean2 + add2SideL);

        float maxLean2L = 0.0f;
        if (impl_->bbBendElbowsTimer > 0.0f)
        {
            const Vec3 comVelN = metrics_.comVelRelative.Normalized();
            const float backDotVel = angBodyBack.Dot(comVelN);
            const float sideDotVel = angBodyRight.Dot(comVelN);
            if ((backDotVel > 0.0f && sideDotVel > 0.0f) || (backDotVel > 0.5f))
                lElb = std::max(lElb, p.elbowAngleOnContact);
            else
                maxLean2L = impl_->bbMaxLean2OnPush;
        }
        lElb = Clamp(lElb, bendElbowsGait, 6.0f);

        float desL2 = p.shoulderL2 + p.hipL2ArmL2 * lHipActualL2;
        if (p.armsOutOnPush)
        {
            add2SideL =
                -0.5f * armsOutOnPushMult * (Clamp(std::fabs(rHipDesiredL2), kArmsOutThresh, 10.0f) - kArmsOutThresh)
                -0.25f * armsOutOnPushMult * (Clamp(std::fabs(lHipDesiredL2), kArmsOutThresh, 10.0f) - kArmsOutThresh)
                -0.5f * armsOutOnPushMult * (Clamp(std::fabs(rHipActualL2), kArmsOutThresh, 10.0f) - kArmsOutThresh)
                -0.25f * armsOutOnPushMult * (Clamp(std::fabs(lHipActualL2), kArmsOutThresh, 10.0f) - kArmsOutThresh);
            desL2 = Clamp(desL2 + add2Lean2 + add2SideL, p.armsOutMinLean2, desL2 - maxLean2L);
        }
        lShL2 = desL2;

        // Right Arm driven by Left Hip
        angleDelta = lHipDesiredL1 - kFudge1 * lHipActualL1 - kA * (kFudge2 * lHipActualL1 - rHipActualL1);
        if (shoulderGain > 0.1f)
            angleDelta += p.shoulderL1 / shoulderGain;
        rShL1 = Clamp(joints_[static_cast<int>(JointId::RightShoulder)].lean1 + shoulderGain * angleDelta, -9.99f, 9.99f);
        rShTw = p.shoulderTwist;

        const float elbDeltaR = lHipDesiredL1 - lHipActualL1;
        rElb = joints_[static_cast<int>(JointId::RightElbow)].lean1 + elbowGain * elbDeltaR;
        if (p.armsOutOnPush)
            rElb += p.armsOutStraightenElbows * (add2Lean2 + add2SideL);

        float maxLean2R = 0.0f;
        if (impl_->bbBendElbowsTimer > 0.0f)
        {
            const Vec3 comVelN = metrics_.comVelRelative.Normalized();
            const float backDotVel = angBodyBack.Dot(comVelN);
            const float sideDotVel = angBodyRight.Dot(comVelN);
            if ((backDotVel > 0.0f && sideDotVel < 0.0f) || (backDotVel > 0.5f))
                rElb = std::max(rElb, p.elbowAngleOnContact);
            else
                maxLean2R = impl_->bbMaxLean2OnPush;
        }
        rElb = Clamp(rElb, bendElbowsGait, 6.0f);

        float desR2 = p.shoulderL2 + p.hipL2ArmL2 * rHipActualL2;
        if (p.armsOutOnPush)
        {
            add2SideR =
                -0.5f * armsOutOnPushMult * (Clamp(std::fabs(lHipDesiredL2), kArmsOutThresh, 10.0f) - kArmsOutThresh)
                -0.25f * armsOutOnPushMult * (Clamp(std::fabs(rHipDesiredL2), kArmsOutThresh, 10.0f) - kArmsOutThresh)
                -0.5f * armsOutOnPushMult * (Clamp(std::fabs(lHipActualL2), kArmsOutThresh, 10.0f) - kArmsOutThresh)
                -0.25f * armsOutOnPushMult * (Clamp(std::fabs(rHipActualL2), kArmsOutThresh, 10.0f) - kArmsOutThresh);
            desR2 = Clamp(desR2 + add2Lean2 + add2SideR, p.armsOutMinLean2, desR2 - maxLean2R);
        }
        rShL2 = desR2;
    }

    // Exact zero-pose blend when calm
    sp0L1 *= 0.5f;
    sp0Tw *= 0.5f;
    sp1L1 = Lerp(sp1L1, 0.0f, blendFactor);
    sp2L1 = Lerp(sp2L1, 0.0f, blendFactor);
    sp3L1 = Lerp(sp3L1, 0.0f, blendFactor);
    sp1Tw = Lerp(sp1Tw, 0.0f, blendFactor);
    sp2Tw = Lerp(sp2Tw, 0.0f, blendFactor);
    sp3Tw = Lerp(sp3Tw, 0.0f, blendFactor);

    lClavL2 = Lerp(lClavL2, 0.0f, blendFactor);
    rClavL2 = Lerp(rClavL2, 0.0f, blendFactor);
    lShL1 = Lerp(lShL1, 0.0f, blendFactor);
    lShL2 = Lerp(lShL2, 0.5f, blendFactor);
    lShTw = Lerp(lShTw, 0.0f, blendFactor);
    lElb  = Lerp(lElb,  0.4f, blendFactor);
    rShL1 = Lerp(rShL1, 0.0f, blendFactor);
    rShL2 = Lerp(rShL2, 0.5f, blendFactor);
    rShTw = Lerp(rShTw, 0.0f, blendFactor);
    rElb  = Lerp(rElb,  0.4f, blendFactor);

    LimbRequest req{};
    req.behaviorId = static_cast<int>(BehaviorId::BodyBalance);
    req.priority = TaskPriority::Balance;
    req.subPriority = 0;

    // Spine0: preserve balancer lean2!
    req.SetJointActive(JointId::Spine0, true);
    req.SetJointLean1(JointId::Spine0, sp0L1);
    req.SetJointTwist(JointId::Spine0, sp0Tw);
    if (!impl_->balancer.active)
        req.SetJointLean2(JointId::Spine0, 0.0f);
    req.SetJointStiffness(JointId::Spine0, p.spineStiffness, p.spineDamping, 1.5f);
    req.SetJointOpposeGravity(JointId::Spine0, 2.0f);

    req.SetJointTarget3Dof(JointId::Spine1, sp1L1, 0.0f, sp1Tw);
    req.SetJointTarget3Dof(JointId::Spine2, sp2L1, 0.0f, sp2Tw);
    req.SetJointTarget3Dof(JointId::Spine3, sp3L1, 0.0f, sp3Tw);
    req.SetJointStiffness(JointId::Spine1, p.spineStiffness, p.spineDamping, 1.5f);
    req.SetJointStiffness(JointId::Spine2, p.spineStiffness, p.spineDamping, 1.5f);
    req.SetJointStiffness(JointId::Spine3, p.spineStiffness, p.spineDamping, 1.5f);
    req.SetJointOpposeGravity(JointId::Spine1, 2.0f);
    req.SetJointOpposeGravity(JointId::Spine2, 2.0f);
    req.SetJointOpposeGravity(JointId::Spine3, 0.0f); // Exact reference: Spine3 has 0 opposeGravity

    // Necks (default zero, overridden if HeadLook is active)
    req.SetJointTarget3Dof(JointId::LowerNeck, 0.0f, 0.0f, 0.0f);
    req.SetJointTarget3Dof(JointId::UpperNeck, 0.0f, 0.0f, 0.0f);
    req.SetJointStiffness(JointId::LowerNeck, p.armStiffness, 1.0f, 1.5f);
    req.SetJointStiffness(JointId::UpperNeck, p.armStiffness, 1.0f, 1.5f);
    req.SetJointOpposeGravity(JointId::LowerNeck, 1.0f);
    req.SetJointOpposeGravity(JointId::UpperNeck, 1.0f);

    // Arms: exact stiffness/damping & ZERO opposeGravity on Shoulder/Elbow/Wrist (Clavicles = 2.0f)
    const float elbowFreq = p.armStiffness * 0.9f;
    const float elbowStr = elbowFreq * elbowFreq;
    const float elbowDamp = 2.0f * elbowFreq * (p.armDamping * 0.8f);

    req.SetJointTarget3Dof(JointId::LeftClavicle, 0.0f, lClavL2, 0.0f);
    req.SetJointTarget3Dof(JointId::LeftShoulder, lShL1, lShL2, lShTw);
    req.SetJointTarget1Dof(JointId::LeftElbow, lElb);
    req.SetJointTarget3Dof(JointId::LeftWrist, 0.0f, 0.0f, 0.0f);

    req.SetJointTarget3Dof(JointId::RightClavicle, 0.0f, rClavL2, 0.0f);
    req.SetJointTarget3Dof(JointId::RightShoulder, rShL1, rShL2, rShTw);
    req.SetJointTarget1Dof(JointId::RightElbow, rElb);
    req.SetJointTarget3Dof(JointId::RightWrist, 0.0f, 0.0f, 0.0f);

    req.SetMaskStiffness(kMaskArms, p.armStiffness, p.armDamping);
    req.SetJointStiffness(JointId::LeftClavicle, 9.0f, 1.0f);
    req.SetJointStiffness(JointId::RightClavicle, 9.0f, 1.0f);
    req.SetJointMuscle(JointId::LeftElbow, elbowStr, elbowDamp);
    req.SetJointMuscle(JointId::RightElbow, elbowStr, elbowDamp);

    req.SetMaskOpposeGravity(kMaskArms, 0.0f);
    req.SetJointOpposeGravity(JointId::LeftClavicle, 2.0f);
    req.SetJointOpposeGravity(JointId::RightClavicle, 2.0f);

    req.SetMaskActive(kMaskUpperBody, true);
    arbitrator_.Submit(req);
}

// =============================================================================
// Main Per-Tick Orchestration Pipeline
// =============================================================================

void ProceduralCharacter::Step(IPhysicsAdapter& physics, float dt)
{
    const float safeDt = Clamp(dt, 1.0e-4f, 0.05f);
    simTime_ += safeDt;
    ++tickCount_;

    RefreshFromPhysics(physics);
    ComputeWholeBodyMetrics(physics);

    arbitrator_.BeginTick();
    postureConfig_.overrideFootSupport = false;
    postureConfig_.leftHandGrounded = false;
    postureConfig_.rightHandGrounded = false;
    postureConfig_.footUsesCanonicalAxes = impl_->legCanonicalAxes;
    impl_->footSlipMult = 1.0f;

    // Reset per-tick stiffness scaling (BallisticReaction sets it explicitly when active)
    for (int j = 0; j < kJointCount; ++j)
    {
        JointActuatorState& a = effectors_.ActuatorByIndex(j);
        a.strengthScale = 1.0f;
        a.dampingScale = 1.0f;
        a.muscleStiffnessScale = 1.0f;
    }

    const Vec3 up = metrics_.upAxis;
    const Vec3 bodyRight = impl_->canonicalComFrame.right;
    const Vec3 bodyUp = impl_->canonicalComFrame.forward;
    const Vec3 bodyBack = impl_->canonicalComFrame.up;
    const Vec3 bodyFwd = -bodyBack;
    const Vec3 floorVel = physics.GetFloorVelocity();

    // Behavior 14: RelaxAll
    if (impl_->relaxAllActive)
    {
        if (impl_->legSelfCollisionDisabled)
        {
            physics.SetLegSelfCollisionEnabled(true);
            impl_->legSelfCollisionDisabled = false;
        }
        LimbRequest req{};
        req.behaviorId = static_cast<int>(BehaviorId::RelaxAll);
        req.priority = TaskPriority::Reflex;
        req.subPriority = 7;
        req.mask = kMaskAll;
        req.SetMaskActive(kMaskAll, false);
        req.SetMaskOpposeGravity(kMaskAll, 0.0f);
        arbitrator_.Submit(req);
    }

    // Behavior 12: ActivePose
    if (impl_->activePoseActive && animPose_.valid)
    {
        const ActivePoseParams& p = impl_->activePose;
        LimbRequest req{};
        req.behaviorId = static_cast<int>(BehaviorId::ActivePose);
        req.priority = TaskPriority::ActivePose;
        req.mask = p.mask;
        req.SetMaskActive(p.mask, true);
        req.SetMaskStiffness(p.mask, p.stiffness, p.damping);
        req.SetMaskOpposeGravity(p.mask, p.gravityCompensation);

        for (int j = 0; j < kJointCount; ++j)
        {
            if ((p.mask & (1u << static_cast<uint32_t>(j))) == 0)
                continue;
            const SwingTwistAngles& a = animPose_.jointAngles[j];
            req.goals[j].setAngles = true;
            req.goals[j].lean1 = a.lean1;
            req.goals[j].lean2 = a.lean2;
            req.goals[j].twist = a.twist;
            if (p.useVelocityFeedforward)
            {
                const SwingTwistAngles& v = animPose_.jointAngularVelocities[j];
                req.goals[j].setVelocities = true;
                req.goals[j].lean1Vel = v.lean1;
                req.goals[j].lean2Vel = v.lean2;
                req.goals[j].twistVel = v.twist;
            }
        }
        arbitrator_.Submit(req);
    }

    // Behavior 1: DynamicBalancer
    if (impl_->balancer.active)
    {
        if (impl_->balancerPendingActivate || !impl_->balancer.initialized)
        {
            impl_->balancer.Activate(
                impl_->balancerParams,
                rig_,
                parts_,
                impl_->initialPartTransforms,
                joints_,
                impl_->leftKneeRestMat,
                impl_->rightKneeRestMat,
                metrics_,
                impl_->canonicalComFrame,
                floorVel,
                effectors_);
            impl_->balancerPendingActivate = false;

            if (!impl_->legSelfCollisionDisabled)
            {
                physics.SetLegSelfCollisionEnabled(false);
                impl_->legSelfCollisionDisabled = true;
            }
        }

        bool stepIncremented = false;
        bool justFailed = false;
        impl_->balancer.Step(
            impl_->balancerParams,
            rig_,
            parts_,
            joints_,
            impl_->leftKneeRestMat,
            impl_->rightKneeRestMat,
            metrics_,
            impl_->canonicalComFrame,
            floorVel,
            impl_->staggerActive,
            safeDt,
            physics,
            effectors_,
            postureConfig_,
            arbitrator_,
            diagnostics_,
            stepIncremented,
            justFailed);

        if (stepIncremented)
        {
            EmitEvent({
                BehaviorEventType::StepTaken,
                static_cast<int>(BehaviorId::DynamicBalancer),
                impl_->balancer.footState.numOfSteps,
                static_cast<float>(diagnostics_.stepPhase),
                metrics_.capturePoint
            });
        }
        if (justFailed)
        {
            if (impl_->legSelfCollisionDisabled)
            {
                physics.SetLegSelfCollisionEnabled(true);
                impl_->legSelfCollisionDisabled = false;
            }
            EmitEvent({
                BehaviorEventType::BalanceFailed,
                static_cast<int>(BehaviorId::DynamicBalancer),
                static_cast<int>(impl_->balancer.failReason),
                metrics_.pelvisHeightAboveGround,
                metrics_.comVel
            });
            if (impl_->balancerParams.autoTriggerCatchFallOnFail &&
                !impl_->catchFallActive &&
                !impl_->bodyBalanceActive &&
                !impl_->braceActive &&
                !impl_->ballisticActive)
            {
                CatchFallParams cf{};
                cf.start = true;
                Configure(cf);
            }
        }
    }
    else if (impl_->legSelfCollisionDisabled)
    {
        physics.SetLegSelfCollisionEnabled(true);
        impl_->legSelfCollisionDisabled = false;
    }

    // Behavior 2: BodyBalance
    if (impl_->bodyBalanceActive)
        StepBodyBalance(physics, safeDt);

    // Behavior 5: BraceForImpact (higher priority than BodyBalance)
    if (impl_->braceActive)
        StepBraceForImpact(physics, safeDt);

    // Behavior 4: BallisticReaction (Shot + ReachForWound)
    if (impl_->ballisticActive)
        StepBallisticReaction(physics, safeDt);

    // Behavior 6: StaggerFall
    if (impl_->staggerActive)
        StepStaggerFall(physics, safeDt);

    // Behavior 10: Explicit SpineTwist
    if (impl_->spineTwistActive)
        StepSpineTwist(safeDt, false, impl_->spineTwist, TaskPriority::Defensive, 1);

    // Behavior 3: CatchFall
    if (impl_->catchFallActive)
        StepCatchFall(physics, safeDt);

    // Behavior 9: Explicit HeadLook (highest neck/head priority)
    if (impl_->headLookActive)
        StepHeadLook(safeDt, false, impl_->headLook, TaskPriority::Reflex, 4);

    // Behavior 8: ArmWindmill
    if (impl_->windmillActive)
    {
        const ArmWindmillParams& p = impl_->windmill;
        float dirSign = 1.0f;
        if (p.adaptiveDirection)
        {
            const float pitchRate = metrics_.comAngVel.Dot(bodyRight);
            dirSign = (pitchRate >= 0.0f) ? 1.0f : -1.0f;
        }
        impl_->windmillPhase += dirSign * p.angularSpeed * safeDt;

        LimbRequest req{};
        req.behaviorId = static_cast<int>(BehaviorId::ArmWindmill);
        req.priority = TaskPriority::ArmAction;

        auto driveArm = [&](bool isLeft, float radius, float phaseOffset) {
            const float phase = impl_->windmillPhase + phaseOffset;
            const float sideSign = isLeft ? 1.0f : -1.0f;
            const JointId shId = isLeft ? JointId::LeftShoulder : JointId::RightShoulder;
            const Vec3 shPos = joints_[static_cast<int>(shId)].worldAnchor;
            const Vec3 target = shPos +
                bodyRight * (-sideSign * 0.25f) +
                bodyFwd * (std::cos(phase) * radius) +
                up * (std::sin(phase) * radius);

            detail::ExactArmIkOptions opt{};
            opt.isLeft = isLeft;
            opt.targetWorld = target;
            opt.dragReduction = 0.5f;
            opt.clavicleMode = detail::ClavicleMatchMode::UsingTwist;
            opt.muscleStrengthOverride = p.armStiffness * p.armStiffness;
            opt.muscleDampingOverride = 2.0f * p.armStiffness * p.armDamping;
            detail::ApplyExactArmIk(
                opt, rig_, parts_, joints_, effectors_,
                isLeft ? impl_->leftElbowRestMat : impl_->rightElbowRestMat, req);
            const JointMask m = isLeft ? kMaskLeftArm : kMaskRightArm;
            req.SetMaskActive(m, true);
            req.SetMaskStiffness(m, p.armStiffness, p.armDamping);
            req.SetMaskOpposeGravity(m, 1.0f);
        };

        if (p.useLeftArm)  driveArm(true, p.leftRadius, 0.0f);
        if (p.useRightArm) driveArm(false, p.rightRadius, kPi);
        arbitrator_.Submit(req);
    }

    // Behavior 11: PointArm
    if (impl_->pointArmActive)
    {
        const PointArmParams& p = impl_->pointArm;
        LimbRequest req{};
        req.behaviorId = static_cast<int>(BehaviorId::PointArm);
        req.priority = TaskPriority::ArmAction;

        auto driveArm = [&](bool isLeft) {
            detail::ExactArmIkOptions opt{};
            opt.isLeft = isLeft;
            opt.targetWorld = p.targetWorld;
            opt.twist = p.elbowTwist;
            opt.dragReduction = 0.5f;
            opt.clavicleMode = detail::ClavicleMatchMode::Proportional;
            opt.muscleStrengthOverride = p.armStiffness * p.armStiffness;
            opt.muscleDampingOverride = 2.0f * p.armStiffness * p.armDamping;
            detail::ApplyExactArmIk(
                opt, rig_, parts_, joints_, effectors_,
                isLeft ? impl_->leftElbowRestMat : impl_->rightElbowRestMat, req);
            if (p.pointHandAtTarget)
                req.SetJointTarget3Dof(isLeft ? JointId::LeftWrist : JointId::RightWrist, 0.0f, 0.0f, 0.0f);
            const JointMask m = isLeft ? kMaskLeftArm : kMaskRightArm;
            req.SetMaskActive(m, true);
            req.SetMaskStiffness(m, p.armStiffness, p.armDamping, 1.5f);
            req.SetMaskOpposeGravity(m, 1.0f);
        };

        if (p.useLeftArm)  driveArm(true);
        if (p.useRightArm) driveArm(false);
        arbitrator_.Submit(req);
    }

    // Behavior 7: HighFall
    if (impl_->highFallActive)
    {
        impl_->highFallTimer += safeDt;
        const HighFallParams& p = impl_->highFall;
        const float heightAboveGround = metrics_.pelvisHeightAboveGround;
        const float fallSpeed = -metrics_.comVel.Dot(up);

        if (heightAboveGround < p.prepareLandingHeight && fallSpeed > 1.5f)
        {
            EmitEvent({BehaviorEventType::HighFallLanding, static_cast<int>(BehaviorId::HighFall), 0, heightAboveGround, metrics_.comVel});
            if (p.autoTriggerCatchFall && !impl_->catchFallActive)
            {
                CatchFallParams cf{};
                cf.start = true;
                cf.armStiffness = 15.0f;
                Configure(cf);
            }
        }

        LimbRequest req{};
        req.behaviorId = static_cast<int>(BehaviorId::HighFall);
        req.priority = TaskPriority::Defensive;
        req.subPriority = -1;

        const float t = impl_->highFallTimer;
        req.SetJointTarget3Dof(JointId::LeftShoulder, 0.8f + 0.55f * std::sin(t * p.armWindmillSpeed), 0.55f, -0.3f);
        req.SetJointTarget1Dof(JointId::LeftElbow, 0.9f + 0.35f * std::cos(t * p.armWindmillSpeed));
        req.SetJointTarget3Dof(JointId::RightShoulder, 0.8f - 0.55f * std::sin(t * p.armWindmillSpeed), 0.55f, -0.3f);
        req.SetJointTarget1Dof(JointId::RightElbow, 0.9f - 0.35f * std::cos(t * p.armWindmillSpeed));

        const float pedalL = std::sin(t * p.legPedalSpeed);
        req.SetJointTarget3Dof(JointId::LeftHip, 0.45f + 0.35f * pedalL, 0.12f, 0.0f);
        req.SetJointTarget1Dof(JointId::LeftKnee, -0.75f - 0.35f * pedalL);
        req.SetJointTarget3Dof(JointId::RightHip, 0.45f - 0.35f * pedalL, 0.12f, 0.0f);
        req.SetJointTarget1Dof(JointId::RightKnee, -0.75f + 0.35f * pedalL);

        req.SetJointTarget3Dof(JointId::Spine0, 0.15f, 0.0f, 0.0f);
        req.SetJointTarget3Dof(JointId::Spine1, 0.18f, 0.0f, 0.0f);
        req.SetJointTarget3Dof(JointId::Spine2, 0.18f, 0.0f, 0.0f);
        req.SetJointTarget3Dof(JointId::LowerNeck, -0.25f, 0.0f, 0.0f);
        req.SetJointTarget3Dof(JointId::UpperNeck, -0.20f, 0.0f, 0.0f);

        req.SetMaskActive(kMaskAll, true);
        req.SetMaskStiffness(kMaskAll, p.bodyStiffness, 0.9f);
        req.SetMaskOpposeGravity(kMaskAll, 0.25f);
        arbitrator_.Submit(req);
    }

    // Behavior 13: StayUpright
    if (impl_->stayUprightActive && !impl_->relaxAllActive)
    {
        const StayUprightParams& p = impl_->stayUpright;
        const BodyPartState& pelvis = parts_[static_cast<int>(BodyPartId::Pelvis)];
        const Vec3 tiltAxis = bodyUp.Cross(up);
        const float sinAngle = tiltAxis.Length();
        Vec3 uprightTorque{};
        if (sinAngle > kEpsilon)
        {
            const float angle = SafeAsin(sinAngle);
            uprightTorque = (tiltAxis / sinAngle) * (angle * p.torqueStrength);
        }
        const Vec3 horizAngVel = pelvis.angularVelocity - up * pelvis.angularVelocity.Dot(up);
        uprightTorque -= horizAngVel * p.torqueDamping;
        uprightTorque = uprightTorque.ClampedLength(p.maxTorque);
        physics.ApplyPartTorque(static_cast<int>(BodyPartId::Pelvis), uprightTorque);
        if (p.applyToSpineAlso)
            physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine2), uprightTorque * 0.45f);
    }

    // =========================================================================
    // Post-Step Pipeline (Exact order matching reference postStep):
    //   1. LimbArbitrator Resolve & EffectorController CommitToPhysics
    //   2. Foot Slip Twist Compensation (60.0, 10.0, footSlipMult)
    //   3. ZMP Posture Gravity Compensation (0.05, 0.15)
    //   4. 1-DOF Soft-Limit Braking Springs
    //   5. Diagnostic Telemetry Snapshot
    // =========================================================================
    arbitrator_.Resolve(rig_, effectors_);
    const int clampedJoints = effectors_.CommitToPhysics(rig_, physics, safeDt);

    if (impl_->balancer.active && !impl_->balancer.failed && !impl_->relaxAllActive)
    {
        auto applyFootTwistComp = [&](BodyPartId footId, float& startTwist, bool& orientInit, bool prevCol) {
            const BodyPartState& foot = parts_[static_cast<int>(footId)];
            if (!foot.HasExternalContact())
                return;

            const Vec3 xAxis(1.0f, 0.0f, 0.0f);
            const Vec3 otherHoriz = up.Cross(xAxis);
            const Vec3 footUp = detail::GetFootUpCanonical(foot.worldTransform, impl_->legCanonicalAxes);
            const Vec3 footBack = detail::GetFootBackCanonical(foot.worldTransform, impl_->legCanonicalAxes);

            const float height = std::max(0.0f, up.Dot(footUp));
            const float x = footBack.Dot(xAxis);
            const float y = footBack.Dot(otherHoriz);
            const float twist = std::atan2(x, y);
            const float twistVel = foot.angularVelocity.Dot(up);

            if (!prevCol || !orientInit)
            {
                startTwist = twist;
                orientInit = true;
            }

            float dif = twist - startTwist;
            if (dif > kPi) dif -= kTwoPi;
            if (dif < -kPi) dif += kTwoPi;

            // The torque is held for the whole step and comes from this step's velocity, so past
            // I / dt the damping overshoots and the foot's yaw rattles harder every step. Keep both
            // gains within what the foot's own yaw inertia can take.
            const Vec3 upLocal = foot.worldTransform.InverseTransformVector(up);
            const float yawInertia = upLocal.x * upLocal.x * foot.angularInertia.x +
                                     upLocal.y * upLocal.y * foot.angularInertia.y +
                                     upLocal.z * upLocal.z * foot.angularInertia.z;
            const float twistDamping = std::min(10.0f, 0.5f * yawInertia / safeDt);
            const float twistStiffness = std::min(60.0f, 0.25f * yawInertia / (safeDt * safeDt));
            const float scale = Clamp(60.0f * safeDt, 1.0f, 60.0f);
            const Vec3 torque = up * (((dif * twistStiffness - twistVel * twistDamping) * height * impl_->footSlipMult) / scale);
            physics.ApplyPartTorque(static_cast<int>(footId), torque);
        };

        applyFootTwistComp(BodyPartId::LeftFoot, impl_->fscLeftTwist, impl_->footLOrientInit, impl_->prevLeftFootExt);
        applyFootTwistComp(BodyPartId::RightFoot, impl_->fscRightTwist, impl_->footROrientInit, impl_->prevRightFootExt);
    }

    impl_->prevLeftFootExt = parts_[static_cast<int>(BodyPartId::LeftFoot)].HasExternalContact();
    impl_->prevRightFootExt = parts_[static_cast<int>(BodyPartId::RightFoot)].HasExternalContact();

    const bool useLeftSupport = postureConfig_.overrideFootSupport
        ? postureConfig_.leftFootGroundedOverride
        : parts_[static_cast<int>(BodyPartId::LeftFoot)].HasAnyContact();
    const bool useRightSupport = postureConfig_.overrideFootSupport
        ? postureConfig_.rightFootGroundedOverride
        : parts_[static_cast<int>(BodyPartId::RightFoot)].HasAnyContact();
    Vec3 zmpForPosture = metrics_.zmpPoint;
    if (useLeftSupport || useRightSupport)
    {
        const Mat34* lfTm = useLeftSupport ? &parts_[static_cast<int>(BodyPartId::LeftFoot)].worldTransform : nullptr;
        const Mat34* rfTm = useRightSupport ? &parts_[static_cast<int>(BodyPartId::RightFoot)].worldTransform : nullptr;
        EvaluateFootRectSupport(metrics_.comPos, lfTm, rfTm, 0.05f, 0.15f, up, &zmpForPosture);
    }

    float gravTorqueSum = 0.0f;
    if (!impl_->relaxAllActive)
    {
        gravTorqueSum = postureController_.Apply(
            rig_, parts_, joints_,
            metrics_.comPos, zmpForPosture,
            physics.GetGravity(), floorVel,
            postureConfig_, effectors_, physics);
    }

    float softLimitSum = 0.0f;
    const float comAngSpeed = metrics_.comAngVel.Length();
    for (const SoftLimit1Dof& sl : softLimits_)
    {
        const int jIdx = static_cast<int>(sl.GetJointId());
        softLimitSum += sl.Tick(rig_, parts_, joints_[jIdx], comAngSpeed, physics);
    }

    diagnostics_.simulationTime = simTime_;
    diagnostics_.tickIndex = tickCount_;
    diagnostics_.comPos = metrics_.comPos;
    diagnostics_.comVel = metrics_.comVel;
    diagnostics_.capturePoint = metrics_.capturePoint;
    diagnostics_.zmpPoint = zmpForPosture;
    diagnostics_.supportMargin = metrics_.supportMargin;
    diagnostics_.pelvisHeight = metrics_.pelvisHeightAboveGround;
    diagnostics_.headHeight = metrics_.headHeightAboveGround;
    diagnostics_.uprightDot = metrics_.uprightDot;
    if (!impl_->balancer.active)
    {
        diagnostics_.stepPhase = impl_->balancer.failed ? BalanceStepPhase::Failed : BalanceStepPhase::Standing;
        diagnostics_.failReason = impl_->balancer.failReason;
    }
    diagnostics_.leftFootGrounded = metrics_.leftFootGrounded;
    diagnostics_.rightFootGrounded = metrics_.rightFootGrounded;
    diagnostics_.leftFootPos = parts_[static_cast<int>(BodyPartId::LeftFoot)].worldTransform.pos;
    diagnostics_.rightFootPos = parts_[static_cast<int>(BodyPartId::RightFoot)].worldTransform.pos;
    diagnostics_.gravityCompTorqueSum = gravTorqueSum;
    diagnostics_.softLimitTorqueSum = softLimitSum;
    diagnostics_.clampedJointCount = clampedJoints;
    for (int i = 0; i < kLimbCount; ++i)
        diagnostics_.limbOwnerBehavior[i] = arbitrator_.GetLimbOwnerBehavior(static_cast<LimbId>(i));
}

} // namespace ppa
