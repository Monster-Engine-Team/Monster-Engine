#include "ppa/EffectorDrive.h"

#include <algorithm>
#include <cmath>

namespace ppa
{

// =============================================================================
// EffectorController
// =============================================================================

void EffectorController::Initialize(const RigDefinition& rig)
{
    ResetToDefaults(rig);
}

void EffectorController::ResetToDefaults(const RigDefinition& rig)
{
    for (int i = 0; i < kJointCount; ++i)
    {
        const JointSpec& spec = rig.joints[i];
        JointActuatorState& a = actuators_[i];
        a = JointActuatorState{};
        a.active = true;
        a.muscleStrength = spec.defaultMuscleStrength;
        a.muscleDamping = spec.defaultMuscleDamping;
        a.muscleStiffness = spec.defaultMuscleStiffness;
        a.leanForceCap = spec.defaultLeanForceCap;
        a.twistForceCap = spec.defaultTwistForceCap;
        a.injuryAmount = 0.0f;
        a.strengthScale = 1.0f;
        a.dampingScale = 1.0f;
        a.muscleStiffnessScale = 1.0f;
        a.opposeGravity = 0.0f;
        a.partOfGroundedChain = false;
    }
}

JointDriveCommand3Dof EffectorController::BuildCommand3Dof(
    const JointSpec& spec,
    const JointActuatorState& state,
    float dt,
    bool* outWasClamped)
{
    JointDriveCommand3Dof cmd{};
    cmd.driveEnabled = state.active;
    if (outWasClamped)
        *outWasClamped = false;

    if (!state.active)
    {
        cmd.muscleStrength = 0.0f;
        cmd.muscleDamping = std::max(spec.minMuscleDamping, state.muscleDamping * 0.05f);
        cmd.internalStiffness = 0.05f;
        cmd.effectiveLeanForceCap = 0.0f;
        cmd.effectiveTwistForceCap = 0.0f;
        return cmd;
    }

    const float safeDt = Clamp(dt, 1.0e-4f, 0.05f);

    // Apply motor sign reversals (maps symmetric logical limb coordinates to rig coordinates)
    float l1 = spec.reverseLean1 ? -state.desiredLean1 : state.desiredLean1;
    float l2 = spec.reverseLean2 ? -state.desiredLean2 : state.desiredLean2;
    float tw = spec.reverseTwist ? -state.desiredTwist : state.desiredTwist;

    const float l1Vel = spec.reverseLean1 ? -state.desiredLean1Vel : state.desiredLean1Vel;
    const float l2Vel = spec.reverseLean2 ? -state.desiredLean2Vel : state.desiredLean2Vel;
    const float twVel = spec.reverseTwist ? -state.desiredTwistVel : state.desiredTwistVel;

    // Injury & weakness scaling: strength * (1 - injury)^2 * strengthScale, damping * (1 - injury) * dampingScale
    const float health = Clamp(1.0f - state.injuryAmount, 0.0f, 1.0f);
    const float effStrength = std::max(0.1f, state.muscleStrength * health * health * std::max(0.01f, state.strengthScale));
    const float effDamping = std::max(spec.minMuscleDamping, state.muscleDamping * health * std::max(0.01f, state.dampingScale));
    const float effMuscleStiff = std::max(0.05f, state.muscleStiffness * std::max(0.01f, state.muscleStiffnessScale));

    // Elliptical 3-DOF limit extension clamp:
    //   extendAmount = 1.0 + 20.0 / (strength + eps)
    // Allows compliant low-strength muscles to reach slightly past limits to generate
    // full holding torque at boundary, while stiff muscles clamp tightly to anatomical bounds.
    const float extendAmount = 1.0f + 20.0f / (effStrength + 1.0e-10f);
    const float midL1 = spec.MidLean1();
    const float midL2 = spec.MidLean2();
    const float midTw = spec.MidTwist();

    const float extL1 = std::max(kEpsilon, spec.ExtentLean1() * spec.softLimitLean1Scale);
    const float extL2 = std::max(kEpsilon, spec.ExtentLean2() * spec.softLimitLean2Scale);
    const float extTw = std::max(kEpsilon, spec.ExtentTwist() * spec.softLimitTwistScale);

    const float relL1 = (l1 - midL1) / extL1;
    const float relL2 = (l2 - midL2) / extL2;
    const float magSqr = relL1 * relL1 + relL2 * relL2;
    bool swingClamped = false;
    if (magSqr > extendAmount)
    {
        const float scale = extendAmount / SafeSqrt(magSqr);
        l1 = midL1 + relL1 * scale * extL1;
        l2 = midL2 + relL2 * scale * extL2;
        swingClamped = true;
    }

    const float twBound = extTw * extendAmount;
    const float clampedTw = Clamp(tw, midTw - twBound, midTw + twBound);
    const bool twistClamped = (std::fabs(clampedTw - tw) > 1.0e-5f);
    tw = clampedTw;

    if (outWasClamped)
        *outWasClamped = (swingClamped || twistClamped);

    // Implicit Euler internal stabilization factor:
    //   f2 = (strength + 8 * damping) * 0.5 * muscleStiffness * dt
    //   internalStiffness = clamp(f2 / (f2 + 1), 0.1 * dt * 60, 0.9999)
    //   effectiveForceCap = forceCap / (1 - internalStiffness)
    const float f2 = (effStrength + 8.0f * effDamping) * 0.5f * effMuscleStiff * safeDt;
    const float minInternal = Clamp(0.1f * safeDt * 60.0f, 0.01f, 0.95f);
    const float internalStiffness = Clamp(f2 / (f2 + 1.0f), minInternal, 0.9999f);
    const float invOneMinus = 1.0f / std::max(1.0e-4f, 1.0f - internalStiffness);

    cmd.targetLean1 = l1;
    cmd.targetLean2 = l2;
    cmd.targetTwist = tw;
    cmd.targetLean1Vel = l1Vel;
    cmd.targetLean2Vel = l2Vel;
    cmd.targetTwistVel = twVel;
    cmd.muscleStrength = effStrength;
    cmd.muscleDamping = effDamping;
    cmd.internalStiffness = internalStiffness;
    cmd.rawLeanForceCap = state.leanForceCap;
    cmd.rawTwistForceCap = state.twistForceCap;
    cmd.effectiveLeanForceCap = state.leanForceCap * invOneMinus;
    cmd.effectiveTwistForceCap = state.twistForceCap * invOneMinus;

    return cmd;
}

JointDriveCommand1Dof EffectorController::BuildCommand1Dof(
    const JointSpec& spec,
    const JointActuatorState& state,
    float dt,
    bool* outWasClamped)
{
    JointDriveCommand1Dof cmd{};
    cmd.driveEnabled = state.active;
    if (outWasClamped)
        *outWasClamped = false;

    if (!state.active)
    {
        cmd.muscleStrength = 0.0f;
        cmd.muscleDamping = std::max(spec.minMuscleDamping, state.muscleDamping * 0.05f);
        cmd.internalStiffness = 0.05f;
        cmd.effectiveForceCap = 0.0f;
        return cmd;
    }

    const float safeDt = Clamp(dt, 1.0e-4f, 0.05f);
    const float health = Clamp(1.0f - state.injuryAmount, 0.0f, 1.0f);
    const float effStrength = std::max(0.1f, state.muscleStrength * health * health * std::max(0.01f, state.strengthScale));
    const float effDamping = std::max(spec.minMuscleDamping, state.muscleDamping * health * std::max(0.01f, state.dampingScale));
    const float effMuscleStiff = std::max(0.05f, state.muscleStiffness * std::max(0.01f, state.muscleStiffnessScale));

    // 1-DOF target clamping with 1.6x extension margin
    const float mid = spec.MidLean1();
    const float halfRange = spec.ExtentLean1() * 1.6f;
    const float targetAngle = Clamp(state.desiredLean1, mid - halfRange, mid + halfRange);
    if (outWasClamped)
        *outWasClamped = (std::fabs(targetAngle - state.desiredLean1) > 1.0e-5f);

    const float f2 = (effStrength + 8.0f * effDamping) * 0.5f * effMuscleStiff * safeDt;
    const float minInternal = Clamp(0.1f * safeDt * 60.0f, 0.01f, 0.95f);
    const float internalStiffness = Clamp(f2 / (f2 + 1.0f), minInternal, 0.9999f);
    const float invOneMinus = 1.0f / std::max(1.0e-4f, 1.0f - internalStiffness);

    cmd.targetAngle = targetAngle;
    cmd.targetAngularVel = state.desiredLean1Vel;
    cmd.muscleStrength = effStrength;
    cmd.muscleDamping = effDamping;
    cmd.internalStiffness = internalStiffness;
    cmd.rawForceCap = state.leanForceCap;
    cmd.effectiveForceCap = state.leanForceCap * invOneMinus;

    return cmd;
}

int EffectorController::CommitToPhysics(
    const RigDefinition& rig,
    IPhysicsAdapter& physics,
    float dt) const
{
    int clampedCount = 0;
    for (int i = 0; i < kJointCount; ++i)
    {
        const JointSpec& spec = rig.joints[i];
        bool clamped = false;
        if (spec.dofType == JointDofType::ThreeDof)
        {
            const JointDriveCommand3Dof cmd = BuildCommand3Dof(spec, actuators_[i], dt, &clamped);
            physics.ApplyJointDrive3Dof(i, cmd);
        }
        else
        {
            const JointDriveCommand1Dof cmd = BuildCommand1Dof(spec, actuators_[i], dt, &clamped);
            physics.ApplyJointDrive1Dof(i, cmd);
        }
        if (clamped)
            ++clampedCount;
    }
    return clampedCount;
}

// =============================================================================
// SoftLimit1Dof
// =============================================================================

void SoftLimit1Dof::Configure(
    JointId jointId,
    const RigDefinition& rig,
    float stiffness,
    float dampingRatio,
    float limitMarginRad,
    bool velocityScaled)
{
    jointId_ = jointId;
    stiffness_ = std::max(1.0f, stiffness);
    dampingRatio_ = std::max(0.1f, dampingRatio);
    limitMarginRad_ = std::max(0.01f, limitMarginRad);
    velocityScaled_ = velocityScaled;
    enabled_ = true;

    const JointSpec& j = rig.GetJoint(jointId);
    const BodyPartSpec& pParent = rig.parts[j.parentPartIndex];
    const BodyPartSpec& pChild = rig.parts[j.childPartIndex];

    // Precomputed reduced mass: m_comb = (mParent * mChild) / (mParent + mChild)
    const float denom = std::max(kEpsilon, pParent.mass + pChild.mass);
    reducedMass_ = (pParent.mass * pChild.mass) / denom;

    // Average moment arm from joint anchor to parent and child CoMs
    const float rParent = (pParent.restOffsetFromPelvis - j.restAnchorFromPelvis).Length();
    const float rChild = (pChild.restOffsetFromPelvis - j.restAnchorFromPelvis).Length();
    momentArm_ = std::max(0.05f, 0.5f * (rParent + rChild));
}

float SoftLimit1Dof::Tick(
    const RigDefinition& rig,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const JointState& jointState,
    float comAngularSpeed,
    IPhysicsAdapter& physics) const
{
    if (!enabled_)
        return 0.0f;

    const JointSpec& spec = rig.GetJoint(jointId_);
    if (spec.dofType != JointDofType::OneDof)
        return 0.0f;

    const float angle = jointState.lean1;
    const float angleVel = jointState.lean1Vel;

    const float softMin = spec.minLean1 + limitMarginRad_;
    const float softMax = spec.maxLean1 - limitMarginRad_;

    float penetration = 0.0f;
    if (angle < softMin)
        penetration = angle - softMin; // negative -> push positive
    else if (angle > softMax)
        penetration = angle - softMax; // positive -> push negative
    else
        return 0.0f;

    // Velocity-scaled braking stiffness prevents over-stiff locks during slow motion
    float effStiff = stiffness_;
    if (velocityScaled_)
    {
        const float velScale = Clamp(comAngularSpeed / 4.0f, 0.0f, 1.0f);
        effStiff = std::max(stiffness_ * velScale, 3.0f);
    }

    // Dynamic moment arm refinement from live part positions
    const Vec3 pParentPos = parts[spec.parentPartIndex].worldTransform.pos;
    const Vec3 pChildPos = parts[spec.childPartIndex].worldTransform.pos;
    const float liveArm = 0.5f * ((pParentPos - jointState.worldAnchor).Length() +
                                  (pChildPos - jointState.worldAnchor).Length());
    const float arm = (liveArm > 0.02f) ? liveArm : momentArm_;

    // Second-order spring-damper acceleration & braking torque:
    //   accel  = -(stiff^2 * penetration + 2 * stiff * damp * angleVel)
    //   torque = reducedMass * accel * momentArm
    const float accel = -(effStiff * effStiff * penetration + 2.0f * effStiff * dampingRatio_ * angleVel);
    float torque = reducedMass_ * accel * arm;

    // Only oppose further penetration into the stop; clamp to joint force cap
    if (penetration > 0.0f && torque > 0.0f)
        torque = 0.0f;
    if (penetration < 0.0f && torque < 0.0f)
        torque = 0.0f;

    torque = Clamp(torque, -spec.defaultLeanForceCap, spec.defaultLeanForceCap);
    if (std::fabs(torque) > kEpsilon)
    {
        physics.ApplyJointTorque1Dof(static_cast<int>(jointId_), torque);
    }
    return std::fabs(torque);
}

// =============================================================================
// ZmpPostureController (1-to-1 Subtree Gravity Compensation & ZMP Projection)
// =============================================================================

float ZmpPostureController::Apply(
    const RigDefinition& rig,
    const std::array<BodyPartState, kBodyPartCount>& parts,
    const std::array<JointState, kJointCount>& joints,
    const Vec3& comPos,
    const Vec3& zmpPoint,
    const Vec3& gravityIn,
    const Vec3& floorVel,
    const PostureConfig& config,
    EffectorController& effectors,
    IPhysicsAdapter& physics) const
{
    if (!config.enabled)
        return 0.0f;

    const bool leftFootConn = config.overrideFootSupport
        ? config.leftFootGroundedOverride
        : parts[static_cast<int>(BodyPartId::LeftFoot)].HasAnyContact();
    const bool rightFootConn = config.overrideFootSupport
        ? config.rightFootGroundedOverride
        : parts[static_cast<int>(BodyPartId::RightFoot)].HasAnyContact();
    const bool leftHandConn = config.leftHandGrounded;
    const bool rightHandConn = config.rightHandGrounded;

    // Mark grounded support chains (joints whose traversal reverses to carry body weight to floor)
    auto setGrounded = [&](JointId id, bool g) {
        effectors.Actuator(id).partOfGroundedChain = g;
    };
    setGrounded(JointId::LeftHip, leftFootConn);
    setGrounded(JointId::LeftKnee, leftFootConn);
    setGrounded(JointId::LeftAnkle, leftFootConn);

    setGrounded(JointId::RightHip, rightFootConn);
    setGrounded(JointId::RightKnee, rightFootConn);
    setGrounded(JointId::RightAnkle, rightFootConn);

    const bool spineConn = leftHandConn || rightHandConn;
    setGrounded(JointId::Spine0, spineConn);
    setGrounded(JointId::Spine1, spineConn);
    setGrounded(JointId::Spine2, spineConn);
    setGrounded(JointId::Spine3, spineConn);

    setGrounded(JointId::LeftClavicle, leftHandConn);
    setGrounded(JointId::LeftShoulder, leftHandConn);
    setGrounded(JointId::LeftElbow, leftHandConn);
    setGrounded(JointId::LeftWrist, leftHandConn);

    setGrounded(JointId::RightClavicle, rightHandConn);
    setGrounded(JointId::RightShoulder, rightHandConn);
    setGrounded(JointId::RightElbow, rightHandConn);
    setGrounded(JointId::RightWrist, rightHandConn);

    setGrounded(JointId::LowerNeck, false);
    setGrounded(JointId::UpperNeck, false);

    // Optional ZMP projection of effective gravity vector:
    // When CoM is outside support, project gravity onto (ZMP - CoM) ray so legs
    // never fight unrealistically against an unsupported tip-over.
    Vec3 effGravity = gravityIn;
    if (config.useZmpProjection && (leftFootConn || rightFootConn || leftHandConn || rightHandConn))
    {
        const Vec3 toZmp = zmpPoint - comPos;
        if (toZmp.LengthSq() > 1.0e-4f)
        {
            const Vec3 dir = toZmp.Normalized();
            effGravity = dir * gravityIn.Dot(dir);
        }
    }

    // Step 1: Initialize per-part mass-weighted CoM & velocity accumulators
    std::array<float, kBodyPartCount> subMass{};
    std::array<Vec3, kBodyPartCount> subCom{};
    std::array<Vec3, kBodyPartCount> subComVel{};

    for (int i = 0; i < kBodyPartCount; ++i)
    {
        const float m = std::max(0.05f, parts[i].mass);
        subMass[i] = m;
        subCom[i] = parts[i].worldTransform.pos * m;
        subComVel[i] = (parts[i].linearVelocity - floorVel) * m;
    }

    // Step 2: Accumulate bottom-up for non-grounded (free) limbs
    for (int j = kJointCount - 1; j >= 0; --j)
    {
        if (effectors.ActuatorByIndex(j).partOfGroundedChain)
            continue;
        const JointSpec& spec = rig.joints[j];
        subMass[spec.parentPartIndex] += subMass[spec.childPartIndex];
        subCom[spec.parentPartIndex] += subCom[spec.childPartIndex];
        subComVel[spec.parentPartIndex] += subComVel[spec.childPartIndex];
    }

    // Step 3: Accumulate top-down (reversed) for grounded support chains
    for (int j = 0; j < kJointCount; ++j)
    {
        if (!effectors.ActuatorByIndex(j).partOfGroundedChain)
            continue;
        const JointSpec& spec = rig.joints[j];
        subMass[spec.childPartIndex] += subMass[spec.parentPartIndex];
        subCom[spec.childPartIndex] += subCom[spec.parentPartIndex];
        subComVel[spec.childPartIndex] += subComVel[spec.parentPartIndex];
    }

    int groundedLimbCount = 0;
    if (leftFootConn) ++groundedLimbCount;
    if (rightFootConn) ++groundedLimbCount;
    if (leftHandConn) ++groundedLimbCount;
    if (rightHandConn) ++groundedLimbCount;

    const float dampT = config.velocityDampingTime;
    float totalTorqueMag = 0.0f;

    auto velocityAtWorldPoint = [&](int partIdx, const Vec3& worldPt) -> Vec3 {
        const BodyPartState& p = parts[partIdx];
        return (p.linearVelocity - floorVel) + p.angularVelocity.Cross(worldPt - p.worldTransform.pos);
    };

    // Step 4: Compute & apply gravity-opposing torque per joint
    for (int j = 0; j < kJointCount; ++j)
    {
        const JointActuatorState& act = effectors.ActuatorByIndex(j);
        if (!act.active || act.opposeGravity <= kEpsilon)
            continue;

        const JointSpec& spec = rig.joints[j];
        const bool isGroundedChain = act.partOfGroundedChain;
        const bool isLegJoint = (j >= static_cast<int>(JointId::LeftHip) &&
                                 j <= static_cast<int>(JointId::RightAnkle));
        const bool doubleSupport = leftFootConn && rightFootConn && isLegJoint && isGroundedChain;

        Vec3 toCom{};
        Vec3 weight{};

        if (doubleSupport)
        {
            // Pair left/right equivalent leg joint (offset +/-3)
            const int pairedIdx = (j <= static_cast<int>(JointId::LeftAnkle)) ? (j + 3) : (j - 3);
            const int parent1 = spec.parentPartIndex;
            const int parent2 = rig.joints[pairedIdx].parentPartIndex;

            // The pair carries everything above both joints once: both chains share the pelvis
            // subtree (the hips have it as their common parent), so count it a single time.
            const int pelvisIdx = static_cast<int>(BodyPartId::Pelvis);
            float pairMass = subMass[parent1];
            Vec3 pairComSum = subCom[parent1] + subComVel[parent1] * dampT;
            if (parent2 != parent1)
            {
                pairMass += subMass[parent2] - subMass[pelvisIdx];
                pairComSum += subCom[parent2] + subComVel[parent2] * dampT;
                pairComSum -= subCom[pelvisIdx] + subComVel[pelvisIdx] * dampT;
            }
            const float avgMass = std::max(0.1f, pairMass);
            const Vec3 avgCom = pairComSum / avgMass;

            Vec3 pos1 = joints[j].worldAnchor + velocityAtWorldPoint(parent1, joints[j].worldAnchor) * dampT;
            Vec3 pos2 = joints[pairedIdx].worldAnchor + velocityAtWorldPoint(parent2, joints[pairedIdx].worldAnchor) * dampT;

            const Vec3 between = pos2 - pos1;
            const float betweenLen = between.Length();
            Vec3 effPos = 0.5f * (pos1 + pos2);
            weight = effGravity * avgMass;

            if (betweenLen > 1.0e-4f)
            {
                const Vec3 betweenDir = between / betweenLen;
                const float t = (avgCom - pos1).Dot(betweenDir) / betweenLen;
                effPos = Vec3::Lerp(pos1, pos2, t);
                // Remove force component along inter-leg line so left & right legs never fight laterally
                weight -= betweenDir * weight.Dot(betweenDir);
            }
            // Each of the two legs takes half of the pair's torque (groundedLimbCount division below).
            toCom = effPos - avgCom;
        }
        else
        {
            const int subIdx = isGroundedChain ? spec.parentPartIndex : spec.childPartIndex;
            const float m = std::max(0.05f, subMass[subIdx]);
            const Vec3 predAnchor = joints[j].worldAnchor + velocityAtWorldPoint(subIdx, joints[j].worldAnchor) * dampT;
            const Vec3 predSubCom = (subCom[subIdx] + subComVel[subIdx] * dampT) / m;
            toCom = predAnchor - predSubCom;
            weight = effGravity * m;
        }

        Vec3 torque = toCom.Cross(weight);

        if (isGroundedChain && groundedLimbCount > 0)
        {
            torque /= static_cast<float>(groundedLimbCount);
        }
        if (isGroundedChain)
        {
            torque = -torque;
        }

        const float maxTorque = act.muscleStrength * config.torqueClampScale * act.opposeGravity;

        if (spec.dofType == JointDofType::ThreeDof)
        {
            torque = torque.ClampedLength(maxTorque);

            // Asymmetric ankle heel/toe clamp:
            // Limits backward ankle torque to 25% (short heel lever) and roll to 50%,
            // preventing unnatural heel-lift when pushed backward.
            if (j == static_cast<int>(JointId::LeftAnkle) || j == static_cast<int>(JointId::RightAnkle))
            {
                const Mat34& footTm = parts[spec.childPartIndex].worldTransform;
                const Vec3 footSide = footTm.right;
                const float pitchDot = footSide.Dot(torque);
                if (pitchDot > maxTorque * 0.25f)
                {
                    torque -= footSide * (pitchDot - maxTorque * 0.25f);
                }
                const Vec3 footFwd = config.footUsesCanonicalAxes ? footTm.up : footTm.forward;
                float rollDot = footFwd.Dot(torque);
                const float rollLimit = maxTorque * 0.5f;
                if (rollDot > rollLimit)
                    rollDot -= rollLimit;
                else if (rollDot < -rollLimit)
                    rollDot += rollLimit;
                else
                    rollDot = 0.0f;
                torque -= footFwd * rollDot;
            }

            physics.ApplyJointTorque3Dof(j, torque);
            totalTorqueMag += torque.Length();
        }
        else
        {
            const Vec3 axis = joints[j].worldHingeAxis.Normalized();
            const float scalarTorque = Clamp(torque.Dot(axis), -maxTorque, maxTorque);
            physics.ApplyJointTorque1Dof(j, scalarTorque);
            totalTorqueMag += std::fabs(scalarTorque);
        }
    }

    return totalTorqueMag;
}

} // namespace ppa
