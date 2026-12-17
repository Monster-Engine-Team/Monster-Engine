#pragma once

#include "ppa/MathTypes.h"
#include "ppa/PhysicsAdapter.h"
#include "ppa/RigDefinition.h"

#include <array>

namespace ppa
{

// Lightweight built-in articulated humanoid dynamics sandbox implementing IPhysicsAdapter.
// Used for zero-dependency unit tests, quantitative A/B comparison (Active Balance vs Passive
// Ragdoll), and diagnostic CSV generation without requiring external physics libraries.
class StandaloneTestSolver : public IPhysicsAdapter
{
public:
    explicit StandaloneTestSolver(const RigDefinition& rig = HumanoidRigPreset::CreateStandardAdult());

    void ResetStanding(const Vec3& pelvisWorldPos = {0.0f, 0.0f, 0.94f});
    void ResetAirborne(const Vec3& pelvisWorldPos, const Vec3& initialVel);

    void SetFloorHeight(float z) { floorZ_ = z; }
    void SetGravity(const Vec3& g) { gravity_ = g; }

    // Advance articulated dynamics by dt using the joint drives & torques submitted this tick.
    void StepPhysics(float dt);

    // IPhysicsAdapter implementation
    BodyPartState GetPartState(int partIndex) const override;
    JointState GetJointState(int jointIndex) const override;
    void ApplyJointDrive3Dof(int jointIndex, const JointDriveCommand3Dof& cmd) override;
    void ApplyJointDrive1Dof(int jointIndex, const JointDriveCommand1Dof& cmd) override;
    void ApplyJointTorque3Dof(int jointIndex, const Vec3& worldTorque) override;
    void ApplyJointTorque1Dof(int jointIndex, float scalarTorque) override;
    void ApplyPartTorque(int partIndex, const Vec3& worldTorque) override;
    void ApplyPartImpulse(int partIndex, const Vec3& worldImpulse, const Vec3& worldPos) override;
    RayProbeHit CastEnvironmentRay(const Vec3& rayStart, const Vec3& rayEnd) const override;
    Vec3 GetGravity() const override { return gravity_; }

    // Telemetry accessors
    float GetLastSoftLimitTorque(JointId id) const { return accumTorque1Dof_[static_cast<int>(id)]; }
    const JointDriveCommand3Dof& GetLastDrive3Dof(JointId id) const { return cmd3Dof_[static_cast<int>(id)]; }
    const JointDriveCommand1Dof& GetLastDrive1Dof(JointId id) const { return cmd1Dof_[static_cast<int>(id)]; }

private:
    void RebuildForwardKinematics(float dt);

    RigDefinition rig_;
    Vec3 gravity_{0.0f, 0.0f, -9.81f};
    float floorZ_ = 0.0f;

    // Root (Pelvis) free-body state
    Vec3 rootPos_{0.0f, 0.0f, 0.94f};
    Quat rootRot_ = Quat::Identity();
    Vec3 rootLinVel_{};
    Vec3 rootAngVel_{};

    // Joint coordinates (angles & angular velocities)
    std::array<SwingTwistAngles, kJointCount> qAngles_{};
    std::array<SwingTwistAngles, kJointCount> qVels_{};

    // Latest actuator commands & accumulated torques
    std::array<JointDriveCommand3Dof, kJointCount> cmd3Dof_{};
    std::array<JointDriveCommand1Dof, kJointCount> cmd1Dof_{};
    std::array<Vec3, kJointCount> accumTorque3Dof_{};
    std::array<float, kJointCount> accumTorque1Dof_{};
    std::array<Vec3, kBodyPartCount> accumPartTorque_{};

    // Cached FK world states
    std::array<BodyPartState, kBodyPartCount> parts_{};
    std::array<JointState, kJointCount> joints_{};
    std::array<Vec3, kBodyPartCount> prevPos_{};
};

} // namespace ppa
