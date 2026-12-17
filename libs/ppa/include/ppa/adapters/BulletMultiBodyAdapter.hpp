#pragma once

// =============================================================================
// BulletMultiBodyAdapter.hpp — Header-only Bullet Physics 3 (btMultiBody) Adapter
// =============================================================================
// Bridges Procedural Physics Animation (ppa) directly to Bullet Physics Featherstone
// articulated bodies (btMultiBody + btMultiBodyDynamicsWorld).
//
// Features:
//   - Works with BOTH Y-up (standard Bullet) and Z-up worlds via exact orthogonal basis mapping.
//   - Translates implicit-Euler stabilized 3-DOF & 1-DOF joint drives to
//     btMultiBodySphericalJointMotor and btMultiBodyJointMotor without explicit-torque explosion.
//   - Applies ZMP gravity compensation & 1-DOF soft-limit braking torques cleanly via
//     btMultiBody::addJointTorqueMultiDof / addJointTorque.
//   - Reads real ground contacts directly from btDispatcher contact manifolds.
//   - Runs self-ignoring floor raycasts via btCollisionWorld::ClosestRayResultCallback.
//   - Includes BuildHumanoidMultiBody() factory to spawn a ready-to-simulate 21-part humanoid
//     with high-friction feet (1.15), spherical/hinge motors, and anatomical joint limits.
//
// Define PPA_BULLET_HEADERS_INCLUDED before including this header if you include custom
// Bullet header paths yourself.
// =============================================================================

#ifndef PPA_BULLET_HEADERS_INCLUDED
#include <btBulletDynamicsCommon.h>
#include <BulletDynamics/Featherstone/btMultiBody.h>
#include <BulletDynamics/Featherstone/btMultiBodyDynamicsWorld.h>
#include <BulletDynamics/Featherstone/btMultiBodyJointLimitConstraint.h>
#include <BulletDynamics/Featherstone/btMultiBodyJointMotor.h>
#include <BulletDynamics/Featherstone/btMultiBodyLinkCollider.h>
#include <BulletDynamics/Featherstone/btMultiBodySphericalJointLimit.h>
#include <BulletDynamics/Featherstone/btMultiBodySphericalJointMotor.h>
#endif

#include "ppa/MathTypes.h"
#include "ppa/PhysicsAdapter.h"
#include "ppa/RigDefinition.h"

#include <array>
#include <cmath>
#include <memory>
#include <vector>

namespace ppa
{

enum class BulletWorldUpAxis : int
{
    YUp = 0, // Standard Bullet / OpenGL convention: +X right, +Y up, -Z forward
    ZUp = 1  // Robotics / CAD convention: +X right, +Y forward, +Z up
};

struct BulletAdapterConfig
{
    BulletWorldUpAxis worldUp = BulletWorldUpAxis::YUp;
    float groundNormalMinDot = 0.35f;   // Minimum contact normal dot upAxis to count as ground
    float motorKpScale = 1.0f;          // Fine-tune position gain scaling into Bullet motor Kp
    float motorKdScale = 1.0f;          // Fine-tune velocity damping scaling into Bullet motor Kd
    float motorErp = 0.25f;             // Constraint ERP for spherical motors
    float maxImpulseScale = 1.0f;       // Global scale on maxAppliedImpulse = forceCap * dt
    float footFriction = 1.15f;         // Recommended >= 1.0 to avoid foot slip during stepping
    float bodyFriction = 0.65f;
    float linearDamping = 0.04f;
    float angularDamping = 0.04f;
    bool createJointLimits = true;
    bool disableAdjacentLinkCollisions = true;
};

class BulletMultiBodyAdapter : public IPhysicsAdapter
{
public:
    BulletMultiBodyAdapter(
        btMultiBodyDynamicsWorld* world,
        const RigDefinition& rig,
        const BulletAdapterConfig& config = {})
        : world_(world), rig_(rig), config_(config)
    {
        prevPartTransforms_.fill(Mat34::Identity());
        partStates_.fill(BodyPartState{});
        jointStates_.fill(JointState{});
        sphericalMotors_.fill(nullptr);
        hingeMotors_.fill(nullptr);
        sphericalLimits_.fill(nullptr);
        hingeLimits_.fill(nullptr);
    }

    ~BulletMultiBodyAdapter() override
    {
        DestroyOwnedResources();
    }

    BulletMultiBodyAdapter(const BulletMultiBodyAdapter&) = delete;
    BulletMultiBodyAdapter& operator=(const BulletMultiBodyAdapter&) = delete;

