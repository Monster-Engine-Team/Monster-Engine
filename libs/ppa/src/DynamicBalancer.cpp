#include "DynamicBalancerInternal.h"

#include <algorithm>
#include <cmath>

namespace ppa
{
namespace detail
{

namespace
{

inline float EvaluatePid(
    float pos, float posScale,
    float integral, float integralScale,
    float vel, float velScale,
    float muscleStrength)
{
    return (pos * posScale + integral * integralScale + vel * velScale) / muscleStrength;
}

inline void ClampVec3Mag(Vec3& v, float minMag, float maxMag)
{
    const float mag2 = v.LengthSq();
    if (!(mag2 > 1.0e-12f && std::isfinite(mag2)))
    {
        v = Vec3::Zero();
        return;
    }
    if (mag2 > maxMag * maxMag)
    {
        v *= (maxMag / std::sqrt(mag2));
    }
    else if (mag2 < minMag * minMag)
    {
        v *= (minMag / std::sqrt(mag2));
    }
}

// Returns the foot's vertical (sole-normal) axis, supporting both canonical frames
// (where basis 1 / forward is vertical) and Z-up frames (where basis 2 / up is vertical).
inline Vec3 GetFootUpAxis(const Mat34& footTm, bool legCanonical)
{
    return legCanonical ? footTm.forward : footTm.up;
}

// Returns the foot's back-pointing axis (+c in canonical frame, -forward in Z-up frame).
inline Vec3 GetFootBackAxis(const Mat34& footTm, bool legCanonical)
{
    return legCanonical ? footTm.up : -footTm.forward;
}

// Returns pelvis back-pointing axis (+c in canonical frame, -forward in Z-up frame).
inline Vec3 GetPelvisBackAxis(const Mat34& pelvisTm, bool torsoCanonical)
{
    return torsoCanonical ? pelvisTm.up : -pelvisTm.forward;
}

// Returns pelvis right-pointing axis (-b in canonical frame, +right in Z-up frame).
inline Vec3 GetPelvisRightAxis(const Mat34& pelvisTm, bool torsoCanonical)
{
    return torsoCanonical ? -pelvisTm.forward : pelvisTm.right;
}

void MeasureCharacterPose(
    const Mat34& leftFootMat,
    const Mat34& rightFootMat,
    const Mat34& pelvisMat,
    const Mat34& headMat,
    const Mat34& initLeftFoot,
    const Mat34& initRightFoot,
    const Mat34& initPelvis,
    const Vec3& upAxis,
    float& outLegSeparation,
    float& outLegStraightness,
    float& outFootTurnOut,
    float& outHipYaw,
    float& outDefaultHipPitch)
{
    Vec3 toRight = rightFootMat.pos - leftFootMat.pos;
    toRight -= upAxis * upAxis.Dot(toRight);
    outLegSeparation = toRight.Length() * 0.75f;

    const Vec3 feetToRoot = pelvisMat.pos - (leftFootMat.pos + rightFootMat.pos) * 0.5f;
    const float hipHeight = feetToRoot.Dot(upAxis);

    const float initHeight = (initPelvis.pos - (initLeftFoot.pos + initRightFoot.pos) * 0.5f).Dot(upAxis);
    if (std::fabs(initHeight) > 1.0e-5f)
    {
        const float straightness = hipHeight / initHeight + 0.1f;
        outLegStraightness = (straightness < 1.0f) ? straightness : 1.0f;
    }
    else
    {
        outLegStraightness = 0.99f;
    }

    const bool initLegCanon = std::fabs(initLeftFoot.forward.Dot(upAxis)) >= std::fabs(initLeftFoot.up.Dot(upAxis));
    const bool initTorsoCanon = std::fabs(initPelvis.right.Dot(upAxis)) > std::fabs(initPelvis.up.Dot(upAxis));
    const Vec3 lBack = GetFootBackAxis(leftFootMat, initLegCanon);
    const Vec3 rBack = GetFootBackAxis(rightFootMat, initLegCanon);
    const Vec3 pBack = GetPelvisBackAxis(pelvisMat, initTorsoCanon);

    Vec3 cross = rBack.Cross(lBack);
    outFootTurnOut = SafeAsin(cross.Dot(upAxis)) * 0.25f;

    const Vec3 footForward = (rBack + lBack).Normalized({0.0f, -1.0f, 0.0f});
    cross = footForward.Cross(pBack);
    outHipYaw = SafeAsin(cross.Dot(upAxis)) * 0.5f;
    (void)headMat;
    outDefaultHipPitch = 0.0f;
}

} // namespace

JointSnapshot3Dof MakeSnapshot3Dof(
    const JointSpec& spec,
    const JointState& state,
    const JointActuatorState& actuator)
{
    JointSnapshot3Dof snap{};
    snap.frameParent = state.jointFrameParent;
    snap.frameChild = state.jointFrameChild;
    snap.anchorPos = state.worldAnchor;

    snap.muscleDamping = actuator.muscleDamping;
    snap.muscleStrength = actuator.muscleStrength;

    snap.lean1Extent = spec.ExtentLean1();
    snap.lean2Extent = spec.ExtentLean2();
    snap.twistExtent = spec.ExtentTwist();

    // Reversed mid angles match the joint's logical coordinate convention
    snap.midLean1 = spec.reverseLean1 ? -spec.MidLean1() : spec.MidLean1();
    snap.midLean2 = spec.reverseLean2 ? -spec.MidLean2() : spec.MidLean2();
    snap.midTwist = spec.reverseTwist ? -spec.MidTwist() : spec.MidTwist();

    snap.reverseLean1 = spec.reverseLean1;
    snap.reverseLean2 = spec.reverseLean2;
    snap.reverseTwist = spec.reverseTwist;

    snap.desiredLean1 = actuator.desiredLean1;
    snap.desiredLean2 = actuator.desiredLean2;
    snap.desiredTwist = actuator.desiredTwist;

    snap.actualLean1 = state.lean1;
    snap.actualLean2 = state.lean2;
    snap.actualTwist = state.twist;
    return snap;
}

JointSnapshot1Dof MakeSnapshot1Dof(
    const JointSpec& spec,
    const JointState& state,
    const JointActuatorState& actuator)
{
    JointSnapshot1Dof snap{};
    snap.frameParent = state.jointFrameParent;
    snap.frameChild = state.jointFrameChild;
    snap.anchorPos = state.worldAnchor;

    snap.muscleDamping = actuator.muscleDamping;
    snap.muscleStrength = actuator.muscleStrength;
    snap.extent = spec.ExtentLean1();
    snap.midAngle = spec.MidLean1();

    snap.desiredAngle = actuator.desiredLean1;
    snap.actualAngle = state.lean1;
    return snap;
}

// =============================================================================
// Stage 1: Pelvis Control (Sway, Hip Twist, Ankle/Hip Balance PID)
// =============================================================================

void SolvePelvisControl(
    const BalancerReadOnlyPacket& ro,
    const BalancerBodyPacket& body,
    BalancerPelvisState& pelvis)
{
    const bool balancing = pelvis.leftFootBalance && pelvis.rightFootBalance && (!ro.stagger) && (!ro.fallToKnees);

    pelvis.pelvisSway = body.pelvis.transform.pos - body.comPos;
    ro.Level(pelvis.pelvisSway);

    // Hip Twist Controller
    constexpr float kTwistLimit = 0.6f;
    bool dualFacing = true;
    Vec3 vel = body.lvlComVelRelative;
    if (body.lvlComVelRelative.Length() < ro.useComDirTurnVelThresh)
    {
        vel = -body.comFrame.up; // -bodyBack = bodyForward
        ro.Level(vel);
    }
    if (pelvis.useCustomTurnDir)
    {
        dualFacing = false;
        vel = pelvis.customTurnDir;
    }

    float leftFootFlat = 1.0f;
    float rightFootFlat = 1.0f;
    if (ro.stagger)
    {
        const Vec3 lfUp = GetFootUpAxis(body.leftFoot.transform, ro.legCanonicalAxes);
        const Vec3 rfUp = GetFootUpAxis(body.rightFoot.transform, ro.legCanonicalAxes);
        leftFootFlat = std::fabs(lfUp.Dot(ro.leftFootProbeNormal));
        leftFootFlat *= leftFootFlat * leftFootFlat;
        rightFootFlat = std::fabs(rfUp.Dot(ro.rightFootProbeNormal));
        rightFootFlat *= rightFootFlat * rightFootFlat;
    }

    if (pelvis.leftFootBalance && !pelvis.rightFootBalance)
    {
        const float desiredAngle = Clamp(
            ComputeVelocityTurnAngle(1.0f, body.pelvis.transform, vel, body.comAngVel, dualFacing, false),
            -kTwistLimit, kTwistLimit);
        const float blend = std::min(vel.Length() * 2.0f, 1.0f);
        pelvis.twistLeft += (desiredAngle - pelvis.twistLeft) * blend * 0.2f * leftFootFlat;
        pelvis.twistRight = pelvis.twistLeft * 0.5f;
    }
    else if (!pelvis.leftFootBalance && pelvis.rightFootBalance)
    {
        const float desiredAngle = Clamp(
            ComputeVelocityTurnAngle(-1.0f, body.pelvis.transform, vel, body.comAngVel, dualFacing, false),
            -kTwistLimit, kTwistLimit);
        const float blend = std::min(vel.Length() * 2.0f, 1.0f);
        pelvis.twistRight += (desiredAngle - pelvis.twistRight) * blend * 0.2f * rightFootFlat;
        pelvis.twistLeft = pelvis.twistRight * 0.5f;
    }
    else if (pelvis.useCustomTurnDir)
    {
        const float twistMid = (pelvis.twistLeft - pelvis.twistRight) * 0.5f;
        pelvis.twistLeft = Clamp(
            twistMid + ComputeVelocityTurnAngle(1.0f, body.pelvis.transform, vel, body.comAngVel, dualFacing, true),
            -kTwistLimit, kTwistLimit);
        pelvis.twistRight = -pelvis.twistLeft;
    }
    else
    {
        constexpr float kReduceSpeed = 0.5f;
        const float leftTarget = ro.hipYaw - ro.footTurnOut;
        const float rightTarget = -ro.hipYaw - ro.footTurnOut;

        if (pelvis.twistLeft > leftTarget)
            pelvis.twistLeft = std::max(leftTarget, pelvis.twistLeft - kReduceSpeed * ro.timeStep);
        else
            pelvis.twistLeft = std::min(pelvis.twistLeft + kReduceSpeed * ro.timeStep, leftTarget);

        if (pelvis.twistRight > rightTarget)
            pelvis.twistRight = std::max(rightTarget, pelvis.twistRight - kReduceSpeed * ro.timeStep);
        else
            pelvis.twistRight = std::min(pelvis.twistRight + kReduceSpeed * ro.timeStep, rightTarget);
    }

    // Balance PID Controller
    constexpr float kAnkleP = 476.0f;
    constexpr float kAnkleI = 208.0f;
    const float ankleD = kAnkleP * ro.balanceTime;

    Vec3 bodyBackLevelled = body.comFrame.up;     // canonical COMTM.c = back
    Vec3 bodyRightLevelled = body.comFrame.right; // canonical COMTM.a = right
    ro.Level(bodyBackLevelled);
    ro.Level(bodyRightLevelled);

    const Vec3 toCom = body.comPos - pelvis.centreOfFeet;

    float forwardsLean = -toCom.Dot(bodyBackLevelled);
    const float rightLean = toCom.Dot(bodyRightLevelled);
    const float forwardsLeanVel = -body.lvlComVelRelative.Dot(bodyBackLevelled);
    const float rightLeanVel = body.lvlComVelRelative.Dot(bodyRightLevelled);

    constexpr float kFootLength = 0.15f;
    forwardsLean = Clamp(forwardsLean, -kFootLength * 0.5f, kFootLength);

    if (balancing)
    {
        constexpr float kIntVariation = 0.1f;
        pelvis.totalForwards = Clamp(
            pelvis.totalForwards + forwardsLean * ro.timeStep,
            ro.ankleEquilibrium - kIntVariation,
            ro.ankleEquilibrium + kIntVariation);
        pelvis.totalRight = Clamp(
            pelvis.totalRight + rightLean * ro.timeStep,
            -kIntVariation,
            kIntVariation);
    }

    const float legP = kAnkleP * 0.5f;
    const float legI = kAnkleI * 0.5f;
    const float legD = ankleD * 0.5f;

    pelvis.hipRollCalc = 0.5f * EvaluatePid(rightLean, legP, pelvis.totalRight, legI, rightLeanVel, legD, 144.0f);
    if (balancing)
    {
        pelvis.ankleLean = -EvaluatePid(forwardsLean, kAnkleP, pelvis.totalForwards, kAnkleI, forwardsLeanVel, ankleD, 144.0f);

        // Dampen backward-recovery overshoot by gently pitching hips forward
        const float tip = -Clamp(-0.7f * forwardsLeanVel, 0.0f, 0.5f);
        pelvis.hipPitch += tip;
    }
    else
    {
        pelvis.ankleLean = 0.0f;
        if (!ro.stagger)
        {
            const float tip = -Clamp(-0.2f * forwardsLeanVel, 0.0f, 0.5f);
            pelvis.hipPitch += tip;
        }
    }

    // Attenuate acute ankle lean if toes are already lifting off ground
    const Vec3 lfBack = GetFootBackAxis(body.leftFoot.transform, ro.legCanonicalAxes);
    const Vec3 rfBack = GetFootBackAxis(body.rightFoot.transform, ro.legCanonicalAxes);
    const float leftFootUp = -lfBack.Dot(ro.leftFootProbeNormal);
    const float rightFootUp = -rfBack.Dot(ro.rightFootProbeNormal);
    const float toeLift = leftFootUp + rightFootUp;
    if (toeLift > 0.05f)
    {
        pelvis.ankleLean += (0.0f - pelvis.ankleLean) * std::min((toeLift - 0.05f) * 3.0f, 1.0f);
    }
}

// =============================================================================
// Stage 2: Foot Placement & Stepping State Machine
// =============================================================================

void SelectStepFoot(
    const BalancerReadOnlyPacket& ro,
    const BalancerBodyPacket& body,
    BalancerFootState& foot)
{
    bool leftDistBeyondRight = (foot.leftDistance > foot.rightDistance) && !foot.isInsideSupport;
    bool rightDistBeyondLeft = (foot.rightDistance > foot.leftDistance) && !foot.isInsideSupport;

    // On first step, pick true distance to predicted CoM without lateral hip offset bias
    if (foot.numOfSteps <= 0)
    {
        Vec3 progCom = body.comPos + body.lvlComVelRelative * ro.balanceTime;
        ro.Level(progCom, ro.upLeaned.Dot(foot.centreOfFeet));
        const float leftDist = ro.HorizDist(body.leftFoot.transform.pos, progCom);
        const float rightDist = ro.HorizDist(body.rightFoot.transform.pos, progCom);
        leftDistBeyondRight = (leftDist > rightDist) && !foot.isInsideSupport;
        rightDistBeyondLeft = (rightDist > leftDist) && !foot.isInsideSupport;
    }

    const bool airborne = !body.leftFootCollided && !body.rightFootCollided;
    if ((foot.footChoice == StepFootChoice::NotStepping && (!foot.isInsideSupport || foot.stepIfInSupport)) ||
        (airborne && ro.changeStepTime > 0.0f && ro.timeTakenForStep > ro.changeStepTime))
    {
        bool stepLeft = false;
        if (body.rightFootCollided)
        {
            if (foot.forceStep == 1 && (foot.numOfSteps - foot.numOfStepsAtForceStep) < 1)
                stepLeft = true;
            else
                stepLeft = leftDistBeyondRight || !body.leftFootCollided;
        }
        else
        {
            if (foot.alwaysStepWithFarthest)
                stepLeft = !body.leftFootCollided && leftDistBeyondRight;
            else
                stepLeft = !body.leftFootCollided && rightDistBeyondLeft;
        }
        if (foot.forceStep == 1 && (foot.numOfSteps - foot.numOfStepsAtForceStep) < 1)
            stepLeft = true;

        bool stepRight = false;
        if (body.leftFootCollided)
        {
            if (foot.forceStep == 2 && (foot.numOfSteps - foot.numOfStepsAtForceStep) < 1)
                stepRight = true;
            else
                stepRight = rightDistBeyondLeft || !body.rightFootCollided;
        }
        else
        {
            if (foot.alwaysStepWithFarthest)
                stepRight = !body.rightFootCollided && rightDistBeyondLeft;
            else
                stepRight = !body.rightFootCollided && leftDistBeyondRight;
        }
        if (foot.forceStep == 2 && (foot.numOfSteps - foot.numOfStepsAtForceStep) < 1)
            stepRight = true;

        if (stepLeft || stepRight)
        {
            if (foot.forceStep == 2 && (foot.numOfSteps - foot.numOfStepsAtForceStep) < 1)
            {
                stepRight = true;
                stepLeft = false;
            }
            if (foot.forceStep == 1 && (foot.numOfSteps - foot.numOfStepsAtForceStep) < 1)
            {
                stepLeft = true;
                stepRight = false;
            }
        }

        if (ro.changeStepTime > 0.0f && ro.timeTakenForStep > ro.changeStepTime)
        {
            stepLeft = false;
            stepRight = false;
            if (foot.footChoice == StepFootChoice::LeftStep)
                stepRight = true;
            else if (foot.footChoice == StepFootChoice::RightStep)
                stepLeft = true;
            else if (foot.footChoice == StepFootChoice::NotStepping)
            {
                stepLeft = true;
                stepRight = true;
            }
        }

        if (stepLeft && stepRight)
        {
            stepLeft = stepRight = false;
            if (foot.alwaysStepWithFarthest)
            {
                if (foot.leftDistance > foot.rightDistance)
                    stepLeft = true;
                else
                    stepRight = true;
            }
            else
            {
                if (ro.randomUnit < 0.5f)
                    stepRight = true;
                else
                    stepLeft = true;
            }
        }

        if (stepLeft)
        {
            foot.footChoice = StepFootChoice::LeftStep;
            foot.leftGround = body.rightFootCollided && (!body.leftFootCollided && !body.leftFootCollidedLast);
            foot.achievedGoal = foot.leftDistance < foot.rightDistance - 0.2f;
            if (foot.forceStep && (foot.numOfSteps - foot.numOfStepsAtForceStep) < 1)
                foot.leftGround = false;
        }
        else if (stepRight)
        {
            foot.footChoice = StepFootChoice::RightStep;
            foot.leftGround = body.leftFootCollided && (!body.rightFootCollided && !body.rightFootCollidedLast);
            foot.achievedGoal = foot.rightDistance < foot.leftDistance - 0.2f;
            if (foot.forceStep && (foot.numOfSteps - foot.numOfStepsAtForceStep) < 1)
                foot.leftGround = false;
        }
        else
        {
            return;
        }

        if (ro.movingFloor)
        {
            Vec3 leftFootPos = body.leftFoot.transform.pos;
            Vec3 rightFootPos = body.rightFoot.transform.pos;
            ro.Level(leftFootPos, foot.groundHeightLeft);
            ro.Level(rightFootPos, foot.groundHeightRight);
            if (!body.leftFootCollided || !body.rightFootCollided)
                SeparateFootTargets(leftFootPos, rightFootPos, ro.legSeparation + ro.extraFeetApart);
            if (body.leftFootCollided && body.rightFootCollided)
            {
                const Vec3 progCom = body.comPos + body.lvlComVelRelative * ro.balanceTime;
                ConstrainFootTargets(leftFootPos, rightFootPos, ro.legSeparation + ro.extraFeetApart + ro.legsApartMax, progCom);
            }
            foot.stepFootStart = (foot.footChoice == StepFootChoice::RightStep)
                ? (foot.rightFootPos - leftFootPos)
                : (foot.leftFootPos - rightFootPos);
        }
        else
        {
            foot.stepFootStart = (foot.footChoice == StepFootChoice::RightStep)
                ? foot.rightFootPos
                : foot.leftFootPos;
        }

        foot.numOfSteps++;
        foot.numOfSteps4Max++;
        foot.newStep = true;
    }
}

void SolveFootPlacement(
    const BalancerReadOnlyPacket& ro,
    const BalancerBodyPacket& body,
    BalancerFootState& foot)
{
    foot.groundHeightLeft = ro.upLeaned.Dot(ro.leftFootProbeHitPos);
    foot.leftFootPos = body.leftFoot.transform.pos;

    foot.groundHeightRight = ro.upLeaned.Dot(ro.rightFootProbeHitPos);
    foot.rightFootPos = body.rightFoot.transform.pos;

    ro.Level(foot.leftFootPos, foot.groundHeightLeft);
    ro.Level(foot.rightFootPos, foot.groundHeightRight);

    if (!body.leftFootCollided || !body.rightFootCollided)
    {
        SeparateFootTargets(foot.leftFootPos, foot.rightFootPos, ro.legSeparation + ro.extraFeetApart);
    }

    if (body.leftFootCollided && body.rightFootCollided)
    {
        const Vec3 progCom = body.comPos + body.lvlComVelRelative * ro.balanceTime;
        ConstrainFootTargets(foot.leftFootPos, foot.rightFootPos, ro.legSeparation + ro.extraFeetApart + ro.legsApartMax, progCom);
    }

    foot.RecalculateCentreOfFeet();

    foot.leftDistance = 0.0f;
    foot.rightDistance = 0.0f;

    Vec3 progCom = ro.stagger ? body.pelvis.transform.pos : body.comPos;
    progCom += body.lvlComVelRelative * ro.balanceTime;
    ro.Level(progCom, ro.upLeaned.Dot(foot.centreOfFeet));

    if (ro.avoidObstacle)
    {
        Vec3 poly[4] = {ro.obstacleCorners[3], ro.obstacleCorners[2], ro.obstacleCorners[1], ro.obstacleCorners[0]};
        Vec3 clipped{};
        ClipSegmentToConvexPolygon2D(poly, 4, progCom, body.comPos, &clipped);
        progCom = clipped;
    }
    else if (ro.impactOccurred)
    {
        const float movement = (body.comVel - body.floorVelocity + body.comAngVel).Length();
        float exclusionZone = ro.exclusionZone + std::min(movement * 0.2f, 0.5f);
        if (ro.obstacleState == BalancerObstacleState::GlancingSpin ||
            ro.obstacleState == BalancerObstacleState::DrapeGlancingSpin)
            exclusionZone = 0.4f;
        if (ro.obstacleState == BalancerObstacleState::Rebound)
            exclusionZone = 0.1f;
        if (ro.teeter)
            exclusionZone = ro.exclusionZone;

        const Vec3 planePt = ro.pos1stContact + ro.normal1stContact * exclusionZone;
        if (ro.normal1stContact.Dot(progCom - planePt) * ro.sideOfPlane > 0.0f)
        {
            progCom -= ro.normal1stContact * ro.normal1stContact.Dot(progCom - planePt);
        }
    }

    const float insideResult = EvaluateSupportPolygon(
        progCom,
        &body.leftFoot.transform,
        &body.rightFoot.transform,
        &body.leftHand.transform, body.leftHandCollided,
        &body.rightHand.transform, body.rightHandCollided,
        0.05f + ro.stepDecisionThreshold,
        0.15f + ro.stepDecisionThreshold,
        ro.upReal,
        nullptr);

    foot.isInsideSupport = (insideResult <= 0.0f);
    foot.isInsideSupportHonest = foot.isInsideSupport;

    if (foot.isInsideSupport)
    {
        float legsApart = ro.legsApartRestep;
        if (ro.obstacleState == BalancerObstacleState::LeanAgainst ||
            ro.obstacleState == BalancerObstacleState::LeanAgainstStable)
            legsApart = 0.5f;

        const float distanceApart = ro.HorizDist(body.leftFoot.transform.pos, body.rightFoot.transform.pos);
        if (distanceApart > ro.legSeparation + ro.extraFeetApart + legsApart)
            foot.isInsideSupport = false;
        if (distanceApart < ro.legSeparation + ro.extraFeetApart - ro.legsTogetherRestep)
            foot.isInsideSupport = false;
    }

    // Lateral-step offset shaping
    Vec3 dir = progCom - body.rightFoot.transform.pos;
    ro.Level(dir);
    dir.NormalizeInPlace();
    float f = dir.Dot(body.comFrame.right);
    const Vec3 progComLeft = progCom + body.comFrame.up * (body.comFrame.up.Dot(dir) * f * -ro.lateralStepOffset);

    dir = progCom - body.leftFoot.transform.pos;
    ro.Level(dir);
    dir.NormalizeInPlace();
    f = dir.Dot(body.comFrame.right);
    const Vec3 progComRight = progCom + body.comFrame.up * (body.comFrame.up.Dot(dir) * f * ro.lateralStepOffset);

    Vec3 desiredPosRight = progComRight + body.comFrame.right * ro.lateralStepOffset;
    Vec3 desiredPosLeft = progComLeft - body.comFrame.right * ro.lateralStepOffset;

    if (ro.avoidLeg)
    {
        const float leftHeight = desiredPosLeft.z;
        const float rightHeight = desiredPosRight.z;
        constexpr float kFootLen = 0.15f;

        Vec3 normalInLeft = body.rightThigh.transform.pos - body.leftThigh.transform.pos;
        ro.LevelReal(normalInLeft, 0.0f);
        normalInLeft.NormalizeInPlace();
        const Vec3 normalInRight = -normalInLeft;

        const Vec3 lfBack = GetFootBackAxis(body.leftFoot.transform, ro.legCanonicalAxes);
        const Vec3 rfBack = GetFootBackAxis(body.rightFoot.transform, ro.legCanonicalAxes);
        const Vec3 insideHeelLeft = body.leftFoot.transform.pos + normalInLeft * ro.avoidFootWidth + lfBack * kFootLen;
        const Vec3 insideHeelRight = body.rightFoot.transform.pos + normalInRight * ro.avoidFootWidth + rfBack * kFootLen;

        float d = normalInRight.Dot(desiredPosLeft - insideHeelRight);
        if (d < 0.0f)
        {
            desiredPosLeft -= normalInRight * d;
            ro.LevelReal(desiredPosLeft, leftHeight);
        }
        d = normalInLeft.Dot(desiredPosRight - insideHeelLeft);
        if (d < 0.0f)
        {
            desiredPosRight -= normalInLeft * d;
            ro.LevelReal(desiredPosRight, rightHeight);
        }
        d = normalInRight.Dot(insideHeelLeft - insideHeelRight);
        if (d < 0.0f)
        {
            desiredPosLeft -= normalInRight * (ro.avoidFeedback * d);
            ro.LevelReal(desiredPosLeft, leftHeight);
        }
        d = normalInLeft.Dot(insideHeelRight - insideHeelLeft);
        if (d < 0.0f)
        {
            desiredPosRight -= normalInLeft * (ro.avoidFeedback * d);
            ro.LevelReal(desiredPosRight, rightHeight);
        }
    }

    foot.leftDistance = ro.HorizDist(body.leftFoot.transform.pos, desiredPosLeft);
    foot.rightDistance = ro.HorizDist(body.rightFoot.transform.pos, desiredPosRight);

    const int prevNumSteps = foot.numOfSteps;
    if (!foot.forceBalance && !foot.dontChangeStep)
    {
        SelectStepFoot(ro, body, foot);
    }

    if (foot.footChoice == StepFootChoice::NotStepping)
    {
        foot.leftFootBalance = body.leftFootCollided;
        foot.rightFootBalance = body.rightFootCollided;
        return;
    }

    const JointSnapshot3Dof* activeHip = nullptr;
    const PartKinematics* activeFoot = nullptr;
    Vec3* ikFootPos = nullptr;
    Vec3 ikStanceFoot{};
    Vec3 desiredPos{};
    bool leftGroundNow = false;
    float sidewaysL = 0.0f;
    float sidewaysR = 0.0f;

    if (foot.footChoice == StepFootChoice::LeftStep)
    {
        activeHip = &body.leftHip;
        activeFoot = &body.leftFoot;
        if (foot.forceStep == 1 && (foot.numOfSteps - foot.numOfStepsAtForceStep) <= 1)
            leftGroundNow = body.rightFootCollided && (!body.leftFootCollided && !body.leftFootCollidedLast);
        else
            leftGroundNow = !body.leftFootCollided;

        desiredPos = desiredPosLeft;

        // Side-step reach clamp (prevents excessive cross-over lunge on hard lateral hits)
        {
            Vec3 hipRight = GetPelvisRightAxis(body.pelvis.transform, ro.torsoCanonicalAxes);
            // Measured on the ground plane from the pelvis: no basis vector of the pelvis frame may
            // be added here, as on a Z-up pelvis its 'right' axis is horizontal and a metre long.
            Vec3 hip2DesiredPos = desiredPosLeft - body.pelvis.transform.pos;
            ro.Level(hipRight);
            ro.Level(hip2DesiredPos);
            const float toDesired = hip2DesiredPos.Length();
            hipRight.NormalizeInPlace();
            hip2DesiredPos.NormalizeInPlace();
            sidewaysL = hipRight.Dot(hip2DesiredPos);
            constexpr float kSideClamp = 0.32f;
            if (sidewaysL > 0.7f)
            {
                hip2DesiredPos *= toDesired;
                Vec3 err = hip2DesiredPos;
                hip2DesiredPos = hip2DesiredPos.ClampedLength(kSideClamp);
                err -= hip2DesiredPos;
                desiredPos -= err;
            }
        }

        ikFootPos = &foot.leftFootPos;
        ikStanceFoot = foot.rightFootPos;
        if (foot.leftDistance < foot.rightDistance - 0.2f)
            foot.achievedGoal = true;
    }
    else
    {
        activeHip = &body.rightHip;
        activeFoot = &body.rightFoot;
        if (foot.forceStep == 2 && (foot.numOfSteps - foot.numOfStepsAtForceStep) <= 1)
            leftGroundNow = body.leftFootCollided && (!body.rightFootCollided && !body.rightFootCollidedLast);
        else
            leftGroundNow = !body.rightFootCollided;

        desiredPos = desiredPosRight;

        {
            Vec3 hipRight = GetPelvisRightAxis(body.pelvis.transform, ro.torsoCanonicalAxes);
            // Measured on the ground plane from the pelvis: no basis vector of the pelvis frame may
            // be added here, as on a Z-up pelvis its 'right' axis is horizontal and a metre long.
            Vec3 hip2DesiredPos = desiredPosRight - body.pelvis.transform.pos;
            ro.Level(hipRight);
            ro.Level(hip2DesiredPos);
            const float toDesired = hip2DesiredPos.Length();
            hipRight.NormalizeInPlace();
            hip2DesiredPos.NormalizeInPlace();
            sidewaysR = -hipRight.Dot(hip2DesiredPos);
            constexpr float kSideClamp = 0.32f;
            if (sidewaysR > 0.7f)
            {
                hip2DesiredPos *= toDesired;
                Vec3 err = hip2DesiredPos;
                hip2DesiredPos = hip2DesiredPos.ClampedLength(kSideClamp);
                err -= hip2DesiredPos;
                desiredPos -= err;
            }
        }

        ikFootPos = &foot.rightFootPos;
        ikStanceFoot = foot.leftFootPos;
        if (foot.leftDistance > foot.rightDistance - 0.2f)
            foot.achievedGoal = true;
    }

    bool stepExit = false;
    {
        float stepGrad = 0.5f;
        const float halfBalanceTime = ro.balanceTimeHip * 0.5f;
        bool airborne = false;
        if (foot.leftFootBalance)
            airborne = !body.leftFootCollided && !body.leftFootCollidedLast;
        else
            airborne = !body.rightFootCollided && !body.rightFootCollidedLast;

        if (airborne)
            stepGrad = 0.01f;

        if (leftGroundNow)
            foot.leftGround = true;

        foot.centreOfFeet = body.comPos + body.lvlComVelRelative * halfBalanceTime;

        ClampFootTargetToPelvisReach(
            desiredPos,
            ro.upLeaned,
            body.pelvis.transform,
            activeHip->lean1Extent * ro.stepClampScale * ro.hipLean1Offset,
            activeHip->lean2Extent * ro.stepClampScale * ro.hipLean2Offset);

        Vec3 stepFootStart = ro.movingFloor
            ? ((foot.footChoice == StepFootChoice::RightStep)
                ? (foot.leftFootPos + foot.stepFootStart)
                : (foot.rightFootPos + foot.stepFootStart))
            : foot.stepFootStart;

        Vec3 toTarget = desiredPos - stepFootStart;
        ro.Level(toTarget);
        toTarget.NormalizeInPlace();

        const float dist = desiredPos.Dot(toTarget) - activeFoot->transform.pos.Dot(toTarget);
        const float ratioA = ro.HorizDist(activeFoot->transform.pos, desiredPos);
        const float ratioB = ro.HorizDist(activeFoot->transform.pos, stepFootStart) + kFloatEps;
        const float dToStart = ratioA / ratioB;
        float difference = body.comVel.Dot(toTarget) - activeFoot->linearVel.Dot(toTarget);

        // Toe-brush ground continuation test
        constexpr float kToeCheckLength = 0.2f;
        const Vec3 activeFootBack = GetFootBackAxis(activeFoot->transform, ro.legCanonicalAxes);
        const Vec3 toe = activeFoot->transform.pos - activeFootBack * (kToeCheckLength * 0.5f);
        const float distanceToTarget = ro.HorizDist(desiredPos, toe);
        const float oldDistanceToTarget = ro.HorizDist(foot.oldDesiredPos, foot.oldFootPos);
        const bool targetComingToFoot =
            ro.HorizDist(foot.oldDesiredPos, toe) > ro.HorizDist(desiredPos, foot.oldFootPos);
        float speedToTarget = (oldDistanceToTarget - distanceToTarget) / std::max(1.0e-4f, ro.timeStep);
        foot.oldDesiredPos = desiredPos;
        foot.oldFootPos = toe;

        difference = std::min(difference, 0.0f);
        float distanceToGoal = dist + 0.03f * difference;
        if (sidewaysL > 1.8f || sidewaysR > 1.8f)
            distanceToGoal = dist + 0.1f * difference;

        ro.Level(desiredPos, ro.upLeaned.Dot(*ikFootPos));

        float height = Clamp(stepGrad * distanceToGoal, -ro.stepHeight, ro.stepHeight);

        float h = 0.0f;
        float scale = 1.0f;
        if (foot.footChoice == StepFootChoice::RightStep)
        {
            const Vec3 rfBack = GetFootBackAxis(body.rightFoot.transform, ro.legCanonicalAxes);
            const Vec3 rot = body.rightFoot.angularVel.Cross(rfBack) * 0.07f;
            h = (rfBack + rot).Dot(ro.rightFootProbeNormal);
            scale = 1.5f / (ro.rightFootProbeNormal.Dot(ro.upLeaned) + 0.5f);
        }
        else
        {
            const Vec3 lfBack = GetFootBackAxis(body.leftFoot.transform, ro.legCanonicalAxes);
            const Vec3 rot = body.leftFoot.angularVel.Cross(lfBack) * 0.07f;
            h = (lfBack + rot).Dot(ro.leftFootProbeNormal);
            scale = 1.5f / (ro.leftFootProbeNormal.Dot(ro.upLeaned) + 0.5f);
        }

        height += 0.1f * std::min(std::fabs(h), 1.0f);

        Vec3 endPos = (foot.footChoice == StepFootChoice::RightStep)
            ? ro.rightFootProbeHitPos
            : ro.leftFootProbeHitPos;

        if (!foot.leftGround && !foot.isInsideSupportHonest)
        {
            height += 0.07f;
            if (foot.forceStep && (foot.numOfSteps - foot.numOfStepsAtForceStep) == 1)
                height += foot.forceStepExtraHeight;
            endPos += ro.upLeaned * std::max(0.0f, (stepFootStart - endPos).Dot(ro.upLeaned));
        }

        height *= scale;
        height += ro.upLeaned.Dot(endPos);

        // Compensate for toe pitch droop during swing
        if (!foot.isInsideSupportHonest)
        {
            const Mat34& footTM = (foot.footChoice == StepFootChoice::RightStep)
                ? body.rightFoot.transform
                : body.leftFoot.transform;
            const Vec3 fBack = GetFootBackAxis(footTM, ro.legCanonicalAxes);
            constexpr float kHalfFootL = 0.26448f * 0.5f;
            const Vec3 ankleToToe = -fBack * (kHalfFootL * 0.5f);
            const float toeDz = ankleToToe.Dot(ro.upReal);
            height -= toeDz;
            if (toeDz > 0.0f)
                height -= toeDz;
        }

        if (h < -0.4f || targetComingToFoot)
            speedToTarget = -1.0f;

        ro.Level(desiredPos, height);

        Vec3 dif = desiredPos - *ikFootPos;
        ro.Level(dif);
        if (!(dif.LengthSq() > 1.0e-12f && dif.IsFinite()))
            dif = Vec3::Zero();
        else
            ClampVec3Mag(dif, 0.0f, 0.1f);
        desiredPos += dif;

        ClampFootTargetToPelvisReach(
            desiredPos,
            ro.upLeaned,
            body.pelvis.transform,
            activeHip->lean1Extent * ro.stepClampScale * ro.hipLean1Offset,
            activeHip->lean2Extent * ro.stepClampScale * ro.hipLean2Offset);

        *ikFootPos = desiredPos;

        const Vec3 desiredCentre = (*ikFootPos + ikStanceFoot) * 0.5f;
        ro.Level(foot.centreOfFeet, ro.upLeaned.Dot(desiredCentre));

        if (foot.footChoice == StepFootChoice::LeftStep)
        {
            foot.leftFootBalance = false;
            foot.rightFootBalance = true;
            const bool hitGroundProper = body.leftFootCollided && speedToTarget < 0.0f;
            if ((dToStart < 0.5f || (foot.achievedGoal && foot.leftGround)) && hitGroundProper)
                stepExit = true;
            if (body.leftFootCollided && !body.rightFootCollided && !body.rightFootCollidedLast)
                stepExit = true;
        }
        else
        {
            foot.leftFootBalance = true;
            foot.rightFootBalance = false;
            const bool hitGroundProper = body.rightFootCollided && speedToTarget < 0.0f;
            if ((dToStart < 0.5f || (foot.achievedGoal && foot.leftGround)) && hitGroundProper)
                stepExit = true;
            if (body.rightFootCollided && !body.leftFootCollided && !body.leftFootCollidedLast)
                stepExit = true;
        }
    }

    if (stepExit)
    {
        if (foot.footChoice == StepFootChoice::LeftStep)
            foot.leftFootBalance = true;
        else
            foot.rightFootBalance = true;

        foot.footChoice = StepFootChoice::NotStepping;

        if (!foot.forceBalance && !foot.dontChangeStep)
        {
            SelectStepFoot(ro, body, foot);
            if (prevNumSteps == foot.numOfSteps - 2)
            {
                foot.numOfSteps -= 1;
                foot.numOfSteps4Max -= 1;
            }
        }
    }

    if (foot.forceBalance)
    {
        foot.footChoice = StepFootChoice::NotStepping;
    }
}

// =============================================================================
// Stage 3: Balance Legs Solve (Pelvis Counter-Rotation + Exact Leg IK + Ankles)
// =============================================================================

void SolveBalanceLegs(
    const BalancerReadOnlyPacket& ro,
    const BalancerFootState& foot,
    const BalancerPelvisState& pelvis,
    BalancerBodyPacket& body)
{
    Vec3 lFootPos = foot.leftFootPos;
    Vec3 rFootPos = foot.rightFootPos;
    const float hipRollAdd = 0.0f;

    const float legLength = ro.fullLegLength * ro.legStraightness;
    float groundHeightLeft = lFootPos.Dot(ro.upLeaned);
    float groundHeightRight = rFootPos.Dot(ro.upLeaned);

    const float r = std::max(0.1f, ro.fullLegLength);
    const float rSqr = r * r;

    const float horizL2 = std::pow((ro.HorizDist(foot.centreOfFeet, lFootPos) - ro.hipWidth) * 1.3f, 2.0f);
    const float horizR2 = std::pow((ro.HorizDist(foot.centreOfFeet, rFootPos) - ro.hipWidth) * 1.3f, 2.0f);
    const float leftXSqr = std::min(horizL2, rSqr * 0.5625f);
    const float rightXSqr = std::min(horizR2, rSqr * 0.5625f);

    groundHeightLeft -= r - SafeSqrt(rSqr - leftXSqr);
    groundHeightRight -= r - SafeSqrt(rSqr - rightXSqr);

    const float halfFootDist = ro.HorizDist(lFootPos, rFootPos) * 0.5f;

    if (foot.leftFootBalance)
        lFootPos += ro.upLeaned * ((pelvis.hipRollCalc + hipRollAdd) * ro.hipWidth);
    if (foot.rightFootBalance)
        rFootPos -= ro.upLeaned * ((pelvis.hipRollCalc + hipRollAdd) * ro.hipWidth);

    const float hipRollLean = Clamp(pelvis.hipRollCalc, -0.2f, 0.2f);
    body.spine0.desiredLean2 = hipRollLean + hipRollAdd;

    // Waist height from stance triangle
    const float lSquared = std::min(halfFootDist * halfFootDist, 0.5625f * legLength * legLength);
    body.newWaistHeight = SafeSqrt(legLength * legLength - lSquared);

    Vec3 pelvisPos = foot.centreOfFeet + ro.upLeaned * body.newWaistHeight + pelvis.pelvisSway;

    // Counter-rotate foot targets and ground normals into the desired pelvis orientation.
    // Auto-adapt Z-up pelvis frames (right=+X, fwd=+Y, up=+Z) into the canonical pelvis
    // basis (right=up, fwd=left, up=back) using bind-pose convention so tilt never flips it.
    const Mat34 pelvisCanon = ro.torsoCanonicalAxes
        ? body.pelvis.transform
        : Mat34::FromBasisPos(
            body.pelvis.transform.up,
            -body.pelvis.transform.right,
            -body.pelvis.transform.forward,
            body.pelvis.transform.pos);

    const Vec3 pelvisBack = pelvisCanon.up;
    Vec3 upL = ro.leftFootProbeNormal;
    Vec3 upR = ro.rightFootProbeNormal;
    Vec3 leftFootCopy = lFootPos;
    Vec3 rightFootCopy = rFootPos;

    bool airborne = false;
    if (foot.leftFootBalance)
        airborne = !ro.airborneStep && !body.leftFootCollided && !body.leftFootCollidedLast;
    else
        airborne = !ro.airborneStep && !body.rightFootCollided && !body.rightFootCollidedLast;

    if ((foot.leftFootBalance || foot.rightFootBalance) && !airborne)
    {
        Mat34 tempMat = Mat34::Identity();
        tempMat.right = ro.leanHipUp;
        tempMat.forward = pelvisBack.Cross(tempMat.right).Normalized({-1.0f, 0.0f, 0.0f});
        tempMat.up = tempMat.right.Cross(tempMat.forward);

        Mat34 newMat = Mat34::FromEulerXYZ(
            pelvis.hipYaw,
            -pelvis.hipPitch,
            pelvis.hipRoll - (pelvis.hipRollCalc + hipRollAdd));
        newMat = newMat.Compose3x3After(tempMat);

        // Angular-velocity damping rotation on target pelvis orientation
        const Vec3 angVelScaled = body.pelvis.angularVel * (-0.1f);
        const Mat34 velRot = Mat34::FromQuatPos(Quat::FromRotationVector(angVelScaled), Vec3::Zero());
        newMat = newMat.Compose3x3After(velRot);
        newMat.pos = pelvisPos;

        if (foot.leftFootBalance)
        {
            ClampFootTargetToPelvisReach(
                lFootPos,
                ro.upLeaned,
                newMat,
                body.leftHip.lean1Extent * ro.stepClampScale * ro.hipLean1Offset,
                body.leftHip.lean2Extent * ro.stepClampScale * ro.hipLean2Offset);
        }
        if (foot.rightFootBalance)
        {
            ClampFootTargetToPelvisReach(
                rFootPos,
                ro.upLeaned,
                newMat,
                body.rightHip.lean1Extent * ro.stepClampScale * ro.hipLean1Offset,
                body.rightHip.lean2Extent * ro.stepClampScale * ro.hipLean2Offset);
        }

        // Virtual transform mapping desired pelvis frame -> current pelvis frame
        const Mat34 invNew = newMat.FastInverse();
        const Mat34 delta = invNew.ComposeAfter(pelvisCanon);

        if (foot.leftFootBalance)
        {
            upL = delta.TransformVector(ro.leftFootProbeNormal);
            leftFootCopy = delta.TransformPoint(lFootPos);
        }
        if (foot.rightFootBalance)
        {
            upR = delta.TransformVector(ro.rightFootProbeNormal);
            rightFootCopy = delta.TransformPoint(rFootPos);
        }
    }

    constexpr float kMaxFootSpeed = 5.0f;
    const float leftDrag = ro.dragReduction;
    const float rightDrag = ro.dragReduction;

    LimbIkParams leftIkIn{}, rightIkIn{};
    LimbIkResult leftIkOut{}, rightIkOut{};

    // Left leg IK input
    leftIkIn.hingeJoint = &body.leftKnee;
    leftIkIn.rootJoint = &body.leftHip;
    leftIkIn.rootPart = &body.pelvis;
    leftIkIn.endPart = &body.leftFoot;
    leftIkIn.restHingeInRootChild = &body.leftKneeRestMat;
    if (!foot.rightFootBalance && foot.leftFootBalance && ro.plantLeg &&
        ro.obstacleState != BalancerObstacleState::LeanAgainst)
    {
        leftFootCopy = lFootPos;
    }
    leftIkIn.target = &leftFootCopy;
    leftIkIn.twist = pelvis.twistLeft + ro.hipTwistOffset;
    leftIkIn.useTargetVelocity = true;
    leftIkIn.targetVelocity = &body.comVel;
    leftIkIn.sideDirection = 1.0f;
    leftIkIn.hingeDirection = -1.0f;
    leftIkIn.twistIsFixed = false;
    leftIkIn.blend = 1.0f;
    leftIkIn.maxReachDistance = -1.0f;

    leftIkOut.hingeJoint = body.leftKnee;
    leftIkOut.rootJoint = body.leftHip;

    if ((!foot.leftFootBalance && !airborne) || foot.stepWithBoth)
    {
        leftIkIn.advancedIk = true;
        leftIkIn.dragReduction = leftDrag;
        const Vec3 relFootVel = (body.leftFoot.linearVel - ro.leftFootHitPosVel) * 0.05f;
        const Vec3 diff = leftFootCopy - (body.leftFoot.transform.pos + relFootVel);
        const float change = diff.Dot(ro.upLeaned);
        leftIkIn.straightness = Clamp(change * 4.0f + 0.1f, 0.15f, 0.6f);
        leftIkIn.maxSpeed = kMaxFootSpeed;
    }
    else
    {
        leftIkIn.advancedIk = false;
        leftIkIn.dragReduction = 0.0f;
    }

    // Right leg IK input
    rightIkIn.hingeJoint = &body.rightKnee;
    rightIkIn.rootJoint = &body.rightHip;
    rightIkIn.rootPart = &body.pelvis;
    rightIkIn.endPart = &body.rightFoot;
    rightIkIn.restHingeInRootChild = &body.rightKneeRestMat;
    if (foot.rightFootBalance && !foot.leftFootBalance && ro.plantLeg &&
        ro.obstacleState != BalancerObstacleState::LeanAgainst)
    {
        rightFootCopy = rFootPos;
    }
    rightIkIn.target = &rightFootCopy;
    rightIkIn.twist = pelvis.twistRight + ro.hipTwistOffset;
    rightIkIn.useTargetVelocity = true;
    rightIkIn.targetVelocity = &body.comVel;
    rightIkIn.sideDirection = -1.0f;
    rightIkIn.hingeDirection = -1.0f;
    rightIkIn.twistIsFixed = false;
    rightIkIn.blend = 1.0f;
    rightIkIn.maxReachDistance = -1.0f;

    rightIkOut.hingeJoint = body.rightKnee;
    rightIkOut.rootJoint = body.rightHip;

    if ((!foot.rightFootBalance && !airborne) || foot.stepWithBoth)
    {
        rightIkIn.advancedIk = true;
        rightIkIn.dragReduction = rightDrag;
        const Vec3 relFootVel = (body.rightFoot.linearVel - ro.rightFootHitPosVel) * 0.05f;
        const Vec3 diff = rightFootCopy - (body.rightFoot.transform.pos + relFootVel);
        const float change = diff.Dot(ro.upLeaned);
        rightIkIn.straightness = Clamp(change * 4.0f + 0.1f, 0.15f, 0.6f);
        rightIkIn.maxSpeed = kMaxFootSpeed;
    }
    else
    {
        rightIkIn.advancedIk = false;
        rightIkIn.dragReduction = 0.0f;
    }

    if (foot.stepWithBoth)
    {
        if (foot.rightFootBalance)
        {
            rightFootCopy = (rightFootCopy + leftFootCopy) * 0.5f + ro.leftToRightHip * 3.5f;
        }
        if (foot.leftFootBalance)
        {
            leftFootCopy = (leftFootCopy + rightFootCopy) * 0.5f - ro.leftToRightHip * 3.5f;
        }
    }

    SolveLimbIK(leftIkIn, leftIkOut);
    SolveLimbIK(rightIkIn, rightIkOut);

    bool steppingUp = false;
    if (ro.stepUp)
    {
        if (leftIkIn.advancedIk)
            steppingUp = ro.leftFootProbeHitPos.Dot(ro.upReal) > ro.rightFootProbeHitPos.Dot(ro.upReal) + 0.1f;
        else if (rightIkIn.advancedIk)
            steppingUp = ro.rightFootProbeHitPos.Dot(ro.upReal) > ro.leftFootProbeHitPos.Dot(ro.upReal) + 0.1f;
    }

    Vec3 bodyBackLevelled = body.comFrame.up;
    ro.Level(bodyBackLevelled);
    const float forwardsLeanVel = -body.lvlComVelRelative.Dot(bodyBackLevelled);
    constexpr bool kGoWithMovement = true;
    constexpr float kGoWithMovementMag = 0.8f;

    // Left ankle pitch control
    if (leftIkIn.advancedIk)
    {
        if (ro.flatterSwingFeet || steppingUp)
        {
            body.leftAnkle.desiredLean1 = ComputeAnklePitchForKnee(
                body.leftKnee.anchorPos, body.leftAnkle.anchorPos, body.leftKnee, upL);
        }
        else
        {
            Vec3 footVel = body.leftFoot.linearVel - body.floorVelocity;
            Vec3 footBack = GetFootBackAxis(body.leftFoot.transform, ro.legCanonicalAxes);
            ro.Level(footVel, 0.0f);
            ro.Level(footBack, 0.0f);
            footVel.NormalizeInPlace();
            footBack.NormalizeInPlace();
            const float dum = footVel.Dot(footBack);
            MatchFootToGroundPitch(body.leftShin, body.leftAnkle, upL, (dum < -0.3f) ? ro.stagger : false, ro.legCanonicalAxes);

            float angle = 0.0f;
            const bool newAnkles = (body.comFrame.up.Dot(footVel) > 0.4f);
            if (!newAnkles)
            {
                const Vec3 temp = body.leftFoot.transform.right.Cross(ro.upReal).Normalized();
                angle = temp.Dot(ro.leftFootProbeNormal);
                body.leftAnkle.desiredLean1 = angle * 0.8f + body.leftAnkle.desiredLean1 * 0.2f;
                if (!ro.stagger && body.comFrame.up.Dot(footVel) < 0.0f)
                {
                    body.leftAnkle.desiredLean1 -= 0.2f;
                }
            }
        }
    }
    else
    {
        if (body.lvlComVelRelative.Length() < 1.0f && ro.flatterStaticFeet)
        {
            upL = (upL - body.lvlComVelRelative * 0.2f).Normalized(ro.upReal);
            body.leftAnkle.desiredLean1 = ComputeAnklePitchForKnee(
                body.leftKnee.anchorPos, body.leftAnkle.anchorPos, body.leftKnee, upL);
        }
        else
        {
            const float comMag = body.lvlComVelRelative.Length();
            if (ro.stagger && kGoWithMovement && comMag < 1.0f)
            {
                upL = (upL + body.lvlComVelRelative * (kGoWithMovementMag * comMag)).Normalized(ro.upReal);
            }
            Vec3 kneePos{};
            ComputeLimbHingeWorldPos(kneePos, leftIkOut.rootJoint, leftIkOut.hingeJoint, 1.0f);
            // The shin runs from the knee to the ankle, not to the foot's centre of mass.
            const Vec3 leftAnkleTarget = leftFootCopy + (body.leftAnkle.anchorPos - body.leftFoot.transform.pos);
            const float ankleLean = ComputeAnklePitchForKnee(kneePos, leftAnkleTarget, leftIkOut.hingeJoint, upL);

            if (ro.stagger)
            {
                if (comMag > 1.0f)
                    body.leftAnkle.desiredLean1 = -ankleLean;
                else
                {
                    body.leftAnkle.desiredLean1 = ankleLean;
                }
            }
            else
            {
                if (forwardsLeanVel > 0.0f && (steppingUp || (ro.pushOff && foot.footChoice != StepFootChoice::NotStepping)))
                    body.leftAnkle.desiredLean1 = -ankleLean;
                else
                {
                    body.leftAnkle.desiredLean1 = ankleLean;
                }
            }
        }
    }

    // Right ankle pitch control
    if (rightIkIn.advancedIk)
    {
        if (ro.flatterSwingFeet || steppingUp)
        {
            body.rightAnkle.desiredLean1 = ComputeAnklePitchForKnee(
                body.rightKnee.anchorPos, body.rightAnkle.anchorPos, body.rightKnee, upR);
        }
        else
        {
            Vec3 footVel = body.rightFoot.linearVel - body.floorVelocity;
            Vec3 footBack = GetFootBackAxis(body.rightFoot.transform, ro.legCanonicalAxes);
            ro.Level(footVel, 0.0f);
            ro.Level(footBack, 0.0f);
            footVel.NormalizeInPlace();
            footBack.NormalizeInPlace();
            const float dum = footVel.Dot(footBack);
            MatchFootToGroundPitch(body.rightShin, body.rightAnkle, upR, (dum < -0.3f) ? ro.stagger : false, ro.legCanonicalAxes);

            float angle = 0.0f;
            const bool newAnkles = (body.comFrame.up.Dot(footVel) > 0.4f);
            if (!newAnkles)
            {
                const Vec3 temp = body.rightFoot.transform.right.Cross(ro.upReal).Normalized();
                angle = temp.Dot(ro.rightFootProbeNormal);
                body.rightAnkle.desiredLean1 = angle * 0.8f + body.rightAnkle.desiredLean1 * 0.2f;
                if (!ro.stagger && body.comFrame.up.Dot(footVel) < 0.0f)
                {
                    body.rightAnkle.desiredLean1 -= 0.2f;
                }
            }
        }
    }
    else
    {
        if (body.lvlComVelRelative.Length() < 1.0f && ro.flatterStaticFeet)
        {
            upR = (upR - body.lvlComVelRelative * 0.2f).Normalized(ro.upReal);
            body.rightAnkle.desiredLean1 = ComputeAnklePitchForKnee(
                body.rightKnee.anchorPos, body.rightAnkle.anchorPos, body.rightKnee, upR);
        }
        else
        {
            const float comMag = body.lvlComVelRelative.Length();
            if (ro.stagger && kGoWithMovement && comMag < 1.0f)
            {
                upR = (upR + body.lvlComVelRelative * (kGoWithMovementMag * comMag)).Normalized(ro.upReal);
            }
            Vec3 kneePos{};
            ComputeLimbHingeWorldPos(kneePos, rightIkOut.rootJoint, rightIkOut.hingeJoint, -1.0f);
            const Vec3 rightAnkleTarget = rightFootCopy + (body.rightAnkle.anchorPos - body.rightFoot.transform.pos);
            const float ankleLean = ComputeAnklePitchForKnee(kneePos, rightAnkleTarget, rightIkOut.hingeJoint, upR);

            if (ro.stagger)
            {
                if (comMag > 1.0f)
                    body.rightAnkle.desiredLean1 = -ankleLean;
                else
                {
                    body.rightAnkle.desiredLean1 = ankleLean;
                }
            }
            else
            {
                if (forwardsLeanVel > 0.0f && (steppingUp || (ro.pushOff && foot.footChoice != StepFootChoice::NotStepping)))
                    body.rightAnkle.desiredLean1 = -ankleLean;
                else
                {
                    body.rightAnkle.desiredLean1 = ankleLean;
                }
            }
        }
    }

    body.leftKnee = leftIkOut.hingeJoint;
    body.leftHip = leftIkOut.rootJoint;
    body.rightKnee = rightIkOut.hingeJoint;
    body.rightHip = rightIkOut.rootJoint;

    if (!std::isfinite(body.leftHip.desiredLean1) || !std::isfinite(body.leftHip.desiredLean2) ||
        !std::isfinite(body.rightHip.desiredLean1) || !std::isfinite(body.rightHip.desiredLean2))
    {
        body.leftHip.desiredLean1 = body.leftHip.desiredLean2 = 0.0f;
        body.rightHip.desiredLean1 = body.rightHip.desiredLean2 = 0.0f;
    }

    float left1 = 0.0f, left2 = 0.0f, right1 = 0.0f, right2 = 0.0f;
    body.leftHip.GetLimitOvershoot(left1, left2);
    body.rightHip.GetLimitOvershoot(right1, right2);

    if (foot.leftFootBalance)
        body.leftAnkle.desiredLean1 += pelvis.ankleLean + hipRollLean;
    body.leftAnkle.desiredLean2 = pelvis.twistLeft * 0.5f;

    if (foot.rightFootBalance)
        body.rightAnkle.desiredLean1 += pelvis.ankleLean - hipRollLean;
    body.rightAnkle.desiredLean2 = pelvis.twistRight * 0.5f;

    // Lateral hip-roll recovery when lateral hip limits are exceeded (critical for sideways pushes)
    const float exceedRight = std::max(-right2, left2);
    const float exceedLeft = std::max(-left2, right2);

    if (exceedRight > 0.0f && exceedLeft <= 0.0f)
    {
        body.rightHip.desiredLean2 += exceedRight;
        if (foot.leftFootBalance)
            body.leftHip.desiredLean2 -= exceedRight;
        body.spine0.desiredLean2 -= exceedRight;
    }

    if (exceedLeft > 0.0f && exceedRight <= 0.0f)
    {
        body.leftHip.desiredLean2 += exceedLeft;
        if (foot.rightFootBalance)
            body.rightHip.desiredLean2 -= exceedLeft;
        body.spine0.desiredLean2 -= exceedLeft;
    }
}

// =============================================================================
// DynamicBalancerEngine (Full Orchestration)
// =============================================================================

void DynamicBalancerEngine::Reset()
{
    active = false;
    initialized = false;
    failed = false;
    firstTick = true;
    rampDownBegun = false;
    failReason = BalanceFailReason::None;
    timer = 0.0f;
    balanceTimeAtRampDownStart = 50.0f;
    balanceInstability = 0.0f;
    legStraightnessModifier = 0.0f;
    hipPitch = 0.0f;
    hipRoll = 0.0f;
    hipYaw = 0.0f;
    useCustomTurnDir = false;
    customTurnDir = Vec3::Zero();
    autoLeanActive = false;
    autoLeanHipsActive = false;
    autoLeanForceActive = false;
    hasCustomLegStiffness = false;
    hasCustomStagger = false;
    hasCustomPlantLeg = false;
    hasCustomBalanceTime = false;
    balanceIndefinitely = false;
    prevLeftFootCollided = false;
    prevRightFootCollided = false;
    ro = BalancerReadOnlyPacket{};
    body = BalancerBodyPacket{};
    footState = BalancerFootState{};
    pelvisState = BalancerPelvisState{};
}

void DynamicBalancerEngine::Activate(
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
    EffectorController& effectors)
{
    Reset();
    active = true;
    initialized = true;
    firstTick = true;

    leftLegStiffness = params.legStiffness;
    rightLegStiffness = params.legStiffness;
    leftLegSwingDamping = params.legDamping;
    rightLegSwingDamping = params.legDamping;
    opposeGravityLegs = 1.0f;
    opposeGravityAnkles = 1.0f;
    giveUpHeight = params.failMinPelvisHeight;

    const Vec3 upAxis = metrics.upAxis;

    // Default character configuration values (matching standard adult rig)
    cfgLegSeparation = 0.23f;
    cfgLegStraightness = 0.99f;
    cfgFootTurnOut = 0.0f;
    cfgHipYaw = 0.0f;
    cfgDefaultHipPitch = 0.0f;

    // Initialize RO packet
    const Vec3 lfPos = parts[static_cast<int>(BodyPartId::LeftFoot)].worldTransform.pos;
    const Vec3 rfPos = parts[static_cast<int>(BodyPartId::RightFoot)].worldTransform.pos;
    ro.leftFootProbeHitPos = lfPos - upAxis * 0.03f;
    ro.leftFootProbeNormal = upAxis;
    ro.leftFootHitPosVel = Vec3::Zero();
    ro.rightFootProbeHitPos = rfPos - upAxis * 0.03f;
    ro.rightFootProbeNormal = upAxis;
    ro.rightFootHitPosVel = Vec3::Zero();
    ro.upReal = upAxis;
    ro.upLeaned = upAxis;
    ro.leanHipUp = upAxis;

    ro.balanceTime = params.balanceTime;
    ro.balanceTimeHip = params.balanceTimeHip;
    ro.dragReduction = params.dragReduction;
    ro.stepDecisionThreshold = params.stepDecisionThreshold;
    ro.ankleEquilibrium = 0.0f;
    ro.extraFeetApart = params.extraFeetApart;
    ro.stepHeight = params.stepHeight;
    ro.legsApartRestep = params.legsApartRestep;
    ro.legsTogetherRestep = params.legsTogetherRestep;
    ro.legsApartMax = params.legsApartMax;
    ro.stepClampScale = params.stepClampScale;
    ro.taperKneeStrength = params.taperKneeStrength;
    ro.stagger = params.staggerMode;
    ro.plantLeg = params.plantStanceLeg;
    ro.avoidLeg = params.avoidLegCrossing;
    ro.legSeparation = cfgLegSeparation;
    ro.legStraightness = cfgLegStraightness - params.crouchAmount;
    ro.hipYaw = cfgHipYaw;
    ro.footTurnOut = cfgFootTurnOut;
    ro.defaultHipPitch = cfgDefaultHipPitch;
    ro.lateralStepOffset = 0.08f + (ro.legSeparation + ro.extraFeetApart) * 0.3f;
    ro.randomUnit = rng.NextFloat01();
    ro.torsoCanonicalAxes =
        std::fabs(initialPartTransforms[static_cast<int>(BodyPartId::Pelvis)].right.Dot(upAxis)) >
        std::fabs(initialPartTransforms[static_cast<int>(BodyPartId::Pelvis)].up.Dot(upAxis));
    ro.legCanonicalAxes =
        std::fabs(initialPartTransforms[static_cast<int>(BodyPartId::LeftShin)].forward.Dot(upAxis)) >=
        std::fabs(initialPartTransforms[static_cast<int>(BodyPartId::LeftShin)].up.Dot(upAxis));

    // Measure full leg length from initial bind transforms (+ ankle-to-sole offset)
    const Vec3 initFootMid =
        (initialPartTransforms[static_cast<int>(BodyPartId::LeftFoot)].pos +
         initialPartTransforms[static_cast<int>(BodyPartId::RightFoot)].pos) * 0.5f;
    const Vec3 initPelvisVec = initialPartTransforms[static_cast<int>(BodyPartId::Pelvis)].pos - initFootMid;
    const float measuredLegLen = initPelvisVec.Dot(upAxis);
    ro.fullLegLength = (measuredLegLen > 0.3f ? measuredLegLen : rig.legLength) + 0.07522f * 0.4f;

    // Measure hip half-width from pelvis to left hip anchor
    const Vec3 pelvisPos = parts[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos;
    const Vec3 hipOffset = joints[static_cast<int>(JointId::LeftHip)].jointFrameParent.pos - pelvisPos;
    const float measuredHipW = hipOffset.Cross(upAxis).Length();
    ro.hipWidth = (measuredHipW > 0.03f) ? measuredHipW : (rig.hipWidth * 0.5f);

    // Initialize FootState
    footState = BalancerFootState{};
    footState.leftFootPos = lfPos;
    footState.rightFootPos = rfPos;
    footState.RecalculateCentreOfFeet();
    footState.groundHeightLeft = upAxis.Dot(lfPos);
    footState.groundHeightRight = upAxis.Dot(rfPos);
    footState.maxSteps = params.maxSteps;
    footState.alwaysStepWithFarthest = params.alwaysStepWithFarthest;

    // Initialize PelvisState from current character pose
    pelvisState = BalancerPelvisState{};
    pelvisState.centreOfFeet = footState.centreOfFeet;
    pelvisState.totalForwards = ro.ankleEquilibrium;
    pelvisState.waistHeight = 100.0f;

    float dmySep = 0.0f, dmyStr = 0.0f, curTurnOut = 0.0f, curHipYaw = 0.0f, curHipPitch = 0.0f;
    MeasureCharacterPose(
        parts[static_cast<int>(BodyPartId::LeftFoot)].worldTransform,
        parts[static_cast<int>(BodyPartId::RightFoot)].worldTransform,
        parts[static_cast<int>(BodyPartId::Pelvis)].worldTransform,
        parts[static_cast<int>(BodyPartId::Head)].worldTransform,
        initialPartTransforms[static_cast<int>(BodyPartId::LeftFoot)],
        initialPartTransforms[static_cast<int>(BodyPartId::RightFoot)],
        initialPartTransforms[static_cast<int>(BodyPartId::Pelvis)],
        upAxis,
        dmySep, dmyStr, curTurnOut, curHipYaw, curHipPitch);
    pelvisState.twistLeft = curHipYaw - curTurnOut;
    pelvisState.twistRight = -curHipYaw - curTurnOut;

    prevLeftFootCollided = parts[static_cast<int>(BodyPartId::LeftFoot)].HasExternalContact();
    prevRightFootCollided = parts[static_cast<int>(BodyPartId::RightFoot)].HasExternalContact();

    PopulateBodyPacket(
        rig, parts, joints, leftKneeRestMat, rightKneeRestMat,
        metrics, canonicalComFrame, floorVel, effectors);
}

void DynamicBalancerEngine::PopulateBodyPacket(
    const RigDefinition& rig,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const Mat34& leftKneeRestMat,
    const Mat34& rightKneeRestMat,
    const WholeBodyMetrics& metrics,
    const Mat34& canonicalComFrame,
    const Vec3& floorVel,
    const EffectorController& effectors)
{
    body.comPos = metrics.comPos;
    body.comVel = metrics.comVel;
    body.floorVelocity = floorVel;
    body.lvlComVelRelative = metrics.comVel - floorVel;
    ro.Level(body.lvlComVelRelative);
    body.comAngVel = metrics.comAngVel;
    body.comFrame = canonicalComFrame;

    auto copyPart = [&](BodyPartId id, PartKinematics& dst) {
        const BodyPartState& p = parts[static_cast<int>(id)];
        dst.transform = p.worldTransform;
        dst.linearVel = p.linearVelocity;
        dst.angularVel = p.angularVelocity;
    };

    copyPart(BodyPartId::LeftHand, body.leftHand);
    copyPart(BodyPartId::RightHand, body.rightHand);
    copyPart(BodyPartId::LeftThigh, body.leftThigh);
    copyPart(BodyPartId::LeftShin, body.leftShin);
    copyPart(BodyPartId::LeftFoot, body.leftFoot);
    copyPart(BodyPartId::RightThigh, body.rightThigh);
    copyPart(BodyPartId::RightShin, body.rightShin);
    copyPart(BodyPartId::RightFoot, body.rightFoot);
    copyPart(BodyPartId::Pelvis, body.pelvis);

    body.leftHip = MakeSnapshot3Dof(
        rig.GetJoint(JointId::LeftHip),
        joints[static_cast<int>(JointId::LeftHip)],
        effectors.Actuator(JointId::LeftHip));
    body.leftKnee = MakeSnapshot1Dof(
        rig.GetJoint(JointId::LeftKnee),
        joints[static_cast<int>(JointId::LeftKnee)],
        effectors.Actuator(JointId::LeftKnee));
    body.leftAnkle = MakeSnapshot3Dof(
        rig.GetJoint(JointId::LeftAnkle),
        joints[static_cast<int>(JointId::LeftAnkle)],
        effectors.Actuator(JointId::LeftAnkle));
    body.leftKneeRestMat = leftKneeRestMat;

    body.rightHip = MakeSnapshot3Dof(
        rig.GetJoint(JointId::RightHip),
        joints[static_cast<int>(JointId::RightHip)],
        effectors.Actuator(JointId::RightHip));
    body.rightKnee = MakeSnapshot1Dof(
        rig.GetJoint(JointId::RightKnee),
        joints[static_cast<int>(JointId::RightKnee)],
        effectors.Actuator(JointId::RightKnee));
    body.rightAnkle = MakeSnapshot3Dof(
        rig.GetJoint(JointId::RightAnkle),
        joints[static_cast<int>(JointId::RightAnkle)],
        effectors.Actuator(JointId::RightAnkle));
    body.rightKneeRestMat = rightKneeRestMat;

    body.spine0 = MakeSnapshot3Dof(
        rig.GetJoint(JointId::Spine0),
        joints[static_cast<int>(JointId::Spine0)],
        effectors.Actuator(JointId::Spine0));

    const bool lfCol = parts[static_cast<int>(BodyPartId::LeftFoot)].HasAnyContact();
    const bool rfCol = parts[static_cast<int>(BodyPartId::RightFoot)].HasExternalContact();
    body.leftFootCollidedLast = prevLeftFootCollided;
    body.rightFootCollidedLast = prevRightFootCollided;
    body.leftFootCollided = lfCol;
    body.rightFootCollided = rfCol;
    prevLeftFootCollided = lfCol;
    prevRightFootCollided = rfCol;

    body.leftHandCollided = false;
    body.rightHandCollided = false;
    body.newWaistHeight = 0.0f;
}

void DynamicBalancerEngine::ProbeUnevenTerrain(
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const WholeBodyMetrics& metrics,
    IPhysicsAdapter& physics)
{
    constexpr float kFootProbeRayLower = 1.0f;

    const Vec3 lKneePos = joints[static_cast<int>(JointId::LeftKnee)].worldAnchor;
    const Vec3 rKneePos = joints[static_cast<int>(JointId::RightKnee)].worldAnchor;
    const float heightL = lKneePos.Dot(ro.upLeaned);
    const float heightR = rKneePos.Dot(ro.upLeaned);

    Vec3 leftStart = footState.leftFootPos;
    Vec3 rightStart = footState.rightFootPos;
    if (leftStart.Length() > 99999.0f || rightStart.Length() > 99999.0f)
        return;

    ro.Level(leftStart, heightL);
    ro.Level(rightStart, heightR);
    const Vec3 leftEnd = leftStart - ro.upReal * kFootProbeRayLower;
    const Vec3 rightEnd = rightStart - ro.upReal * kFootProbeRayLower;

    const RayProbeHit leftHit = physics.CastEnvironmentRay(leftStart, leftEnd);
    const RayProbeHit rightHit = physics.CastEnvironmentRay(rightStart, rightEnd);
    ro.probeHitLeft = leftHit.hit;
    ro.probeHitRight = rightHit.hit;

    const Vec3 leanOffset = Vec3(-ro.upLeaned.x, -ro.upLeaned.y, ro.upLeaned.z) - ro.upReal;

    const Vec3 oldHitPosLeft = ro.leftFootProbeHitPos;
    if (ro.probeHitLeft)
    {
        ro.leftFootProbeHitPos = leftHit.hitPosition + ro.upLeaned * 0.03f;
        ro.leftFootProbeNormal = (leanOffset + leftHit.hitNormal).Normalized(ro.upReal);
    }
    else
    {
        ro.leftFootProbeHitPos = leftStart - ro.upLeaned * (ro.legStraightness * ro.fullLegLength);
        ro.leftFootProbeNormal = ro.probeHitRight
            ? (leanOffset + rightHit.hitNormal).Normalized(ro.upReal)
            : (leanOffset + ro.upReal).Normalized(ro.upReal);
    }
    if (!firstTick)
        ro.leftFootHitPosVel = (ro.leftFootProbeHitPos - oldHitPosLeft) / std::max(1.0e-4f, ro.timeStep);

    const Vec3 oldHitPosRight = ro.rightFootProbeHitPos;
    if (ro.probeHitRight)
    {
        ro.rightFootProbeHitPos = rightHit.hitPosition + ro.upLeaned * 0.03f;
        ro.rightFootProbeNormal = (leanOffset + rightHit.hitNormal).Normalized(ro.upReal);
    }
    else
    {
        ro.rightFootProbeHitPos = rightStart - ro.upLeaned * (ro.legStraightness * ro.fullLegLength);
        ro.rightFootProbeNormal = ro.probeHitLeft
            ? (leanOffset + leftHit.hitNormal).Normalized(ro.upReal)
            : (leanOffset + ro.upReal).Normalized(ro.upReal);
    }
    if (!firstTick)
        ro.rightFootHitPosVel = (ro.rightFootProbeHitPos - oldHitPosRight) / std::max(1.0e-4f, ro.timeStep);

    // Prevent climbing two steps simultaneously
    if (ro.stepUp && !footState.newStep)
    {
        if (footState.footChoice == StepFootChoice::LeftStep &&
            oldHitPosLeft.Dot(ro.upReal) > oldHitPosRight.Dot(ro.upReal) + 0.1f &&
            ro.leftFootProbeHitPos.Dot(ro.upReal) > oldHitPosLeft.Dot(ro.upReal) + 0.1f)
        {
            ro.leftFootProbeHitPos = oldHitPosLeft;
            ro.leftFootHitPosVel = Vec3::Zero();
        }
        if (footState.footChoice == StepFootChoice::RightStep &&
            oldHitPosRight.Dot(ro.upReal) > oldHitPosLeft.Dot(ro.upReal) + 0.1f &&
            ro.rightFootProbeHitPos.Dot(ro.upReal) > oldHitPosRight.Dot(ro.upReal) + 0.1f)
        {
            ro.rightFootProbeHitPos = oldHitPosRight;
            ro.rightFootHitPosVel = Vec3::Zero();
        }
    }

    // Stop tripping near drop-offs when trailing swing foot passes behind stance foot
    const Vec3 leftFootW = parts[static_cast<int>(BodyPartId::LeftFoot)].worldTransform.pos;
    const Vec3 rightFootW = parts[static_cast<int>(BodyPartId::RightFoot)].worldTransform.pos;
    if (footState.footChoice == StepFootChoice::RightStep &&
        ro.rightFootProbeHitPos.Dot(ro.upReal) < oldHitPosRight.Dot(ro.upReal) - 0.1f)
    {
        const Vec3 l2r = rightFootW - leftFootW;
        if (metrics.comVelRelative.Dot(l2r) < 0.0f)
        {
            const float targetH = parts[static_cast<int>(BodyPartId::LeftFoot)].HasExternalContact()
                ? leftFootW.Dot(ro.upReal)
                : ro.leftFootProbeHitPos.Dot(ro.upReal);
            ro.LevelReal(ro.rightFootProbeHitPos, targetH);
            ro.rightFootHitPosVel = Vec3::Zero();
        }
    }
    if (footState.footChoice == StepFootChoice::LeftStep &&
        ro.leftFootProbeHitPos.Dot(ro.upReal) < oldHitPosLeft.Dot(ro.upReal) - 0.1f)
    {
        const Vec3 l2r = rightFootW - leftFootW;
        if (metrics.comVelRelative.Dot(l2r) > 0.0f)
        {
            const float targetH = parts[static_cast<int>(BodyPartId::RightFoot)].HasExternalContact()
                ? rightFootW.Dot(ro.upReal)
                : ro.rightFootProbeHitPos.Dot(ro.upReal);
            ro.LevelReal(ro.leftFootProbeHitPos, targetH);
            ro.leftFootHitPosVel = Vec3::Zero();
        }
    }

    // Increase step clearance when stepping up onto a raised ledge
    if (ro.stepUp)
    {
        bool steppingUp = false;
        if (footState.footChoice == StepFootChoice::LeftStep)
            steppingUp = ro.leftFootProbeHitPos.Dot(ro.upReal) > ro.rightFootProbeHitPos.Dot(ro.upReal) + 0.1f;
        else if (footState.footChoice == StepFootChoice::RightStep)
            steppingUp = ro.rightFootProbeHitPos.Dot(ro.upReal) > ro.leftFootProbeHitPos.Dot(ro.upReal) + 0.1f;
        if (steppingUp)
            ro.stepHeight += stepHeightInc4Step;
    }
}

bool DynamicBalancerEngine::UpdateBalanceStatus(
    const DynamicBalancerParams& params,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const WholeBodyMetrics& metrics,
    bool staggerBehaviorActive)
{
    const Vec3 leftFootPos = parts[static_cast<int>(BodyPartId::LeftFoot)].worldTransform.pos;
    const Vec3 rightFootPos = parts[static_cast<int>(BodyPartId::RightFoot)].worldTransform.pos;
    const Vec3 leftKneePos = joints[static_cast<int>(JointId::LeftKnee)].worldAnchor;
    const Vec3 rightKneePos = joints[static_cast<int>(JointId::RightKnee)].worldAnchor;
    const Vec3 bodyCom = metrics.comPos;

    float horizDist = std::min(ro.HorizDistReal(leftFootPos, bodyCom), ro.HorizDistReal(rightFootPos, bodyCom));
    float horizDistKnee = std::min(ro.HorizDistReal(leftKneePos, bodyCom), ro.HorizDistReal(rightKneePos, bodyCom));

    const Vec3 centrePoint = (leftFootPos + rightFootPos) * 0.5f;
    const Vec3 centrePointKnee = (leftKneePos + rightKneePos) * 0.5f;

    const float leftFootH = ro.upReal.Dot(leftFootPos);
    const float rightFootH = ro.upReal.Dot(rightFootPos);
    const float leftKneeH = ro.upReal.Dot(leftKneePos);
    const float rightKneeH = ro.upReal.Dot(rightKneePos);

    horizDist = std::min(horizDist, ro.HorizDistReal(centrePoint, bodyCom));
    horizDistKnee = std::min(horizDistKnee, ro.HorizDistReal(centrePointKnee, bodyCom));

    const float height = ro.upReal.Dot(bodyCom) - std::min(leftFootH, rightFootH);
    const float heightKnee = ro.upReal.Dot(bodyCom) - std::min(leftKneeH, rightKneeH);

    // Check backward lean and back arch limits
    const Vec3 spineDir =
        (parts[static_cast<int>(BodyPartId::Spine3)].worldTransform.pos -
         parts[static_cast<int>(BodyPartId::Pelvis)].worldTransform.pos).Normalized(ro.upReal);
    const Mat34& pelvisTM = parts[static_cast<int>(BodyPartId::Pelvis)].worldTransform;
    Vec3 backwards = GetPelvisBackAxis(pelvisTM, ro.torsoCanonicalAxes);
    backwards -= ro.upReal * backwards.Dot(ro.upReal);
    backwards.NormalizeInPlace();

    const bool leanedTooFarBack = spineDir.Dot(backwards) > backwardsLeanCutoff;
    if (leanedTooFarBack && !staggerBehaviorActive && !rampDownBegun)
    {
        rampDownBegun = true;
        balanceTimeAtRampDownStart = timer;
    }

    const float archDot = spineDir.Dot(ro.upReal);
    const float backArchCumul =
        joints[static_cast<int>(JointId::Spine0)].lean1 +
        joints[static_cast<int>(JointId::Spine1)].lean1 +
        joints[static_cast<int>(JointId::Spine2)].lean1 +
        joints[static_cast<int>(JointId::Spine3)].lean1;
    const bool backArchedBack = (archDot < 0.75f) && (backArchCumul < -0.5f) && !staggerBehaviorActive;

    constexpr float kKneeHeightMult = 2.4f;
    const float effGiveUpHeight = params.failMinPelvisHeight;
    const float effGiveUpThreshold = ro.giveUpThreshold;

    if (horizDist > effGiveUpThreshold * height ||
        horizDistKnee > kKneeHeightMult * heightKnee ||
        height < effGiveUpHeight ||
        backArchedBack)
    {
        failed = true;
        active = false;
        if (height < effGiveUpHeight)
            failReason = BalanceFailReason::PelvisTooLow;
        else
            failReason = BalanceFailReason::ExcessiveLean;
        return false;
    }

    // Update smoothed instability estimate
    constexpr float kPredTime = 0.3f;
    const Vec3 newLF = leftFootPos + parts[static_cast<int>(BodyPartId::LeftFoot)].linearVelocity * kPredTime;
    const Vec3 newRF = rightFootPos + parts[static_cast<int>(BodyPartId::RightFoot)].linearVelocity * kPredTime;
    const Vec3 newMid = (leftFootPos + rightFootPos) * 0.5f;
    const Vec3 newCom = bodyCom + body.lvlComVelRelative * kPredTime;
    float nextDist = std::min(ro.HorizDistReal(newLF, newCom), ro.HorizDistReal(newRF, newCom));
    nextDist = std::min(nextDist, ro.HorizDistReal(newMid, newCom));
    const float newInstab = nextDist / std::max(0.05f, 0.6f * height * 0.5f * 0.6f);
    if (newInstab > balanceInstability)
        balanceInstability = newInstab;
    else
        balanceInstability += (newInstab - balanceInstability) * 0.25f;

    return true;
}

void DynamicBalancerEngine::CalibrateLowerBodyEffectors(
    const DynamicBalancerParams& params,
    LimbArbitrator& arbitrator,
    int behaviorId,
    int priority)
{
    (void)params;
    (void)priority;
    const float lStiff = leftLegStiffness;
    const float lStr = lStiff * lStiff;
    const float lDamp = 2.0f * lStiff;
    const float rStiff = rightLegStiffness;
    const float rStr = rStiff * rStiff;
    const float rDamp = 2.0f * rStiff;

    LimbRequest legReq{};
    legReq.behaviorId = behaviorId;
    legReq.priority = TaskPriority::Balance;
    legReq.subPriority = -1;

    auto setLegBase = [&](JointId hipId, JointId kneeId, JointId ankleId, float str, float damp) {
        legReq.SetJointActive(hipId, true);
        legReq.SetJointMuscle(hipId, str, damp, 1.5f);
        legReq.SetJointOpposeGravity(hipId, opposeGravityLegs);

        legReq.SetJointActive(kneeId, true);
        legReq.SetJointMuscle(kneeId, str, damp, 2.0f);
        legReq.SetJointOpposeGravity(kneeId, 2.0f * opposeGravityLegs);

        legReq.SetJointActive(ankleId, true);
        legReq.SetJointMuscle(ankleId, str, damp, 10.0f);
        legReq.SetJointOpposeGravity(ankleId, 2.0f * opposeGravityAnkles);
    };

    setLegBase(JointId::LeftHip, JointId::LeftKnee, JointId::LeftAnkle, lStr, lDamp);
    setLegBase(JointId::RightHip, JointId::RightKnee, JointId::RightAnkle, rStr, rDamp);
    arbitrator.Submit(legReq);

    const float sStiff = std::max(lStiff, rStiff);
    LimbRequest spReq{};
    spReq.behaviorId = behaviorId;
    spReq.priority = TaskPriority::Balance;
    spReq.subPriority = -3;
    spReq.SetJointActive(JointId::Spine0, true);
    spReq.SetJointMuscle(JointId::Spine0, sStiff * sStiff, 2.0f * sStiff, 1.5f);
    spReq.SetJointOpposeGravity(JointId::Spine0, opposeGravityLegs);
    arbitrator.Submit(spReq);
}

void DynamicBalancerEngine::Step(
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
    bool& outJustFailed)
{
    outStepIncremented = false;
    outJustFailed = false;
    if (!active || failed)
        return;

    const float safeDt = Clamp(dt, 1.0e-4f, 0.05f);
    timer += safeDt;

    if (!hasCustomLegStiffness)
    {
        leftLegStiffness = params.legStiffness;
        rightLegStiffness = params.legStiffness;
    }
    leftLegSwingDamping = params.legDamping;
    rightLegSwingDamping = params.legDamping;

    ro.timeStep = safeDt;
    ro.upReal = metrics.upAxis;
    ro.upLeaned = metrics.upAxis;
    ro.leanHipUp = metrics.upAxis;

    // Optional auto-lean modulation & lean helper force
    const bool anyFootContact =
        parts[static_cast<int>(BodyPartId::LeftFoot)].HasExternalContact() ||
        parts[static_cast<int>(BodyPartId::RightFoot)].HasExternalContact();
    if (autoLeanActive && anyFootContact)
    {
        const Vec3 upOff = autoLeanDir * autoLeanAmount;
        ro.upLeaned = (ro.upLeaned + upOff - ro.upLeaned * ro.upLeaned.Dot(upOff)).Normalized(metrics.upAxis);
    }
    if (autoLeanHipsActive && anyFootContact)
    {
        const Vec3 upOff = autoLeanHipsDir * autoLeanHipsAmount;
        ro.leanHipUp = (ro.leanHipUp + upOff - ro.leanHipUp * ro.leanHipUp.Dot(upOff)).Normalized(metrics.upAxis);
    }
    if (autoLeanForceActive && anyFootContact && autoLeanForceBodyPart >= 0 && autoLeanForceBodyPart < kBodyPartCount)
    {
        Vec3 dirLvl = LevelVector(autoLeanForceDir, metrics.upAxis, 0.0f);
        if (dirLvl.LengthSq() > kFloatEps)
        {
            dirLvl.NormalizeInPlace();
            const Vec3 force = dirLvl * (autoLeanForceAmount * metrics.totalMass * 9.81f);
            physics.ApplyPartForce(autoLeanForceBodyPart, force);
        }
    }

    ro.extraFeetApart = params.extraFeetApart;
    ro.lateralStepOffset = 0.08f + (ro.legSeparation + ro.extraFeetApart) * 0.3f;
    ro.stepClampScale = params.stepClampScale;
    ro.balanceTime = hasCustomBalanceTime ? customBalanceTime : params.balanceTime;
    ro.balanceTimeHip = params.balanceTimeHip;
    ro.dragReduction = params.dragReduction;
    ro.stepDecisionThreshold = params.stepDecisionThreshold;
    ro.legsApartRestep = params.legsApartRestep;
    ro.legsTogetherRestep = params.legsTogetherRestep;
    ro.legsApartMax = params.legsApartMax;
    ro.taperKneeStrength = params.taperKneeStrength;
    ro.stagger = hasCustomStagger ? customStagger : params.staggerMode;
    ro.plantLeg = hasCustomPlantLeg ? customPlantLeg : params.plantStanceLeg;
    ro.avoidLeg = params.avoidLegCrossing;
    ro.stepHeight = params.stepHeight;
    ro.randomUnit = rng.NextFloat01();
    ro.leftToRightHip =
        joints[static_cast<int>(JointId::RightHip)].worldAnchor -
        joints[static_cast<int>(JointId::LeftHip)].worldAnchor;

    footState.maxSteps = params.maxSteps;
    footState.alwaysStepWithFarthest = params.alwaysStepWithFarthest;

    if (footState.newStep)
    {
        if (footState.numOfSteps > 0)
            ro.timeTakenForStep = 0.0f;
        const float lMidTw = rig.GetJoint(JointId::LeftHip).reverseTwist
            ? -rig.GetJoint(JointId::LeftHip).MidTwist()
            : rig.GetJoint(JointId::LeftHip).MidTwist();
        const float rMidTw = rig.GetJoint(JointId::RightHip).reverseTwist
            ? -rig.GetJoint(JointId::RightHip).MidTwist()
            : rig.GetJoint(JointId::RightHip).MidTwist();
        pelvisState.twistLeft = joints[static_cast<int>(JointId::LeftHip)].twist - lMidTw;
        pelvisState.twistRight = joints[static_cast<int>(JointId::RightHip)].twist - rMidTw;
    }

    // Calibrate lower-body baseline strengths before populating shadow packet so limbIK sees real muscle gains
    const float baseLStr = leftLegStiffness * leftLegStiffness;
    const float baseLDamp = 2.0f * leftLegStiffness;
    const float baseRStr = rightLegStiffness * rightLegStiffness;
    const float baseRDamp = 2.0f * rightLegStiffness;
    effectors.Actuator(JointId::LeftHip).muscleStrength = baseLStr;
    effectors.Actuator(JointId::LeftHip).muscleDamping = baseLDamp;
    effectors.Actuator(JointId::LeftKnee).muscleStrength = baseLStr;
    effectors.Actuator(JointId::LeftKnee).muscleDamping = baseLDamp;
    effectors.Actuator(JointId::LeftAnkle).muscleStrength = baseLStr;
    effectors.Actuator(JointId::LeftAnkle).muscleDamping = baseLDamp;
    effectors.Actuator(JointId::RightHip).muscleStrength = baseRStr;
    effectors.Actuator(JointId::RightHip).muscleDamping = baseRDamp;
    effectors.Actuator(JointId::RightKnee).muscleStrength = baseRStr;
    effectors.Actuator(JointId::RightKnee).muscleDamping = baseRDamp;
    effectors.Actuator(JointId::RightAnkle).muscleStrength = baseRStr;
    effectors.Actuator(JointId::RightAnkle).muscleDamping = baseRDamp;

    PopulateBodyPacket(
        rig, parts, joints, leftKneeRestMat, rightKneeRestMat,
        metrics, canonicalComFrame, floorVel, effectors);

    if (ro.changeStepTime > 0.0f)
        ro.timeTakenForStep += safeDt;

    if (!UpdateBalanceStatus(params, parts, joints, metrics, staggerBehaviorActive))
    {
        outJustFailed = true;
        postureConfig.overrideFootSupport = false;
        diag.stepPhase = BalanceStepPhase::Failed;
        diag.failReason = failReason;
        return;
    }

    // Sync pelvis packet inputs
    pelvisState.centreOfFeet = footState.centreOfFeet;
    pelvisState.leftFootBalance = footState.leftFootBalance;
    pelvisState.rightFootBalance = footState.rightFootBalance;
    ro.legStraightness = cfgLegStraightness + legStraightnessModifier - params.crouchAmount;
    pelvisState.hipPitch = hipPitch + params.hipPitchOffset + cfgDefaultHipPitch;
    pelvisState.hipRoll = hipRoll + params.hipRollOffset;
    pelvisState.hipYaw = hipYaw + params.hipYawOffset;
    pelvisState.useCustomTurnDir = useCustomTurnDir || params.useCustomTurnDir;
    pelvisState.customTurnDir = useCustomTurnDir ? customTurnDir : params.customTurnDir;

    const int stepsBefore = std::max(0, footState.numOfSteps);

    if (firstTick)
    {
        SolveFootPlacement(ro, body, footState);
        footState.numOfSteps = -1;
        footState.numOfSteps4Max = -1;
    }

    ProbeUnevenTerrain(parts, joints, metrics, physics);
    footState.newStep = false;

    // Run all 3 exact balancer stages
    SolveFootPlacement(ro, body, footState);
    pelvisState.centreOfFeet = footState.centreOfFeet;
    SolvePelvisControl(ro, body, pelvisState);
    SolveBalanceLegs(ro, footState, pelvisState, body);

    firstTick = false;

    if (footState.numOfSteps < 0)
        footState.numOfSteps = 0;
    if (footState.numOfSteps4Max < 0)
        footState.numOfSteps4Max = 0;
    if (footState.numOfSteps > stepsBefore)
        outStepIncremented = true;

    pelvisState.waistHeight = body.newWaistHeight;

    // Configure posture grounded support chain based on stepping leg
    switch (footState.footChoice)
    {
    case StepFootChoice::LeftStep:
        postureConfig.overrideFootSupport = true;
        postureConfig.leftFootGroundedOverride = false;
        postureConfig.rightFootGroundedOverride = true;
        break;
    case StepFootChoice::RightStep:
        postureConfig.overrideFootSupport = true;
        postureConfig.leftFootGroundedOverride = true;
        postureConfig.rightFootGroundedOverride = false;
        break;
    case StepFootChoice::NotStepping:
    default:
        postureConfig.overrideFootSupport = false;
        break;
    }

    // Dynamic muscle stiffness modulation (LOOSER_ANKLES + LOOSER_TAPERED_KNEE_STRENGTH)
    const float airborneAnkleStiff = Clamp(1.0f + 4.0f * (60.0f * safeDt - 1.0f), 1.0f, 5.0f);
    const float leftAnkleMuscleStiff = body.leftFootCollided ? 10.0f : airborneAnkleStiff;
    const float rightAnkleMuscleStiff = body.rightFootCollided ? 10.0f : airborneAnkleStiff;

    const float lKneeBase = kneeStrength * leftLegStiffness;
    float lKneeStrength = lKneeBase * lKneeBase;
    float lKneeMuscleStiff = 2.0f;
    float lHipDamping = 2.0f * leftLegSwingDamping * leftLegStiffness;
    if (footState.leftFootBalance)
    {
        const float angle = -joints[static_cast<int>(JointId::LeftKnee)].lean1;
        const float str = lKneeBase * (ro.taperKneeStrength
            ? Clamp(1.0f - 2.0f * (angle - 1.5f) / (kPi - 1.5f), 0.2f, 1.0f)
            : 1.0f);
        lKneeStrength = str * str;
        lKneeMuscleStiff = 1.5f;
        lHipDamping = 2.0f * leftLegStiffness;
    }
    else
    {
        const float kneeMin = -minKneeAngle;
        const float kneeAng = joints[static_cast<int>(JointId::LeftKnee)].lean1;
        if (kneeAng > kneeMin)
        {
            const float kneeAngVel = joints[static_cast<int>(JointId::LeftKnee)].lean1Vel;
            const float bendRate = (kneeAngVel > 0.0f) ? Clamp(kneeAngVel, 0.0f, 5.0f) : 0.0f;
            body.leftKnee.desiredAngle = std::min(
                kneeAng - bendRate + 20.0f * safeDt * (kneeMin - kneeAng),
                body.leftKnee.desiredAngle);
        }
    }

    const float rKneeBase = kneeStrength * rightLegStiffness;
    float rKneeStrength = rKneeBase * rKneeBase;
    float rKneeMuscleStiff = 2.0f;
    float rHipDamping = 2.0f * rightLegSwingDamping * rightLegStiffness;
    if (footState.rightFootBalance)
    {
        const float angle = -joints[static_cast<int>(JointId::RightKnee)].lean1;
        const float str = rKneeBase * (ro.taperKneeStrength
            ? Clamp(1.0f - 2.0f * (angle - 1.5f) / (kPi - 1.5f), 0.2f, 1.0f)
            : 1.0f);
        rKneeStrength = str * str;
        rKneeMuscleStiff = 1.5f;
        rHipDamping = 2.0f * rightLegStiffness;
    }
    else
    {
        const float kneeMin = -minKneeAngle;
        const float kneeAng = joints[static_cast<int>(JointId::RightKnee)].lean1;
        if (kneeAng > kneeMin)
        {
            const float kneeAngVel = joints[static_cast<int>(JointId::RightKnee)].lean1Vel;
            const float bendRate = (kneeAngVel > 0.0f) ? Clamp(kneeAngVel, 0.0f, 5.0f) : 0.0f;
            body.rightKnee.desiredAngle = std::min(
                kneeAng - bendRate + 20.0f * safeDt * (kneeMin - kneeAng),
                body.rightKnee.desiredAngle);
        }
    }

    // Modulate ankle opposeGravity by how flat each foot is to ground
    float dotL = 1.0f;
    if (footState.footChoice != StepFootChoice::LeftStep)
        dotL = ro.leftFootProbeNormal.Dot(GetFootUpAxis(body.leftFoot.transform, ro.legCanonicalAxes));
    const float oppAnkleL = 2.0f * opposeGravityAnkles * dotL * dotL;

    float dotR = 1.0f;
    if (footState.footChoice != StepFootChoice::RightStep)
        dotR = ro.rightFootProbeNormal.Dot(GetFootUpAxis(body.rightFoot.transform, ro.legCanonicalAxes));
    const float oppAnkleR = 2.0f * opposeGravityAnkles * dotR * dotR;

    // Optional ramp-down after maxBalanceTime or maxSteps
    float rampLAnkle = 1.0f, rampRAnkle = 1.0f, rampLHip = 1.0f, rampRHip = 1.0f, rampLKnee = 1.0f, rampRKnee = 1.0f;
    if (!balanceIndefinitely && (timer >= params.maxBalanceTime || footState.maxSteps <= footState.numOfSteps4Max) && !rampDownBegun)
    {
        rampDownBegun = true;
        balanceTimeAtRampDownStart = timer;
    }
    if (rampDownBegun && timer >= balanceTimeAtRampDownStart)
    {
        const float elapsed = timer - balanceTimeAtRampDownStart;
        rampRAnkle = rampRKnee = 1.0f / (0.6f * elapsed + 1.0f);
        rampRHip = rampLAnkle = rampLHip = 1.0f / (0.4f * elapsed + 1.0f);
        rampLKnee = 1.0f / (0.3f * elapsed + 1.0f);
    }

    const int behaviorId = static_cast<int>(BehaviorId::DynamicBalancer);

    // Submit all 6 leg joints at TaskPriority::Balance (subPriority=0)
    LimbRequest legReq{};
    legReq.behaviorId = behaviorId;
    legReq.priority = TaskPriority::Balance;
    legReq.subPriority = 0;

    auto submit3 = [&](JointId id, const JointSnapshot3Dof& snap, float str, float damp, float mStiff, float opp) {
        legReq.SetJointActive(id, true);
        legReq.SetJointTarget3Dof(id, snap.desiredLean1, snap.desiredLean2, snap.desiredTwist);
        legReq.SetJointMuscle(id, str, damp, mStiff);
        legReq.SetJointOpposeGravity(id, opp);
    };

    auto submit1 = [&](JointId id, const JointSnapshot1Dof& snap, float str, float damp, float mStiff, float opp) {
        legReq.SetJointActive(id, true);
        legReq.SetJointTarget1Dof(id, snap.desiredAngle);
        legReq.SetJointMuscle(id, str, damp, mStiff);
        legReq.SetJointOpposeGravity(id, opp);
    };

    submit3(JointId::LeftHip, body.leftHip,
            baseLStr * rampLHip * rampLHip, lHipDamping * rampLHip, 1.5f, opposeGravityLegs);
    submit1(JointId::LeftKnee, body.leftKnee,
            lKneeStrength * rampLKnee * rampLKnee, baseLDamp * rampLKnee, lKneeMuscleStiff, 2.0f * opposeGravityLegs);
    submit3(JointId::LeftAnkle, body.leftAnkle,
            baseLStr * rampLAnkle * rampLAnkle, baseLDamp * rampLAnkle, leftAnkleMuscleStiff, oppAnkleL);

    submit3(JointId::RightHip, body.rightHip,
            baseRStr * rampRHip * rampRHip, rHipDamping * rampRHip, 1.5f, opposeGravityLegs);
    submit1(JointId::RightKnee, body.rightKnee,
            rKneeStrength * rampRKnee * rampRKnee, baseRDamp * rampRKnee, rKneeMuscleStiff, 2.0f * opposeGravityLegs);
    submit3(JointId::RightAnkle, body.rightAnkle,
            baseRStr * rampRAnkle * rampRAnkle, baseRDamp * rampRAnkle, rightAnkleMuscleStiff, oppAnkleR);

    arbitrator.Submit(legReq);

    // Spine0: DynamicBalancer sets lean2 (hip-roll counter-lean) and base stiffness/opposeGravity.
    // Submit at TaskPriority::Balance with subPriority = -2 so BodyBalance (subPriority=0) can
    // layer Spine0 lean1 & twist cleanly without overwriting Spine0 lean2, and HeadLook (Gaze=40)
    // retains top Spine-limb priority.
    const float spineStiff = std::max(leftLegStiffness, rightLegStiffness);
    LimbRequest sp0Req{};
    sp0Req.behaviorId = behaviorId;
    sp0Req.priority = TaskPriority::Balance;
    sp0Req.subPriority = -2;
    sp0Req.SetJointActive(JointId::Spine0, true);
    sp0Req.SetJointTarget3Dof(JointId::Spine0,
        body.spine0.desiredLean1, body.spine0.desiredLean2, body.spine0.desiredTwist);
    sp0Req.SetJointMuscle(JointId::Spine0, spineStiff * spineStiff, 2.0f * spineStiff, 1.5f);
    sp0Req.SetJointOpposeGravity(JointId::Spine0, opposeGravityLegs);
    arbitrator.Submit(sp0Req);

    // Update diagnostics
    switch (footState.footChoice)
    {
    case StepFootChoice::LeftStep:  diag.stepPhase = BalanceStepPhase::SteppingLeft; break;
    case StepFootChoice::RightStep: diag.stepPhase = BalanceStepPhase::SteppingRight; break;
    default:                        diag.stepPhase = BalanceStepPhase::Standing; break;
    }
    diag.failReason = failReason;
    diag.totalStepsTaken = footState.numOfSteps;
    diag.leftFootTarget = footState.leftFootPos;
    diag.rightFootTarget = footState.rightFootPos;
    diag.hipRollPidOutput = pelvisState.hipRollCalc;
    diag.ankleLeanPidOutput = pelvisState.ankleLean;
}

} // namespace detail
} // namespace ppa
