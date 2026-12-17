#include "BehaviorInternal.h"

#include <algorithm>
#include <cmath>

namespace ppa
{

namespace detail
{

void ApplyExactArmIk(
    const ExactArmIkOptions& opt,
    const RigDefinition& rig,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const EffectorController& effectors,
    const Mat34& elbowRestMat,
    LimbRequest& req)
{
    const float sideDir = opt.isLeft ? 1.0f : -1.0f;
    const JointId clId = opt.isLeft ? JointId::LeftClavicle : JointId::RightClavicle;
    const JointId shId = opt.isLeft ? JointId::LeftShoulder : JointId::RightShoulder;
    const JointId elId = opt.isLeft ? JointId::LeftElbow : JointId::RightElbow;
    const JointId wrId = opt.isLeft ? JointId::LeftWrist : JointId::RightWrist;
    const BodyPartId clPartId = opt.isLeft ? BodyPartId::LeftClavicle : BodyPartId::RightClavicle;
    const BodyPartId handPartId = opt.isLeft ? BodyPartId::LeftHand : BodyPartId::RightHand;

    const BodyPartState& clavState = parts[static_cast<int>(clPartId)];
    const BodyPartState& handState = parts[static_cast<int>(handPartId)];

    PartKinematics rootPart{clavState.worldTransform, clavState.linearVelocity, clavState.angularVelocity};
    PartKinematics endPart{handState.worldTransform, handState.linearVelocity, handState.angularVelocity};

    JointSnapshot3Dof shoulderSnap = MakeSnapshot3Dof(
        rig.GetJoint(shId), joints[static_cast<int>(shId)], effectors.Actuator(shId));
    JointSnapshot1Dof elbowSnap = MakeSnapshot1Dof(
        rig.GetJoint(elId), joints[static_cast<int>(elId)], effectors.Actuator(elId));
    JointSnapshot3Dof wristSnap = MakeSnapshot3Dof(
        rig.GetJoint(wrId), joints[static_cast<int>(wrId)], effectors.Actuator(wrId));

    if (opt.muscleStrengthOverride > 0.0f)
        shoulderSnap.muscleStrength = opt.muscleStrengthOverride;
    if (opt.muscleDampingOverride > 0.0f)
        shoulderSnap.muscleDamping = opt.muscleDampingOverride;

    Vec3 targetCopy = opt.targetWorld;
    LimbIkParams ikIn{};
    ikIn.rootJoint = &shoulderSnap;
    ikIn.hingeJoint = &elbowSnap;
    ikIn.rootPart = &rootPart;
    ikIn.endPart = &endPart;
    ikIn.restHingeInRootChild = &elbowRestMat;
    ikIn.target = &targetCopy;
    ikIn.targetVelocity = opt.useTargetVel ? &opt.targetVel : nullptr;
    ikIn.useTargetVelocity = opt.useTargetVel;
    ikIn.twist = opt.twist;
    ikIn.dragReduction = opt.dragReduction;
    ikIn.maxReachDistance = opt.maxReachDistance;
    ikIn.blend = 1.0f;
    ikIn.straightness = opt.straightness;
    ikIn.maxSpeed = opt.maxSpeed;
    ikIn.sideDirection = sideDir;
    ikIn.hingeDirection = 1.0f;
    ikIn.advancedIk = opt.advancedIk;

    LimbIkResult ikOut{};
    ikOut.rootJoint = shoulderSnap;
    ikOut.hingeJoint = elbowSnap;
    SolveLimbIK(ikIn, ikOut);

    if (opt.clampElbowMax)
        ikOut.hingeJoint.desiredAngle = std::min(ikOut.hingeJoint.desiredAngle, opt.maxElbowAngle);

    req.SetJointTarget3Dof(shId, ikOut.rootJoint.desiredLean1, ikOut.rootJoint.desiredLean2, ikOut.rootJoint.desiredTwist);
    req.SetJointTarget1Dof(elId, ikOut.hingeJoint.desiredAngle);

    if (opt.clavicleMode == ClavicleMatchMode::UsingTwist)
    {
        bool setTw = false;
        float clavTw = 0.0f;
        MatchClavicleToShoulderUsingTwist(rig.GetJoint(shId), ikOut.rootJoint.desiredLean1, setTw, clavTw);
        if (setTw)
            req.SetJointTwist(clId, clavTw);
    }
    else if (opt.clavicleMode == ClavicleMatchMode::Proportional)
    {
        float cL1 = 0.0f, cL2 = 0.0f;
        MatchClavicleToShoulder(
            rig.GetJoint(clId), rig.GetJoint(shId),
            ikOut.rootJoint.desiredLean1, ikOut.rootJoint.desiredLean2,
            cL1, cL2);
        req.SetJointLean1(clId, cL1);
        req.SetJointLean2(clId, cL2);
    }

    if (opt.solveWrist)
    {
        Vec3 elbowPos{};
        ComputeLimbHingeWorldPos(elbowPos, ikOut.rootJoint, ikOut.hingeJoint, sideDir);
        SolveWristSurfaceIK(
            opt.wristTarget,
            opt.wristNormal,
            elbowPos,
            ikOut.rootJoint,
            wristSnap,
            sideDir,
            opt.wristUseActualAngles,
            opt.wristTwistLimit);
        req.SetJointTarget3Dof(wrId, wristSnap.desiredLean1, wristSnap.desiredLean2, wristSnap.desiredTwist);
    }
}

void ApplyAntiSpinAroundVerticalAxis(
    float zAxisSpinReduction,
    const WholeBodyMetrics& metrics,
    IPhysicsAdapter& physics)
{
    const float clampRed = Clamp(zAxisSpinReduction, 0.0f, 1.0f);
    if (clampRed <= kFloatEps)
        return;

    const Vec3 axis = metrics.upAxis.Normalized({0.0f, 0.0f, 1.0f});
    const float currRotOntoUp = metrics.comAngVel.Dot(axis);
    const Vec3 torque = axis * (-metrics.totalMass * 0.2f * currRotOntoUp * clampRed);

    physics.ApplyPartTorque(static_cast<int>(BodyPartId::Pelvis), torque);
    physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine0), torque);
    physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine1), torque);
    physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine2), torque);
    physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine3), torque);
}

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
    bool allowTimedBrace)
{
    const Vec3 dir = (target - chestPos).Normalized();
    const float speedTowards = dir.Dot(comVel - targetVel);
    const float dist = (target - chestPos).Length();
    const float blend = Clamp(2.0f * dt, 0.0f, 1.0f);

    const float tempDist = std::max(0.1f, dist - speedTowards * targetPredictionTime);
    distanceToTarget = std::min(tempDist, distanceToTarget * (1.0f - blend) + tempDist * blend);

    const float extraDist = doBrace ? 0.1f : 0.0f;
    doBrace = (distanceToTarget < (braceDistance + extraDist));
    if (overrideBraceDecision != nullptr)
        doBrace = *overrideBraceDecision;

    shouldBrace = doBrace;
    if (shouldBrace && braceTime < -99.0f)
        braceTime = minBraceTime;

    if (!shouldBrace && braceTime > 0.0f && allowTimedBrace)
        doBrace = true;

    if (!doBrace)
        backwardsBraceTimer = 0.0f;

    backwardsBraceTimer += dt;
    if (backwardsBraceTimer < timeToBackwardsBrace)
    {
        const Vec3 toTargetLvl = LevelVector(target - comPos, upAxis, 0.0f);
        const float targetForwards = -bodyBack.Dot(toTargetLvl);
        if (targetForwards < 0.0f)
            doBrace = false;
    }
}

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
    FastRng& rng)
{
    const bool wasReachingLeft = braceLeft;
    const bool wasReachingRight = braceRight;
    const bool wasNotReaching = !braceLeft && !braceRight;

    if (doBrace)
    {
        if (braceTime > 0.0f)
            braceTime -= dt;

        constexpr float kOneHandAngle = 0.25f;
        const Mat34& sp2Tm = parts[static_cast<int>(BodyPartId::Spine2)].worldTransform;
        const Vec3 bodyLeftLvl = LevelVector(GetPartLeftCanonical(sp2Tm, torsoCanonical), upAxis, 0.0f).Normalized();

        // Left arm acceptance angle with hysteresis
        const Vec3 lShToTarget = LevelVector(target - joints[static_cast<int>(JointId::LeftShoulder)].worldAnchor, upAxis, 0.0f).Normalized();
        float sideAngle = SafeAcos(bodyLeftLvl.Dot(lShToTarget));
        float test = (kPi - kOneHandAngle) - sideAngle;
        if (!braceLeft && test > 0.2f)
            braceLeft = true;
        else if (braceLeft && test < -0.2f)
            braceLeft = false;

        // Right arm acceptance angle with hysteresis
        const Vec3 rShToTarget = LevelVector(target - joints[static_cast<int>(JointId::RightShoulder)].worldAnchor, upAxis, 0.0f).Normalized();
        sideAngle = SafeAcos(bodyLeftLvl.Dot(rShToTarget));
        test = sideAngle - kOneHandAngle;
        if (!braceRight && test > 0.2f)
            braceRight = true;
        else if (braceRight && test < -0.2f)
            braceRight = false;
    }
    else
    {
        braceLeft = false;
        braceRight = false;
        braceTime = -100.0f;
    }

    if (wasNotReaching || (wasReachingLeft && braceRight && !braceLeft) || (wasReachingRight && braceLeft && !braceRight))
        handsDelay = rng.NextRanged(handsDelayMin, handsDelayMax);

    if (braceRight && braceLeft)
    {
        if (wasNotReaching)
        {
            const float lDist = (target - joints[static_cast<int>(JointId::LeftWrist)].worldAnchor).Length();
            const float rDist = (target - joints[static_cast<int>(JointId::RightWrist)].worldAnchor).Length();
            delayLeftHand = (lDist > rDist);
        }
        braceLeft = (handsDelay < 0.0f || !delayLeftHand);
        braceRight = (handsDelay < 0.0f || delayLeftHand);
    }

    if (handsDelay >= 0.0f)
        handsDelay -= dt;

    if (!doBrace)
    {
        handsDelay = 0.0f;
        leftHandSeparation = rng.NextRanged(0.17f, 0.40f);
        rightHandSeparation = rng.NextRanged(0.17f, 0.40f);
    }
}