    // -------------------------------------------------------------------------
    // Option A: Build a complete 21-part / 20-joint humanoid btMultiBody directly
    // from RigDefinition and register all motors, limits, and colliders in world_.
    // -------------------------------------------------------------------------
    btMultiBody* BuildHumanoidMultiBody(const Vec3& spawnPelvisPosRigSpace)
    {
        DestroyOwnedResources();
        if (!world_)
            return nullptr;

        const BodyPartSpec& rootSpec = rig_.parts[0];
        const btScalar baseMass = static_cast<btScalar>(rootSpec.mass);
        btVector3 baseInertia(0, 0, 0);
        auto* rootShape = new btCapsuleShapeZ(
            static_cast<btScalar>(rootSpec.capsuleRadius),
            static_cast<btScalar>(rootSpec.capsuleLength));
        ownedShapes_.push_back(rootShape);
        rootShape->calculateLocalInertia(baseMass, baseInertia);

        // 20 child links (link i corresponds to part i+1 and joint i)
        multiBody_ = new btMultiBody(kJointCount, baseMass, baseInertia, false, false);
        ownsMultiBody_ = true;

        multiBody_->setBasePos(ToBulletVec(spawnPelvisPosRigSpace));
        multiBody_->setWorldToBaseRot(ToBulletQuat(Quat::Identity()).inverse());
        multiBody_->setCanSleep(false);
        multiBody_->setHasSelfCollision(false);
        multiBody_->setLinearDamping(static_cast<btScalar>(config_.linearDamping));
        multiBody_->setAngularDamping(static_cast<btScalar>(config_.angularDamping));
        multiBody_->useGlobalVelocities(true);

        // Configure all 20 child links (16 spherical + 4 revolute hinges)
        for (int j = 0; j < kJointCount; ++j)
        {
            const JointSpec& js = rig_.joints[j];
            const BodyPartSpec& ps = rig_.parts[js.childPartIndex];
            const BodyPartSpec& parentSpec = rig_.parts[js.parentPartIndex];

            const int linkIdx = j;                        // 0..19
            const int parentLink = js.parentPartIndex - 1;// -1 for Pelvis base

            btCollisionShape* shape = nullptr;
            if (ps.isBoxFoot)
            {
                shape = new btBoxShape(btVector3(
                    static_cast<btScalar>(rig_.footHalfWidth),
                    static_cast<btScalar>(rig_.footHalfLength),
                    static_cast<btScalar>(0.045f)));
            }
            else
            {
                shape = new btCapsuleShapeZ(
                    static_cast<btScalar>(ps.capsuleRadius),
                    static_cast<btScalar>(std::max(0.02f, ps.capsuleLength)));
            }
            ownedShapes_.push_back(shape);

            btVector3 linkInertia(0, 0, 0);
            shape->calculateLocalInertia(static_cast<btScalar>(ps.mass), linkInertia);

            const Vec3 parentToPivot = js.restAnchorFromPelvis - parentSpec.restOffsetFromPelvis;
            const Vec3 pivotToChild = ps.restOffsetFromPelvis - js.restAnchorFromPelvis;

            const btVector3 btParentToPivot = ToBulletVec(parentToPivot);
            const btVector3 btPivotToChild = ToBulletVec(pivotToChild);
            const btQuaternion rotParentToThis(0, 0, 0, 1);

            if (js.dofType == JointDofType::ThreeDof)
            {
                multiBody_->setupSpherical(
                    linkIdx,
                    static_cast<btScalar>(ps.mass),
                    linkInertia,
                    parentLink,
                    rotParentToThis,
                    btParentToPivot,
                    btPivotToChild,
                    config_.disableAdjacentLinkCollisions);
            }
            else
            {
                multiBody_->setupRevolute(
                    linkIdx,
                    static_cast<btScalar>(ps.mass),
                    linkInertia,
                    parentLink,
                    rotParentToThis,
                    ToBulletVec(js.hingeAxisLocal),
                    btParentToPivot,
                    btPivotToChild,
                    config_.disableAdjacentLinkCollisions);
            }
        }

        multiBody_->finalizeMultiDof();
        world_->addMultiBody(multiBody_);

        // Attach colliders for base (Pelvis) + 20 links
        auto* baseCollider = new btMultiBodyLinkCollider(multiBody_, -1);
        baseCollider->setCollisionShape(rootShape);
        btTransform baseTr;
        baseTr.setIdentity();
        baseTr.setOrigin(ToBulletVec(spawnPelvisPosRigSpace));
        baseCollider->setWorldTransform(baseTr);
        baseCollider->setFriction(static_cast<btScalar>(config_.bodyFriction));
        multiBody_->setBaseCollider(baseCollider);
        world_->addCollisionObject(baseCollider);
        ownedColliders_.push_back(baseCollider);

        for (int j = 0; j < kJointCount; ++j)
        {
            const JointSpec& js = rig_.joints[j];
            const BodyPartSpec& ps = rig_.parts[js.childPartIndex];

            auto* collider = new btMultiBodyLinkCollider(multiBody_, j);
            collider->setCollisionShape(ownedShapes_[static_cast<size_t>(j + 1)]);
            btTransform tr;
            tr.setIdentity();
            tr.setOrigin(ToBulletVec(spawnPelvisPosRigSpace + ps.restOffsetFromPelvis));
            collider->setWorldTransform(tr);
            collider->setFriction(static_cast<btScalar>(ps.isBoxFoot ? config_.footFriction : config_.bodyFriction));
            multiBody_->getLink(j).m_collider = collider;
            world_->addCollisionObject(collider);
            ownedColliders_.push_back(collider);
        }

        // Create motors & limits for all 20 joints
        CreateMotorsAndLimits();
        hasPrevSample_ = false;
        return multiBody_;
    }

