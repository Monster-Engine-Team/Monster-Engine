#include "ppa/InverseKinematics.h"

#include <algorithm>
#include <cmath>

namespace ppa
{

namespace
{

void SolveFreeLean(
    const Quat& addedRot,
    const Vec3& endPosLocal,
    const Vec3& e1,
    float& outLean1,
    float& outLean2,
    float& outTwist)
{
    const Quat q1 = Quat::FromVectors(e1, endPosLocal);
    const Quat q2 = q1 * addedRot;
    const Vec3 twistSwing = QuatToDriveTwistSwing(q2);
    outTwist = twistSwing.x;
    outLean1 = twistSwing.y;
    outLean2 = twistSwing.z;
}

void SolveFreeLeanWithPole(
    const Vec3& poleVector,
    const Vec3& endPosLocal,
    const Vec3& e1,
    float& outLean1,
    float& outLean2,
    float& outTwist,
    const LimbIkParams& input)
{
    const Quat q1 = Quat::FromVectors(e1, endPosLocal);
    const Mat34 mat = Mat34::FromQuatPos(q1, Vec3::Zero());
    const float endLenSq = std::max(kFloatEps, endPosLocal.LengthSq());

    Vec3 adjustedPole = poleVector - endPosLocal * (poleVector.Dot(endPosLocal) / endLenSq);
    adjustedPole.NormalizeInPlace();

    Vec3 adjustedElbowPole = mat.right - endPosLocal * (mat.right.Dot(endPosLocal) / endLenSq);
    adjustedElbowPole.NormalizeInPlace();

    Quat q2 = Quat::FromVectors(adjustedElbowPole, adjustedPole);
    Vec3 extraTwistAxis{};
    float extraTwistMag = 0.0f;
    q2.ToAxisAngle(extraTwistAxis, extraTwistMag);
    extraTwistAxis *= (-input.sideDirection * extraTwistMag);
    if (extraTwistAxis.Dot(mat.up) < 0.0f)
    {
        q2 = Quat::FromVectors(adjustedPole, adjustedElbowPole);
    }

    const Quat q3 = q2 * q1;
    const Vec3 twistSwing = QuatToDriveTwistSwing(q3);
    outTwist = twistSwing.x;
    outLean1 = twistSwing.y;
    outLean2 = twistSwing.z;
}

Vec3 StabilizeTargetForRootMotion(const LimbIkParams& input)
{
    const float timeLagDR =
        (input.rootJoint->muscleDamping / (input.rootJoint->muscleStrength + 0.1f)) * input.dragReduction;

    Vec3 toEndPos = *input.target - input.rootJoint->frameParent.pos;

    // Compensate for angular velocity of root part (pelvis / clavicle)
    Vec3 vel1 = toEndPos.Cross(input.rootPart->angularVel) * timeLagDR;

    // Keep radial distance from root joint invariant
    const float dist1 = toEndPos.Length();
    toEndPos += vel1;
    const float dist2 = toEndPos.Length();
    toEndPos.NormalizeInPlace();
    vel1 += toEndPos * (dist1 - dist2);

    // Compensate for linear velocity relative to optional target velocity
    Vec3 vel2 = input.rootPart->linearVel;
    if (input.useTargetVelocity && input.targetVelocity)
    {
        vel2 -= *input.targetVelocity;
    }
    vel2 *= timeLagDR;
    vel1 -= vel2;

    Vec3 result = *input.target + vel1;

    // Clamp to minimal distance along direction to original target
    constexpr float kMinTargetDistance = 0.1f;
    const Vec3 targetDir = (*input.target - input.rootJoint->frameParent.pos).Normalized({0.0f, 0.0f, -1.0f});
    const float forwardAmount = (result - input.rootJoint->frameParent.pos).Dot(targetDir);
    if (forwardAmount < kMinTargetDistance)
    {
        result += targetDir * (kMinTargetDistance - forwardAmount);
    }

    return result;
}

} // namespace

// =============================================================================
// Exact Matrix-Frame 2-Bone Limb IK
// =============================================================================

void SolveLimbIK(LimbIkParams& input, LimbIkResult& output)
{
    if (!input.target || !input.rootJoint || !input.hingeJoint ||
        !input.rootPart || !input.endPart || !input.restHingeInRootChild)
    {
        return;
    }

    if (input.dragReduction > 0.0f)
        output.stabilizedTarget = StabilizeTargetForRootMotion(input);
    else
        output.stabilizedTarget = *input.target;

    float advBlend = 0.0f;
    if (input.advancedIk)
    {
        const float maxError =
            input.maxSpeed * input.rootJoint->muscleDamping / std::max(input.rootJoint->muscleStrength, 1.0e-10f);
        constexpr float kMinDist = 0.1f;

        Vec3 newTarget = output.stabilizedTarget - input.endPart->transform.pos;
        const float length = std::min(newTarget.Length(), maxError) + 0.0001f;
        newTarget.NormalizeInPlace();
        newTarget *= length;

        const float maxStraightness = std::max(0.0f, 1.0f - kMinDist / std::max(length, 1.0e-10f));
        const float straightness = (input.straightness > maxStraightness)
            ? (maxStraightness + input.straightness) * 0.5f
            : input.straightness;
        newTarget *= (1.0f - straightness);
        newTarget += input.endPart->transform.pos;

        output.stabilizedTarget = newTarget;
        input.dragReduction *= (1.0f - straightness);
        advBlend = 1.0f / (1.0001f - straightness);
    }

    if (input.maxReachDistance > 0.0f)
    {
        Vec3 rootToTarget = output.stabilizedTarget - input.rootJoint->anchorPos;
        const float reachDist = Clamp(rootToTarget.Length(), 0.0f, input.maxReachDistance);
        rootToTarget.NormalizeInPlace();
        output.stabilizedTarget = input.rootJoint->anchorPos + rootToTarget * reachDist;
    }

    // Express end-effector center in hinge child frame, then rotate into rest hinge frame (rootChild space)
    Vec3 toEnd = input.hingeJoint->frameChild.InverseTransformPoint(input.endPart->transform.pos);
    toEnd = input.restHingeInRootChild->TransformVector(toEnd);

    const float upperLength = input.restHingeInRootChild->pos.Length();
    const float lowerLength = toEnd.Length();
    if (upperLength <= kFloatEps || lowerLength <= kFloatEps)
        return;

    const Vec3 cross = toEnd.Cross(input.restHingeInRootChild->pos);
    const float sinAngle = input.restHingeInRootChild->up.Dot(cross) / (upperLength * lowerLength);
    const float extraAngle = SafeAsin(sinAngle);

    // Transform target into root joint parent limit frame
    Vec3 endPartLocal = input.rootJoint->frameParent.InverseTransformPoint(output.stabilizedTarget);
    const float targetLength = endPartLocal.Length();
    if (targetLength <= 0.0f || !endPartLocal.IsFinite())
        return;

    if (targetLength > upperLength + lowerLength)
    {
        endPartLocal *= ((upperLength + lowerLength) / targetLength);
    }

    const float cosAngle =
        (lowerLength * lowerLength + upperLength * upperLength - targetLength * targetLength) /
        (2.0f * upperLength * lowerLength);
    float oneDofAngle = extraAngle + input.hingeDirection * (kPi - SafeAcos(cosAngle));

    const Vec3 hingeAxis = input.restHingeInRootChild->up * oneDofAngle;
    const Quat qHinge = Quat::FromRotationVector(hingeAxis);
    const Vec3 rotatedToEnd = qHinge.Rotate(toEnd);
    const Vec3 e0 = rotatedToEnd + input.restHingeInRootChild->pos;

    Vec3 twistVec = e0.Normalized({0.0f, 0.0f, 1.0f}) * (input.sideDirection * input.twist);
    Quat addedRot = Quat::FromRotationVector(twistVec);

    float lean1 = 0.0f;
    float lean2 = 0.0f;
    float tw = 0.0f;
    if (input.poleDirection)
    {
        SolveFreeLeanWithPole(*input.poleDirection, endPartLocal, e0, lean1, lean2, tw, input);
    }
    else
    {
        SolveFreeLean(addedRot, endPartLocal, e0, lean1, lean2, tw);
    }

    // Re-solve if twist exceeds anatomical twist extent
    if (std::fabs(tw) > input.rootJoint->twistExtent)
    {
        const float oldTwist = tw;
        const float twistDif = tw - Clamp(tw, -input.rootJoint->twistExtent, input.rootJoint->twistExtent);
        Vec3 retryTwistVec = e0.Normalized({0.0f, 0.0f, 1.0f}) * (input.sideDirection * input.twist - twistDif);
        addedRot = Quat::FromRotationVector(retryTwistVec);
        SolveFreeLean(addedRot, endPartLocal, e0, lean1, lean2, tw);
        tw = oldTwist;
    }

    const float l1Ext = std::max(kFloatEps, input.rootJoint->lean1Extent);
    const float l2Ext = std::max(kFloatEps, input.rootJoint->lean2Extent);
    const float mag = (lean1 * lean1) / (l1Ext * l1Ext) + (lean2 * lean2) / (l2Ext * l2Ext);
    if (mag > 1.0f && !input.twistIsFixed)
    {
        const float scale = 1.0f / std::sqrt(mag);
        const float mag2 = std::sqrt(lean1 * lean1 + lean2 * lean2);
        oneDofAngle += Clamp(input.hingeDirection * mag2 * (1.0f - scale), -0.5f, 0.5f);
    }

    const float invBlend = 1.0f - input.blend;
    output.hingeJoint.desiredAngle = input.hingeJoint->desiredAngle * invBlend + oneDofAngle * input.blend;
    output.rootJoint.desiredLean1 =
        input.rootJoint->desiredLean1 * invBlend + (input.rootJoint->midLean1 + lean1) * input.blend;
    output.rootJoint.desiredLean2 =
        input.rootJoint->desiredLean2 * invBlend + (input.rootJoint->midLean2 + input.sideDirection * lean2) * input.blend;
    output.rootJoint.desiredTwist =
        input.rootJoint->desiredTwist * invBlend + (input.rootJoint->midTwist + input.sideDirection * tw) * input.blend;

    if (input.advancedIk)
    {
        output.rootJoint.BlendDesiredWithActual(advBlend);
        output.hingeJoint.BlendDesiredWithActual(advBlend);
    }
}

void ComputeLimbHingeWorldPos(
    Vec3& outHingeWorld,
    const JointSnapshot3Dof& rootJoint,
    const JointSnapshot1Dof& hingeJoint,
    float sideDirection)
{
    const float upperLength = rootJoint.frameParent.pos.Distance(hingeJoint.frameParent.pos);
    Vec3 midPt(0.0f, 0.0f, upperLength);
    const Vec3 ts(
        (rootJoint.desiredTwist - rootJoint.midTwist) * sideDirection,
        rootJoint.desiredLean1 - rootJoint.midLean1,
        (rootJoint.desiredLean2 - rootJoint.midLean2) * sideDirection);

    const Quat q = DriveTwistSwingToQuat(ts);
    midPt = q.Rotate(midPt);
    outHingeWorld = rootJoint.frameParent.TransformPoint(midPt);
}

float ComputeAnklePitchForKnee(
    const Vec3& kneePos,
    const Vec3& targetPos,
    const JointSnapshot1Dof& kneeJoint,
    const Vec3& upAxis)
{
    const Vec3 sideways = kneeJoint.frameParent.up;
    const Vec3 toKnee = (kneePos - targetPos).Normalized({0.0f, 0.0f, 1.0f});
    const Vec3 kneeCross = toKnee.Cross(upAxis);
    const float sinAngle = kneeCross.Dot(sideways);
    return SafeAsin(sinAngle);
}

float SolveWristSurfaceIK(
    const Vec3& target,
    const Vec3& normal,
    const Vec3& elbowPos,
    const JointSnapshot3Dof& shoulder,
    JointSnapshot3Dof& wrist,
    float sideDirection,
    bool useActualAngles,
    float twistLimit)
{
    Vec3 xAxis = wrist.frameParent.right;
    Vec3 zAxis = wrist.frameParent.up;

    const Vec3 shoulderVec = shoulder.frameParent.pos - elbowPos;
    const Vec3 wristVec = target - elbowPos;

    Vec3 yAxis = wristVec.Cross(shoulderVec);
    const float length = yAxis.Length();
    yAxis.NormalizeInPlace();
    if (length > 0.05f && !useActualAngles)
    {
        zAxis = wristVec.Normalized({0.0f, 0.0f, 1.0f});
        xAxis = yAxis.Cross(zAxis);
    }
    else
    {
        yAxis = zAxis.Cross(xAxis);
    }

    yAxis *= sideDirection;

    float dotX = xAxis.Dot(normal);
    float dotY = -yAxis.Dot(normal);
    const float dotZ = zAxis.Dot(normal);

    const float dist = std::sqrt(dotX * dotX + dotY * dotY) + kFloatEps;
    const float invDist = 1.0f / dist;
    dotX *= invDist;
    dotY *= invDist;
    const float limit = twistLimit * dist;

    float twist = std::atan2(dotX, dotY);
    twist = Clamp(twist, -limit, limit);
    wrist.desiredTwist = twist;

    dotY = std::cos(twist);
    dotX = std::sin(twist);

    const Vec3 xyVec = xAxis * dotX - yAxis * dotY;
    const float dotXY = xyVec.Dot(normal);
    const float leanAngle = std::atan2(dotZ, dotXY);

    wrist.desiredLean1 = -leanAngle * dotX;
    wrist.desiredLean2 = leanAngle * dotY;

    return -normal.Dot(yAxis);
}

void MatchFootToGroundPitch(
    const PartKinematics& shin,
    JointSnapshot3Dof& ankle,
    const Vec3& upAxis,
    bool staggerMode,
    bool canonicalShinAxes)
{
    const Vec3 shinBack = canonicalShinAxes ? shin.transform.up : -shin.transform.forward;
    const Vec3 shinPitchAxis = shin.transform.right;
    const float height = shinBack.Dot(upAxis);
    const float angVel = shin.angularVel.Dot(shinPitchAxis) *
        (ankle.muscleDamping / std::max(ankle.muscleStrength, 1.0e-10f));

    ankle.desiredLean1 = staggerMode ? (height + angVel) : (height - angVel);
}

void MatchClavicleToShoulder(
    const JointSpec& clavicleSpec,
    const JointSpec& shoulderSpec,
    float shoulderDesiredLean1,
    float shoulderDesiredLean2,
    float& outClavicleLean1,
    float& outClavicleLean2)
{
    const float l1Gte = shoulderDesiredLean1 * (clavicleSpec.maxLean1 / std::max(kFloatEps, shoulderSpec.maxLean1));
    const float l1Lt  = shoulderDesiredLean1 * (clavicleSpec.minLean1 / std::min(-kFloatEps, shoulderSpec.minLean1));
    const float l2Gte = shoulderDesiredLean2 * (clavicleSpec.maxLean2 / std::max(kFloatEps, shoulderSpec.maxLean2));
    const float l2Lt  = shoulderDesiredLean2 * (clavicleSpec.minLean2 / std::min(-kFloatEps, shoulderSpec.minLean2));
    outClavicleLean1 = SelectNonNeg(shoulderDesiredLean1, l1Gte, l1Lt);
    outClavicleLean2 = SelectNonNeg(shoulderDesiredLean2, l2Gte, l2Lt);
}

void MatchClavicleToShoulderUsingTwist(
    const JointSpec& shoulderSpec,
    float shoulderDesiredLean1,
    bool& outSetTwist,
    float& outClavicleTwist)
{
    outSetTwist = false;
    outClavicleTwist = 0.0f;
    const float lean1MaxXS = shoulderDesiredLean1 - shoulderSpec.maxLean1;
    if (lean1MaxXS > 0.0f)
    {
        outSetTwist = true;
        outClavicleTwist = -lean1MaxXS;
        return;
    }
    const float lean1MinXS = shoulderDesiredLean1 - shoulderSpec.minLean1;
    if (lean1MinXS < 0.0f)
    {
        outSetTwist = true;
        outClavicleTwist = -lean1MinXS;
    }
}

void ComputeKeepHeadAwayFromGround(
    const Mat34& neckTransform,
    const Vec3& avoidDirection,
    float leanAmount,
    bool canonicalTorsoAxes,
    float& outLean1,
    float& outLean2)
{
    // Canonical neck part: c (up) = back, a (right) = sideways/right
    // Z-up neck part:      -forward = back, right = sideways/right
    const Vec3 backAxis = canonicalTorsoAxes ? neckTransform.up : -neckTransform.forward;
    const Vec3 sideAxis = neckTransform.right;
    const float neckLean1 = backAxis.Dot(avoidDirection);
    const float neckLean2 = sideAxis.Dot(avoidDirection);
    outLean1 = -neckLean1 * leanAmount;
    outLean2 = -neckLean2 * leanAmount;
}

Vec3 ComputeLeadTargetPosition(
    const Vec3& targetPos,
    const Vec3& targetVel,
    const Vec3& sourcePos,
    const Vec3& sourceVel,
    const Vec3& sourceAngVel,
    float deltaTime)
{
    const Vec3 dR = targetPos - sourcePos;
    Vec3 relVel = dR.Cross(sourceAngVel);
    relVel -= sourceVel;
    relVel += targetVel;
    return targetPos + relVel * deltaTime;
}

void DistributeNeckAngles(
    float angle,
    float lowerMin,
    float lowerMax,
    float upperMin,
    float upperMax,
    float& outLower,
    float& outUpper)
{
    const float invMin = 1.0f / std::min(-kFloatEps, lowerMin + upperMin);
    const float invMax = 1.0f / std::max(kFloatEps, lowerMax + upperMax);
    const float weightLower = SelectNonNeg(angle, lowerMax * invMax, lowerMin * invMin);
    const float weightUpper = SelectNonNeg(angle, upperMax * invMax, upperMin * invMin);
    outLower = weightLower * angle;
    outUpper = weightUpper * angle;
}

float ComputeKineticEnergyPerKg(
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const Vec3& floorVel)
{
    float totalKe = 0.0f;
    float totalMass = 0.0f;
    for (int i = 0; i < kBodyPartCount; ++i)
    {
        const float m = std::max(0.05f, parts[i].mass);
        const Vec3 relV = parts[i].linearVelocity - floorVel;
        totalKe += 0.5f * m * relV.LengthSq();
        totalMass += m;
        const float avgInertia = (parts[i].angularInertia.x + parts[i].angularInertia.y + parts[i].angularInertia.z) * 0.3333f;
        totalKe += 0.5f * avgInertia * parts[i].angularVelocity.LengthSq();
    }
    return totalKe / std::max(kFloatEps, totalMass);
}

// =============================================================================
// High-Level Convenience Wrappers (preserved for standalone & Bullet callers)
// =============================================================================

TwoBoneIkOutput SolveTwoBoneLimbIK(
    const TwoBoneIkInput& input,
    const JointSpec& rootJointSpec,
    const JointSpec& hingeJointSpec)
{
    TwoBoneIkOutput out{};

    const float L1 = std::max(0.05f, input.upperSegmentLength);
    const float L2 = std::max(0.05f, input.lowerSegmentLength);
    const float maxReach = (L1 + L2) * Clamp(input.maxReachScale, 0.8f, 0.999f);
    const float minReach = std::fabs(L1 - L2) + 0.03f;

    Vec3 stabilizedTarget = input.targetWorldPos;
    if (input.dragReduction > 0.0f)
    {
        const float timeLagDR =
            (input.rootMuscleDamping / (input.rootMuscleStrength + 0.1f)) * input.dragReduction;
        Vec3 toEnd = input.targetWorldPos - input.rootJointWorldPos;
        const float dist1 = toEnd.Length();
        Vec3 vel1 = toEnd.Cross(input.rootParentAngVel) * timeLagDR;
        Vec3 shifted = toEnd + vel1;
        const float dist2 = shifted.Length();
        if (dist2 > kEpsilon)
        {
            vel1 += (shifted / dist2) * (dist1 - dist2);
        }
        Vec3 relLinVel = input.rootParentLinVel;
        if (input.useTargetVelocity)
            relLinVel -= input.targetWorldVel;
        vel1 -= relLinVel * timeLagDR;
        stabilizedTarget = input.targetWorldPos + vel1;

        const Vec3 dir = (input.targetWorldPos - input.rootJointWorldPos).Normalized({0.0f, 0.0f, -1.0f});
        const float fwd = (stabilizedTarget - input.rootJointWorldPos).Dot(dir);
        if (fwd < 0.1f)
            stabilizedTarget += dir * (0.1f - fwd);
    }

    float advBlend = 1.0f;
    if (input.advancedSwingMode && input.hasCurrentAngles)
    {
        const float maxError = input.maxEndSpeed * input.rootMuscleDamping / std::max(1.0f, input.rootMuscleStrength);
        Vec3 delta = stabilizedTarget - input.currentEndWorldPos;
        const float dLen = delta.Length();
        const float clampedLen = std::min(dLen, maxError) + 1.0e-4f;
        if (dLen > kEpsilon)
            delta *= (clampedLen / dLen);

        const float maxStraight = std::max(0.0f, 1.0f - 0.1f / std::max(0.01f, clampedLen));
        const float effStraight = (input.straightness > maxStraight)
            ? 0.5f * (maxStraight + input.straightness)
            : input.straightness;
        stabilizedTarget = input.currentEndWorldPos + delta * (1.0f - effStraight);
        advBlend = 1.0f / (1.0001f - effStraight);
    }

    const Vec3 localTargetRaw = input.rootParentWorldTransform.InverseTransformPoint(stabilizedTarget);
    const Vec3 localRoot = input.rootParentWorldTransform.InverseTransformPoint(input.rootJointWorldPos);
    Vec3 toTarget = localTargetRaw - localRoot;

    float dist = toTarget.Length();
    if (dist < minReach)
    {
        toTarget = toTarget.Normalized({0.0f, 0.0f, -1.0f}) * minReach;
        dist = minReach;
        out.targetClamped = true;
    }
    else if (dist > maxReach)
    {
        toTarget = toTarget.Normalized({0.0f, 0.0f, -1.0f}) * maxReach;
        dist = maxReach;
        out.targetClamped = true;
    }

    const float cosHinge = Clamp((L1 * L1 + L2 * L2 - dist * dist) / (2.0f * L1 * L2), -1.0f, 1.0f);
    float bendMag = std::max(input.minBendAngle, kPi - std::acos(cosHinge));
    float hingeAngle = input.hingeSign * bendMag;

    const float cosUpperOffset = Clamp((L1 * L1 + dist * dist - L2 * L2) / (2.0f * L1 * dist), -1.0f, 1.0f);
    const float upperOffsetAngle = std::acos(cosUpperOffset);

    const float downComponent = -toTarget.z;
    const float fwdComponent = toTarget.y;
    const float sideComponent = toTarget.x * input.sideSign;

    const float pitchToTarget = std::atan2(fwdComponent, std::max(0.02f, std::fabs(downComponent)));
    float desiredLean1 = pitchToTarget - input.hingeSign * upperOffsetAngle;
    const float verticalPlaneLen = std::sqrt(fwdComponent * fwdComponent + downComponent * downComponent);
    float desiredLean2 = std::atan2(sideComponent, std::max(0.05f, verticalPlaneLen));
    float desiredTwist = input.desiredTwist;

    if (input.hasPoleHint)
    {
        const Vec3 localPole = input.rootParentWorldTransform.InverseTransformVector(input.poleHintWorld).Normalized({0.0f, 1.0f, 0.0f});
        const float poleLat = localPole.x * input.sideSign;
        desiredTwist += Clamp(poleLat * 0.4f, -0.5f, 0.5f);
    }

    const float relL1 = (desiredLean1 - rootJointSpec.MidLean1()) / std::max(kEpsilon, rootJointSpec.ExtentLean1());
    const float relL2 = (desiredLean2 - rootJointSpec.MidLean2()) / std::max(kEpsilon, rootJointSpec.ExtentLean2());
    const float ellipseMagSq = relL1 * relL1 + relL2 * relL2;
    if (ellipseMagSq > 1.0f)
    {
        const float scale = 1.0f / std::sqrt(ellipseMagSq);
        const float totalSwing = std::sqrt(desiredLean1 * desiredLean1 + desiredLean2 * desiredLean2);
        hingeAngle += Clamp(input.hingeSign * totalSwing * (1.0f - scale), -0.45f, 0.45f);
    }

    if (input.advancedSwingMode && input.hasCurrentAngles && advBlend > 1.001f)
    {
        desiredLean1 = Lerp(input.currentRootAngles.lean1, desiredLean1, advBlend);
        desiredLean2 = Lerp(input.currentRootAngles.lean2, desiredLean2, advBlend);
        desiredTwist = Lerp(input.currentRootAngles.twist, desiredTwist, advBlend);
        hingeAngle = Lerp(input.currentHingeAngle, hingeAngle, advBlend);
    }

    out.rootAngles.lean1 = Clamp(desiredLean1, rootJointSpec.minLean1 - 0.15f, rootJointSpec.maxLean1 + 0.15f);
    out.rootAngles.lean2 = Clamp(desiredLean2, rootJointSpec.minLean2 - 0.15f, rootJointSpec.maxLean2 + 0.15f);
    out.rootAngles.twist = Clamp(desiredTwist, rootJointSpec.minTwist - 0.1f, rootJointSpec.maxTwist + 0.1f);
    out.hingeAngle = Clamp(hingeAngle, hingeJointSpec.minLean1, hingeJointSpec.maxLean1);
    return out;
}

SwingTwistAngles SolveClavicleAssist(
    const Mat34& upperSpineWorld,
    const Vec3& shoulderWorldPos,
    const Vec3& targetWorldPos,
    float sideSign,
    float blend)
{
    const Vec3 localDir = upperSpineWorld.InverseTransformVector((targetWorldPos - shoulderWorldPos).Normalized());
    SwingTwistAngles out{};
    out.lean1 = Clamp(localDir.y * 0.45f * blend, -0.35f, 0.45f);
    out.lean2 = Clamp(localDir.z * 0.55f * blend - localDir.x * sideSign * 0.15f * blend, -0.40f, 0.45f);
    out.twist = Clamp(-localDir.y * 0.2f * blend, -0.25f, 0.25f);
    return out;
}

SwingTwistAngles SolveAnkleAlignment(
    const Mat34& shinWorld,
    const Vec3& desiredGroundNormal,
    const Vec3& desiredForwardHint,
    float lean1Offset,
    float lean2Offset)
{
    const Vec3 nLocal = shinWorld.InverseTransformVector(desiredGroundNormal.Normalized());
    const Vec3 fLocal = shinWorld.InverseTransformVector(desiredForwardHint.Normalized());

    SwingTwistAngles out{};
    out.lean1 = Clamp(std::atan2(nLocal.y, std::max(0.15f, nLocal.z)) + lean1Offset, -0.65f, 0.70f);
    out.lean2 = Clamp(-std::atan2(nLocal.x, std::max(0.15f, nLocal.z)) + lean2Offset, -0.40f, 0.40f);
    out.twist = Clamp(-std::atan2(fLocal.x, std::max(0.25f, fLocal.y)) * 0.35f, -0.35f, 0.35f);
    return out;
}

SwingTwistAngles SolveWristSurfaceAlignment(
    const Mat34& forearmWorld,
    const Vec3& surfaceNormal,
    const Vec3& fingersDirHint)
{
    const Vec3 nLocal = forearmWorld.InverseTransformVector(surfaceNormal.Normalized());
    const Vec3 fLocal = forearmWorld.InverseTransformVector(fingersDirHint.Normalized());

    SwingTwistAngles out{};
    out.lean1 = Clamp(std::atan2(nLocal.y, std::max(0.1f, -nLocal.z)), -0.9f, 0.9f);
    out.lean2 = Clamp(-std::atan2(nLocal.x, std::max(0.1f, -nLocal.z)), -0.5f, 0.5f);
    out.twist = Clamp(std::atan2(fLocal.x, std::max(0.1f, fLocal.y)) * 0.5f, -1.0f, 1.0f);
    return out;
}

HeadLookSolution SolveHeadLook(
    const Mat34& upperSpineWorld,
    const Vec3& headWorldPos,
    const Vec3& lookTargetWorld,
    const Vec3& upAxis,
    float spineContribution)
{
    HeadLookSolution sol{};
    const Vec3 toTargetWorld = (lookTargetWorld - headWorldPos).Normalized(upperSpineWorld.forward);
    const Vec3 localDir = upperSpineWorld.InverseTransformVector(toTargetWorld);

    const float yaw = std::atan2(-localDir.x, std::max(0.05f, localDir.y));
    const float horiz = std::sqrt(localDir.x * localDir.x + localDir.y * localDir.y);
    const float pitch = std::atan2(localDir.z, std::max(0.05f, horiz));

    const float clampedYaw = Clamp(yaw, -1.25f, 1.25f);
    const float clampedPitch = Clamp(pitch, -0.75f, 0.75f);

    sol.yawErrorRad = yaw;
    sol.pitchErrorRad = pitch;

    const float sc = Clamp(spineContribution, 0.0f, 0.5f);
    const float neckShare = 1.0f - sc;

    sol.upperSpine.twist = clampedYaw * sc;
    sol.upperSpine.lean1 = -clampedPitch * sc * 0.6f;

    sol.lowerNeck.twist = clampedYaw * neckShare * 0.45f;
    sol.lowerNeck.lean1 = -clampedPitch * neckShare * 0.45f;

    sol.upperNeck.twist = clampedYaw * neckShare * 0.55f;
    sol.upperNeck.lean1 = -clampedPitch * neckShare * 0.55f;
    (void)upAxis;
    return sol;
}

} // namespace ppa
