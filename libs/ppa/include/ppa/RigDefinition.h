#pragma once

#include "ppa/MathTypes.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace ppa
{

constexpr int kBodyPartCount = 21;
constexpr int kJointCount = 20;
constexpr int kLimbCount = 5;

enum class BodyPartId : int
{
    Pelvis = 0,
    LeftThigh = 1,
    LeftShin = 2,
    LeftFoot = 3,
    RightThigh = 4,
    RightShin = 5,
    RightFoot = 6,
    Spine0 = 7,
    Spine1 = 8,
    Spine2 = 9,
    Spine3 = 10,
    LeftClavicle = 11,
    LeftUpperArm = 12,
    LeftForearm = 13,
    LeftHand = 14,
    RightClavicle = 15,
    RightUpperArm = 16,
    RightForearm = 17,
    RightHand = 18,
    Neck = 19,
    Head = 20
};

enum class JointId : int
{
    LeftHip = 0,
    LeftKnee = 1,
    LeftAnkle = 2,
    RightHip = 3,
    RightKnee = 4,
    RightAnkle = 5,
    Spine0 = 6,
    Spine1 = 7,
    Spine2 = 8,
    Spine3 = 9,
    LeftClavicle = 10,
    LeftShoulder = 11,
    LeftElbow = 12,
    LeftWrist = 13,
    RightClavicle = 14,
    RightShoulder = 15,
    RightElbow = 16,
    RightWrist = 17,
    LowerNeck = 18,
    UpperNeck = 19
};

enum class JointDofType : uint8_t
{
    ThreeDof = 3,
    OneDof = 1
};

enum class LimbId : int
{
    Spine = 0,
    LeftArm = 1,
    RightArm = 2,
    LeftLeg = 3,
    RightLeg = 4
};

// Bitmask over the 20 articulated joints.
using JointMask = uint32_t;

constexpr JointMask JointBit(JointId id)
{
    return 1u << static_cast<uint32_t>(id);
}

constexpr JointMask kMaskLeftLeg =
    JointBit(JointId::LeftHip) | JointBit(JointId::LeftKnee) | JointBit(JointId::LeftAnkle);

constexpr JointMask kMaskRightLeg =
    JointBit(JointId::RightHip) | JointBit(JointId::RightKnee) | JointBit(JointId::RightAnkle);

constexpr JointMask kMaskLowerBody = kMaskLeftLeg | kMaskRightLeg;

constexpr JointMask kMaskSpineOnly =
    JointBit(JointId::Spine0) | JointBit(JointId::Spine1) |
    JointBit(JointId::Spine2) | JointBit(JointId::Spine3);

constexpr JointMask kMaskHead =
    JointBit(JointId::LowerNeck) | JointBit(JointId::UpperNeck);

constexpr JointMask kMaskSpineAndHead = kMaskSpineOnly | kMaskHead;

constexpr JointMask kMaskLeftArm =
    JointBit(JointId::LeftClavicle) | JointBit(JointId::LeftShoulder) |
    JointBit(JointId::LeftElbow) | JointBit(JointId::LeftWrist);

constexpr JointMask kMaskRightArm =
    JointBit(JointId::RightClavicle) | JointBit(JointId::RightShoulder) |
    JointBit(JointId::RightElbow) | JointBit(JointId::RightWrist);

constexpr JointMask kMaskArms = kMaskLeftArm | kMaskRightArm;
constexpr JointMask kMaskUpperBody = kMaskSpineAndHead | kMaskArms;
constexpr JointMask kMaskAll = (1u << kJointCount) - 1u;

struct BodyPartSpec
{
    BodyPartId id = BodyPartId::Pelvis;
    const char* name = "";
    int parentPartIndex = -1; // -1 for Pelvis root
    float mass = 1.0f;        // kg
    float capsuleRadius = 0.08f;
    float capsuleLength = 0.25f;
    bool isBoxFoot = false;
    Vec3 restOffsetFromPelvis{}; // Standing pose offset relative to Pelvis origin (Z-up)
    Quat restOrientation = Quat::Identity();
};

struct JointSpec
{
    JointId id = JointId::LeftHip;
    const char* name = "";
    JointDofType dofType = JointDofType::ThreeDof;
    LimbId limb = LimbId::Spine;

    int parentPartIndex = 0;
    int childPartIndex = 1;

    // Joint anchor in standing pose relative to Pelvis origin (Z-up)
    Vec3 restAnchorFromPelvis{};
    // Hinge axis in parent local frame (used for 1-DOF joints: knees and elbows)
    Vec3 hingeAxisLocal{1.0f, 0.0f, 0.0f};

    // Angular limits (radians).
    // For 1-DOF joints, minLean1 / maxLean1 hold the hinge min / max angles.
    float minLean1 = -0.5f;
    float maxLean1 = 0.5f;
    float minLean2 = -0.5f;
    float maxLean2 = 0.5f;
    float minTwist = -0.5f;
    float maxTwist = 0.5f;

    // Motor sign conventions (mirror symmetry for right-side limbs)
    bool reverseLean1 = false;
    bool reverseLean2 = false;
    bool reverseTwist = false;

    // Soft-limit scaling multipliers (1.0 = full anatomical limit)
    float softLimitLean1Scale = 1.0f;
    float softLimitLean2Scale = 1.0f;
    float softLimitTwistScale = 1.0f;

    // Default actuator parameters
    float defaultLeanForceCap = 300.0f;   // N*m
    float defaultTwistForceCap = 300.0f;  // N*m
    float defaultMuscleStiffness = 1.0f;  // Internal stabilization gain multiplier
    float defaultMuscleStrength = 100.0f; // omega^2
    float defaultMuscleDamping = 20.0f;   // 2 * omega * zeta
    float minMuscleDamping = 0.1f;

    float MidLean1() const { return 0.5f * (minLean1 + maxLean1); }
    float ExtentLean1() const { return 0.5f * (maxLean1 - minLean1); }
    float MidLean2() const { return 0.5f * (minLean2 + maxLean2); }
    float ExtentLean2() const { return 0.5f * (maxLean2 - minLean2); }
    float MidTwist() const { return 0.5f * (minTwist + maxTwist); }
    float ExtentTwist() const { return 0.5f * (maxTwist - minTwist); }
};

struct RigDefinition
{
    std::array<BodyPartSpec, kBodyPartCount> parts{};
    std::array<JointSpec, kJointCount> joints{};

    // Derived anthropometric metrics used by balancer and IK
    float standingPelvisHeight = 0.96f;
    float legLength = 0.88f;
    float armLength = 0.62f;
    float hipWidth = 0.22f;
    float naturalLegSeparation = 0.24f;
    float footHalfWidth = 0.055f;
    float footHalfLength = 0.135f;
    float footFriction = 1.15f;
    float totalMass = 0.0f;

    const JointSpec& GetJoint(JointId id) const { return joints[static_cast<int>(id)]; }
    const BodyPartSpec& GetPart(BodyPartId id) const { return parts[static_cast<int>(id)]; }
    static LimbId GetLimbForJoint(JointId id);
};

struct HumanoidRigPreset
{
    // Standard 21-part / 20-joint adult humanoid rig (~79 kg, ~1.76 m tall, Z-up).
    static RigDefinition CreateStandardAdult();
};

} // namespace ppa
