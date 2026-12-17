#pragma once

#include "ppa/MathTypes.h"
#include "ppa/RigDefinition.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace ppa
{

enum class BalanceStepPhase : int
{
    Standing = 0,
    SteppingLeft = 1,
    SteppingRight = 2,
    Failed = 3
};

enum class BalanceFailReason : int
{
    None = 0,
    MaxStepsExceeded = 1,
    PelvisTooLow = 2,
    ExcessiveLean = 3,
    AirborneTimeout = 4,
    ForcedFailure = 5
};

// Whole-body dynamic state computed once per tick from the 21 body parts.
struct WholeBodyMetrics
{
    Vec3 upAxis{0.0f, 0.0f, 1.0f};
    float totalMass = 79.0f;

    Vec3 comPos{};
    Vec3 comVel{};
    Vec3 comVelRelative{}; // comVel - floorVel
    Vec3 comAngVel{};
    Vec3 angularMomentum{};

    // Gravity-aligned CoM reference frame (Z-up right-handed):
    //   right   = horizontal body right (+X)
    //   forward = horizontal body forward (+Y)
    //   up      = world upAxis (+Z)
    //   pos     = comPos
    Mat34 comFrame = Mat34::Identity();

    float pelvisHeightAboveGround = 0.96f;
    float headHeightAboveGround = 1.72f;
    float uprightDot = 1.0f; // dot(torsoUp, upAxis)

    bool leftFootGrounded = false;
    bool rightFootGrounded = false;
    bool leftHandGrounded = false;
    bool rightHandGrounded = false;

    float supportMargin = 0.0f; // <= 0 inside support polygon, > 0 outside
    Vec3 zmpPoint{};
    Vec3 capturePoint{}; // comPos + comVelRelative * balanceTime
};

// Optional kinematic animation pose input per joint (for ActivePose / pose-blended ragdoll).
struct AnimationPoseBuffer
{
    bool valid = false;
    std::array<SwingTwistAngles, kJointCount> jointAngles{};
    std::array<SwingTwistAngles, kJointCount> jointAngularVelocities{};
};

// Structured events emitted by procedural behaviors to game/app code.
enum class BehaviorEventType : int
{
    BehaviorStarted = 0,
    BehaviorFinished = 1,
    StepTaken = 2,
    BalanceFailed = 3,
    HighFallLanding = 4,
    ImpactBraced = 5
};

struct BehaviorEvent
{
    BehaviorEventType type = BehaviorEventType::BehaviorStarted;
    int behaviorId = -1;
    int intPayload = 0;
    float floatPayload = 0.0f;
    Vec3 vecPayload{};
};

using BehaviorEventCallback = std::function<void(const BehaviorEvent&)>;

// Per-tick diagnostic snapshot designed for A/B comparison against a user's custom active ragdoll.
struct DiagnosticSnapshot
{
    float simulationTime = 0.0f;
    int tickIndex = 0;

    Vec3 comPos{};
    Vec3 comVel{};
    Vec3 capturePoint{};
    Vec3 zmpPoint{};
    float supportMargin = 0.0f;

    float pelvisHeight = 0.0f;
    float headHeight = 0.0f;
    float uprightDot = 1.0f;

    BalanceStepPhase stepPhase = BalanceStepPhase::Standing;
    BalanceFailReason failReason = BalanceFailReason::None;
    int totalStepsTaken = 0;

    bool leftFootGrounded = false;
    bool rightFootGrounded = false;
    Vec3 leftFootPos{};
    Vec3 rightFootPos{};
    Vec3 leftFootTarget{};
    Vec3 rightFootTarget{};

    float hipRollPidOutput = 0.0f;
    float ankleLeanPidOutput = 0.0f;
    float gravityCompTorqueSum = 0.0f;
    float softLimitTorqueSum = 0.0f;
    int clampedJointCount = 0;

    std::array<int, kLimbCount> limbOwnerBehavior{-1, -1, -1, -1, -1};

    static std::string CsvHeader();
    std::string ToCsvRow() const;
};

} // namespace ppa
