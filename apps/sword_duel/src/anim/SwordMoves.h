#pragma once
/**
 * SwordMoves - Data for every sword move, authored as sword trajectories.
 *
 * Moves are not clips: each key places the sword (grip point, blade direction and the
 * direction the edge faces) plus a few torso parameters in character space. The arms
 * reach the sword through IK, so the same data drives any humanoid skeleton.
 * Tip and grip are interpolated with Catmull-Rom splines, which turns a handful of keys
 * into round, readable swing arcs.
 */

#include <vector>

#include "../core/DuelMath.h"

namespace SwordDuel {

// Upper body intent for one frame (character space).
struct UpperPose {
    glm::vec3 grip{0.0f}, blade{kFwd}, edge{-kUp};
    float     twoHand = 0.0f;  // 0..1, left hand joins the hilt
    float     twist   = 0.0f;  // degrees, positive turns the chest to the right
    float     bend    = 0.0f;  // degrees, positive bends forward
    float     lean    = 0.0f;  // degrees, positive tilts to the right
    float     crouch  = 0.0f;  // metres the pelvis drops
    float     leftReach = 0.0f;  // 0 = balance pose, 1 = arm flung out (stagger)

    static UpperPose Blend(const UpperPose& a, const UpperPose& b, float t);
};

struct SwordKey {
    float     t;
    glm::vec3 grip, blade, edge;
    float     twist, bend, lean, crouch;
    float     twoHand;
    Ease      ease;  // easing used to arrive at this key
};

enum class AttackKind { Light, Heavy, Thrust };

struct AttackDef {
    const char*           name        = "";
    AttackKind            kind        = AttackKind::Light;
    float                 duration    = 0.6f;
    float                 activeStart = 0.3f, activeEnd = 0.5f;  // normalised hit window
    float                 chainOpen   = 0.5f;                    // next move may start after this
    float                 lunge = 0.0f, lungeStart = 0.2f, lungeEnd = 0.5f;
    float                 spin = 0.0f, spinStart = 0.0f, spinEnd = 0.0f;  // degrees, positive = right
    float                 damage = 10.0f, staminaCost = 0.0f;
    float                 hitDistance = 1.35f;  // ideal distance to the target at the hit frame
    bool                  guardBreak = false;
    float                 hitStop = 0.06f, shake = 0.25f;
    std::vector<SwordKey> keys;

    UpperPose Sample(float normalizedTime) const;
    float     LungeProgress(float normalizedTime) const;
    float     SpinProgress(float normalizedTime) const;
    bool      IsActive(float t) const { return t >= activeStart && t <= activeEnd; }
};

enum MoveId : int {
    kMoveForehand = 0,
    kMoveBackhand,
    kMovePirouette,
    kMoveThrust,
    kMoveOverhead,
    kMoveHeavySlash,
    kMoveCounter,
    kMoveCount
};

const AttackDef& GetMove(MoveId id);

// Static poses.
UpperPose GuardPose();
UpperPose BlockPose();
UpperPose ParryPose(float t);  // deflect, t in [0, 1]
UpperPose RecoilPose();
UpperPose StaggerPose(float side);
UpperPose HitPose();
UpperPose RunPose();
UpperPose RollPose();
UpperPose DodgePose(const glm::vec3& charDir);

}  // namespace SwordDuel
