#include "ppa/adapters/StandaloneTestSolver.h"

#include <algorithm>
#include <cmath>

namespace ppa
{

StandaloneTestSolver::StandaloneTestSolver(const RigDefinition& rig)
    : rig_(rig)
{
    ResetStanding({0.0f, 0.0f, rig_.standingPelvisHeight});
}

void StandaloneTestSolver::ResetStanding(const Vec3& pelvisWorldPos)
{
    rootPos_ = pelvisWorldPos;
    rootRot_ = Quat::Identity();
    rootLinVel_ = Vec3::Zero();
    rootAngVel_ = Vec3::Zero();

    for (int j = 0; j < kJointCount; ++j)
    {
        qAngles_[j] = {};
        qVels_[j] = {};
        cmd3Dof_[j] = {};
        cmd1Dof_[j] = {};
        accumTorque3Dof_[j] = Vec3::Zero();
        accumTorque1Dof_[j] = 0.0f;
    }
    accumPartTorque_.fill(Vec3::Zero());

    // Slight natural knee flexion at standing rest
    qAngles_[static_cast<int>(JointId::LeftKnee)].lean1 = -0.06f;
    qAngles_[static_cast<int>(JointId::RightKnee)].lean1 = -0.06f;

    RebuildForwardKinematics(1.0f / 60.0f);
    for (int i = 0; i < kBodyPartCount; ++i)
        prevPos_[i] = parts_[i].worldTransform.pos;
}

void StandaloneTestSolver::ResetAirborne(const Vec3& pelvisWorldPos, const Vec3& initialVel)
{
    ResetStanding(pelvisWorldPos);
    rootLinVel_ = initialVel;
    RebuildForwardKinematics(1.0f / 60.0f);
}

BodyPartState StandaloneTestSolver::GetPartState(int partIndex) const
{
    if (partIndex < 0 || partIndex >= kBodyPartCount)
        return {};
    return parts_[partIndex];
}

JointState StandaloneTestSolver::GetJointState(int jointIndex) const
{
    if (jointIndex < 0 || jointIndex >= kJointCount)
        return {};
    return joints_[jointIndex];
}

void StandaloneTestSolver::ApplyJointDrive3Dof(int jointIndex, const JointDriveCommand3Dof& cmd)
{
    if (jointIndex >= 0 && jointIndex < kJointCount)
        cmd3Dof_[jointIndex] = cmd;
}

void StandaloneTestSolver::ApplyJointDrive1Dof(int jointIndex, const JointDriveCommand1Dof& cmd)
{
    if (jointIndex >= 0 && jointIndex < kJointCount)
        cmd1Dof_[jointIndex] = cmd;
}

void StandaloneTestSolver::ApplyJointTorque3Dof(int jointIndex, const Vec3& worldTorque)
{
    if (jointIndex >= 0 && jointIndex < kJointCount)
        accumTorque3Dof_[jointIndex] += worldTorque;
}

void StandaloneTestSolver::ApplyJointTorque1Dof(int jointIndex, float scalarTorque)
{
    if (jointIndex >= 0 && jointIndex < kJointCount)
        accumTorque1Dof_[jointIndex] += scalarTorque;
}

void StandaloneTestSolver::ApplyPartTorque(int partIndex, const Vec3& worldTorque)
{
    if (partIndex >= 0 && partIndex < kBodyPartCount)
        accumPartTorque_[partIndex] += worldTorque;
}

void StandaloneTestSolver::ApplyPartImpulse(int partIndex, const Vec3& worldImpulse, const Vec3& worldPos)
{
    if (partIndex < 0 || partIndex >= kBodyPartCount)
        return;

    const float totalMass = std::max(1.0f, rig_.totalMass);
    rootLinVel_ += worldImpulse / totalMass;

    const Vec3 lever = worldPos - rootPos_;
    // Effective whole-body pitch/roll inertia (~24 kg*m^2 for a ~79 kg, 1.76 m humanoid)
    rootAngVel_ += lever.Cross(worldImpulse) / 24.0f;
}

RayProbeHit StandaloneTestSolver::CastEnvironmentRay(const Vec3& rayStart, const Vec3& rayEnd) const
{
    RayProbeHit hit{};
    const float dz = rayEnd.z - rayStart.z;
    if (std::fabs(dz) <= kEpsilon)
        return hit;

    const float t = (floorZ_ - rayStart.z) / dz;
    if (t >= 0.0f && t <= 1.0f)
    {
        hit.hit = true;
        hit.hitPosition = Vec3::Lerp(rayStart, rayEnd, t);
        hit.hitNormal = Vec3::UnitZ();
        hit.distance = (hit.hitPosition - rayStart).Length();
    }
    return hit;
}

void StandaloneTestSolver::StepPhysics(float dt)
{
    const float safeDt = Clamp(dt, 1.0e-4f, 0.05f);

    // 1. Integrate all 20 articulated joints using implicit-Euler damped PD + external torques
    for (int j = 0; j < kJointCount; ++j)
    {
        const JointSpec& spec = rig_.joints[j];
        SwingTwistAngles& q = qAngles_[j];
        SwingTwistAngles& v = qVels_[j];

        if (spec.dofType == JointDofType::ThreeDof)
        {
            const JointDriveCommand3Dof& c = cmd3Dof_[j];
            if (c.driveEnabled && c.muscleStrength > 0.1f)
            {
                const float effK = c.muscleStrength;
                const float effD = c.muscleDamping;
                const float denom = 1.0f + safeDt * effD + safeDt * safeDt * effK;

                auto stepAxis = [&](float& angle, float& vel, float target, float targetVel, float minA, float maxA) {
                    const float accel = effK * (target - angle) + effD * (targetVel - vel);
                    vel = (vel + accel * safeDt) / denom;
                    angle += vel * safeDt;
                    if (angle < minA) { angle = minA; vel = std::max(0.0f, vel); }
                    if (angle > maxA) { angle = maxA; vel = std::min(0.0f, vel); }
                };

                stepAxis(q.lean1, v.lean1, c.targetLean1, c.targetLean1Vel, spec.minLean1, spec.maxLean1);
                stepAxis(q.lean2, v.lean2, c.targetLean2, c.targetLean2Vel, spec.minLean2, spec.maxLean2);
                stepAxis(q.twist, v.twist, c.targetTwist, c.targetTwistVel, spec.minTwist, spec.maxTwist);
            }
            else
            {
                // Passive limp joint collapses gently under gravity + light friction
                const float damp = std::exp(-2.2f * safeDt);
                v.lean1 = v.lean1 * damp + 1.2f * safeDt;
                v.lean2 *= damp;
                v.twist *= damp;
                q.lean1 = Clamp(q.lean1 + v.lean1 * safeDt, spec.minLean1, spec.maxLean1);
                q.lean2 = Clamp(q.lean2 + v.lean2 * safeDt, spec.minLean2, spec.maxLean2);
                q.twist = Clamp(q.twist + v.twist * safeDt, spec.minTwist, spec.maxTwist);
            }
        }
        else
        {
            const JointDriveCommand1Dof& c = cmd1Dof_[j];
            const float softTorque = accumTorque1Dof_[j];
            const float invInertia = 1.0f / std::max(0.15f, rig_.parts[spec.childPartIndex].mass * 0.08f);

            if (c.driveEnabled && c.muscleStrength > 0.1f)
            {
                const float denom = 1.0f + safeDt * c.muscleDamping + safeDt * safeDt * c.muscleStrength;
                const float accel = c.muscleStrength * (c.targetAngle - q.lean1) +
                                    c.muscleDamping * (c.targetAngularVel - v.lean1) +
                                    softTorque * invInertia;
                v.lean1 = (v.lean1 + accel * safeDt) / denom;
            }
            else
            {
                const float damp = std::exp(-2.0f * safeDt);
                const float gravFold = (j == static_cast<int>(JointId::LeftKnee) || j == static_cast<int>(JointId::RightKnee)) ? -3.0f : 0.8f;
                v.lean1 = v.lean1 * damp + (gravFold + softTorque * invInertia) * safeDt;
            }
            q.lean1 += v.lean1 * safeDt;
            if (q.lean1 < spec.minLean1) { q.lean1 = spec.minLean1; v.lean1 = std::max(0.0f, v.lean1); }
            if (q.lean1 > spec.maxLean1) { q.lean1 = spec.maxLean1; v.lean1 = std::min(0.0f, v.lean1); }
        }
    }

    // 2. Integrate whole-body root dynamics with realistic leg support & inverted-pendulum coupling
    const float totalMass = std::max(1.0f, rig_.totalMass);
    Vec3 netForce = gravity_ * totalMass;
    Vec3 netTorque = accumPartTorque_[0];

    const bool legsActive = cmd3Dof_[static_cast<int>(JointId::LeftHip)].driveEnabled ||
                            cmd3Dof_[static_cast<int>(JointId::RightHip)].driveEnabled;
    const float avgLegStrength = 0.5f * (cmd3Dof_[static_cast<int>(JointId::LeftHip)].muscleStrength +
                                         cmd3Dof_[static_cast<int>(JointId::RightHip)].muscleStrength);

    const BodyPartState& lf = parts_[static_cast<int>(BodyPartId::LeftFoot)];
    const BodyPartState& rf = parts_[static_cast<int>(BodyPartId::RightFoot)];
    const float lowestFootZ = std::min(lf.worldTransform.pos.z, rf.worldTransform.pos.z);
    const bool anyFootOnFloor = (lowestFootZ <= floorZ_ + 0.16f);

    if (legsActive && anyFootOnFloor && avgLegStrength > 25.0f)
    {
        // Active legs generate vertical support matching actual stance-leg reach & horizontal
        // foot-friction braking proportional to active muscle strength and foot placement under CoM.
        const float legSupportFactor = Clamp(avgLegStrength / 144.0f, 0.2f, 1.2f);
        const float stanceReachZ = Clamp(rootPos_.z - lowestFootZ, 0.55f, rig_.standingPelvisHeight);
        const float targetPelvisZ = floorZ_ + 0.045f + stanceReachZ;
        const float zErr = targetPelvisZ - rootPos_.z;
        const float supportFz = totalMass * (-gravity_.z) * legSupportFactor +
                                (zErr * 1800.0f - rootLinVel_.z * 320.0f) * legSupportFactor;
        netForce.z += std::max(0.0f, supportFz);

        // Foot center relative to pelvis creates horizontal restoring force & pitch/roll moment
        const Vec3 footCenter = 0.5f * (lf.worldTransform.pos + rf.worldTransform.pos);
        const Vec3 horizOffset = LevelVector(footCenter - rootPos_, Vec3::UnitZ(), 0.0f);
        const float frictionAccel = rig_.footFriction * 4.2f * legSupportFactor;
        netForce.x += (horizOffset.x * 180.0f - rootLinVel_.x * totalMass * frictionAccel * 0.42f);
        netForce.y += (horizOffset.y * 180.0f - rootLinVel_.y * totalMass * frictionAccel * 0.42f);

        // Active ankle/hip uprighting torque from grounded legs
        const Vec3 pelvisUp = Mat34::FromQuatPos(rootRot_, rootPos_).up;
        const Vec3 uprightAxis = pelvisUp.Cross(Vec3::UnitZ());
        const float tiltMag = uprightAxis.Length();
        if (tiltMag > kEpsilon)
        {
            const float tiltAngle = std::asin(Clamp(tiltMag, -1.0f, 1.0f));
            // If tilted past ~68 deg, legs lose mechanical leverage and character falls
            const float leverage = Clamp(1.0f - (tiltAngle / 1.20f), 0.0f, 1.0f);
            netTorque += (uprightAxis / tiltMag) * (tiltAngle * 420.0f * legSupportFactor * leverage);
        }
        netTorque -= rootAngVel_ * (75.0f * legSupportFactor);
    }
    else
    {
        // Passive ragdoll or airborne: gravity topples torso cleanly if slightly tilted or moving
        if (anyFootOnFloor && rootPos_.z > floorZ_ + 0.18f)
        {
            const Vec3 horizVel = LevelVector(rootLinVel_, Vec3::UnitZ(), 0.0f);
            const Vec3 toppleAxis = Vec3::UnitZ().Cross(horizVel);
            netTorque += toppleAxis * 38.0f;
            const Vec3 pelvisUp = Mat34::FromQuatPos(rootRot_, rootPos_).up;
            const Vec3 tiltVec = pelvisUp.Cross(Vec3::UnitZ());
            // Gravity destabilizes inverted pendulum when muscles are limp
            netTorque -= tiltVec * 95.0f;
        }
    }

    // Integrate pelvis linear & angular state
    rootLinVel_ += (netForce / totalMass) * safeDt;
    rootPos_ += rootLinVel_ * safeDt;

    rootAngVel_ += (netTorque / 12.0f) * safeDt;
    rootAngVel_ *= std::exp(-0.5f * safeDt);
    const Quat dRot = Quat::FromRotationVector(rootAngVel_ * safeDt);
    rootRot_ = (dRot * rootRot_).Normalized();

    // Floor collision plane for pelvis & passive body collapse
    const float minPelvisZ = floorZ_ + 0.14f;
    if (rootPos_.z < minPelvisZ)
    {
        rootPos_.z = minPelvisZ;
        if (rootLinVel_.z < 0.0f)
            rootLinVel_.z = 0.0f;
        rootLinVel_.x *= std::exp(-6.0f * safeDt);
        rootLinVel_.y *= std::exp(-6.0f * safeDt);
        rootAngVel_ *= std::exp(-4.0f * safeDt);
    }

    // Clear per-tick external torque accumulators
    accumTorque3Dof_.fill(Vec3::Zero());
    accumTorque1Dof_.fill(0.0f);
    accumPartTorque_.fill(Vec3::Zero());

    // Rebuild 21-part FK world transforms and floor contacts
    RebuildForwardKinematics(safeDt);
}

void StandaloneTestSolver::RebuildForwardKinematics(float dt)
{
    const float invDt = 1.0f / std::max(1.0e-4f, dt);

    // Part 0: Pelvis
    parts_[0].worldTransform = Mat34::FromQuatPos(rootRot_, rootPos_);
    parts_[0].linearVelocity = rootLinVel_;
    parts_[0].angularVelocity = rootAngVel_;
    parts_[0].mass = rig_.parts[0].mass;
    parts_[0].isColliding = (rootPos_.z <= floorZ_ + 0.16f);
    parts_[0].isGroundContact = parts_[0].isColliding;
    parts_[0].isExternalContact = parts_[0].isColliding;

    // Forward kinematics through the 20 joints in topological order (parent always < child)
    for (int j = 0; j < kJointCount; ++j)
    {
        const JointSpec& spec = rig_.joints[j];
        const int pIdx = spec.parentPartIndex;
        const int cIdx = spec.childPartIndex;

        const Mat34& parentTm = parts_[pIdx].worldTransform;
        const Vec3 parentToAnchor = spec.restAnchorFromPelvis - rig_.parts[pIdx].restOffsetFromPelvis;
        const Vec3 anchorToChild = rig_.parts[cIdx].restOffsetFromPelvis - spec.restAnchorFromPelvis;

        const Vec3 worldAnchor = parentTm.TransformPoint(parentToAnchor);

        Quat qRel = Quat::Identity();
        if (spec.dofType == JointDofType::ThreeDof)
        {
            // Map joint coordinates cleanly into visual swing/twist orientation around rest pose
            const float l1 = spec.reverseLean1 ? -qAngles_[j].lean1 : qAngles_[j].lean1;
            const float l2 = spec.reverseLean2 ? -qAngles_[j].lean2 : qAngles_[j].lean2;
            const float tw = spec.reverseTwist ? -qAngles_[j].twist : qAngles_[j].twist;
            // Pitch about local X (lean1), roll about local Y (lean2), yaw about local Z (twist)
            qRel = Quat::FromEulerXYZ(-l1, l2, tw);
        }
        else
        {
            qRel = Quat::FromAxisAngle(spec.hingeAxisLocal, qAngles_[j].lean1);
        }

        const Quat childRot = (parentTm.ToQuat() * qRel).Normalized();
        Vec3 childPos = worldAnchor + childRot.Rotate(anchorToChild);

        bool grounded = false;
        const float minZ = floorZ_ + (rig_.parts[cIdx].isBoxFoot ? 0.045f : rig_.parts[cIdx].capsuleRadius);
        if (childPos.z <= minZ + 0.025f)
        {
            grounded = true;
            if (childPos.z < minZ)
                childPos.z = minZ;
        }

        BodyPartState& cp = parts_[cIdx];
        cp.worldTransform = Mat34::FromQuatPos(childRot, childPos);
        cp.linearVelocity = (childPos - prevPos_[cIdx]) * invDt;
        cp.angularVelocity = rootAngVel_;
        cp.mass = rig_.parts[cIdx].mass;
        cp.isColliding = grounded;
        cp.isGroundContact = grounded;
        cp.isExternalContact = grounded;
        if (grounded)
        {
            cp.lastContactPoint = {childPos.x, childPos.y, floorZ_};
            cp.lastContactNormal = Vec3::UnitZ();
        }
        prevPos_[cIdx] = childPos;

        // Populate JointState
        JointState& js = joints_[j];
        js.worldAnchor = worldAnchor;
        js.worldHingeAxis = parentTm.TransformVector(spec.hingeAxisLocal).Normalized();
        js.lean1 = spec.reverseLean1 ? -qAngles_[j].lean1 : qAngles_[j].lean1;
        js.lean2 = spec.reverseLean2 ? -qAngles_[j].lean2 : qAngles_[j].lean2;
        js.twist = spec.reverseTwist ? -qAngles_[j].twist : qAngles_[j].twist;
        js.lean1Vel = spec.reverseLean1 ? -qVels_[j].lean1 : qVels_[j].lean1;
        js.lean2Vel = spec.reverseLean2 ? -qVels_[j].lean2 : qVels_[j].lean2;
        js.twistVel = spec.reverseTwist ? -qVels_[j].twist : qVels_[j].twist;
    }
}

} // namespace ppa
