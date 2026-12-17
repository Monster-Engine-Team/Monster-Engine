#pragma once

#include "ppa/MathTypes.h"
#include "ppa/PhysicsAdapter.h"
#include "ppa/RigDefinition.h"

#include <array>

namespace ppa
{

// Per-joint desired actuator state resolved by the LimbArbitrator before physics commit.
struct JointActuatorState
{
    bool active = true;

    // Target angles (in logical limb-symmetric coordinates; reverse flags are applied on commit)
    float desiredLean1 = 0.0f;
    float desiredLean2 = 0.0f;
    float desiredTwist = 0.0f;

    float desiredLean1Vel = 0.0f;
    float desiredLean2Vel = 0.0f;
    float desiredTwistVel = 0.0f;

    // Natural-frequency muscle parameters:
    //   muscleStrength = omega^2
    //   muscleDamping  = 2 * omega * dampingRatio
    float muscleStrength = 100.0f;
    float muscleDamping = 20.0f;
    float muscleStiffness = 1.0f;

    float leanForceCap = 300.0f;
    float twistForceCap = 300.0f;

    // Injury factor in [0, 1]: scales strength by (1 - injury)^2 and damping by (1 - injury)
    float injuryAmount = 0.0f;

    // Multiplicative effector stiffness scaling (used by dynamic weakness ramps; 1.0 = unscaled)
    float strengthScale = 1.0f;
    float dampingScale = 1.0f;
    float muscleStiffnessScale = 1.0f;

    // Gravity opposition multiplier in [0, 2] (0 = disabled, 1 = full tree gravity compensation)
    float opposeGravity = 0.0f;

    // True when this joint belongs to a grounded support chain (reverses subtree gravity traversal)
    bool partOfGroundedChain = false;

    void SetStiffness(float naturalFreq, float dampingRatio = 1.0f, float minDamping = 0.1f)
    {
        const float w = std::max(0.1f, naturalFreq);
        muscleStrength = w * w;
        muscleDamping = std::max(minDamping, 2.0f * w * std::max(0.05f, dampingRatio));
    }
};

// Computes implicit-Euler stabilized drive commands for all 20 joints with exact
// elliptical 3-DOF limit extension clamping and injury degradation.
class EffectorController
{
public:
    void Initialize(const RigDefinition& rig);
    void ResetToDefaults(const RigDefinition& rig);

    JointActuatorState& Actuator(JointId id) { return actuators_[static_cast<int>(id)]; }
    const JointActuatorState& Actuator(JointId id) const { return actuators_[static_cast<int>(id)]; }
    JointActuatorState& ActuatorByIndex(int index) { return actuators_[index]; }
    const JointActuatorState& ActuatorByIndex(int index) const { return actuators_[index]; }

    // Commits all 20 actuators to the physics adapter and reports how many hit target clamping.
    int CommitToPhysics(
        const RigDefinition& rig,
        IPhysicsAdapter& physics,
        float dt) const;

    // Pure math helpers exposed for unit testing and custom adapters
    static JointDriveCommand3Dof BuildCommand3Dof(
        const JointSpec& spec,
        const JointActuatorState& state,
        float dt,
        bool* outWasClamped = nullptr);

    static JointDriveCommand1Dof BuildCommand1Dof(
        const JointSpec& spec,
        const JointActuatorState& state,
        float dt,
        bool* outWasClamped = nullptr);

private:
    std::array<JointActuatorState, kJointCount> actuators_{};
};

// 1-DOF soft-limit braking spring-damper for hinges (knees & elbows).
// Prevents violent hyper-extension chatter against hard Bullet joint limit constraints.
class SoftLimit1Dof
{
public:
    void Configure(
        JointId jointId,
        const RigDefinition& rig,
        float stiffness = 20.0f,
        float dampingRatio = 1.0f,
        float limitMarginRad = 0.12f,
        bool velocityScaled = true);

    void SetEnabled(bool enabled) { enabled_ = enabled; }
    bool IsEnabled() const { return enabled_; }
    JointId GetJointId() const { return jointId_; }

    // Computes and applies soft braking torque when angle approaches hard min/max stops.
    // Returns magnitude of applied torque (N*m).
    float Tick(
        const RigDefinition& rig,
        const std::array<BodyPartState, kBodyPartCount>& parts,
        const JointState& jointState,
        float comAngularSpeed,
        IPhysicsAdapter& physics) const;

private:
    JointId jointId_ = JointId::LeftKnee;
    bool enabled_ = true;
    bool velocityScaled_ = true;
    float stiffness_ = 20.0f;
    float dampingRatio_ = 1.0f;
    float limitMarginRad_ = 0.12f;
    float reducedMass_ = 2.0f;
    float momentArm_ = 0.2f;
};

// Subtree gravity-compensation & Zero-Moment-Point (ZMP) posture controller.
// Propagates subtree mass/CoM/CoM-velocity bottom-up for free limbs and top-down for
// grounded support chains, splits torque across double-support legs, projects gravity
// onto the ZMP ray when off-balance, and applies asymmetric heel/toe ankle torque caps.
struct PostureConfig
{
    bool enabled = true;
    bool useZmpProjection = true;
    float velocityDampingTime = 0.10f; // Predictive damping lookahead (seconds)
    float torqueClampScale = 0.20f;    // Multiplies muscleStrength * opposeGravity
    bool leftFootGroundedOverride = false;
    bool rightFootGroundedOverride = false;
    bool overrideFootSupport = false;
    bool leftHandGrounded = false;
    bool rightHandGrounded = false;
    bool footUsesCanonicalAxes = true;
};

class ZmpPostureController
{
public:
    // Applies tree gravity compensation torques to all active joints via IPhysicsAdapter.
    // Returns the L2 sum of applied gravity-compensation torques for diagnostic telemetry.
    float Apply(
        const RigDefinition& rig,
        const std::array<BodyPartState, kBodyPartCount>& parts,
        const std::array<JointState, kJointCount>& joints,
        const Vec3& comPos,
        const Vec3& zmpPoint,
        const Vec3& gravity,
        const Vec3& floorVel,
        const PostureConfig& config,
        EffectorController& effectors,
        IPhysicsAdapter& physics) const;
};

} // namespace ppa
