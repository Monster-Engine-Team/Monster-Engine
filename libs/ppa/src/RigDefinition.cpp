#include "ppa/RigDefinition.h"

namespace ppa
{

LimbId RigDefinition::GetLimbForJoint(JointId id)
{
    switch (id)
    {
    case JointId::LeftHip:
    case JointId::LeftKnee:
    case JointId::LeftAnkle:
        return LimbId::LeftLeg;
    case JointId::RightHip:
    case JointId::RightKnee:
    case JointId::RightAnkle:
        return LimbId::RightLeg;
    case JointId::LeftClavicle:
    case JointId::LeftShoulder:
    case JointId::LeftElbow:
    case JointId::LeftWrist:
        return LimbId::LeftArm;
    case JointId::RightClavicle:
    case JointId::RightShoulder:
    case JointId::RightElbow:
    case JointId::RightWrist:
        return LimbId::RightArm;
    case JointId::Spine0:
    case JointId::Spine1:
    case JointId::Spine2:
    case JointId::Spine3:
    case JointId::LowerNeck:
    case JointId::UpperNeck:
    default:
        return LimbId::Spine;
    }
}

RigDefinition HumanoidRigPreset::CreateStandardAdult()
{
    RigDefinition rig{};

    // -------------------------------------------------------------------------
    // 21 Body Parts (Z-up right-handed standing frame: +X right, +Y forward, +Z up)
    // Anatomical masses and segment dimensions for a ~79 kg, ~1.76 m adult humanoid.
    // -------------------------------------------------------------------------
    auto setPart = [&](BodyPartId id, const char* name, int parent, float mass,
                       float radius, float length, const Vec3& restOffset, bool boxFoot = false) {
        BodyPartSpec& p = rig.parts[static_cast<int>(id)];
        p.id = id;
        p.name = name;
        p.parentPartIndex = parent;
        p.mass = mass;
        p.capsuleRadius = radius;
        p.capsuleLength = length;
        p.isBoxFoot = boxFoot;
        p.restOffsetFromPelvis = restOffset;
        p.restOrientation = Quat::Identity();
    };

    setPart(BodyPartId::Pelvis,       "Pelvis",        -1, 13.8f, 0.140f, 0.125f, { 0.000f,  0.000f,  0.000f});
    setPart(BodyPartId::LeftThigh,    "LeftThigh",      0,  9.5f, 0.087f, 0.370f, {-0.112f, -0.006f, -0.217f});
    setPart(BodyPartId::LeftShin,     "LeftShin",       1,  5.0f, 0.064f, 0.450f, {-0.143f, -0.032f, -0.625f});
    setPart(BodyPartId::LeftFoot,     "LeftFoot",       2,  2.0f, 0.055f, 0.270f, {-0.162f,  0.028f, -0.882f}, true);
    setPart(BodyPartId::RightThigh,   "RightThigh",     0,  9.5f, 0.087f, 0.370f, { 0.112f, -0.006f, -0.217f});
    setPart(BodyPartId::RightShin,    "RightShin",      4,  5.0f, 0.064f, 0.450f, { 0.143f, -0.032f, -0.625f});
    setPart(BodyPartId::RightFoot,    "RightFoot",      5,  2.0f, 0.055f, 0.270f, { 0.162f,  0.028f, -0.882f}, true);
    setPart(BodyPartId::Spine0,       "Spine0",         0,  8.8f, 0.137f, 0.100f, { 0.000f,  0.008f,  0.137f});
    setPart(BodyPartId::Spine1,       "Spine1",         7,  7.5f, 0.143f, 0.100f, { 0.000f,  0.003f,  0.241f});
    setPart(BodyPartId::Spine2,       "Spine2",         8,  6.3f, 0.145f, 0.085f, { 0.000f, -0.001f,  0.379f});
    setPart(BodyPartId::Spine3,       "Spine3",         9,  5.0f, 0.106f, 0.224f, { 0.000f, -0.040f,  0.532f});
    setPart(BodyPartId::LeftClavicle, "LeftClavicle",  10,  2.8f, 0.076f, 0.115f, {-0.138f, -0.032f,  0.542f});
    setPart(BodyPartId::LeftUpperArm, "LeftUpperArm",  11,  3.0f, 0.064f, 0.254f, {-0.268f, -0.043f,  0.418f});
    setPart(BodyPartId::LeftForearm,  "LeftForearm",   12,  1.3f, 0.045f, 0.237f, {-0.419f, -0.040f,  0.198f});
    setPart(BodyPartId::LeftHand,     "LeftHand",      13,  0.5f, 0.038f, 0.099f, {-0.541f, -0.026f,  0.010f});
    setPart(BodyPartId::RightClavicle,"RightClavicle", 10,  2.8f, 0.076f, 0.115f, { 0.138f, -0.032f,  0.542f});
    setPart(BodyPartId::RightUpperArm,"RightUpperArm", 15,  3.0f, 0.064f, 0.254f, { 0.268f, -0.043f,  0.418f});
    setPart(BodyPartId::RightForearm, "RightForearm",  16,  1.3f, 0.045f, 0.237f, { 0.419f, -0.040f,  0.198f});
    setPart(BodyPartId::RightHand,    "RightHand",     17,  0.5f, 0.038f, 0.099f, { 0.541f, -0.026f,  0.010f});
    setPart(BodyPartId::Neck,         "Neck",          10,  1.1f, 0.068f, 0.057f, { 0.000f, -0.006f,  0.664f});
    setPart(BodyPartId::Head,         "Head",          19,  6.3f, 0.102f, 0.065f, { 0.000f,  0.017f,  0.784f});

    // -------------------------------------------------------------------------
    // 20 Articulated Joints (16 x 3-DOF Twist-Swing + 4 x 1-DOF Hinge)
    // -------------------------------------------------------------------------
    auto set3Dof = [&](JointId id, const char* name, BodyPartId parent, BodyPartId child,
                       const Vec3& anchor,
                       float minL1, float maxL1, float minL2, float maxL2, float minTw, float maxTw,
                       bool revL1, bool revL2, bool revTw,
                       float leanCap, float twistCap, float stiffMult) {
        JointSpec& j = rig.joints[static_cast<int>(id)];
        j.id = id;
        j.name = name;
        j.dofType = JointDofType::ThreeDof;
        j.limb = RigDefinition::GetLimbForJoint(id);
        j.parentPartIndex = static_cast<int>(parent);
        j.childPartIndex = static_cast<int>(child);
        j.restAnchorFromPelvis = anchor;
        j.minLean1 = minL1; j.maxLean1 = maxL1;
        j.minLean2 = minL2; j.maxLean2 = maxL2;
        j.minTwist = minTw; j.maxTwist = maxTw;
        j.reverseLean1 = revL1;
        j.reverseLean2 = revL2;
        j.reverseTwist = revTw;
        j.defaultLeanForceCap = leanCap;
        j.defaultTwistForceCap = twistCap;
        j.defaultMuscleStiffness = stiffMult;
        j.defaultMuscleStrength = 100.0f;
        j.defaultMuscleDamping = 20.0f;
    };

    auto set1Dof = [&](JointId id, const char* name, BodyPartId parent, BodyPartId child,
                       const Vec3& anchor, const Vec3& hingeAxis,
                       float minAngle, float maxAngle, float forceCap, float stiffMult) {
        JointSpec& j = rig.joints[static_cast<int>(id)];
        j.id = id;
        j.name = name;
        j.dofType = JointDofType::OneDof;
        j.limb = RigDefinition::GetLimbForJoint(id);
        j.parentPartIndex = static_cast<int>(parent);
        j.childPartIndex = static_cast<int>(child);
        j.restAnchorFromPelvis = anchor;
        j.hingeAxisLocal = hingeAxis;
        j.minLean1 = minAngle;
        j.maxLean1 = maxAngle;
        j.defaultLeanForceCap = forceCap;
        j.defaultTwistForceCap = forceCap;
        j.defaultMuscleStiffness = stiffMult;
        j.defaultMuscleStrength = 100.0f;
        j.defaultMuscleDamping = 20.0f;
    };

    // Left Leg
    set3Dof(JointId::LeftHip,    "LeftHip",    BodyPartId::Pelvis,    BodyPartId::LeftThigh,
            {-0.095f, 0.000f, -0.030f},
            -0.3618f, 1.5708f, -0.5236f, 0.3491f, -0.5236f, 0.2236f,
            false, false, false, 300.0f, 300.0f, 0.5f);

    set1Dof(JointId::LeftKnee,   "LeftKnee",   BodyPartId::LeftThigh, BodyPartId::LeftShin,
            {-0.128f, -0.018f, -0.425f}, {1.0f, 0.0f, 0.0f},
            -2.4435f, 0.0f, 1000.0f, 0.5f);

    set3Dof(JointId::LeftAnkle,  "LeftAnkle",  BodyPartId::LeftShin,  BodyPartId::LeftFoot,
            {-0.155f, -0.025f, -0.840f},
            -0.6981f, 0.6109f, -0.2618f, 0.2618f, -0.5236f, 0.5236f,
            false, false, false, 300.0f, 300.0f, 5.0f);

    // Right Leg (mirrored reverseLean2 / reverseTwist)
    set3Dof(JointId::RightHip,   "RightHip",   BodyPartId::Pelvis,     BodyPartId::RightThigh,
            { 0.095f, 0.000f, -0.030f},
            -0.3618f, 1.5708f, -0.3491f, 0.5236f, -0.2236f, 0.5236f,
            false, true, true, 300.0f, 300.0f, 0.5f);

    set1Dof(JointId::RightKnee,  "RightKnee",  BodyPartId::RightThigh, BodyPartId::RightShin,
            { 0.128f, -0.018f, -0.425f}, {1.0f, 0.0f, 0.0f},
            -2.4435f, 0.0f, 1000.0f, 0.5f);

    set3Dof(JointId::RightAnkle, "RightAnkle", BodyPartId::RightShin,  BodyPartId::RightFoot,
            { 0.155f, -0.025f, -0.840f},
            -0.6981f, 0.6109f, -0.2618f, 0.2618f, -0.5236f, 0.5236f,
            false, true, true, 300.0f, 300.0f, 5.0f);

    // Spine Chain
    set3Dof(JointId::Spine0, "Spine0", BodyPartId::Pelvis, BodyPartId::Spine0,
            {0.0f, 0.005f, 0.080f},
            -0.1745f, 0.3491f, -0.1745f, 0.1745f, -0.1047f, 0.1047f,
            false, false, false, 300.0f, 300.0f, 1.5f);

    set3Dof(JointId::Spine1, "Spine1", BodyPartId::Spine0, BodyPartId::Spine1,
            {0.0f, 0.005f, 0.190f},
            -0.1745f, 0.3491f, -0.1745f, 0.1745f, -0.1047f, 0.1047f,
            false, false, false, 300.0f, 300.0f, 1.5f);

    set3Dof(JointId::Spine2, "Spine2", BodyPartId::Spine1, BodyPartId::Spine2,
            {0.0f, 0.001f, 0.310f},
            -0.1745f, 0.3840f, -0.1745f, 0.1745f, -0.1745f, 0.1745f,
            false, false, false, 300.0f, 300.0f, 1.5f);

    set3Dof(JointId::Spine3, "Spine3", BodyPartId::Spine2, BodyPartId::Spine3,
            {0.0f, -0.015f, 0.455f},
            -0.1745f, 0.3145f, -0.1745f, 0.1745f, -0.1745f, 0.1745f,
            false, false, false, 300.0f, 300.0f, 1.5f);

    // Left Arm
    set3Dof(JointId::LeftClavicle, "LeftClavicle", BodyPartId::Spine3, BodyPartId::LeftClavicle,
            {-0.065f, -0.035f, 0.540f},
            -0.5236f, 0.5236f, -0.9981f, 0.0873f, -0.1745f, 0.1745f,
            false, false, false, 300.0f, 300.0f, 1.0f);

    set3Dof(JointId::LeftShoulder, "LeftShoulder", BodyPartId::LeftClavicle, BodyPartId::LeftUpperArm,
            {-0.200f, -0.038f, 0.530f},
            -0.7854f, 1.6894f, -0.9236f, 0.8036f, -1.4000f, 0.5000f,
            false, false, false, 300.0f, 300.0f, 0.5f);

    set1Dof(JointId::LeftElbow,    "LeftElbow",    BodyPartId::LeftUpperArm, BodyPartId::LeftForearm,
            {-0.345f, -0.042f, 0.305f}, {1.0f, 0.0f, 0.0f},
            0.0f, 2.6180f, 1000.0f, 0.5f);

    set3Dof(JointId::LeftWrist,    "LeftWrist",    BodyPartId::LeftForearm, BodyPartId::LeftHand,
            {-0.485f, -0.033f, 0.100f},
            -0.5000f, 0.5000f, -0.7000f, 1.6000f, -0.9000f, 0.9000f,
            false, false, false, 300.0f, 300.0f, 10.0f);

    // Right Arm (mirrored reverseLean2 / reverseTwist)
    set3Dof(JointId::RightClavicle, "RightClavicle", BodyPartId::Spine3, BodyPartId::RightClavicle,
            { 0.065f, -0.035f, 0.540f},
            -0.5236f, 0.5236f, -0.0873f, 0.9981f, -0.1745f, 0.1745f,
            false, true, true, 300.0f, 300.0f, 1.0f);

    set3Dof(JointId::RightShoulder, "RightShoulder", BodyPartId::RightClavicle, BodyPartId::RightUpperArm,
            { 0.200f, -0.038f, 0.530f},
            -0.7854f, 1.6894f, -0.8036f, 0.9236f, -0.5000f, 1.4000f,
            false, true, true, 300.0f, 300.0f, 0.5f);

    set1Dof(JointId::RightElbow,    "RightElbow",    BodyPartId::RightUpperArm, BodyPartId::RightForearm,
            { 0.345f, -0.042f, 0.305f}, {1.0f, 0.0f, 0.0f},
            0.0f, 2.6180f, 1000.0f, 0.5f);

    set3Dof(JointId::RightWrist,    "RightWrist",    BodyPartId::RightForearm, BodyPartId::RightHand,
            { 0.485f, -0.033f, 0.100f},
            -0.5000f, 0.5000f, -1.6000f, 0.7000f, -0.9000f, 0.9000f,
            false, true, true, 300.0f, 300.0f, 10.0f);

    // Neck & Head
    set3Dof(JointId::LowerNeck, "LowerNeck", BodyPartId::Spine3, BodyPartId::Neck,
            {0.0f, -0.020f, 0.610f},
            -0.6109f, 0.2618f, -0.2618f, 0.2618f, -0.3491f, 0.3491f,
            false, false, false, 300.0f, 300.0f, 1.5f);

    set3Dof(JointId::UpperNeck, "UpperNeck", BodyPartId::Neck, BodyPartId::Head,
            {0.0f, 0.005f, 0.715f},
            -0.3000f, 0.6109f, -0.4363f, 0.4363f, -0.7854f, 0.7854f,
            false, false, false, 300.0f, 300.0f, 1.5f);

    // Compute total mass and anthropometric lengths
    float massSum = 0.0f;
    for (const BodyPartSpec& p : rig.parts)
        massSum += p.mass;
    rig.totalMass = massSum;

    rig.standingPelvisHeight = 0.94f;
    rig.legLength = 0.86f;
    rig.armLength = 0.60f;
    rig.hipWidth = 0.19f;
    rig.naturalLegSeparation = 0.24f;
    rig.footHalfWidth = 0.055f;
    rig.footHalfLength = 0.135f;
    rig.footFriction = 1.15f;

    return rig;
}

} // namespace ppa
