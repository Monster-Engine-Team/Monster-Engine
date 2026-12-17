#pragma once

#include "ppa/MathTypes.h"
#include "ppa/RigDefinition.h"

namespace ppa
{

struct BodyPartState
{
    Mat34 worldTransform = Mat34::Identity();
    Vec3 linearVelocity{};
    Vec3 angularVelocity{};
    Vec3 angularInertia{0.02f, 0.02f, 0.02f};
    float mass = 1.0f;
    bool isColliding = false;
    bool isGroundContact = false;
    bool isExternalContact = false; // Contact with environment or another character (excluding self)
    Vec3 lastContactPoint{};
    Vec3 lastContactNormal{0.0f, 0.0f, 1.0f};

    bool HasExternalContact() const
    {
        return isExternalContact || isGroundContact;
    }

    bool HasAnyContact() const
    {
        return isColliding || isExternalContact || isGroundContact;
    }
};

struct JointState
{
    // Current relative angles in the joint's logical drive convention (after reverse flags & mid offset)
    float lean1 = 0.0f;
    float lean2 = 0.0f;
    float twist = 0.0f;

    // Current relative angular velocities (rad/s)
    float lean1Vel = 0.0f;
    float lean2Vel = 0.0f;
    float twistVel = 0.0f;

    // World-space anchor position and 1-DOF rotation axis
    Vec3 worldAnchor{};
    Vec3 worldHingeAxis{1.0f, 0.0f, 0.0f};

    // Exact world-space joint limit frames:
    //   jointFrameParent (matrix1): fixed to parent body part, centered at joint anchor
    //   jointFrameChild  (matrix2): fixed to child body part, centered at joint anchor
    // For 3-DOF joints, local Z is the twist/bone axis and X/Y are lean1/lean2 axes.
    // For 1-DOF hinges, local Z is the hinge rotation axis.
    // When hasJointFrames is false, ProceduralCharacter synthesizes frames from body part transforms.
    Mat34 jointFrameParent = Mat34::Identity();
    Mat34 jointFrameChild = Mat34::Identity();
    bool hasJointFrames = false;
};

struct JointDriveCommand3Dof
{
    bool driveEnabled = true;

    // Desired angles (radians, already limit-clamped and reverse-mapped)
    float targetLean1 = 0.0f;
    float targetLean2 = 0.0f;
    float targetTwist = 0.0f;

    // Desired angular velocities (rad/s)
    float targetLean1Vel = 0.0f;
    float targetLean2Vel = 0.0f;
    float targetTwistVel = 0.0f;

    // Natural-frequency PD parameters
    float muscleStrength = 100.0f; // omega^2
    float muscleDamping = 20.0f;   // 2 * omega * zeta

    // Implicit Euler stabilization parameters (critical for 60 Hz stability in Bullet btMultiBody)
    float internalStiffness = 0.5f;   // f2 / (f2 + 1) in (0, 0.9999]
    float effectiveLeanForceCap = 300.0f;
    float effectiveTwistForceCap = 300.0f;
    float rawLeanForceCap = 300.0f;
    float rawTwistForceCap = 300.0f;
};

struct JointDriveCommand1Dof
{
    bool driveEnabled = true;

    float targetAngle = 0.0f;
    float targetAngularVel = 0.0f;

    float muscleStrength = 100.0f;
    float muscleDamping = 20.0f;

    float internalStiffness = 0.5f;
    float effectiveForceCap = 1000.0f;
    float rawForceCap = 1000.0f;
};

struct RayProbeHit
{
    bool hit = false;
    Vec3 hitPosition{};
    Vec3 hitNormal{0.0f, 0.0f, 1.0f};
    Vec3 hitVelocity{};
    float distance = 0.0f;
};

// Engine-agnostic physics bridge.
// Implement this interface for your physics backend (or drop in BulletMultiBodyAdapter.hpp).
class IPhysicsAdapter
{
public:
    virtual ~IPhysicsAdapter() = default;

    // Read current body part transforms, velocities, masses, and contacts.
    virtual BodyPartState GetPartState(int partIndex) const = 0;

    // Read current joint angles, angular velocities, world anchor, and optional joint limit frames.
    virtual JointState GetJointState(int jointIndex) const = 0;

    // Write implicit motor targets & torque caps to a 3-DOF spherical joint.
    virtual void ApplyJointDrive3Dof(int jointIndex, const JointDriveCommand3Dof& cmd) = 0;

    // Write implicit motor target & torque cap to a 1-DOF hinge joint.
    virtual void ApplyJointDrive1Dof(int jointIndex, const JointDriveCommand1Dof& cmd) = 0;

    // Apply an internal action-reaction torque across a 3-DOF joint (world-space torque applied
    // positively to child and negatively to parent, used by ZMP gravity compensation).
    virtual void ApplyJointTorque3Dof(int jointIndex, const Vec3& worldTorque) = 0;

    // Apply an internal scalar torque around a 1-DOF joint hinge axis (used by soft limits and
    // gravity compensation).
    virtual void ApplyJointTorque1Dof(int jointIndex, float scalarTorque) = 0;

    // Apply an external world-space torque directly to a body part (used by foot-slip & upright assist).
    virtual void ApplyPartTorque(int partIndex, const Vec3& worldTorque) = 0;

    // Apply an external world-space impulse to a body part at an optional world position.
    virtual void ApplyPartImpulse(int partIndex, const Vec3& worldImpulse, const Vec3& worldPos) = 0;

    // Optional continuous world-space force applied to a body part's center of mass.
    virtual void ApplyPartForce(int /*partIndex*/, const Vec3& /*worldForce*/) {}

    // Cast an environment raycast ignoring the character's own body parts.
    virtual RayProbeHit CastEnvironmentRay(const Vec3& rayStart, const Vec3& rayEnd) const = 0;

    // World gravity vector (e.g., {0, 0, -9.81} for Z-up or {0, -9.81, 0} for Y-up).
    virtual Vec3 GetGravity() const = 0;

    // Optional moving-platform velocity underneath the character.
    virtual Vec3 GetFloorVelocity() const { return Vec3::Zero(); }

    // Optional callback to disable/re-enable leg-to-leg self-collision during active balancing
    // so rapid cross-steps and lateral recoveries do not snag the ankles/shins against each other.
    virtual void SetLegSelfCollisionEnabled(bool /*enabled*/) {}
};

} // namespace ppa
