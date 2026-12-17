#include "ppa/ProceduralPhysicsAnim.h"
#include "ppa/adapters/StandaloneTestSolver.h"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace
{

int gFailures = 0;

void Check(bool condition, const char* expr, const char* file, int line)
{
    if (!condition)
    {
        ++gFailures;
        std::cerr << "[FAIL] " << file << ":" << line << " -> " << expr << "\n";
    }
}

#define EXPECT_TRUE(x) Check((x), #x, __FILE__, __LINE__)
#define EXPECT_NEAR(a, b, eps) Check(std::fabs((a) - (b)) <= (eps), #a " ~= " #b, __FILE__, __LINE__)

void TestSwingTwistRoundtrip()
{
    const ppa::SwingTwistAngles cases[] = {
        { 0.0f,  0.0f,  0.0f},
        { 0.6f,  0.0f,  0.0f},
        { 0.0f, -0.5f,  0.0f},
        { 0.0f,  0.0f,  0.9f},
        { 0.45f, -0.35f,  0.75f},
        {-0.80f,  0.40f, -1.10f},
        { 1.20f,  0.25f, -0.60f}
    };

    for (const ppa::SwingTwistAngles& in : cases)
    {
        const ppa::Quat q = ppa::ComposeSwingTwist(in);
        const ppa::SwingTwistAngles out = ppa::DecomposeSwingTwist(q);
        EXPECT_NEAR(out.lean1, in.lean1, 1.0e-4f);
        EXPECT_NEAR(out.lean2, in.lean2, 1.0e-4f);
        EXPECT_NEAR(out.twist, in.twist, 1.0e-4f);
    }
    std::cout << "[PASS] TestSwingTwistRoundtrip\n";
}

void TestImplicitMuscleStabilityAndClamping()
{
    const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    const ppa::JointSpec& hip = rig.GetJoint(ppa::JointId::LeftHip);

    ppa::JointActuatorState act{};
    act.active = true;
    act.SetStiffness(12.0f, 1.0f); // strength=144, damping=24
    act.muscleStiffness = 1.0f;
    act.leanForceCap = 300.0f;
    act.twistForceCap = 300.0f;
    act.desiredLean1 = 4.0f; // far outside anatomical limit -> must clamp elliptically
    act.desiredLean2 = 3.0f;
    act.desiredTwist = 3.0f;

    bool clamped = false;
    const float dt = 1.0f / 60.0f;
    const ppa::JointDriveCommand3Dof cmd = ppa::EffectorController::BuildCommand3Dof(hip, act, dt, &clamped);

    EXPECT_TRUE(clamped);
    EXPECT_TRUE(cmd.internalStiffness > 0.5f && cmd.internalStiffness < 0.9999f);
    EXPECT_NEAR(cmd.effectiveLeanForceCap, 300.0f / (1.0f - cmd.internalStiffness), 0.1f);
    EXPECT_TRUE(cmd.targetLean1 < 2.2f);

    // Injury scaling: injury=0.5 -> strength scales by 0.25, damping by 0.5
    act.injuryAmount = 0.5f;
    const ppa::JointDriveCommand3Dof injuredCmd = ppa::EffectorController::BuildCommand3Dof(hip, act, dt);
    EXPECT_NEAR(injuredCmd.muscleStrength, 144.0f * 0.25f, 1.0e-2f);
    EXPECT_NEAR(injuredCmd.muscleDamping, 24.0f * 0.5f, 1.0e-2f);

    std::cout << "[PASS] TestImplicitMuscleStabilityAndClamping\n";
}

void TestSoftLimitBraking()
{
    const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    ppa::StandaloneTestSolver solver(rig);
    ppa::SoftLimit1Dof kneeSoft;
    kneeSoft.Configure(ppa::JointId::LeftKnee, rig, 20.0f, 1.0f, 0.15f, true);

    std::array<ppa::BodyPartState, ppa::kBodyPartCount> parts{};
    for (int i = 0; i < ppa::kBodyPartCount; ++i)
        parts[i] = solver.GetPartState(i);

    // Inside safe mid-range (-0.8 rad): zero braking torque
    ppa::JointState safeState = solver.GetJointState(static_cast<int>(ppa::JointId::LeftKnee));
    safeState.lean1 = -0.8f;
    safeState.lean1Vel = 0.0f;
    const float tSafe = kneeSoft.Tick(rig, parts, safeState, 4.0f, solver);
    EXPECT_NEAR(tSafe, 0.0f, 1.0e-5f);

    // Penetrating hyper-extension soft stop (-0.02 rad, near max=0.0, moving +2 rad/s):
    ppa::JointState stopState = safeState;
    stopState.lean1 = -0.02f;
    stopState.lean1Vel = 2.0f;
    const float tStop = kneeSoft.Tick(rig, parts, stopState, 4.0f, solver);
    EXPECT_TRUE(tStop > 5.0f);
    // Braking torque must push knee back negative (away from 0.0 stop)
    EXPECT_TRUE(solver.GetLastSoftLimitTorque(ppa::JointId::LeftKnee) < -5.0f);

    std::cout << "[PASS] TestSoftLimitBraking\n";
}

void TestTwoBoneIkAndHeadLook()
{
    const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    ppa::TwoBoneIkInput ik{};
    ik.rootJointWorldPos = {0.20f, 0.0f, 1.45f};
    ik.rootParentWorldTransform = ppa::Mat34::FromQuatPos(ppa::Quat::Identity(), {0.0f, 0.0f, 1.45f});
    ik.targetWorldPos = {0.20f, 0.40f, 1.45f}; // forward horizontal reach (dist = 0.40m < 0.56m)
    ik.upperSegmentLength = 0.28f;
    ik.lowerSegmentLength = 0.28f;
    ik.hingeSign = 1.0f; // elbow flexes positively
    ik.sideSign = -1.0f; // right arm

    const ppa::TwoBoneIkOutput out = ppa::SolveTwoBoneLimbIK(
        ik, rig.GetJoint(ppa::JointId::RightShoulder), rig.GetJoint(ppa::JointId::RightElbow));
    EXPECT_TRUE(!out.targetClamped);
    // Exact cosine-law angle for L1=L2=0.28, d=0.40 -> bend ~= 1.54 rad
    EXPECT_NEAR(out.hingeAngle, 1.54f, 0.08f);
    EXPECT_TRUE(out.rootAngles.lean1 > 0.3f); // shoulder raised forward

    // HeadLook to target on left (+X=-1, +Y=+2, +Z=+0.3 above head)
    const ppa::HeadLookSolution hl = ppa::SolveHeadLook(
        ppa::Mat34::FromQuatPos(ppa::Quat::Identity(), {0.0f, 0.0f, 1.45f}),
        {0.0f, 0.0f, 1.70f},
        {-1.0f, 2.0f, 2.0f},
        ppa::Vec3::UnitZ(),
        0.25f);
    EXPECT_TRUE(hl.upperNeck.twist > 0.05f);
    EXPECT_TRUE(hl.lowerNeck.twist > 0.02f);

    std::cout << "[PASS] TestTwoBoneIkAndHeadLook\n";
}

void TestFiveLimbPriorityArbitration()
{
    const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    ppa::StandaloneTestSolver solver(rig);
    ppa::ProceduralCharacter character(rig);

    // Simultaneously enable BodyBalance (Balance), HeadLook (Gaze), and PointArm on RightArm (ArmAction)
    ppa::BodyBalanceParams bb{};
    bb.start = true;
    character.Configure(bb);

    ppa::HeadLookParams hl{};
    hl.start = true;
    hl.targetWorld = {2.0f, 3.0f, 1.8f};
    character.Configure(hl);

    ppa::PointArmParams pa{};
    pa.start = true;
    pa.useLeftArm = false;
    pa.useRightArm = true;
    pa.targetWorld = {0.6f, 0.5f, 1.5f};
    character.Configure(pa);

    character.Step(solver, 1.0f / 60.0f);
    const ppa::DiagnosticSnapshot& diag = character.GetDiagnostics();

    // Verify clean conflict-free ownership per limb:
    //   LeftLeg & RightLeg -> DynamicBalancer (0)
    //   LeftArm            -> BodyBalance (1)
    //   RightArm           -> PointArm (10)
    //   Spine/Head top     -> HeadLook (8)
    EXPECT_TRUE(diag.limbOwnerBehavior[static_cast<int>(ppa::LimbId::LeftLeg)] == static_cast<int>(ppa::BehaviorId::DynamicBalancer));
    EXPECT_TRUE(diag.limbOwnerBehavior[static_cast<int>(ppa::LimbId::RightLeg)] == static_cast<int>(ppa::BehaviorId::DynamicBalancer));
    EXPECT_TRUE(diag.limbOwnerBehavior[static_cast<int>(ppa::LimbId::LeftArm)] == static_cast<int>(ppa::BehaviorId::BodyBalance));
    EXPECT_TRUE(diag.limbOwnerBehavior[static_cast<int>(ppa::LimbId::RightArm)] == static_cast<int>(ppa::BehaviorId::PointArm));
    EXPECT_TRUE(diag.limbOwnerBehavior[static_cast<int>(ppa::LimbId::Spine)] == static_cast<int>(ppa::BehaviorId::HeadLook));
    EXPECT_TRUE(diag.gravityCompTorqueSum > 1.0f);

    std::cout << "[PASS] TestFiveLimbPriorityArbitration\n";
}

void TestActiveBalanceVsPassiveRagdollPush()
{
    const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    constexpr float dt = 1.0f / 60.0f;
    constexpr int totalTicks = 120; // 2.0 seconds

    // Run A: Active DynamicBalancer + BodyBalance under 108 N*s forward chest push
    ppa::StandaloneTestSolver activeSolver(rig);
    ppa::ProceduralCharacter activeChar(rig);
    int stepEvents = 0;
    activeChar.SetEventCallback([&](const ppa::BehaviorEvent& ev) {
        if (ev.type == ppa::BehaviorEventType::StepTaken)
            ++stepEvents;
    });

    ppa::BodyBalanceParams bb{};
    bb.start = true;
    activeChar.Configure(bb);

    for (int t = 0; t < totalTicks; ++t)
    {
        if (t == 10)
        {
            const ppa::Vec3 chestPos = activeSolver.GetPartState(static_cast<int>(ppa::BodyPartId::Spine2)).worldTransform.pos;
            activeSolver.ApplyPartImpulse(static_cast<int>(ppa::BodyPartId::Spine2), {0.0f, 108.0f, 0.0f}, chestPos);
        }
        activeChar.Step(activeSolver, dt);
        activeSolver.StepPhysics(dt);
    }
    const ppa::DiagnosticSnapshot activeEnd = activeChar.GetDiagnostics();

    // Run B: Passive RelaxAll ragdoll under identical 108 N*s chest push
    ppa::StandaloneTestSolver passiveSolver(rig);
    ppa::ProceduralCharacter passiveChar(rig);
    ppa::RelaxAllParams relax{};
    relax.start = true;
    passiveChar.Configure(relax);

    for (int t = 0; t < totalTicks; ++t)
    {
        if (t == 10)
        {
            const ppa::Vec3 chestPos = passiveSolver.GetPartState(static_cast<int>(ppa::BodyPartId::Spine2)).worldTransform.pos;
            passiveSolver.ApplyPartImpulse(static_cast<int>(ppa::BodyPartId::Spine2), {0.0f, 108.0f, 0.0f}, chestPos);
        }
        passiveChar.Step(passiveSolver, dt);
        passiveSolver.StepPhysics(dt);
    }
    const ppa::DiagnosticSnapshot passiveEnd = passiveChar.GetDiagnostics();

    std::cout << "  [A/B 108 N*s Push] Active:  headH=" << activeEnd.headHeight
              << "m upright=" << activeEnd.uprightDot
              << " steps=" << activeEnd.totalStepsTaken
              << " gravComp=" << activeEnd.gravityCompTorqueSum << "\n";
    std::cout << "  [A/B 108 N*s Push] Passive: headH=" << passiveEnd.headHeight
              << "m upright=" << passiveEnd.uprightDot
              << " gravComp=" << passiveEnd.gravityCompTorqueSum << "\n";

    EXPECT_TRUE(activeEnd.headHeight > 1.50f);
    EXPECT_TRUE(activeEnd.uprightDot > 0.85f);
    EXPECT_TRUE(activeEnd.totalStepsTaken >= 1 && stepEvents >= 1);
    EXPECT_TRUE(activeEnd.gravityCompTorqueSum > 1.0f);

    EXPECT_TRUE(passiveEnd.headHeight < 0.75f);
    EXPECT_NEAR(passiveEnd.gravityCompTorqueSum, 0.0f, 1.0e-4f);

    // Verify CSV telemetry serialization
    const std::string header = ppa::DiagnosticSnapshot::CsvHeader();
    const std::string row = activeEnd.ToCsvRow();
    EXPECT_TRUE(header.find("capture_point") != std::string::npos || header.find("cp_x") != std::string::npos);
    EXPECT_TRUE(row.size() > 40);

    std::cout << "[PASS] TestActiveBalanceVsPassiveRagdollPush\n";
}

void TestAllRemainingBehaviors()
{
    const ppa::RigDefinition rig = ppa::HumanoidRigPreset::CreateStandardAdult();
    constexpr float dt = 1.0f / 60.0f;

    // 1. BallisticReaction (weakness dip + ReachForWound)
    {
        ppa::StandaloneTestSolver solver(rig);
        ppa::ProceduralCharacter ch(rig);
        ppa::BallisticReactionParams p{};
        p.start = true;
        p.hitPart = ppa::BodyPartId::Spine2;
        p.hitPointLocal = {0.0f, 0.08f, 0.0f};
        p.hitImpulseWorld = {0.0f, -45.0f, 0.0f};
        p.applyImpulseToPhysics = true;
        p.reachWithRightArm = true;
        ch.Configure(p);

        ch.Step(solver, dt);
        const float weakStrength = ch.GetEffectors().Actuator(ppa::JointId::RightShoulder).muscleStrength;
        for (int i = 0; i < 60; ++i)
        {
            ch.Step(solver, dt);
            solver.StepPhysics(dt);
        }
        const float recoveredStrength = ch.GetEffectors().Actuator(ppa::JointId::RightShoulder).muscleStrength;
        EXPECT_TRUE(recoveredStrength > weakStrength * 1.5f);
        EXPECT_TRUE(ch.GetDiagnostics().comPos.IsFinite());
    }

    // 2. HighFall -> auto-triggers CatchFall near ground
    {
        ppa::StandaloneTestSolver solver(rig);
        solver.ResetAirborne({0.0f, 0.0f, 3.0f}, {0.0f, 1.0f, -2.5f});
        ppa::ProceduralCharacter ch(rig);
        bool landingEventSeen = false;
        ch.SetEventCallback([&](const ppa::BehaviorEvent& ev) {
            if (ev.type == ppa::BehaviorEventType::HighFallLanding)
                landingEventSeen = true;
        });

        ppa::HighFallParams hf{};
        hf.start = true;
        hf.prepareLandingHeight = 2.0f;
        hf.autoTriggerCatchFall = true;
        ch.Configure(hf);

        for (int i = 0; i < 40; ++i)
        {
            ch.Step(solver, dt);
            solver.StepPhysics(dt);
        }
        EXPECT_TRUE(landingEventSeen);
        EXPECT_TRUE(ch.IsBehaviorActive(ppa::BehaviorId::CatchFall));
        EXPECT_TRUE(ch.GetDiagnostics().comPos.IsFinite());
    }

    // 3. BraceForImpact, ArmWindmill, SpineTwist, ActivePose, StayUpright
    {
        ppa::StandaloneTestSolver solver(rig);
        ppa::ProceduralCharacter ch(rig);

        ppa::AnimationPoseBuffer anim{};
        anim.valid = true;
        anim.jointAngles[static_cast<int>(ppa::JointId::LeftElbow)].lean1 = 0.9f;
        ch.SetAnimationPose(anim);

        ppa::ActivePoseParams ap{};
        ap.start = true;
        ch.Configure(ap);

        ppa::StayUprightParams su{};
        su.start = true;
        ch.Configure(su);

        ppa::SpineTwistParams st{};
        st.start = true;
        st.targetWorld = {2.0f, 1.0f, 1.0f};
        ch.Configure(st);

        ppa::ArmWindmillParams wm{};
        wm.start = true;
        ch.Configure(wm);

        ppa::BraceForImpactParams br{};
        br.start = true;
        br.threatPosWorld = {0.2f, 1.5f, 1.2f};
        ch.Configure(br);

        for (int i = 0; i < 30; ++i)
        {
            ch.Step(solver, dt);
            solver.StepPhysics(dt);
        }
        EXPECT_TRUE(ch.GetDiagnostics().comPos.IsFinite());
        // BraceForImpact (Defensive=60) must override ArmWindmill (ArmAction=50) on both arms
        EXPECT_TRUE(ch.GetDiagnostics().limbOwnerBehavior[static_cast<int>(ppa::LimbId::LeftArm)] == static_cast<int>(ppa::BehaviorId::BraceForImpact));
        EXPECT_TRUE(ch.GetDiagnostics().limbOwnerBehavior[static_cast<int>(ppa::LimbId::RightArm)] == static_cast<int>(ppa::BehaviorId::BraceForImpact));
    }

    std::cout << "[PASS] TestAllRemainingBehaviors\n";
}

} // namespace

int main()
{
    TestSwingTwistRoundtrip();
    TestImplicitMuscleStabilityAndClamping();
    TestSoftLimitBraking();
    TestTwoBoneIkAndHeadLook();
    TestFiveLimbPriorityArbitration();
    TestActiveBalanceVsPassiveRagdollPush();
    TestAllRemainingBehaviors();

    if (gFailures == 0)
    {
        std::cout << "\nALL CORE BEHAVIOR TESTS PASSED (0 failures).\n";
        return 0;
    }
    std::cerr << "\nTESTS FAILED: " << gFailures << " failure(s).\n";
    return 1;
}