    // -------------------------------------------------------------------------
    // Option B: Attach to an existing user-constructed 21-part btMultiBody
    // (must have 20 links ordered identically to JointId 0..19).
    // -------------------------------------------------------------------------
    bool AttachToExistingMultiBody(btMultiBody* existingBody, bool createMotorsAndLimits = true)
    {
        DestroyOwnedResources();
        if (!existingBody || !world_ || existingBody->getNumLinks() < kJointCount)
            return false;

        multiBody_ = existingBody;
        ownsMultiBody_ = false;
        if (createMotorsAndLimits)
        {
            CreateMotorsAndLimits();
        }
        hasPrevSample_ = false;
        return true;
    }

    // -------------------------------------------------------------------------
    // Call ONCE before ProceduralCharacter::Step(adapter, dt) every substep.
    // Reads live transforms, computes velocities, and harvests floor contacts
    // from btDispatcher manifolds.
    // -------------------------------------------------------------------------
    void SyncFromWorld(float dt)
    {
        lastDt_ = Clamp(dt, 1.0e-4f, 0.05f);
        if (!multiBody_ || !world_)
            return;

        // Clear contact flags before scanning manifolds
        for (BodyPartState& p : partStates_)
        {
            p.isColliding = false;
            p.isGroundContact = false;
            p.isExternalContact = false;
        }

        // 1. Read Base (Pelvis)
        {
            BodyPartState& root = partStates_[0];
            root.worldTransform = FromBulletTransform(multiBody_->getBaseWorldTransform());
            root.linearVelocity = FromBulletVec(multiBody_->getBaseVel());
            root.angularVelocity = FromBulletVec(multiBody_->getBaseOmega());
            root.mass = static_cast<float>(multiBody_->getBaseMass());
        }

        // 2. Read all 20 child links
        const float invDt = 1.0f / lastDt_;
        for (int j = 0; j < kJointCount; ++j)
        {
            const int partIdx = j + 1;
            const btMultiBodyLink& link = multiBody_->getLink(j);
            BodyPartState& ps = partStates_[partIdx];
            ps.worldTransform = FromBulletTransform(link.m_cachedWorldTransform);
            ps.mass = static_cast<float>(link.m_mass);

            if (hasPrevSample_)
            {
                const Mat34& prev = prevPartTransforms_[partIdx];
                ps.linearVelocity = (ps.worldTransform.pos - prev.pos) * invDt;
                const Quat dq = ps.worldTransform.ToQuat() * prev.ToQuat().Conjugate();
                ps.angularVelocity = dq.ToRotationVector() * invDt;
            }
            else
            {
                ps.linearVelocity = partStates_[0].linearVelocity;
                ps.angularVelocity = Vec3::Zero();
            }
        }

        // Cache transforms for next substep velocity computation
        for (int i = 0; i < kBodyPartCount; ++i)
            prevPartTransforms_[i] = partStates_[i].worldTransform;
        hasPrevSample_ = true;

        // 3. Read all 20 joint states (angles, angular velocities, world anchor)
        for (int j = 0; j < kJointCount; ++j)
        {
            const JointSpec& spec = rig_.joints[j];
            JointState& js = jointStates_[j];
            const BodyPartState& parent = partStates_[spec.parentPartIndex];
            const BodyPartState& child = partStates_[spec.childPartIndex];

            const Vec3 localAnchor = spec.restAnchorFromPelvis - rig_.parts[spec.parentPartIndex].restOffsetFromPelvis;
            js.worldAnchor = parent.worldTransform.TransformPoint(localAnchor);

            if (spec.dofType == JointDofType::ThreeDof)
            {
                const btScalar* qPos = multiBody_->getJointPosMultiDof(j);
                const btScalar* qVel = multiBody_->getJointVelMultiDof(j);
                if (qPos)
                {
                    const btQuaternion btQ(qPos[0], qPos[1], qPos[2], qPos[3]);
                    const SwingTwistAngles st = DecomposeSwingTwist(FromBulletQuat(btQ));
                    js.lean1 = spec.reverseLean1 ? -st.lean1 : st.lean1;
                    js.lean2 = spec.reverseLean2 ? -st.lean2 : st.lean2;
                    js.twist = spec.reverseTwist ? -st.twist : st.twist;
                }
                if (qVel)
                {
                    const Vec3 wLocal = FromBulletVec(btVector3(qVel[0], qVel[1], qVel[2]));
                    js.twistVel = spec.reverseTwist ? -wLocal.x : wLocal.x;
                    js.lean2Vel = spec.reverseLean2 ? -wLocal.y : wLocal.y;
                    js.lean1Vel = spec.reverseLean1 ? -wLocal.z : wLocal.z;
                }

                // Populate exact world-space limit-center joint frames for matrix-frame Limb IK
                Vec3 boneLocal = (rig_.parts[spec.childPartIndex].restOffsetFromPelvis - spec.restAnchorFromPelvis)
                    .Normalized({0.0f, 0.0f, -1.0f});
                if (j == static_cast<int>(JointId::LeftHip) || j == static_cast<int>(JointId::RightHip))
                    boneLocal = {0.0f, 0.0f, -1.0f};
                else if ((j >= static_cast<int>(JointId::Spine0) && j <= static_cast<int>(JointId::Spine3)) ||
                         j == static_cast<int>(JointId::LowerNeck) || j == static_cast<int>(JointId::UpperNeck))
                    boneLocal = {0.0f, 0.0f, 1.0f};

                Vec3 fwdHint = (std::fabs(boneLocal.y) < 0.95f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
                const Vec3 rZero = (fwdHint - boneLocal * fwdHint.Dot(boneLocal)).Normalized({0.0f, 1.0f, 0.0f});
                const Vec3 fZero = boneLocal.Cross(rZero).Normalized({1.0f, 0.0f, 0.0f});
                const Mat34 zeroBasis = Mat34::FromBasisPos(rZero, fZero, boneLocal, Vec3::Zero());
                const Quat qMid = DriveTwistSwingToQuat({spec.MidTwist(), spec.MidLean1(), spec.MidLean2()});
                const Mat34 parentBasis = zeroBasis.Multiply(Mat34::FromQuatPos(qMid, Vec3::Zero()));

                js.jointFrameParent = Mat34::FromBasisPos(
                    parent.worldTransform.TransformVector(parentBasis.right),
                    parent.worldTransform.TransformVector(parentBasis.forward),
                    parent.worldTransform.TransformVector(parentBasis.up),
                    js.worldAnchor);
                js.jointFrameChild = Mat34::FromBasisPos(
                    child.worldTransform.TransformVector(zeroBasis.right),
                    child.worldTransform.TransformVector(zeroBasis.forward),
                    child.worldTransform.TransformVector(zeroBasis.up),
                    js.worldAnchor);
                js.hasJointFrames = true;
            }
            else
            {
                const btScalar* qPos = multiBody_->getJointPosMultiDof(j);
                const btScalar* qVel = multiBody_->getJointVelMultiDof(j);
                js.lean1 = qPos ? static_cast<float>(qPos[0]) : 0.0f;
                js.lean1Vel = qVel ? static_cast<float>(qVel[0]) : 0.0f;
                js.worldHingeAxis = parent.worldTransform.TransformVector(spec.hingeAxisLocal).Normalized();

                const Vec3 hLocal = spec.hingeAxisLocal.Normalized({1.0f, 0.0f, 0.0f});
                const Vec3 refLocal = (std::fabs(hLocal.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
                const Vec3 rLocal = (refLocal - hLocal * refLocal.Dot(hLocal)).Normalized({0.0f, 1.0f, 0.0f});
                const Vec3 fLocal = hLocal.Cross(rLocal).Normalized({0.0f, 0.0f, 1.0f});
                js.jointFrameParent = Mat34::FromBasisPos(
                    parent.worldTransform.TransformVector(rLocal),
                    parent.worldTransform.TransformVector(fLocal),
                    parent.worldTransform.TransformVector(hLocal),
                    js.worldAnchor);
                js.jointFrameChild = Mat34::FromBasisPos(
                    child.worldTransform.TransformVector(rLocal),
                    child.worldTransform.TransformVector(fLocal),
                    child.worldTransform.TransformVector(hLocal),
                    js.worldAnchor);
                js.hasJointFrames = true;
            }
        }

        // 4. Scan btDispatcher contact manifolds for real foot/hand/body ground contacts
        btDispatcher* dispatcher = world_->getDispatcher();
        if (dispatcher)
        {
            const int numManifolds = dispatcher->getNumManifolds();
            for (int m = 0; m < numManifolds; ++m)
            {
                btPersistentManifold* manifold = dispatcher->getManifoldByIndexInternal(m);
                if (!manifold || manifold->getNumContacts() <= 0)
                    continue;

                const btCollisionObject* objA = manifold->getBody0();
                const btCollisionObject* objB = manifold->getBody1();
                const int partA = IdentifyPartFromCollider(objA);
                const int partB = IdentifyPartFromCollider(objB);

                // Ignore self-collisions between two parts of the same humanoid
                if (partA >= 0 && partB >= 0)
                    continue;
                if (partA < 0 && partB < 0)
                    continue;

                const int partIdx = (partA >= 0) ? partA : partB;
                const bool partIsA = (partA >= 0);

                for (int c = 0; c < manifold->getNumContacts(); ++c)
                {
                    const btManifoldPoint& pt = manifold->getContactPoint(c);
                    if (pt.getDistance() > static_cast<btScalar>(0.02f))
                        continue;

                    // Bullet normal points from B toward A
                    btVector3 btNormalOnPart = partIsA ? pt.m_normalWorldOnB : -pt.m_normalWorldOnB;
                    const Vec3 normalRig = FromBulletVec(btNormalOnPart).Normalized();
                    const Vec3 posRig = FromBulletVec(partIsA ? pt.getPositionWorldOnA() : pt.getPositionWorldOnB());

                    BodyPartState& ps = partStates_[partIdx];
                    ps.isColliding = true;
                    ps.isExternalContact = true;
                    ps.lastContactPoint = posRig;
                    ps.lastContactNormal = normalRig;
                    if (normalRig.z >= config_.groundNormalMinDot)
                    {
                        ps.isGroundContact = true;
                    }
                }
            }
        }
    }

    // =========================================================================
    // IPhysicsAdapter implementation
    // =========================================================================

    BodyPartState GetPartState(int partIndex) const override
    {
        if (partIndex < 0 || partIndex >= kBodyPartCount)
            return {};
        return partStates_[partIndex];
    }

    JointState GetJointState(int jointIndex) const override
    {
        if (jointIndex < 0 || jointIndex >= kJointCount)
            return {};
        return jointStates_[jointIndex];
    }

    void ApplyJointDrive3Dof(int jointIndex, const JointDriveCommand3Dof& cmd) override
    {
        if (jointIndex < 0 || jointIndex >= kJointCount)
            return;
        btMultiBodySphericalJointMotor* motor = sphericalMotors_[jointIndex];
        if (!motor)
            return;

        if (!cmd.driveEnabled)
        {
            motor->setMaxAppliedImpulse(static_cast<btScalar>(0.0f));
            return;
        }

        // Convert target (lean1, lean2, twist) -> quaternion in Bullet frame
        const Quat qTargetRig = ComposeSwingTwist({cmd.targetLean1, cmd.targetLean2, cmd.targetTwist});
        const btQuaternion qTargetBt = ToBulletQuat(qTargetRig);

        // Map implicit-Euler stabilization factor directly into Bullet spherical motor Kp/Kd:
        // Bullet's spherical motor computes target velocity proportional to kp * angleError / dt,
        // so feeding internalStiffness (bounded strictly < 1.0) prevents 60 Hz overshoot!
        const float kp = Clamp(cmd.internalStiffness * config_.motorKpScale, 0.02f, 0.95f);
        const float kd = Clamp(0.85f * config_.motorKdScale, 0.05f, 1.0f);

        const btVector3 targetVelBt = ToBulletVec({cmd.targetTwistVel, cmd.targetLean2Vel, cmd.targetLean1Vel});
        const float capTorque = std::max(cmd.rawLeanForceCap, cmd.rawTwistForceCap);
        const float maxImpulse = capTorque * lastDt_ * config_.maxImpulseScale;

        motor->setErp(static_cast<btScalar>(config_.motorErp));
        motor->setPositionTarget(qTargetBt, static_cast<btScalar>(kp));
        motor->setVelocityTarget(targetVelBt, static_cast<btScalar>(kd));
        motor->setMaxAppliedImpulse(static_cast<btScalar>(maxImpulse));
    }

    void ApplyJointDrive1Dof(int jointIndex, const JointDriveCommand1Dof& cmd) override
    {
        if (jointIndex < 0 || jointIndex >= kJointCount)
            return;
        btMultiBodyJointMotor* motor = hingeMotors_[jointIndex];
        if (!motor)
            return;

        if (!cmd.driveEnabled)
        {
            motor->setMaxAppliedImpulse(static_cast<btScalar>(0.0f));
            return;
        }

        const float kp = Clamp(cmd.internalStiffness * config_.motorKpScale, 0.02f, 0.95f);
        const float kd = Clamp(0.85f * config_.motorKdScale, 0.05f, 1.0f);
        const float maxImpulse = cmd.rawForceCap * lastDt_ * config_.maxImpulseScale;

        motor->setPositionTarget(static_cast<btScalar>(cmd.targetAngle), static_cast<btScalar>(kp));
        motor->setVelocityTarget(static_cast<btScalar>(cmd.targetAngularVel), static_cast<btScalar>(kd));
        motor->setMaxAppliedImpulse(static_cast<btScalar>(maxImpulse));
    }

    void ApplyJointTorque3Dof(int jointIndex, const Vec3& worldTorque) override
    {
        if (!multiBody_ || jointIndex < 0 || jointIndex >= kJointCount)
            return;

        // Express world-space action-reaction torque in child link local frame for addJointTorqueMultiDof
        const JointSpec& spec = rig_.joints[jointIndex];
        const Vec3 localTorque = partStates_[spec.childPartIndex].worldTransform.InverseTransformVector(worldTorque);
        const btVector3 btT = ToBulletVec(localTorque);
        const btScalar torqueArr[3] = {btT.x(), btT.y(), btT.z()};
        multiBody_->addJointTorqueMultiDof(jointIndex, torqueArr);
    }

    void ApplyJointTorque1Dof(int jointIndex, float scalarTorque) override
    {
        if (!multiBody_ || jointIndex < 0 || jointIndex >= kJointCount)
            return;
        multiBody_->addJointTorque(jointIndex, static_cast<btScalar>(scalarTorque));
    }

    void ApplyPartTorque(int partIndex, const Vec3& worldTorque) override
    {
        if (!multiBody_ || partIndex < 0 || partIndex >= kBodyPartCount)
            return;
        const btVector3 btT = ToBulletVec(worldTorque);
        if (partIndex == 0)
            multiBody_->addBaseTorque(btT);
        else
            multiBody_->addLinkTorque(partIndex - 1, btT);
    }

    void ApplyPartImpulse(int partIndex, const Vec3& worldImpulse, const Vec3& worldPos) override
    {
        if (!multiBody_ || partIndex < 0 || partIndex >= kBodyPartCount)
            return;
        // Convert impulse to force over lastDt_ for compatibility with Bullet's Featherstone API
        const float invDt = 1.0f / std::max(1.0e-4f, lastDt_);
        const Vec3 force = worldImpulse * invDt;
        const Vec3 lever = worldPos - partStates_[partIndex].worldTransform.pos;
        const Vec3 torque = lever.Cross(force);

        const btVector3 btF = ToBulletVec(force);
        const btVector3 btT = ToBulletVec(torque);
        if (partIndex == 0)
        {
            multiBody_->addBaseForce(btF);
            multiBody_->addBaseTorque(btT);
        }
        else
        {
            multiBody_->addLinkForce(partIndex - 1, btF);
            multiBody_->addLinkTorque(partIndex - 1, btT);
        }
    }

    RayProbeHit CastEnvironmentRay(const Vec3& rayStart, const Vec3& rayEnd) const override
    {
        RayProbeHit out{};
        if (!world_)
            return out;

        const btVector3 btFrom = ToBulletVec(rayStart);
        const btVector3 btTo = ToBulletVec(rayEnd);

        struct SelfIgnoringRayCallback : public btCollisionWorld::ClosestRayResultCallback
        {
            const btMultiBody* ignoreBody = nullptr;
            SelfIgnoringRayCallback(const btVector3& from, const btVector3& to, const btMultiBody* body)
                : btCollisionWorld::ClosestRayResultCallback(from, to), ignoreBody(body) {}

            bool needsCollision(btBroadphaseProxy* proxy0) const override
            {
                if (!btCollisionWorld::ClosestRayResultCallback::needsCollision(proxy0))
                    return false;
                const auto* colObj = static_cast<const btCollisionObject*>(proxy0->m_clientObject);
                if (colObj && ignoreBody)
                {
                    const auto* linkCol = btMultiBodyLinkCollider::upcast(colObj);
                    if (linkCol && linkCol->m_multiBody == ignoreBody)
                        return false;
                }
                return true;
            }
        };

        SelfIgnoringRayCallback cb(btFrom, btTo, multiBody_);
        world_->rayTest(btFrom, btTo, cb);
        if (cb.hasHit())
        {
            out.hit = true;
            out.hitPosition = FromBulletVec(cb.m_hitPointWorld);
            out.hitNormal = FromBulletVec(cb.m_hitNormalWorld).Normalized();
            out.distance = (out.hitPosition - rayStart).Length();
        }
        return out;
    }

    Vec3 GetGravity() const override
    {
        if (!world_)
            return {0.0f, 0.0f, -9.81f};
        return FromBulletVec(world_->getGravity());
    }

    // Coordinate conversion helpers (public for user convenience)
    btVector3 ToBulletVec(const Vec3& v) const
    {
        if (config_.worldUp == BulletWorldUpAxis::YUp)
        {
            // Rig Z-up (X right, Y forward, Z up) -> Bullet Y-up (X right, Y up, -Z forward)
            return btVector3(
                static_cast<btScalar>(v.x),
                static_cast<btScalar>(v.z),
                static_cast<btScalar>(-v.y));
        }
        return btVector3(
            static_cast<btScalar>(v.x),
            static_cast<btScalar>(v.y),
            static_cast<btScalar>(v.z));
    }

    Vec3 FromBulletVec(const btVector3& v) const
    {
        if (config_.worldUp == BulletWorldUpAxis::YUp)
        {
            return {
                static_cast<float>(v.x()),
                static_cast<float>(-v.z()),
                static_cast<float>(v.y())
            };
        }
        return {
            static_cast<float>(v.x()),
            static_cast<float>(v.y()),
            static_cast<float>(v.z())
        };
    }

    btQuaternion ToBulletQuat(const Quat& q) const
    {
        if (config_.worldUp == BulletWorldUpAxis::YUp)
        {
            // Rotate axis by ZUp->YUp (+90 deg around X)
            const Quat basisRot = Quat::FromAxisAngle(Vec3::UnitX(), -kHalfPi);
            const Quat mapped = (basisRot * q * basisRot.Conjugate()).Normalized();
            return btQuaternion(
                static_cast<btScalar>(mapped.x),
                static_cast<btScalar>(mapped.y),
                static_cast<btScalar>(mapped.z),
                static_cast<btScalar>(mapped.w));
        }
        return btQuaternion(
            static_cast<btScalar>(q.x),
            static_cast<btScalar>(q.y),
            static_cast<btScalar>(q.z),
            static_cast<btScalar>(q.w));
    }

    Quat FromBulletQuat(const btQuaternion& q) const
    {
        const Quat raw{
            static_cast<float>(q.x()),
            static_cast<float>(q.y()),
            static_cast<float>(q.z()),
            static_cast<float>(q.w())
        };
        if (config_.worldUp == BulletWorldUpAxis::YUp)
        {
            const Quat basisRot = Quat::FromAxisAngle(Vec3::UnitX(), kHalfPi);
            return (basisRot * raw * basisRot.Conjugate()).Normalized();
        }
        return raw.Normalized();
    }

    Mat34 FromBulletTransform(const btTransform& tr) const
    {
        return Mat34::FromQuatPos(FromBulletQuat(tr.getRotation()), FromBulletVec(tr.getOrigin()));
    }

    btMultiBody* GetMultiBody() const { return multiBody_; }

private:
    void CreateMotorsAndLimits()
    {
        if (!multiBody_ || !world_)
            return;

        for (int j = 0; j < kJointCount; ++j)
        {
            const JointSpec& spec = rig_.joints[j];
            if (spec.dofType == JointDofType::ThreeDof)
            {
                auto* motor = new btMultiBodySphericalJointMotor(
                    multiBody_, j, static_cast<btScalar>(spec.defaultLeanForceCap * (1.0f / 60.0f)));
                motor->setErp(static_cast<btScalar>(config_.motorErp));
                world_->addMultiBodyConstraint(motor);
                sphericalMotors_[j] = motor;

                if (config_.createJointLimits)
                {
                    auto* limit = new btMultiBodySphericalJointLimit(
                        multiBody_, j,
                        static_cast<btScalar>(spec.ExtentLean1()),
                        static_cast<btScalar>(spec.ExtentLean2()),
                        static_cast<btScalar>(spec.ExtentTwist()),
                        static_cast<btScalar>(spec.defaultLeanForceCap * 2.0f));
                    world_->addMultiBodyConstraint(limit);
                    sphericalLimits_[j] = limit;
                }
            }
            else
            {
                auto* motor = new btMultiBodyJointMotor(
                    multiBody_, j,
                    static_cast<btScalar>(0.0f),
                    static_cast<btScalar>(spec.defaultLeanForceCap * (1.0f / 60.0f)));
                world_->addMultiBodyConstraint(motor);
                hingeMotors_[j] = motor;

                if (config_.createJointLimits)
                {
                    auto* limit = new btMultiBodyJointLimitConstraint(
                        multiBody_, j,
                        static_cast<btScalar>(spec.minLean1),
                        static_cast<btScalar>(spec.maxLean1));
                    world_->addMultiBodyConstraint(limit);
                    hingeLimits_[j] = limit;
                }
            }
        }
    }

    void DestroyOwnedResources()
    {
        if (world_)
        {
            for (int j = 0; j < kJointCount; ++j)
            {
                if (sphericalMotors_[j])
                {
                    world_->removeMultiBodyConstraint(sphericalMotors_[j]);
                    delete sphericalMotors_[j];
                    sphericalMotors_[j] = nullptr;
                }
                if (hingeMotors_[j])
                {
                    world_->removeMultiBodyConstraint(hingeMotors_[j]);
                    delete hingeMotors_[j];
                    hingeMotors_[j] = nullptr;
                }
                if (sphericalLimits_[j])
                {
                    world_->removeMultiBodyConstraint(sphericalLimits_[j]);
                    delete sphericalLimits_[j];
                    sphericalLimits_[j] = nullptr;
                }
                if (hingeLimits_[j])
                {
                    world_->removeMultiBodyConstraint(hingeLimits_[j]);
                    delete hingeLimits_[j];
                    hingeLimits_[j] = nullptr;
                }
            }
            for (btMultiBodyLinkCollider* col : ownedColliders_)
            {
                world_->removeCollisionObject(col);
                delete col;
            }
            ownedColliders_.clear();

            if (ownsMultiBody_ && multiBody_)
            {
                world_->removeMultiBody(multiBody_);
                delete multiBody_;
            }
        }
        for (btCollisionShape* shape : ownedShapes_)
            delete shape;
        ownedShapes_.clear();
        multiBody_ = nullptr;
        ownsMultiBody_ = false;
    }

    int IdentifyPartFromCollider(const btCollisionObject* obj) const
    {
        if (!obj || !multiBody_)
            return -1;
        const auto* linkCol = btMultiBodyLinkCollider::upcast(obj);
        if (!linkCol || linkCol->m_multiBody != multiBody_)
            return -1;
        const int partIdx = linkCol->m_link + 1; // base (-1) -> 0, link 0..19 -> 1..20
        return (partIdx >= 0 && partIdx < kBodyPartCount) ? partIdx : -1;
    }

    btMultiBodyDynamicsWorld* world_ = nullptr;
    RigDefinition rig_;
    BulletAdapterConfig config_;
    btMultiBody* multiBody_ = nullptr;
    bool ownsMultiBody_ = false;
    float lastDt_ = 1.0f / 60.0f;
    bool hasPrevSample_ = false;

    std::array<BodyPartState, kBodyPartCount> partStates_{};
    std::array<Mat34, kBodyPartCount> prevPartTransforms_{};
    std::array<JointState, kJointCount> jointStates_{};

    std::array<btMultiBodySphericalJointMotor*, kJointCount> sphericalMotors_{};
    std::array<btMultiBodyJointMotor*, kJointCount> hingeMotors_{};
    std::array<btMultiBodySphericalJointLimit*, kJointCount> sphericalLimits_{};
    std::array<btMultiBodyJointLimitConstraint*, kJointCount> hingeLimits_{};

    std::vector<btCollisionShape*> ownedShapes_;
    std::vector<btMultiBodyLinkCollider*> ownedColliders_;
};

} // namespace ppa