static Vec3 SolveSingleBraceArm(
    bool isLeft,
    const Vec3& desiredReachTarget,
    const Vec3& desiredHandTarget,
    float maxArmLength,
    float armTwist,
    float armStiffness,
    const RigDefinition& rig,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const EffectorController& effectors,
    const Mat34& elbowRestMat,
    LimbRequest& req)
{
    const JointId clId = isLeft ? JointId::LeftClavicle : JointId::RightClavicle;
    const JointId shId = isLeft ? JointId::LeftShoulder : JointId::RightShoulder;
    const JointId wrId = isLeft ? JointId::LeftWrist : JointId::RightWrist;
    const BodyPartId clPartId = isLeft ? BodyPartId::LeftClavicle : BodyPartId::RightClavicle;
    const BodyPartId faPartId = isLeft ? BodyPartId::LeftForearm : BodyPartId::RightForearm;
    const BodyPartId handPartId = isLeft ? BodyPartId::LeftHand : BodyPartId::RightHand;

    const Vec3 shoulderPos = joints[static_cast<int>(shId)].worldAnchor;
    Vec3 reachTarget = desiredReachTarget - shoulderPos;
    const float mag = reachTarget.Length();
    reachTarget.NormalizeInPlace();

    const BodyPartState& handState = parts[static_cast<int>(handPartId)];
    const BodyPartState& forearmState = parts[static_cast<int>(faPartId)];

    const float extension = handState.HasExternalContact() ? 0.05f : 0.0f;
    reachTarget = shoulderPos + reachTarget * std::min(mag + extension, maxArmLength);

    ExactArmIkOptions ikOpt{};
    ikOpt.isLeft = isLeft;
    ikOpt.targetWorld = reachTarget;
    ikOpt.twist = armTwist;
    ikOpt.dragReduction = 1.0f;
    ikOpt.useTargetVel = true;
    ikOpt.targetVel = parts[static_cast<int>(clPartId)].linearVelocity;
    ikOpt.clavicleMode = ClavicleMatchMode::UsingTwist;
    ikOpt.muscleStrengthOverride = armStiffness * armStiffness;
    ikOpt.muscleDampingOverride = 2.0f * armStiffness;

    // Reset clavicle lean1/lean2 to 0 so DefaultArms values do not linger
    req.SetJointLean1(clId, 0.0f);
    req.SetJointLean2(clId, 0.0f);

    const bool handCollided = handState.HasExternalContact();
    const bool forearmCollided = forearmState.HasExternalContact();
    if (handCollided || forearmCollided)
    {
        const Vec3 handNorm = handCollided ? handState.lastContactNormal : forearmState.lastContactNormal;
        ikOpt.solveWrist = true;
        ikOpt.wristTarget = reachTarget;
        ikOpt.wristNormal = handNorm;
        ikOpt.wristUseActualAngles = true;
        ikOpt.wristTwistLimit = 1.0f;
        ApplyExactArmIk(ikOpt, rig, parts, joints, effectors, elbowRestMat, req);
    }
    else
    {
        const Vec3 handPos = handState.worldTransform.pos;
        const Vec3 shoulder2Target = desiredHandTarget - shoulderPos;
        const Vec3 hand2Target = desiredHandTarget - handPos;
        const float hand2TargetLen = hand2Target.Length();
        const bool handNotPastTarget = (hand2Target.Dot(shoulder2Target) > 0.0f);

        if (hand2TargetLen < 0.8f && hand2TargetLen > 0.05f && handNotPastTarget)
        {
            const Vec3 handNorm = (handPos - desiredHandTarget).Normalized();
            ikOpt.solveWrist = true;
            ikOpt.wristTarget = reachTarget;
            ikOpt.wristNormal = handNorm;
            ikOpt.wristUseActualAngles = true;
            ikOpt.wristTwistLimit = 1.0f;
            ApplyExactArmIk(ikOpt, rig, parts, joints, effectors, elbowRestMat, req);

            if (hand2TargetLen > 0.5f)
            {
                const float blend = Clamp(1.0f - (0.8f - hand2TargetLen) / 0.3f, 0.0f, 1.0f);
                const int wrIdx = static_cast<int>(wrId);
                req.goals[wrIdx].lean1 = Lerp(req.goals[wrIdx].lean1, 0.4f, blend);
                req.goals[wrIdx].lean2 = Lerp(req.goals[wrIdx].lean2, -0.4f, blend);
                req.goals[wrIdx].twist = Lerp(req.goals[wrIdx].twist, 1.0f, blend);
            }
        }
        else
        {
            ApplyExactArmIk(ikOpt, rig, parts, joints, effectors, elbowRestMat, req);
            req.SetJointTarget3Dof(wrId, 0.4f, -0.4f, 1.0f);
        }
    }

    return reachTarget;
}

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
    Vec3& outRightHandPos)
{
    outLeftHandPos = Vec3::Zero();
    outRightHandPos = Vec3::Zero();

    const Vec3 up = metrics.upAxis;
    Vec3 armsBracePos = target;
    const Vec3 hipPos = parts[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos;
    Vec3 toTarget = armsBracePos - hipPos;
    const Vec3 rightOffset = toTarget.Cross(up).Normalized();

    // Absorption offset along approach vector
    const Vec3 chestPos = parts[static_cast<int>(BodyPartId::Spine2)].worldTransform.pos;
    const Vec3 toTargetDir = (target - chestPos).Normalized();
    const float speedTowards = toTargetDir.Dot(metrics.comVel - targetVel);
    float dist = (target - chestPos).Length();
    const float scale = Clamp(speedTowards * reachAbsorptionTime, dist - braceDistance, dist - 0.3f);
    armsBracePos -= toTargetDir * scale;

    // Spine2 rotational velocity compensation
    toTarget = armsBracePos - chestPos;
    const Vec3 spineRotVel = parts[static_cast<int>(BodyPartId::Spine2)].angularVelocity;
    dist = toTarget.Length();
    toTarget += toTarget.Cross(spineRotVel) * 0.1f;
    toTarget = toTarget.Normalized() * dist;
    armsBracePos = chestPos + toTarget;

    float handSepDir = 1.0f;
    float armTwist = 0.0f;
    float maxArmLength = 0.55f;
    if (braceLeft && braceRight)
    {
        const Vec3 hipToHead = (parts[static_cast<int>(BodyPartId::Head)].worldTransform.pos - hipPos).Normalized(up);
        const Mat34& sp2Tm = parts[static_cast<int>(BodyPartId::Spine2)].worldTransform;
        const Vec3 sp2Left = GetPartLeftCanonical(sp2Tm, torsoCanonical);
        const Vec3 bodyBack = hipToHead.Cross(sp2Left).Normalized();
        if (bodyBack.Dot(toTarget.Normalized()) > 0.8f)
        {
            handSepDir = -1.0f;
            armTwist = 1.0f;
            maxArmLength = 0.65f;
        }
    }
    else
    {
        handSepDir = 0.0f;
    }

    if (braceLeft)
    {
        req.SetMaskActive(kMaskLeftArm, true);
        req.SetMaskStiffness(kMaskLeftArm, armStiffness, 1.0f);
        req.SetJointStiffness(JointId::LeftElbow, armStiffness, 0.75f);
        req.SetJointStiffness(JointId::LeftWrist, std::max(1.0f, armStiffness - 1.0f), 1.75f);
        req.SetMaskOpposeGravity(kMaskLeftArm, 1.0f);

        const Vec3 offsetRight = rightOffset * (handSepDir * leftHandSeparation * 0.5f);
        outLeftHandPos = SolveSingleBraceArm(
            true,
            armsBracePos - offsetRight,
            target - offsetRight,
            maxArmLength,
            armTwist,
            armStiffness,
            rig, parts, joints, effectors, leftElbowRestMat, req);
    }

    if (braceRight)
    {
        req.SetMaskActive(kMaskRightArm, true);
        req.SetMaskStiffness(kMaskRightArm, armStiffness, 1.0f);
        req.SetJointStiffness(JointId::RightElbow, armStiffness, 0.75f);
        req.SetJointStiffness(JointId::RightWrist, std::max(1.0f, armStiffness - 1.0f), 1.75f);
        req.SetMaskOpposeGravity(kMaskRightArm, 1.0f);

        const Vec3 offsetRight = rightOffset * (handSepDir * rightHandSeparation);
        outRightHandPos = SolveSingleBraceArm(
            false,
            armsBracePos + offsetRight,
            target + offsetRight,
            maxArmLength,
            armTwist,
            armStiffness,
            rig, parts, joints, effectors, rightElbowRestMat, req);
    }
}

} // namespace detail

// =============================================================================
// Behavior 5: BraceForImpact (1:1 Port of BeforeImpact, DecideToBrace,
//   DecideBraceHands, ArmsBrace, DefaultArms, BendAndTwistCharacter,
//   LookAtHandsOrCar, MoveAwayFromCar, OnFallen)
// =============================================================================

void ProceduralCharacter::StepBraceForImpact(IPhysicsAdapter& /*physics*/, float dt)
{
    impl_->braceTimer += dt;
    const BraceForImpactParams& p = impl_->brace;
    const Vec3 up = metrics_.upAxis;
    const Vec3 bodyBack = impl_->canonicalComFrame.up;

    // Compute live threat bounds, corners & zone (front/rear/left/right)
    const Vec3 carPos = p.threatPosWorld;
    Vec3 carVel = p.threatVelWorld;
    const float carVelMag = carVel.Length();
    if (carVelMag > 10.0f)
        carVel *= (10.0f / carVelMag);

    const Vec3 halfExt = p.hasThreatBounds ? p.threatHalfExtents : Vec3{0.26f, 0.26f, 0.26f};
    const Vec3 c1 = carPos + Vec3{ halfExt.x,  halfExt.y, 0.0f};
    const Vec3 c2 = carPos + Vec3{ halfExt.x, -halfExt.y, 0.0f};
    const Vec3 c3 = carPos + Vec3{-halfExt.x, -halfExt.y, 0.0f};
    const Vec3 c4 = carPos + Vec3{-halfExt.x,  halfExt.y, 0.0f};
    impl_->braceCorners[0] = c1;
    impl_->braceCorners[1] = c2;
    impl_->braceCorners[2] = c3;
    impl_->braceCorners[3] = c4;

    {
        Vec3 toChar = metrics_.comPos - carPos;
        const Vec3 toFront = (c1 - c2).Normalized({0.0f, 1.0f, 0.0f});
        const Vec3 toRight = (c1 - c4).Normalized({1.0f, 0.0f, 0.0f});
        const Vec3 toFrontRight = (c1 - carPos).Normalized({0.707f, 0.707f, 0.0f});
        toChar.NormalizeInPlace();
        const float chDotFront = toFront.Dot(toChar);
        const float chDotRight = toRight.Dot(toChar);
        const float frDotFront = toFront.Dot(toFrontRight);
        const float frDotRight = toRight.Dot(toFrontRight);
        const float sgnRight = (chDotRight < 0.0f) ? -1.0f : 1.0f;

        impl_->braceMoveAwayDir = -toRight;
        impl_->braceZone = detail::ThreatZone::ToLeft;
        if (chDotFront >= 0.0f && chDotFront > frDotFront)
        {
            impl_->braceMoveAwayDir = toFront + toRight * (p.moveSideways * sgnRight);
            impl_->braceZone = detail::ThreatZone::ToFront;
        }
        else if (chDotFront < 0.0f && chDotFront < -frDotFront)
        {
            impl_->braceMoveAwayDir = -toFront + toRight * (p.moveSideways * sgnRight);
            impl_->braceZone = detail::ThreatZone::ToRear;
        }
        else if (chDotRight >= 0.0f && chDotRight > frDotRight)
        {
            impl_->braceMoveAwayDir = toRight;
            impl_->braceZone = detail::ThreatZone::ToRight;
        }
    }

    // Check balancer failure -> OnFallen()
    if (impl_->balancer.failed)
    {
        if (!impl_->braceBalanceFailHandled)
        {
            impl_->braceBalanceFailHandled = true;
            impl_->balancer.useCustomTurnDir = false;
            impl_->balancer.customTurnDir = Vec3::Zero();
            impl_->balancer.legStraightnessModifier = 0.0f;
            impl_->balancer.autoLeanActive = false;
            impl_->balancer.autoLeanForceActive = false;

            if (p.autoCatchFallOnFail && !impl_->catchFallActive)
            {
                CatchFallParams cf{};
                cf.start = true;
                constexpr float kDefaultBodyStiff = 12.0f;
                cf.legStiffness = p.bodyStiffness * 6.0f / kDefaultBodyStiff;
                cf.torsoStiffness = p.bodyStiffness * 9.0f / kDefaultBodyStiff;
                cf.armStiffness = p.bodyStiffness * 15.0f / kDefaultBodyStiff;
                Configure(cf);
            }
        }
        return;
    }

    // BeforeImpact(dt)
    impl_->braceTarget = p.threatPosWorld;
    impl_->braceTargetVel = carVel;

    // Optional predicted bounding-box sweep (exact ShouldBrace())
    bool overrideBD = false;
    const bool* overridePtr = nullptr;
    if (p.useNewBracePrediction && p.hasThreatBounds)
    {
        const Vec3 com2Car = impl_->braceTarget - metrics_.comPos;
        float dist2 = com2Car.Length();
        const Vec3 com2CarDir = com2Car.Normalized();
        const Vec3 relVel = impl_->braceTargetVel - metrics_.comVel;
        const float speed2 = com2CarDir.Dot(relVel);
        float predTime = 0.0f;
        if (std::fabs(speed2) > 1.0e-4f)
            predTime = Clamp(-dist2 / speed2, 0.0f, 0.5f);

        Vec3 supportPts[8]{};
        supportPts[0] = c1; supportPts[1] = c2; supportPts[2] = c3; supportPts[3] = c4;
        int numPts = 4;
        if (predTime > 0.0f)
        {
            const float h = c1.Dot(up) + 0.3f;
            for (int k = 0; k < 4; ++k)
                supportPts[4 + k] = LevelVector(supportPts[k] + relVel * predTime, up, h);
            numPts = 8;
        }
        const float insideResult = detail::EvaluateConvexHull2DSignedDist(
            supportPts, numPts, LevelVector(metrics_.comPos, up, 0.0f), up);
        if (insideResult < 0.0f)
            overrideBD = true;

        overrideBD = overrideBD || (dist2 < p.braceDistance);
        dist2 = (impl_->braceTarget - parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos).Length();
        overrideBD = overrideBD || (dist2 < p.braceDistance);
        if (impl_->braceLeft && impl_->braceDoBrace)
        {
            const float d3 = (impl_->braceTarget - parts_[static_cast<int>(BodyPartId::LeftHand)].worldTransform.pos).Length();
            overrideBD = overrideBD || (dist2 < 0.75f && d3 < p.braceDistance);
        }
        if (impl_->braceRight && impl_->braceDoBrace)
        {
            const float d3 = (impl_->braceTarget - parts_[static_cast<int>(BodyPartId::RightHand)].worldTransform.pos).Length();
            overrideBD = overrideBD || (dist2 < 0.75f && d3 < p.braceDistance);
        }
        overridePtr = &overrideBD;
    }

    const bool allowTimedBrace = (impl_->braceZone == detail::ThreatZone::ToFront ||
                                  impl_->braceZone == detail::ThreatZone::ToRear);

    detail::DecideToBrace(
        dt,
        impl_->braceTarget,
        impl_->braceTargetVel,
        parts_[static_cast<int>(BodyPartId::Spine2)].worldTransform.pos,
        metrics_.comPos,
        metrics_.comVel,
        bodyBack,
        up,
        p.braceDistance,
        p.targetPredictionTime,
        p.minBraceTime,
        p.timeToBackwardsBrace,
        impl_->braceDistanceToTarget,
        impl_->braceTime,
        impl_->braceBackwardsTimer,
        impl_->braceShouldBrace,
        impl_->braceDoBrace,
        overridePtr,
        allowTimedBrace);

    detail::DecideBraceHands(
        dt,
        impl_->braceTarget,
        impl_->braceDoBrace,
        parts_,
        joints_,
        up,
        impl_->torsoCanonicalAxes,
        impl_->braceLeft,
        impl_->braceRight,
        impl_->braceTime,
        impl_->braceHandsDelay,
        p.handsDelayMin,
        p.handsDelayMax,
        impl_->braceDelayLeftHand,
        impl_->braceLeftHandSep,
        impl_->braceRightHandSep,
        impl_->rng);

    LimbRequest req{};
    req.behaviorId = static_cast<int>(BehaviorId::BraceForImpact);
    req.priority = TaskPriority::Defensive;
    req.subPriority = 0;

    // Spine base stiffness & gravity opposition
    req.SetMaskActive(kMaskSpineOnly, true);
    req.SetMaskStiffness(kMaskSpineOnly, p.bodyStiffness, 1.0f);
    req.SetMaskOpposeGravity(kMaskSpineOnly, 1.0f);

    if (impl_->braceDoBrace)
    {
        detail::SolveArmsBrace(
            impl_->braceTarget,
            impl_->braceTargetVel,
            p.reachAbsorptionTime,
            p.braceDistance,
            p.bodyStiffness,
            impl_->braceLeft,
            impl_->braceRight,
            impl_->braceLeftHandSep,
            impl_->braceRightHandSep,
            rig_, parts_, joints_, effectors_, metrics_,
            impl_->leftElbowRestMat, impl_->rightElbowRestMat,
            impl_->torsoCanonicalAxes,
            req,
            impl_->braceLeftHandPos,
            impl_->braceRightHandPos);
    }

    // DefaultArms() when not bracing with a given arm and not using BodyBalance arms
    const bool allowBbArms = p.useBodyBalanceArmsWhenIdle && impl_->bodyBalanceActive;
    if ((!impl_->braceLeft || !impl_->braceRight) && !allowBbArms)
    {
        const Vec3 lean = parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos -
                          parts_[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos;
        const Vec3 leanVel = parts_[static_cast<int>(BodyPartId::Spine3)].linearVelocity -
                             parts_[static_cast<int>(BodyPartId::Pelvis)].linearVelocity;
        const Vec3 fall = (lean * 0.5f + leanVel * 0.3f) * 2.0f;
        const float fallMag = Clamp(fall.Length() - 0.15f, 0.0f, 1.0f);

        if (!impl_->braceLeft)
        {
            const Mat34& shMat = joints_[static_cast<int>(JointId::LeftShoulder)].jointFrameParent;
            const JointSpec& shSpec = rig_.GetJoint(JointId::LeftShoulder);
            const JointSpec& clSpec = rig_.GetJoint(JointId::LeftClavicle);
            const float fallX = 4.0f * fall.Dot(shMat.right);
            const float fallZ = Clamp(4.0f * fall.Dot((shMat.up - shMat.forward) * 0.707f), -8.0f, 8.0f);
            const float l1 = -std::sin(fallX);
            const float l2 = std::cos(fallX) + fallZ - 0.5f * fallMag;

            req.SetMaskActive(kMaskLeftArm, true);
            req.SetMaskStiffness(kMaskLeftArm, 7.0f + 3.0f * fallMag, 1.0f);
            req.SetMaskOpposeGravity(kMaskLeftArm, 0.0f);
            req.SetJointOpposeGravity(JointId::LeftShoulder, fallMag);
            req.SetJointOpposeGravity(JointId::LeftClavicle, fallMag);
            req.SetJointTarget3Dof(JointId::LeftShoulder,
                (l1 + shSpec.MidLean1()) * fallMag,
                (l2 + shSpec.MidLean2()) * fallMag + 0.2f * (1.0f - fallMag),
                0.0f);
            req.SetJointTarget3Dof(JointId::LeftClavicle, 0.0f, (l2 + clSpec.MidLean2()) * fallMag, 0.0f);
            req.SetJointTarget3Dof(JointId::LeftWrist, 0.0f, 0.0f, 0.0f);
            req.SetJointTarget1Dof(JointId::LeftElbow, 1.0f * fallMag + 0.7f * (1.0f - fallMag));
        }
        if (!impl_->braceRight)
        {
            const Mat34& shMat = joints_[static_cast<int>(JointId::RightShoulder)].jointFrameParent;
            const JointSpec& shSpec = rig_.GetJoint(JointId::RightShoulder);
            const JointSpec& clSpec = rig_.GetJoint(JointId::RightClavicle);
            const float fallX = 4.0f * fall.Dot(shMat.right);
            const float fallZ = Clamp(4.0f * fall.Dot((shMat.up + shMat.forward) * 0.707f), -8.0f, 8.0f);
            const float l1 = -std::sin(fallX);
            const float l2 = std::cos(fallX) + fallZ - 0.5f * fallMag;

            req.SetMaskActive(kMaskRightArm, true);
            req.SetMaskStiffness(kMaskRightArm, 7.0f + 3.0f * fallMag, 1.0f);
            req.SetMaskOpposeGravity(kMaskRightArm, 0.0f);
            req.SetJointOpposeGravity(JointId::RightShoulder, fallMag);
            req.SetJointOpposeGravity(JointId::RightClavicle, fallMag);
            req.SetJointTarget3Dof(JointId::RightShoulder,
                (l1 + shSpec.MidLean1()) * fallMag,
                (l2 + shSpec.MidLean2()) * fallMag + 0.2f * (1.0f - fallMag),
                -0.1f);
            req.SetJointTarget3Dof(JointId::RightClavicle, 0.0f, (l2 + clSpec.MidLean2()) * fallMag, 0.0f);
            req.SetJointTarget3Dof(JointId::RightWrist, 0.0f, 0.0f, 0.0f);
            req.SetJointTarget1Dof(JointId::RightElbow, 0.8f * fallMag + 0.8f * (1.0f - fallMag));
        }
    }

    // BendAndTwistCharacter(dt)
    if (impl_->braceDoBrace)
    {
        if (impl_->braceLeft && impl_->braceRight && !impl_->spineTwistActive)
        {
            SpineTwistParams st{};
            st.start = true;
            st.targetWorld = impl_->braceTarget;
            st.targetVelWorld = impl_->braceTargetVel;
            st.twistClavicles = false;
            StepSpineTwist(dt, true, st, TaskPriority::Defensive, 1);
        }

        const Vec3 chest = parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos;
        const float h = Clamp(chest.Dot(up) - impl_->braceTarget.Dot(up), -0.5f, 1.1f);
        const Vec3 target2ComLvl = LevelVector(metrics_.comPos - impl_->braceTarget, up, 0.0f).Normalized();
        const float scale = bodyBack.Dot(target2ComLvl);

        if (!(!impl_->braceShouldBrace && impl_->braceDoBrace) && allowTimedBrace)
        {
            impl_->braceSpineLean1 = 0.2f + (h * impl_->braceSpineBendMult) * scale;
            impl_->braceKneeBend = impl_->braceKneeBendTarget;
        }
        if (std::fabs(p.legStiffness - impl_->braceLegStiffOld) > 1.0e-4f)
        {
            impl_->balancer.hasCustomLegStiffness = true;
            impl_->balancer.leftLegStiffness = p.legStiffness;
            impl_->balancer.rightLegStiffness = p.legStiffness;
            impl_->braceLegStiffOld = p.legStiffness;
        }
    }

    const float lean1 = impl_->braceSpineLean1 * (1.5f / 6.0f);
    req.SetJointLean1(JointId::Spine0, lean1 * (1.5f + impl_->braceSpineShape));
    req.SetJointLean1(JointId::Spine1, lean1 * (1.5f + impl_->braceSpineShape));
    req.SetJointLean1(JointId::Spine2, lean1 * (1.5f - impl_->braceSpineShape));
    req.SetJointLean1(JointId::Spine3, lean1 * (1.5f - impl_->braceSpineShape));
    req.SetJointLean2(JointId::Spine1, impl_->braceSpineLean2 * 0.25f);
    req.SetJointLean2(JointId::Spine2, impl_->braceSpineLean2 * 0.25f);
    req.SetJointLean2(JointId::Spine3, impl_->braceSpineLean2 * 0.25f);

    impl_->balancer.hipPitch = -impl_->braceSpineLean1 * (4.0f / 6.0f);
    impl_->balancer.legStraightnessModifier = -impl_->braceKneeBend;
    impl_->balancer.useCustomTurnDir = true;
    impl_->balancer.customTurnDir = (impl_->braceTarget - metrics_.comPos).Normalized(-bodyBack);

    const float spineDec = (!impl_->braceShouldBrace && impl_->braceDoBrace) ? 0.1f : 0.3f;
    const float kneeDec = (!impl_->braceShouldBrace && impl_->braceDoBrace) ? 0.02f : 0.053f;
    impl_->braceSpineLean1 /= (1.0f + spineDec * 60.0f * dt);
    impl_->braceKneeBend /= (1.0f + kneeDec * 60.0f * dt);

    arbitrator_.Submit(req);

    // LookAtHandsOrCar(dt)
    if (p.lookAtThreat && !impl_->headLookActive)
    {
        impl_->braceToggleHeadLookTimer -= dt;
        if (impl_->braceToggleHeadLookTimer <= 0.0f)
        {
            impl_->braceToggleHeadLookTimer = impl_->rng.NextRanged(0.25f, 1.5f);
            impl_->braceLookAtHands = (impl_->rng.NextFloat01() > 0.5f);
        }
        const Vec3 com2Target = (impl_->braceTarget - metrics_.comPos).Normalized();
        const bool lookingBackwards = (bodyBack.Dot(com2Target) > 0.7f);
        const Vec3 lookWorld = p.hasExplicitLookPos ? p.lookPosWorld : impl_->braceTarget;

        HeadLookParams hl{};
        hl.start = true;
        if (impl_->braceLookAtHands && impl_->braceDoBrace && (impl_->braceLeft || impl_->braceRight) && !lookingBackwards)
            hl.targetWorld = lookWorld * 0.17f + impl_->braceTarget * 0.83f;
        else
            hl.targetWorld = lookWorld;
        hl.targetVelWorld = impl_->braceTargetVel;
        hl.stiffness = std::max(1.0f, p.bodyStiffness - 1.0f);
        hl.damping = 1.0f;
        hl.alwaysLook = true;
        StepHeadLook(dt, true, hl, TaskPriority::Reflex, 3);
    }

    // MoveAwayFromCar()
    if (p.moveAway && impl_->braceDoBrace)
    {
        impl_->balancer.autoLeanForceActive = true;
        impl_->balancer.autoLeanForceDir = impl_->braceMoveAwayDir;
        impl_->balancer.autoLeanForceAmount = p.moveAwayAmount;
        impl_->balancer.autoLeanForceBodyPart = static_cast<int>(BodyPartId::Spine1);
        impl_->balancer.autoLeanActive = true;
        impl_->balancer.autoLeanDir = impl_->braceMoveAwayDir;
        impl_->balancer.autoLeanAmount = p.moveAwayLean;
    }
    else
    {
        impl_->balancer.autoLeanForceActive = false;
        impl_->balancer.autoLeanActive = false;
    }
}

// =============================================================================
// Behavior 3: CatchFall (Exact 1:1 Defensive Fall-Arrest Controller)
// =============================================================================

void ProceduralCharacter::StepCatchFall(IPhysicsAdapter& physics, float dt)
{
    const CatchFallParams& p = impl_->catchFall;
    const Vec3 up = metrics_.upAxis;
    const Vec3 floorVel = physics.GetFloorVelocity();
    const Vec3 bodyRight = impl_->canonicalComFrame.right;
    const Vec3 bodyUp = impl_->canonicalComFrame.forward;
    const Vec3 bodyBack = impl_->canonicalComFrame.up;

    if (detail::HasExternalContactMask(parts_, detail::kPartMaskNonFootShin))
    {
        impl_->cfHeadAvoidActive = true;
        impl_->cfOnGround = true;
    }

    if (p.handsAndKnees)
    {
        if (impl_->cfFloorTime > 0.0f)
            impl_->cfFloorTime += dt;
        if (impl_->cfFloorTime > 0.1f && impl_->cfFloorTime < 0.5f && impl_->balancer.active)
            impl_->balancer.hipPitch = -0.5f;
    }

    if (p.zAxisSpinReduction > 0.0f)
        detail::ApplyAntiSpinAroundVerticalAxis(p.zAxisSpinReduction, metrics_, physics);

    float armStrengthLeft = std::max(0.3f, impl_->cfLeftArm.armStrength);
    float armStrengthRight = std::max(0.3f, impl_->cfRightArm.armStrength);

    const float averageSpeed = std::sqrt(2.0f * ComputeKineticEnergyPerKg(parts_, floorVel));
    const float addStr = (averageSpeed * 2.0f - impl_->cfBodyStrength) * p.stoppedStrengthDecay * dt;
    impl_->cfBodyStrength = Clamp(impl_->cfBodyStrength + addStr, 0.2f, 1.0f);

    float strength = impl_->cfBodyStrength;
    float effectorStiffArms = 0.5f;
    float effectorStiffSpine = 0.5f;
    float strengthLeftWrist = std::max(0.6f, armStrengthLeft);
    float strengthRightWrist = std::max(0.6f, armStrengthRight);
    float spineStrengthScale = 1.0f;

    if (p.handsAndKnees)
    {
        strengthLeftWrist = 1.1f;
        strengthRightWrist = 1.1f;
        spineStrengthScale = 1.2f;
        if (impl_->cfFloorTime > 0.1f)
        {
            armStrengthLeft = 0.9f;
            armStrengthRight = 0.9f;
            strength = 0.9f;
            effectorStiffArms = 1.0f;
            effectorStiffSpine = 1.0f;
        }
    }

    // Exact fall direction: Spine3.vel - averageFloorVel, predicted by -0.5 * 9.8 * predictionTime
    const Vec3 avgFloorVel = (impl_->cfLeftArm.floorVel + impl_->cfRightArm.floorVel) * 0.5f;
    Vec3 fallDir = parts_[static_cast<int>(BodyPartId::Spine3)].linearVelocity - avgFloorVel;
    fallDir = LevelVector(fallDir, up, fallDir.Dot(up) - 0.5f * 9.8f * p.probeLookaheadTime);
    impl_->cfFallVelocityMag = std::max(0.01f, fallDir.Length());
    fallDir = fallDir.Normalized(-up);
    impl_->cfFallDirection = fallDir;

    impl_->cfForwardsAmount = -fallDir.Dot(bodyBack);
    const float velForwards = -metrics_.comVelRelative.Dot(bodyBack);
    const float faceDown = Clamp(bodyBack.Dot(up), 0.0f, 1.0f);
    impl_->cfUpwardsness = Clamp(bodyUp.Dot(up), 0.0f, 1.0f);

    LimbRequest req{};
    req.behaviorId = static_cast<int>(BehaviorId::CatchFall);
    req.priority = TaskPriority::Defensive;
    req.subPriority = 2;

    // Exact spine stiffnesses (INCREASE_CHEST_STIFFNESS: Spine2 & Spine3 held at 12.0, damp=0.5, mStiff=0.5)
    const float lowSpineStiff = std::max(1.0f, p.torsoStiffness * strength * spineStrengthScale);
    req.SetMaskActive(kMaskSpineOnly, true);
    req.SetJointStiffness(JointId::Spine0, lowSpineStiff, 0.5f, effectorStiffSpine);
    req.SetJointStiffness(JointId::Spine1, lowSpineStiff, 0.5f, effectorStiffSpine);
    req.SetJointStiffness(JointId::Spine2, 12.0f, 0.5f, effectorStiffSpine);
    req.SetJointStiffness(JointId::Spine3, 12.0f, 0.5f, effectorStiffSpine);
    req.SetMaskOpposeGravity(kMaskSpineOnly, 1.0f);

    // Exact arm stiffnesses (min 3.0, damp=1.0, mStiff=0.5, wrist mStiff=10.0)
    const float lArmStiff = std::max(p.armStiffness * armStrengthLeft, 3.0f);
    const float rArmStiff = std::max(p.armStiffness * armStrengthRight, 3.0f);
    const bool useLeftArm = ((p.excludeMask & kMaskLeftArm) == 0);
    const bool useRightArm = ((p.excludeMask & kMaskRightArm) == 0);

    if (useLeftArm)
    {
        req.SetMaskActive(kMaskLeftArm, true);
        req.SetMaskStiffness(kMaskLeftArm, lArmStiff, p.armDamping, effectorStiffArms);
        req.SetJointStiffness(JointId::LeftWrist, (13.0f + p.armStiffness) * 0.5f * strengthLeftWrist, 1.0f, 10.0f);
        req.SetMaskOpposeGravity(kMaskLeftArm, 1.0f);
    }
    if (useRightArm)
    {
        req.SetMaskActive(kMaskRightArm, true);
        req.SetMaskStiffness(kMaskRightArm, rArmStiff, p.armDamping, effectorStiffArms);
        req.SetJointStiffness(JointId::RightWrist, (13.0f + p.armStiffness) * 0.5f * strengthRightWrist, 1.0f, 10.0f);
        req.SetMaskOpposeGravity(kMaskRightArm, 1.0f);
    }

    // Exact extraSit & spine angles
    const float pitch = Clamp(-velForwards * 2.0f, 0.0f, 1.0f) * impl_->cfUpwardsness;
    const float maxExtraSit = p.handsAndKnees ? 1.0f : 0.5f;
    const float spineLean1Scale = p.handsAndKnees ? 0.2f : 0.1f;
    float extraSit = p.extraSit * Clamp(pitch - 0.5f * impl_->cfForwardsAmount, 0.0f, maxExtraSit);
    float extraSitHips = extraSit;
    if (p.handsAndKnees)
    {
        extraSit = 0.8f;
        extraSitHips = extraSit;
        const float onBackness = -bodyBack.Dot(up);
        if (onBackness > 0.0f)
        {
            extraSit += std::min(2.0f * onBackness * 1.1f, 1.1f / std::max(0.01f, spineLean1Scale * strength));
            extraSitHips = 0.8f - 0.4f * onBackness;
        }
    }

    // Falling backwards the back rounds (some 1 rad over the four spine joints, chin to the chest
    // with it below): the body rolls down onto the seat and then the back instead of landing flat
    // with the head last and fastest.
    const float backwards = p.handsAndKnees ? 0.0f : Clamp(-2.0f * impl_->cfForwardsAmount, 0.0f, 1.0f);
    const float spLean1 = std::max(extraSit * spineLean1Scale, 0.25f * backwards) * strength;
    req.SetJointLean1(JointId::Spine0, spLean1);
    req.SetJointLean1(JointId::Spine1, spLean1);
    req.SetJointLean1(JointId::Spine2, spLean1);
    req.SetJointLean1(JointId::Spine3, spLean1);
    req.SetJointLean2(JointId::Spine0, impl_->cfRandomSpineL2);
    req.SetJointLean2(JointId::Spine1, impl_->cfRandomSpineL2);
    req.SetJointLean2(JointId::Spine2, impl_->cfRandomSpineL2);
    req.SetJointLean2(JointId::Spine3, impl_->cfRandomSpineL2);

    // SpineTwist sub-task toward headTarget
    const Vec3 headTarget = parts_[static_cast<int>(BodyPartId::Head)].worldTransform.pos + impl_->cfFallDirection;
    if (!impl_->spineTwistActive)
    {
        SpineTwistParams st{};
        st.start = true;
        st.targetWorld = headTarget;
        st.twistClavicles = true;
        StepSpineTwist(dt, true, st, TaskPriority::Defensive, 1);
    }
    if (!impl_->stDoingTwist && !p.handsAndKnees)
    {
        const float timeScale = 1.0f / (1.0f + 0.4f * 30.0f * dt);
        req.SetJointTwist(JointId::Spine0, effectors_.Actuator(JointId::Spine0).desiredTwist * timeScale);
        req.SetJointTwist(JointId::Spine1, effectors_.Actuator(JointId::Spine1).desiredTwist * timeScale);
        req.SetJointTwist(JointId::Spine2, effectors_.Actuator(JointId::Spine2).desiredTwist * timeScale);
        req.SetJointTwist(JointId::Spine3, effectors_.Actuator(JointId::Spine3).desiredTwist * timeScale);
    }

    // Exact leg poses & stiffnesses (if balancer is not actively balancing)
    if (!impl_->balancer.active || impl_->balancer.failed)
    {
        const float kneeScale = p.handsAndKnees ? 1.0f : ((1.0f + faceDown) * strength - faceDown);
        req.SetMaskActive(kMaskLowerBody, true);
        req.SetMaskStiffness(kMaskLowerBody, std::max(1.0f, p.legStiffness * strength), 0.5f);
        req.SetJointStiffness(JointId::LeftAnkle, 10.0f, 1.0f);
        req.SetJointStiffness(JointId::RightAnkle, 10.0f, 1.0f);
        req.SetMaskOpposeGravity(kMaskLowerBody, 1.0f);

        req.SetJointTarget3Dof(JointId::LeftAnkle, -impl_->cfKneeBendL, 0.0f, 0.0f);
        req.SetJointTarget3Dof(JointId::RightAnkle, -impl_->cfKneeBendR, 0.0f, 0.0f);
        req.SetJointTarget3Dof(JointId::LeftHip, (impl_->cfKneeBendL + extraSitHips) * strength, p.handsAndKnees ? -0.3f : 0.0f, 0.0f);
        req.SetJointTarget3Dof(JointId::RightHip, (impl_->cfKneeBendR + extraSitHips) * strength, p.handsAndKnees ? -0.3f : 0.0f, 0.0f);
        req.SetJointTarget1Dof(JointId::LeftKnee, std::min(-2.0f * impl_->cfKneeBendL * kneeScale, -0.3f));
        req.SetJointTarget1Dof(JointId::RightKnee, std::min(-2.0f * impl_->cfKneeBendR * kneeScale, -0.3f));
    }

    // ArmState::tick() for Left & Right arms
    auto tickArmState = [&](detail::CatchFallArmState& st, float activeArmStiff) {
        const bool isLeft = st.isLeft;
        const JointId clId = isLeft ? JointId::LeftClavicle : JointId::RightClavicle;
        const JointId shId = isLeft ? JointId::LeftShoulder : JointId::RightShoulder;
        const JointId wrId = isLeft ? JointId::LeftWrist : JointId::RightWrist;
        const BodyPartId clPartId = isLeft ? BodyPartId::LeftClavicle : BodyPartId::RightClavicle;
        const BodyPartId faPartId = isLeft ? BodyPartId::LeftForearm : BodyPartId::RightForearm;
        const BodyPartId handPartId = isLeft ? BodyPartId::LeftHand : BodyPartId::RightHand;
        const uint32_t armPartMask = isLeft ? detail::kPartMaskLeftArm : detail::kPartMaskRightArm;
        const Mat34& restElb = isLeft ? impl_->leftElbowRestMat : impl_->rightElbowRestMat;

        const float armTwist = std::max(0.0f, 0.5f - impl_->cfForwardsAmount);
        Vec3 bodyUpMod = bodyUp;
        Vec3 side = bodyUpMod.Cross(up);
        if (side.LengthSq() > 1.0e-10f)
            side.NormalizeInPlace();
        const Vec3 leanDir = bodyUpMod.Cross(side);
        if (impl_->cfForwardsAmount > 0.0f)
        {
            bodyUpMod = (bodyUpMod + leanDir).Normalized(bodyUp);
            bodyUpMod *= (0.4f + 0.6f * impl_->cfUpwardsness);
        }

        const Vec3 realShoulderPos = joints_[static_cast<int>(shId)].worldAnchor;
        const Vec3 probeShoulderPos =
            realShoulderPos + bodyUpMod * Clamp(impl_->cfForwardsAmount, p.backwardsMinArmOffset, p.forwardMaxArmOffset);

        const Mat34& clavTm = parts_[static_cast<int>(clPartId)].worldTransform;
        const Vec3 armOut = impl_->torsoCanonicalAxes
            ? (-clavTm.forward * 0.2f)
            : (bodyRight * ((isLeft ? -0.2f : 0.2f)));

        Vec3 probeEnd = probeShoulderPos + impl_->cfFallDirection * impl_->cfProbeLength + armOut;
        Vec3 probeEndHit = probeEnd;
        const Vec3 handPos = parts_[static_cast<int>(handPartId)].worldTransform.pos;
        Vec3 groundNormal = up;
        st.timeToImpact = impl_->cfProbeLength * impl_->cfFallVelocityMag;
        st.floorVel = floorVel;

        const RayProbeHit hit = physics.CastEnvironmentRay(probeShoulderPos, probeEnd);
        if (hit.hit)
        {
            probeEndHit = hit.hitPosition;
            groundNormal = hit.hitNormal;
            st.floorVel = hit.hitVelocity;
            st.timeToImpact = (probeEndHit - probeShoulderPos).Length() / impl_->cfFallVelocityMag;
        }

        // updateReachLength(hasHit)
        const float mult = (p.reachLengthMultiplier > 1.0e-6f) ? p.reachLengthMultiplier : 1.0f;
        const bool anyEnvCol = detail::HasExternalContactMask(parts_, 0x1FFFFFu);
        if (hit.hit || anyEnvCol)
        {
            const float w = Clamp(impl_->cfUpwardsness - 0.5f, 0.0f, 1.0f);
            impl_->cfReachLength = (impl_->cfArmLength * mult * 0.7f) +
                                   (impl_->cfArmLength * mult * 0.3f * (1.0f - w));
        }
        else
        {
            impl_->cfReachLength = (impl_->cfArmLength * mult) * 0.9f;
        }

        if (hit.hit)
        {
            probeEnd = probeEndHit;
            const float pLen = (impl_->cfFallDirection * impl_->cfProbeLength + armOut).Length();
            const float hLen = (probeEndHit - probeShoulderPos).Length();
            impl_->cfProbeLength = (std::fabs(pLen - hLen) < 0.005f)
                ? (impl_->cfReachLength + 0.105f)
                : (impl_->cfReachLength + 0.1f);
        }

        const bool armCollided = detail::HasExternalContactMask(parts_, armPartMask);
        const float maxStr = std::min(1.0f, impl_->cfBodyStrength * 3.0f);
        if (armCollided)
            st.armStrength = std::min(st.armStrength - p.armReduceSpeed * dt, impl_->cfBodyStrength);
        else
            st.armStrength = std::min(st.armStrength + 2.0f * dt, maxStr);

        if (p.handsAndKnees)
        {
            if (impl_->cfForwardsAmount < -0.3f)
            {
                probeEnd = handPos - groundNormal * 0.7f;
                if (impl_->balancer.active)
                    impl_->balancer.hipPitch = -0.5f + 3.5f * (impl_->cfForwardsAmount + 0.3f);
            }
        }
        else if (armCollided)
        {
            probeEnd = (probeEnd + handPos) * 0.5f;
            if (impl_->cfForwardsAmount < -0.5f)
                probeEnd = handPos;
        }

        Vec3 target = probeEnd - realShoulderPos;
        const float dist = target.Length();
        const float pushOff = p.handsAndKnees ? 0.7f : 0.4f;
        if (dist > impl_->cfReachLength && dist > kFloatEps)
            target *= (impl_->cfReachLength / dist);
        else if (dist < pushOff)
            target *= (pushOff / (dist + 0.0001f));
        target += realShoulderPos;

        const Vec3 clavVel = parts_[static_cast<int>(clPartId)].linearVelocity;

        // Exact getDesiredWristNormal (Frankenstein default -> groundNormal on contact or TTI < 0.5s)
        const Mat34& lowerArmTm = parts_[static_cast<int>(faPartId)].worldTransform;
        Vec3 wristNormal = impl_->torsoCanonicalAxes ? (-lowerArmTm.up) : (-lowerArmTm.forward);
        if (hit.hit)
        {
            const Vec3 handVel = parts_[static_cast<int>(handPartId)].linearVelocity;
            const Vec3 hand2Hit = probeEndHit - handPos;
            const float dist2Hit = hand2Hit.Length();
            const float vel2Hit = hand2Hit.Normalized().Dot(handVel);
            const float time2Impact = (vel2Hit > 1.0e-4f) ? (dist2Hit / vel2Hit) : 999.0f;

            bool handOrWristCol = parts_[static_cast<int>(handPartId)].HasExternalContact();
            if (!handOrWristCol && parts_[static_cast<int>(faPartId)].HasExternalContact())
            {
                const float dWrist = (parts_[static_cast<int>(faPartId)].lastContactPoint -
                                      joints_[static_cast<int>(wrId)].worldAnchor).Length();
                if (dWrist < 0.05f)
                    handOrWristCol = true;
            }
            if (handOrWristCol || (vel2Hit > 1.0e-4f && (time2Impact < 0.5f || dist2Hit < 0.2f)))
                wristNormal = groundNormal;
        }

        detail::ExactArmIkOptions ikOpt{};
        ikOpt.isLeft = isLeft;
        ikOpt.targetWorld = (armCollided && !hit.hit) ? handPos : target;
        ikOpt.twist = armTwist;
        ikOpt.dragReduction = armCollided ? 0.0f : 0.5f;
        ikOpt.useTargetVel = !armCollided;
        ikOpt.targetVel = clavVel;
        ikOpt.advancedIk = true;
        ikOpt.straightness = 0.4f;
        ikOpt.maxSpeed = 200.0f;
        ikOpt.maxReachDistance = impl_->cfReachLength;
        ikOpt.clampElbowMax = (impl_->cfForwardsAmount < -0.3f);
        ikOpt.maxElbowAngle = st.maxElbowAngleRandom;
        ikOpt.solveWrist = p.alignWristsToFloor;
        ikOpt.wristTarget = target;
        ikOpt.wristNormal = wristNormal;
        ikOpt.wristUseActualAngles = p.handsAndKnees;
        ikOpt.wristTwistLimit = p.handsAndKnees ? 1.0f : 2.4f;
        ikOpt.muscleStrengthOverride = activeArmStiff * activeArmStiff;
        ikOpt.muscleDampingOverride = 2.0f * activeArmStiff * p.armDamping;

        if (impl_->cfForwardsAmount < 0.0f || !armCollided)
        {
            if (std::fabs(impl_->stLastTwist) < 2.0f)
            {
                ikOpt.clavicleMode = detail::ClavicleMatchMode::UsingTwist;
                req.SetJointLean1(clId, 0.0f);
                req.SetJointLean2(clId, 0.0f);
            }
            else
            {
                ikOpt.clavicleMode = detail::ClavicleMatchMode::None;
                req.SetJointTarget3Dof(clId, st.onBackRandomL1, st.onBackRandomL2, 0.3f);
            }
        }
        else
        {
            ikOpt.clavicleMode = detail::ClavicleMatchMode::None;
            req.SetJointTarget3Dof(clId, 0.0f, 0.0f, joints_[static_cast<int>(clId)].twist);
            req.SetJointLean1(JointId::Spine3, -1.0f);
            req.SetJointLean1(JointId::Spine2, -1.0f);
        }

        if (armCollided && hit.hit && p.handsAndKnees)
        {
            if (impl_->cfFloorTime <= 0.0f)
            {
                impl_->cfFloorTime = 1.0e-5f;
                impl_->cfRestart = 0.1f;
            }
            else if (impl_->cfRestart < 1.0f)
            {
                impl_->cfRestart = 0.1f;
            }
        }
        else if (!armCollided && p.handsAndKnees)
        {
            if (impl_->cfRestart < 1.0f)
                impl_->cfRestart -= dt;
            if (impl_->cfRestart < 0.0f)
                impl_->cfFloorTime = -1.0f;
        }

        detail::ApplyExactArmIk(ikOpt, rig_, parts_, joints_, effectors_, restElb, req);
    };

    if (useLeftArm)
        tickArmState(impl_->cfLeftArm, lArmStiff);
    if (useRightArm)
        tickArmState(impl_->cfRightArm, rArmStiff);

    // HeadLook & keepHeadAwayFromGround
    if (p.useHeadLook && !impl_->headLookActive)
    {
        const float neckStiff = std::max(3.0f, p.armStiffness * std::min(armStrengthLeft, armStrengthRight));
        // Falling backwards the chin goes to the chest, the look down the front of the body: people
        // keep the back of the head off the floor so. Looking along such a fall puts the head back,
        // and it reaches the floor first.
        const Vec3 headPos = parts_[static_cast<int>(BodyPartId::Head)].worldTransform.pos;
        const Vec3 chinTuck = (-bodyUp * 0.8f - bodyBack * 0.6f).Normalized(-bodyUp);
        const Vec3 lookDir = (impl_->cfFallDirection * (1.0f - backwards) + chinTuck * backwards).Normalized(chinTuck);
        HeadLookParams hl{};
        hl.start = true;
        hl.targetWorld = headPos + lookDir;
        hl.targetVelWorld = parts_[static_cast<int>(BodyPartId::Spine3)].linearVelocity;
        hl.stiffness = neckStiff;
        hl.damping = 1.0f;
        hl.alwaysLook = true;
        hl.keepHeadAwayFromGround = impl_->cfHeadAvoidActive && !p.handsAndKnees;
        hl.groundNormal = up;
        StepHeadLook(dt, true, hl, TaskPriority::Reflex, 3);
        req.SetMaskOpposeGravity(kMaskHead, 1.0f);
    }
    else if (impl_->cfHeadAvoidActive && !p.handsAndKnees)
    {
        float nl1 = 0.0f, nl2 = 0.0f;
        ComputeKeepHeadAwayFromGround(
            parts_[static_cast<int>(BodyPartId::Neck)].worldTransform,
            -impl_->cfFallDirection, 1.0f, impl_->torsoCanonicalAxes, nl1, nl2);
        req.SetMaskActive(kMaskHead, true);
        req.SetJointLean1(JointId::LowerNeck, nl1);
        req.SetJointLean2(JointId::LowerNeck, nl2);
        req.SetJointLean1(JointId::UpperNeck, nl1);
        req.SetJointLean2(JointId::UpperNeck, nl2);
        req.SetMaskStiffness(kMaskHead, p.torsoStiffness, 1.0f);
        req.SetMaskOpposeGravity(kMaskHead, 1.0f);
    }

    arbitrator_.Submit(req);
    impl_->catchFallTimer += dt;
}

// =============================================================================
// Behavior 4: BallisticReaction (Exact 1:1 Shot + NewHit + ControlStiffness
//   + Exag/CPain + ShockSpin + ReachForWound + DefaultArmMotion + JustWhenFallen)
// =============================================================================

void ProceduralCharacter::StepBallisticReaction(IPhysicsAdapter& physics, float dt)
{
    const BallisticReactionParams& p = impl_->ballistic;
    const Vec3 up = metrics_.upAxis;
    const Vec3 bodyRight = impl_->canonicalComFrame.right;
    const Vec3 bodyBack = impl_->canonicalComFrame.up;

    const int hitPartIdx = std::max(0, std::min(static_cast<int>(p.hitPart), kBodyPartCount - 1));
    const BodyPartState& hitBody = parts_[hitPartIdx];

    // First-frame impact initialization (world-to-local hit point, pain & spin setup)
    if (!impl_->shotImpulseApplied)
    {
        impl_->shotImpulseApplied = true;

        Vec3 hitNormalWorld = p.hitNormalWorld.Normalized(-bodyBack);
        if (p.localHitPointInfo)
        {
            impl_->shotHitPointLocal = p.hitPointLocal;
            impl_->shotHitPointWorld = hitBody.worldTransform.TransformPoint(p.hitPointLocal);
            impl_->shotHitNormalLocal = hitBody.worldTransform.InverseTransformVector(hitNormalWorld);
        }
        else
        {
            impl_->shotHitPointWorld = p.hitPointWorld;
            impl_->shotHitPointLocal = hitBody.worldTransform.InverseTransformPoint(p.hitPointWorld);
            impl_->shotHitNormalLocal = hitBody.worldTransform.InverseTransformVector(hitNormalWorld);
        }

        if (p.applyImpulseToPhysics && p.hitImpulseWorld.LengthSq() > kEpsilon)
        {
            physics.ApplyPartImpulse(hitPartIdx, p.hitImpulseWorld, impl_->shotHitPointWorld);
        }

        const Vec3 bulletVelRaw = (p.bulletVelWorld.LengthSq() > kEpsilon)
            ? p.bulletVelWorld
            : ((p.hitImpulseWorld.LengthSq() > kEpsilon) ? p.hitImpulseWorld : (-hitNormalWorld * 50.0f));
        impl_->shotVelForwards = -bodyBack.Dot(bulletVelRaw);

        // Compute hitPointRight relative to torso center
        const Mat34& baseTm = parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform;
        if (hitPartIdx >= static_cast<int>(BodyPartId::Pelvis) && hitPartIdx <= static_cast<int>(BodyPartId::Spine3))
            impl_->shotHitPointRight = impl_->torsoCanonicalAxes ? -impl_->shotHitPointLocal.y : impl_->shotHitPointLocal.x;
        else
            impl_->shotHitPointRight = (impl_->shotHitPointWorld - baseTm.pos).Dot(bodyRight);
        impl_->shotHitPointRight = Clamp(impl_->shotHitPointRight, -2.0f, 2.0f);

        // Exaggeration lean1/lean2/twist
        const Vec3 bVelLvl = LevelVector(bulletVelRaw, up, 0.0f).Normalized();
        const Vec3 backLvl = LevelVector(bodyBack, up, 0.0f).Normalized();
        const Vec3 rightLvl = LevelVector(bodyRight, up, 0.0f).Normalized();
        impl_->shotExagLean1 = -backLvl.Dot(bVelLvl);
        impl_->shotExagLean2 = -rightLvl.Dot(bVelLvl);
        const Vec3 moment = (bulletVelRaw.Length() > kFloatEps)
            ? ((impl_->shotHitPointWorld - hitBody.worldTransform.pos).Cross(bulletVelRaw) / bulletVelRaw.Length())
            : Vec3::Zero();
        impl_->shotExagTwist = 10.0f * impl_->canonicalComFrame.forward.Dot(moment);

        if (hitPartIdx <= static_cast<int>(BodyPartId::Spine1))
        {
            impl_->shotExagLean1 *= -1.0f;
            impl_->shotExagLean2 *= -1.0f;
        }

        // ShockSpin initialization
        if (p.addShockSpin)
        {
            impl_->shotTorqueSpin = impl_->rng.NextRanged(p.shockSpinMin, p.shockSpinMax);
            if (impl_->shotExagTwist < 0.0f)
                impl_->shotTorqueSpin = -impl_->shotTorqueSpin;
            impl_->shotTorqueSpinTime = 1.0f;
        }
        else if (std::fabs(p.shockSpinTorque) > kEpsilon)
        {
            const Vec3 lever = impl_->shotHitPointWorld - metrics_.comPos;
            const Vec3 spinAxis = lever.Cross(hitNormalWorld).Normalized(up);
            physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine2), spinAxis * p.shockSpinTorque);
        }

        // Select wound reach arm(s)
        bool useLeft = p.reachWithLeftArm;
        bool useRight = p.reachWithRightArm;
        if (p.autoSelectReachArms)
        {
            const bool hitLArm = (hitPartIdx >= static_cast<int>(BodyPartId::LeftClavicle) &&
                                  hitPartIdx <= static_cast<int>(BodyPartId::LeftHand));
            const bool hitRArm = (hitPartIdx >= static_cast<int>(BodyPartId::RightClavicle) &&
                                  hitPartIdx <= static_cast<int>(BodyPartId::RightHand));
            constexpr float kSide = 0.06f;
            useLeft = (impl_->shotHitPointRight > -kSide && !hitLArm) || hitRArm;
            useRight = (impl_->shotHitPointRight <= kSide && !hitRArm) || hitLArm;
        }

        if (p.reachForWound && useLeft)
        {
            impl_->shotWoundLPart = hitPartIdx;
            impl_->shotWoundLOffset = impl_->shotHitPointLocal;
            impl_->shotWoundLNormal = impl_->shotHitNormalLocal;
            impl_->shotHitTimeLeft = 0.0f;
            impl_->shotNewReachL = true;
        }
        if (p.reachForWound && useRight)
        {
            impl_->shotWoundRPart = hitPartIdx;
            impl_->shotWoundROffset = impl_->shotHitPointLocal;
            impl_->shotWoundRNormal = impl_->shotHitNormalLocal;
            impl_->shotHitTimeRight = -0.1f;
            impl_->shotNewReachR = true;
        }
        if (useLeft && useRight)
        {
            const Vec3 localOff = impl_->torsoCanonicalAxes ? Vec3{0.05f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 0.05f};
            impl_->shotWoundLOffset += localOff;
            impl_->shotWoundROffset -= localOff;
        }
        impl_->shotHeadLookAtWound = p.reachForWound && p.lookAtWound &&
            (p.hitPart != BodyPartId::Head && p.hitPart != BodyPartId::Neck);
    }

    impl_->shotTime += dt;
    impl_->shotHitTime += dt;
    impl_->shotHitTimeLeft += dt;
    impl_->shotHitTimeRight += dt;
    impl_->shotControlStiffnessTime += dt;

    // Update world hit point
    impl_->shotHitPointWorld = hitBody.worldTransform.TransformPoint(impl_->shotHitPointLocal);

    if (impl_->balancer.failed)
        impl_->shotFalling = true;

    // ControlStiffness stiffness recovery ramp
    const float rampDur = (p.initialWeaknessDuration > kFloatEps) ? p.initialWeaknessDuration : 0.4f;
    if (impl_->shotControlStiffnessTime >= p.initialWeaknessZeroDuration)
        impl_->shotControlStiffnessScale = std::min(1.0f, impl_->shotControlStiffnessScale + dt / rampDur);

    const float scale = Clamp((1.0f - p.loosenessAmount) + impl_->shotControlStiffnessScale * p.loosenessAmount, 0.05f, 1.0f);
    const float strengthScale = (0.5f + 0.5f * impl_->shotUpperBodyStiffness) * (1.0f + (1.0f - scale) * p.kMultOnLoose);
    // Honor initialWeaknessScale < 1.0 if caller requested explicit strength dip as well as looseness ramp
    const float weakStrFactor = Lerp(Clamp(p.initialWeaknessScale, 0.05f, 1.0f), 1.0f, impl_->shotControlStiffnessScale);

    // ShockSpin decay torque
    if (p.addShockSpin && impl_->shotTorqueSpinTime >= 0.0f)
    {
        Vec3 torqueVec = (joints_[static_cast<int>(JointId::Spine3)].worldAnchor -
                          joints_[static_cast<int>(JointId::Spine0)].worldAnchor).Normalized(up);
        const float twistVelMag = std::fabs(torqueVec.Dot(metrics_.comAngVel));
        if (p.shockSpinMaxTwistVel > 0.0f && twistVelMag > p.shockSpinMaxTwistVel)
        {
            impl_->shotTorqueSpinTime = -1.0f;
        }
        else
        {
            torqueVec *= (impl_->shotTorqueSpin * impl_->shotTorqueSpinTime);
            if (p.shockSpinLiftForceMult > 0.0f)
            {
                Vec3 lift{std::fabs(torqueVec.x), std::fabs(torqueVec.y), std::fabs(torqueVec.z)};
                lift *= p.shockSpinLiftForceMult;
                physics.ApplyPartForce(static_cast<int>(BodyPartId::Spine2), lift);
                physics.ApplyPartForce(static_cast<int>(BodyPartId::Spine3), lift * p.shockSpinScalePerComponent);
                physics.ApplyPartForce(static_cast<int>(BodyPartId::Spine0), lift * (p.shockSpinScalePerComponent * p.shockSpinScalePerComponent));
            }
            const Vec3 t1 = torqueVec * p.shockSpinScalePerComponent;
            physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine1), t1);
            physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine3), t1);
            physics.ApplyPartTorque(static_cast<int>(BodyPartId::Spine0), t1 * p.shockSpinScalePerComponent);
            impl_->shotTorqueSpinTime += (-1.0f - impl_->shotTorqueSpinTime) * (dt * p.shockSpinDecayMult);
        }
    }

    LimbRequest req{};
    req.behaviorId = static_cast<int>(BehaviorId::BallisticReaction);
    req.priority = TaskPriority::Reflex;
    req.subPriority = 0;

    if (!impl_->shotFalling)
    {
        // ControlStiffness stiffnesses & gravity opposition
        const float oppGravArm = 0.5f + 0.5f * impl_->shotUpperBodyStiffness;
        const float armStiffEff = std::max(1.0f, p.armStiffness * strengthScale * weakStrFactor);
        const float spineStiffEff = std::max(1.0f, p.bodyStiffness * strengthScale * weakStrFactor);
        const float armMStiff = (p.minArmsLooseness > 0.0f) ? Clamp(scale, p.minArmsLooseness, 2.0f) : scale;

        req.SetMaskActive(kMaskUpperBody, true);
        req.SetMaskStiffness(kMaskSpineOnly, spineStiffEff, p.spineDamping * scale, scale);
        req.SetMaskOpposeGravity(kMaskSpineOnly, 1.0f + impl_->shotUpperBodyStiffness);

        req.SetMaskStiffness(kMaskArms, armStiffEff, 1.0f * scale, armMStiff);
        req.SetMaskOpposeGravity(kMaskArms, oppGravArm);
        req.SetJointStiffness(JointId::LeftWrist, 13.0f, 1.0f, 1.0f);
        req.SetJointStiffness(JointId::RightWrist, 13.0f, 1.0f, 1.0f);

        if (p.stableHandsAndNeck)
            req.SetMaskStiffness(kMaskHead, p.neckStiffness, p.neckDamping, 1.5f);
        else
            req.SetMaskStiffness(kMaskHead, p.neckStiffness * strengthScale, p.neckDamping * scale, scale * 1.5f);
        req.SetMaskOpposeGravity(kMaskHead, 1.0f);

        // Lower-body leg muscleStiffness & strength loosening (exact controlStiffness lower-body pass)
        {
            const float scale4B = (p.minLegsLooseness > 0.0f) ? Clamp(scale, p.minLegsLooseness, 2.0f) : scale;
            const float legMStiff = 1.5f * scale4B;
            req.SetJointMuscleStiffness(JointId::LeftHip, legMStiff);
            req.SetJointMuscleStiffness(JointId::LeftKnee, legMStiff);
            req.SetJointMuscleStiffness(JointId::RightHip, legMStiff);
            req.SetJointMuscleStiffness(JointId::RightKnee, legMStiff);

            if (impl_->balancer.active)
            {
                const float strengthScale4B = (0.5f + 0.5f * impl_->shotLowerBodyStiffness) *
                    (1.0f + (1.0f - scale4B) * p.kMult4Legs);

                const float lStiff = impl_->balancer.leftLegStiffness * strengthScale4B;
                float lStr = lStiff * lStiff;
                req.SetJointMuscleStrength(JointId::LeftHip, lStr);
                if (impl_->balancer.ro.taperKneeStrength &&
                    impl_->balancer.footState.footChoice != detail::StepFootChoice::LeftStep)
                {
                    const float ang = -joints_[static_cast<int>(JointId::LeftKnee)].lean1;
                    lStr *= Clamp(1.0f - 2.0f * (ang - 1.5f) / (kPi - 1.5f), 0.2f, 1.0f);
                }
                req.SetJointMuscleStrength(JointId::LeftKnee, lStr);

                const float rStiff = impl_->balancer.rightLegStiffness * strengthScale4B;
                float rStr = rStiff * rStiff;
                req.SetJointMuscleStrength(JointId::RightHip, rStr);
                if (impl_->balancer.ro.taperKneeStrength &&
                    impl_->balancer.footState.footChoice != detail::StepFootChoice::RightStep)
                {
                    const float ang = -joints_[static_cast<int>(JointId::RightKnee)].lean1;
                    rStr *= Clamp(1.0f - 2.0f * (ang - 1.5f) / (kPi - 1.5f), 0.2f, 1.0f);
                }
                req.SetJointMuscleStrength(JointId::RightKnee, rStr);
            }
        }

        // Exaggeration / Conscious Pain Spine response
        const float exagEnd = p.exagDuration + p.exagSmooth2Zero + p.exagZeroTime;
        if (impl_->shotHitTime < exagEnd)
        {
            float pain = 0.0f;
            if (impl_->shotHitTime < p.exagDuration)
                pain = 1.0f;
            else if (impl_->shotHitTime < p.exagDuration + p.exagSmooth2Zero && p.exagSmooth2Zero > 1.0e-5f)
                pain = (p.exagDuration + p.exagSmooth2Zero - impl_->shotHitTime) / p.exagSmooth2Zero;

            const float bl1 = pain * p.exagMag * impl_->shotExagLean1;
            const float bl2 = pain * p.exagMag * impl_->shotExagLean2;
            const float btw = pain * p.exagTwistMag * impl_->shotExagTwist;
            req.SetJointTarget3Dof(JointId::Spine0, bl1 * 0.25f, bl2 * 0.25f, btw * 0.25f);
            req.SetJointTarget3Dof(JointId::Spine1, bl1 * 0.25f, bl2 * 0.25f, btw * 0.25f);
            req.SetJointTarget3Dof(JointId::Spine2, bl1 * 0.25f, bl2 * 0.25f, btw * 0.25f);
            req.SetJointTarget3Dof(JointId::Spine3, bl1 * 0.25f, bl2 * 0.25f, btw * 0.25f);
        }
        else
        {
            const float sRampUp = exagEnd;
            const float sHold = sRampUp + p.cpainSmooth2Time;
            const float sRampDown = sHold + p.cpainDuration;
            const float sEnd = sRampDown + p.cpainSmooth2Zero;
            float pain = 0.0f;
            if (impl_->shotHitTime >= sRampUp && impl_->shotHitTime < sHold && p.cpainSmooth2Time > 1.0e-5f)
                pain = (impl_->shotHitTime - sRampUp) / p.cpainSmooth2Time;
            else if (impl_->shotHitTime >= sHold && impl_->shotHitTime < sRampDown)
                pain = 1.0f;
            else if (impl_->shotHitTime >= sRampDown && impl_->shotHitTime < sEnd && p.cpainSmooth2Zero > 1.0e-5f)
                pain = (sEnd - impl_->shotHitTime) / p.cpainSmooth2Zero;

            if (pain > 0.0f)
            {
                const float twL2 = impl_->shotHitPointRight * -10.0f * pain * p.cpainTwistMag;
                float pr = pain * p.cpainMag;
                if (impl_->shotVelForwards > 0.0f)
                    pr *= 0.75f;
                req.SetJointTarget3Dof(JointId::Spine0, pr * 0.25f, twL2 * 0.25f, twL2 * 0.25f);
                req.SetJointTarget3Dof(JointId::Spine1, pr * 0.25f, twL2 * 0.25f, twL2 * 0.25f);
                req.SetJointTarget3Dof(JointId::Spine2, pr * 0.25f, twL2 * 0.25f, twL2 * 0.25f);
                req.SetJointTarget3Dof(JointId::Spine3, pr * 0.25f, twL2 * 0.25f, twL2 * 0.25f);
            }
        }
    }
    else
    {
        // JustWhenFallen -> activate CatchFall with exact stiffnesses
        if (!impl_->shotJustWhenFallenEntered)
            impl_->shotJustWhenFallenEntered = true;
        if (p.autoCatchFallOnFail && !impl_->catchFallActive)
        {
            const float uScale = 0.5f + 0.5f * impl_->shotUpperBodyStiffness;
            const float lScale = 0.5f + 0.5f * impl_->shotLowerBodyStiffness;
            CatchFallParams cf{};
            cf.start = true;
            cf.legStiffness = 6.0f * lScale;
            cf.torsoStiffness = 9.0f * uScale;
            cf.armStiffness = 15.0f * uScale;
            Configure(cf);
        }
    }

    // ReachForWound (local-frame wound tracking + two-bone arm IK)
    auto tickReachWound = [&](bool isLeft, bool& enabled, bool& newReach, float hitTimeArm,
                              int woundPart, const Vec3& woundOff, const Vec3& woundNrm,
                              detail::WoundReachState& st) {
        const bool canReach = p.reachForWound && (woundPart >= 0) &&
            (hitTimeArm >= p.timeBeforeReachForWound) &&
            (hitTimeArm < p.grabHoldTime + p.timeBeforeReachForWound);
        if (!enabled && canReach && newReach)
        {
            enabled = true;
            newReach = false;
            st.isLeft = isLeft;
            st.direction = isLeft ? 1.0f : -1.0f;
            st.woundPart = woundPart;
            st.offset = woundOff;
            st.normal = woundNrm;
        }
        else if (enabled && !canReach)
        {
            enabled = false;
            req.SetJointTarget3Dof(isLeft ? JointId::LeftWrist : JointId::RightWrist, 0.0f, 0.0f, 0.0f);
        }

        if (!enabled)
            return;

        const JointId clId = isLeft ? JointId::LeftClavicle : JointId::RightClavicle;
        const JointId shId = isLeft ? JointId::LeftShoulder : JointId::RightShoulder;
        const JointId elId = isLeft ? JointId::LeftElbow : JointId::RightElbow;
        const JointId wrId = isLeft ? JointId::LeftWrist : JointId::RightWrist;
        const BodyPartId handPartId = isLeft ? BodyPartId::LeftHand : BodyPartId::RightHand;
        const Mat34& restElb = isLeft ? impl_->leftElbowRestMat : impl_->rightElbowRestMat;

        const BodyPartState& wp = parts_[st.woundPart];
        const Vec3 grabPoint = wp.worldTransform.TransformPoint(st.offset);
        const Vec3 worldNormal = wp.worldTransform.TransformVector(st.normal).Normalized(-bodyBack);
        const Vec3 shPos = joints_[static_cast<int>(shId)].worldAnchor;
        const Vec3 shoulder2Grab = grabPoint - shPos;

        const Vec3 sh2Centre = (parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos - shPos).Normalized();
        const float clavDistL1 = Clamp(shoulder2Grab.Dot(sh2Centre) - 0.1f, -0.3f, 0.6f) * 3.0f;
        req.SetJointLean1(clId, rig_.GetJoint(clId).maxLean1 * clavDistL1);
        req.SetJointLean2(clId, 0.0f);
        req.SetJointOpposeGravity(shId, 1.0f);
        req.SetJointOpposeGravity(clId, 1.0f);
        req.SetJointOpposeGravity(elId, 1.0f);

        const Vec3 pushNormal = (-bodyBack).Normalized();
        const Vec3 handPosCur = parts_[static_cast<int>(handPartId)].worldTransform.pos;
        const float distance = (handPosCur - grabPoint).Length();

        const Vec3 el2Wr = (joints_[static_cast<int>(wrId)].worldAnchor - joints_[static_cast<int>(elId)].worldAnchor).Normalized();
        const Vec3 handPos2 = (joints_[static_cast<int>(wrId)].worldAnchor + el2Wr * 0.09f - grabPoint).Normalized();
        float dot = handPos2.Dot(pushNormal);
        const bool avoid = (dot < 0.0f);
        const bool outOfRange = (shoulder2Grab.Length() > 0.65f);

        Vec3 targetPos{};
        if ((distance > 0.15f && distance < 0.45f) || (avoid && !outOfRange))
        {
            dot = (distance > 0.15f && distance < 0.45f) ? 1.0f : std::fabs(Clamp(dot, -0.1f, 0.1f) * 10.0f);
            const float normalAdd = std::min(distance * 0.5f, 0.25f);
            targetPos = grabPoint + pushNormal * (normalAdd * dot);
            if (avoid)
            {
                Vec3 pelvis2Hip = joints_[static_cast<int>(JointId::RightHip)].worldAnchor -
                                  parts_[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos;
                if (isLeft) pelvis2Hip = -pelvis2Hip;
                targetPos += pelvis2Hip * (12.0f * normalAdd * dot);
            }
        }
        else
        {
            targetPos = grabPoint - worldNormal * 0.05f;
        }

        const Vec3 sh2Sp2 = (parts_[static_cast<int>(BodyPartId::Spine2)].worldTransform.pos - shPos).Normalized();
        float armTwist = Clamp(shoulder2Grab.Dot(sh2Sp2) - 0.15f, -0.3f, 0.3f) * 1.5f;
        if (st.woundPart >= static_cast<int>(BodyPartId::LeftThigh) &&
            st.woundPart <= static_cast<int>(BodyPartId::RightShin))
            armTwist = 1.0f;

        st.dist2Target = (handPosCur - targetPos).Length();

        const float reachStiffEff = std::max(1.0f, p.reachStiffness * strengthScale * weakStrFactor);
        detail::ExactArmIkOptions ikOpt{};
        ikOpt.isLeft = isLeft;
        ikOpt.targetWorld = targetPos;
        ikOpt.twist = armTwist;
        ikOpt.dragReduction = 0.0f;
        ikOpt.clavicleMode = detail::ClavicleMatchMode::None;
        ikOpt.solveWrist = (distance < 0.4f);
        ikOpt.wristTarget = grabPoint;
        ikOpt.wristNormal = worldNormal;
        ikOpt.wristUseActualAngles = false;
        ikOpt.wristTwistLimit = 2.4f;
        ikOpt.muscleStrengthOverride = reachStiffEff * reachStiffEff;
        ikOpt.muscleDampingOverride = 2.0f * reachStiffEff;

        detail::ApplyExactArmIk(ikOpt, rig_, parts_, joints_, effectors_, restElb, req);
        if (distance >= 0.4f)
            req.SetJointTarget3Dof(wrId, 0.0f, 0.0f, 0.0f);

        const JointMask armMask = isLeft ? kMaskLeftArm : kMaskRightArm;
        req.SetMaskActive(armMask, true);
        req.SetMaskStiffness(armMask, reachStiffEff, 1.0f);
        req.SetJointStiffness(wrId, 10.0f, 1.0f);

        if (impl_->shotFalling && impl_->catchFallActive)
            impl_->catchFall.excludeMask |= armMask;
    };

    if (impl_->catchFallActive)
        impl_->catchFall.excludeMask = 0;

    tickReachWound(true, impl_->shotReachLeftEnabled, impl_->shotNewReachL, impl_->shotHitTimeLeft,
                   impl_->shotWoundLPart, impl_->shotWoundLOffset, impl_->shotWoundLNormal, impl_->shotReachLeft);
    tickReachWound(false, impl_->shotReachRightEnabled, impl_->shotNewReachR, impl_->shotHitTimeRight,
                   impl_->shotWoundRPart, impl_->shotWoundROffset, impl_->shotWoundRNormal, impl_->shotReachRight);

    // Default arm motion for non-reaching arms when not falling & BodyBalance not active
    if (!impl_->shotFalling && !impl_->bodyBalanceActive)
    {
        const Vec3 lean = parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos -
                          parts_[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos;
        const Vec3 leanVel = parts_[static_cast<int>(BodyPartId::Spine3)].linearVelocity -
                             parts_[static_cast<int>(BodyPartId::Pelvis)].linearVelocity;
        const Vec3 fall = (lean * 0.5f + leanVel * 0.3f) * 2.0f;
        const float fallMag = Clamp(leanVel.Length() - 0.15f, 0.0f, 1.0f);

        if (!impl_->shotReachLeftEnabled)
        {
            const Mat34& shMat = joints_[static_cast<int>(JointId::LeftShoulder)].jointFrameParent;
            const JointSpec& shSpec = rig_.GetJoint(JointId::LeftShoulder);
            const JointSpec& clSpec = rig_.GetJoint(JointId::LeftClavicle);
            const float fallX = 4.0f * fall.Dot(shMat.right);
            const float fallZ = Clamp(4.0f * fall.Dot((shMat.up - shMat.forward) * 0.707f), -8.0f, 8.0f);
            float l1 = -std::sin(fallX);
            if (l1 < 0.0f) l1 *= -0.7f;
            const float l2 = std::cos(fallX) + fallZ - 0.5f * fallMag;
            req.SetJointTarget3Dof(JointId::LeftShoulder,
                Lerp((l1 + shSpec.MidLean1()) * fallMag, 0.0f, 1.0f - fallMag),
                Lerp((l2 + shSpec.MidLean2()) * fallMag + 0.2f * (1.0f - fallMag), 0.0f, 1.0f - fallMag),
                0.0f);
            req.SetJointTarget3Dof(JointId::LeftClavicle, 0.0f, Lerp((l2 + clSpec.MidLean2()) * fallMag, 0.0f, 1.0f - fallMag), 0.0f);
            req.SetJointTarget1Dof(JointId::LeftElbow, Lerp(1.0f * fallMag + 0.7f * (1.0f - fallMag), 0.0f, 1.0f - fallMag));
            req.SetJointTarget3Dof(JointId::LeftWrist, 0.0f, 0.0f, 0.0f);
        }
        if (!impl_->shotReachRightEnabled)
        {
            const Mat34& shMat = joints_[static_cast<int>(JointId::RightShoulder)].jointFrameParent;
            const JointSpec& shSpec = rig_.GetJoint(JointId::RightShoulder);
            const float fallX = 4.0f * fall.Dot(shMat.right);
            const float fallZ = Clamp(4.0f * fall.Dot((shMat.up + shMat.forward) * 0.707f), -8.0f, 8.0f);
            float l1 = -std::sin(fallX);
            if (l1 < 0.0f) l1 *= 0.7f;
            const float l2 = std::cos(fallX) + fallZ - 0.5f * fallMag;
            req.SetJointTarget3Dof(JointId::RightShoulder,
                Lerp((l1 + shSpec.MidLean1()) * fallMag, 0.0f, 1.0f - fallMag),
                Lerp((l2 + shSpec.MidLean2()) * fallMag + 0.2f * (1.0f - fallMag), 0.0f, 1.0f - fallMag),
                Lerp(-0.1f, 0.0f, 1.0f - fallMag));
            req.SetJointTarget3Dof(JointId::RightClavicle, 0.0f, 0.0f, 0.0f);
            req.SetJointTarget1Dof(JointId::RightElbow, Lerp(0.8f * fallMag, 0.0f, 1.0f - fallMag));
            req.SetJointTarget3Dof(JointId::RightWrist, 0.0f, 0.0f, 0.0f);
        }
    }

    arbitrator_.Submit(req);

    // Shot HeadLook (at wound or headLookPos)
    if ((impl_->shotHeadLookAtWound || p.hasHeadLookPos) && !impl_->headLookActive && !impl_->shotFalling)
    {
        HeadLookParams hl{};
        hl.start = true;
        hl.targetWorld = impl_->shotHeadLookAtWound ? impl_->shotHitPointWorld : p.headLookPosWorld;
        hl.targetVelWorld = impl_->shotHeadLookAtWound ? hitBody.linearVelocity : Vec3::Zero();
        hl.stiffness = p.neckStiffness;
        hl.damping = p.neckDamping;
        hl.alwaysLook = true;
        StepHeadLook(dt, true, hl, TaskPriority::Reflex, 3);
    }
}

// =============================================================================
// Behavior 6: StaggerFall (Exact 1:1 Stiffness Ramps, AutoLean, Per-Step Decay,
//   Push-Off Knees & Toe Timers, UpperBodyReaction)
// =============================================================================

void ProceduralCharacter::StepStaggerFall(IPhysicsAdapter& physics, float dt)
{
    const StaggerFallParams& p = impl_->stagger;
    const Vec3 up = metrics_.upAxis;
    const Vec3 bodyRight = impl_->canonicalComFrame.right;
    const Vec3 bodyBack = impl_->canonicalComFrame.up;
    const Vec3 floorVel = physics.GetFloorVelocity();

    if (impl_->balancer.failed)
    {
        if (!impl_->staggerFallHandled)
        {
            impl_->staggerFallHandled = true;
            impl_->balancer.autoLeanActive = false;
            impl_->balancer.autoLeanHipsActive = false;
            if (p.triggerCatchFallOnFail && !impl_->catchFallActive)
            {
                CatchFallParams cf{};
                cf.start = true;
                Configure(cf);
            }
        }
        return;
    }

    impl_->staggerTimer += dt;

    const Vec3 comVel = metrics_.comVelRelative;
    const Vec3 comVelNorm = comVel.Normalized();
    const float backDotVel = bodyBack.Dot(comVelNorm);
    const float sideDotVel = bodyRight.Dot(comVelNorm);
    const bool goingBackwards = (backDotVel > 0.0f);

    // Stiffness ramps over [timeStartEnd, timeStartEnd + rampTimeToEndValues]
    float rampT = 0.0f;
    if (impl_->staggerTimer >= p.timeStartEnd + p.rampTimeToEndValues - kFloatEps)
        rampT = 1.0f;
    else if (impl_->staggerTimer >= p.timeStartEnd && p.rampTimeToEndValues > kFloatEps)
        rampT = (impl_->staggerTimer - p.timeStartEnd) / p.rampTimeToEndValues;

    const float spineStiff = Lerp(p.bodyStiffness, p.spineStiffnessEnd, rampT);
    const float armStiff = Lerp(p.armStiffness, p.armStiffnessEnd, rampT);
    float lowerBodyStiff = p.legStiffness + (goingBackwards ? 0.0f : 2.0f);
    lowerBodyStiff = Lerp(lowerBodyStiff, p.lowerBodyStiffnessEnd, rampT);

    // AutoLean into velocity direction
    const float leanRamp = Clamp(impl_->staggerTimer * p.leanInDirRate, 0.0f, 1.0f);
    const float leanAmt = leanRamp * (goingBackwards ? p.leanInDirMaxB : p.leanInDirMaxF);
    const float leanHipsAmt = leanRamp * (goingBackwards ? p.leanHipsMaxB : p.leanHipsMaxF);
    impl_->balancer.autoLeanActive = true;
    impl_->balancer.autoLeanDir = comVelNorm;
    impl_->balancer.autoLeanAmount = leanAmt;
    impl_->balancer.autoLeanHipsActive = true;
    impl_->balancer.autoLeanHipsDir = comVelNorm;
    impl_->balancer.autoLeanHipsAmount = leanHipsAmt;

    // Balancer stagger flags & step counting
    const detail::StepFootChoice footChoice = impl_->balancer.footState.footChoice;
    impl_->balancer.hasCustomStagger = true;
    impl_->balancer.customStagger = true;
    impl_->balancer.hasCustomBalanceTime = true;
    impl_->balancer.customBalanceTime = p.stepTimeBias;
    if (footChoice != detail::StepFootChoice::NotStepping)
    {
        impl_->balancer.hasCustomPlantLeg = true;
        impl_->balancer.customPlantLeg = (impl_->rng.NextFloat01() > (1.0f - p.staggerStepProb));
    }
    if (footChoice != detail::StepFootChoice::NotStepping && impl_->staggerLastFootState != footChoice)
    {
        impl_->staggerLastFootState = footChoice;
        impl_->staggerNumSteps++;
        if (footChoice == detail::StepFootChoice::LeftStep)
            impl_->staggerLeftToeTimer = 4.0f / 60.0f;
        else if (footChoice == detail::StepFootChoice::RightStep)
            impl_->staggerRightToeTimer = 4.0f / 60.0f;
    }
    impl_->staggerLeftToeTimer -= dt;
    impl_->staggerRightToeTimer -= dt;

    // HipPitch & spine leans
    float speed = Clamp(metrics_.comVelRelative.Length(), 0.0f, 6.0f) / 2.5f;
    float lean1 = -speed * backDotVel / 3.0f;
    float hipPitch = -lean1 * p.hipBendMult;
    if (p.alwaysBendForwards)
        hipPitch = -std::fabs(hipPitch);
    impl_->balancer.hipPitch = hipPitch;

    float lean2 = (sideDotVel < 0.0f) ? (speed * std::fabs(sideDotVel)) : (-speed * std::fabs(sideDotVel));
    if (goingBackwards)
    {
        lean2 *= p.lean2MultB;
        lean1 = 0.0f;
    }
    else
    {
        lean2 *= p.lean2MultF;
        lean1 = p.spineBendMult;
    }
    if (metrics_.comVel.Length() < 1.0f)
        lean2 *= 0.5f;

    // Per-step stiffness reduction & push-off knees/toes
    const float mStiffLeg = goingBackwards ? 1.0f : 0.7f;
    float stepRed = (impl_->staggerNumSteps > p.stepsTillStartEnd)
        ? static_cast<float>(impl_->staggerNumSteps - p.stepsTillStartEnd - 1) * p.perStepReduction
        : 0.0f;

    float ankleStiffL = lowerBodyStiff - 1.0f - stepRed;
    float kneeStiffL  = lowerBodyStiff - 3.0f - stepRed;
    float hipStiffL   = lowerBodyStiff - 1.0f - stepRed;
    float ankleStiffR = lowerBodyStiff - 1.0f - stepRed;
    float kneeStiffR  = lowerBodyStiff - 3.0f - stepRed;
    float hipStiffR   = lowerBodyStiff - 1.0f - stepRed;

    if (footChoice == detail::StepFootChoice::LeftStep)
    {
        const float stanceRed = (impl_->staggerNumSteps >= p.stepsTillStartEnd)
            ? static_cast<float>(impl_->staggerNumSteps - p.stepsTillStartEnd) * p.perStepReduction
            : 0.0f;
        ankleStiffR = lowerBodyStiff + 2.0f - stanceRed;
        kneeStiffR  = lowerBodyStiff - stanceRed;
        hipStiffR   = lowerBodyStiff - stanceRed;
    }
    else if (footChoice == detail::StepFootChoice::RightStep)
    {
        const float stanceRed = (impl_->staggerNumSteps >= p.stepsTillStartEnd)
            ? static_cast<float>(impl_->staggerNumSteps - p.stepsTillStartEnd) * p.perStepReduction
            : 0.0f;
        ankleStiffL = lowerBodyStiff + 2.0f - stanceRed;
        kneeStiffL  = lowerBodyStiff - stanceRed;
        hipStiffL   = lowerBodyStiff - stanceRed;
    }

    ankleStiffL = std::max(7.0f, ankleStiffL);
    kneeStiffL  = std::max(5.0f, kneeStiffL);
    hipStiffL   = std::max(5.0f, hipStiffL);
    ankleStiffR = std::max(7.0f, ankleStiffR);
    kneeStiffR  = std::max(5.0f, kneeStiffR);
    hipStiffR   = std::max(5.0f, hipStiffR);

    LimbRequest req{};
    req.behaviorId = static_cast<int>(BehaviorId::StaggerFall);
    req.priority = TaskPriority::Balance;
    req.subPriority = 2;

    // Spine
    const float motionMult = Clamp(2.0f * std::sqrt(0.5f * ComputeKineticEnergyPerKg(parts_, floorVel)), 0.001f, 1.0f);
    const float calmBlend = 1.0f - motionMult;

    req.SetMaskActive(kMaskSpineOnly, true);
    req.SetMaskStiffness(kMaskSpineOnly, spineStiff, p.spineDamping);
    req.SetJointLean1(JointId::Spine0, Lerp(lean1 * 0.25f, 0.0f, calmBlend));
    req.SetJointLean1(JointId::Spine1, Lerp(lean1 * 0.25f, 0.0f, calmBlend));
    req.SetJointLean1(JointId::Spine2, Lerp(lean1 * 0.25f, 0.0f, calmBlend));
    req.SetJointLean1(JointId::Spine3, Lerp(lean1 * 0.25f, 0.0f, calmBlend));
    req.SetJointLean2(JointId::Spine1, Lerp(lean2 * 0.25f, 0.0f, calmBlend));
    req.SetJointLean2(JointId::Spine2, Lerp(lean2 * 0.25f, 0.0f, calmBlend));
    req.SetJointLean2(JointId::Spine3, Lerp(lean2 * 0.25f, 0.0f, calmBlend));

    // Leg stiffness overrides (preserving balancer desired angles)
    req.SetJointStiffness(JointId::LeftHip, hipStiffL, 1.0f, mStiffLeg);
    req.SetJointStiffness(JointId::LeftKnee, kneeStiffL, 0.9f, mStiffLeg);
    req.SetJointStiffness(JointId::LeftAnkle, ankleStiffL, 1.0f, 4.0f);
    req.SetJointStiffness(JointId::RightHip, hipStiffR, 1.0f, mStiffLeg);
    req.SetJointStiffness(JointId::RightKnee, kneeStiffR, 0.9f, mStiffLeg);
    req.SetJointStiffness(JointId::RightAnkle, ankleStiffR, 1.0f, 4.0f);

    // Toe-timer ankle push-off
    if (footChoice == detail::StepFootChoice::LeftStep && impl_->staggerLeftToeTimer >= 0.0f)
        req.SetJointLean1(JointId::LeftAnkle, Clamp(joints_[static_cast<int>(JointId::LeftAnkle)].lean1 - 6.0f, -9.0f, 9.0f));
    if (footChoice == detail::StepFootChoice::RightStep && impl_->staggerRightToeTimer >= 0.0f)
        req.SetJointLean1(JointId::RightAnkle, Clamp(joints_[static_cast<int>(JointId::RightAnkle)].lean1 - 6.0f, -9.0f, 9.0f));

    // UpperBodyReaction default arms when requested and not overridden by Shot/BodyBalance
    if (p.upperBodyReaction && !impl_->bodyBalanceActive)
    {
        const Vec3 lean = parts_[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos -
                          parts_[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos;
        const Vec3 leanVel = parts_[static_cast<int>(BodyPartId::Spine3)].linearVelocity -
                             parts_[static_cast<int>(BodyPartId::Pelvis)].linearVelocity;
        const Vec3 fall = (lean * 0.5f + leanVel * 0.3f) * 2.0f;
        const float fallMag = Clamp(fall.Length() - 0.15f, 0.0f, 1.0f);

        req.SetMaskActive(kMaskArms, true);
        req.SetMaskStiffness(kMaskArms, armStiff, p.armDamping);
        req.SetJointOpposeGravity(JointId::LeftShoulder, fallMag);
        req.SetJointOpposeGravity(JointId::LeftClavicle, fallMag);
        req.SetJointOpposeGravity(JointId::RightShoulder, fallMag);
        req.SetJointOpposeGravity(JointId::RightClavicle, fallMag);

        const Mat34& lShMat = joints_[static_cast<int>(JointId::LeftShoulder)].jointFrameParent;
        const float lFallX = 4.0f * fall.Dot(lShMat.right);
        const float lFallZ = Clamp(4.0f * fall.Dot((lShMat.up - lShMat.forward) * 0.707f), -8.0f, 8.0f);
        const float lL1 = (-std::sin(lFallX) + rig_.GetJoint(JointId::LeftShoulder).MidLean1()) * fallMag;
        const float lL2 = (std::cos(lFallX) + lFallZ - 0.5f * fallMag + rig_.GetJoint(JointId::LeftShoulder).MidLean2()) * fallMag + 0.2f * (1.0f - fallMag);
        req.SetJointTarget3Dof(JointId::LeftShoulder, Lerp(lL1, 0.0f, calmBlend), Lerp(lL2, 0.5f, calmBlend), 0.0f);
        req.SetJointTarget1Dof(JointId::LeftElbow, Lerp(1.0f * fallMag + 0.7f * (1.0f - fallMag), 0.0f, calmBlend));
        req.SetJointTarget3Dof(JointId::LeftWrist, 0.0f, 0.0f, 0.0f);

        const Mat34& rShMat = joints_[static_cast<int>(JointId::RightShoulder)].jointFrameParent;
        const float rFallX = 4.0f * fall.Dot(rShMat.right);
        const float rFallZ = Clamp(4.0f * fall.Dot((rShMat.up + rShMat.forward) * 0.707f), -8.0f, 8.0f);
        const float rL1 = (-std::sin(rFallX) + rig_.GetJoint(JointId::RightShoulder).MidLean1()) * fallMag;
        const float rL2 = (std::cos(rFallX) + rFallZ - 0.5f * fallMag + rig_.GetJoint(JointId::RightShoulder).MidLean2()) * fallMag + 0.2f * (1.0f - fallMag);
        req.SetJointTarget3Dof(JointId::RightShoulder, Lerp(rL1, 0.0f, calmBlend), Lerp(rL2, 0.5f, calmBlend), Lerp(-0.1f, 0.0f, calmBlend));
        req.SetJointTarget1Dof(JointId::RightElbow, Lerp(0.8f, 0.0f, calmBlend));
        req.SetJointTarget3Dof(JointId::RightWrist, 0.0f, 0.0f, 0.0f);
    }

    arbitrator_.Submit(req);
}

} // namespace ppa
