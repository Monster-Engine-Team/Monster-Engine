#include "SwordMoves.h"

#include <array>

namespace SwordDuel {

namespace {

struct V3 {
    float r, u, f;
};

SwordKey K(float t, V3 grip, V3 blade, V3 edge, float twist, float bend, float lean, float crouch,
           float twoHand = 0.0f, Ease ease = Ease::InOut) {
    return SwordKey{t,
                    CharVec(grip.r, grip.u, grip.f),
                    CharDir(blade.r, blade.u, blade.f),
                    CharDir(edge.r, edge.u, edge.f),
                    twist,
                    bend,
                    lean,
                    crouch,
                    twoHand,
                    ease};
}

// The ready stance: sword low in front, point raised towards the opponent's throat.
constexpr V3 kGuardGrip{0.20f, 1.02f, 0.30f};
constexpr V3 kGuardBlade{-0.22f, 0.62f, 1.0f};
constexpr V3 kGuardEdge{0.0f, -1.0f, 0.25f};

SwordKey GuardKey(float t, Ease ease = Ease::InOut) {
    return K(t, kGuardGrip, kGuardBlade, kGuardEdge, 0.0f, 6.0f, 0.0f, 0.06f, 0.0f, ease);
}

glm::vec3 Orthonormal(const glm::vec3& edge, const glm::vec3& blade) {
    return SafeNormalize(edge - blade * glm::dot(edge, blade), glm::cross(blade, kRight));
}

std::array<AttackDef, kMoveCount> BuildMoves() {
    std::array<AttackDef, kMoveCount> m;

    // Forehand diagonal: from over the right shoulder down to the left hip.
    {
        AttackDef& a = m[kMoveForehand];
        a.name       = "Forehand";
        a.kind       = AttackKind::Light;
        a.duration   = 0.62f;
        a.activeStart = 0.33f, a.activeEnd = 0.53f, a.chainOpen = 0.50f;
        a.lunge = 0.75f, a.lungeStart = 0.14f, a.lungeEnd = 0.50f;
        a.damage = 12.0f, a.hitStop = 0.065f, a.shake = 0.28f;
        a.keys = {
            GuardKey(0.0f),
            K(0.30f, {0.36f, 1.42f, 0.02f}, {0.30f, 0.70f, -0.60f}, {-0.55f, 0.20f, 0.80f}, 38, -4, 6, 0.05f, 0, Ease::InOut),
            K(0.40f, {0.10f, 1.28f, 0.52f}, {-0.50f, 0.35f, 0.80f}, {-0.65f, -0.70f, 0.15f}, 5, 10, -2, 0.10f, 0, Ease::In),
            K(0.52f, {-0.30f, 0.92f, 0.38f}, {-0.65f, -0.55f, -0.45f}, {-0.30f, -0.70f, -0.30f}, -35, 16, -6, 0.12f, 0, Ease::OutCubic),
            K(0.76f, {-0.10f, 1.00f, 0.36f}, {-0.40f, 0.20f, 0.90f}, {0.0f, -1.0f, 0.2f}, -12, 8, -2, 0.08f, 0, Ease::InOut),
            GuardKey(1.0f),
        };
    }

    // Backhand: rising cut from the left hip up past the right shoulder.
    {
        AttackDef& a = m[kMoveBackhand];
        a.name       = "Backhand";
        a.kind       = AttackKind::Light;
        a.duration   = 0.60f;
        a.activeStart = 0.31f, a.activeEnd = 0.52f, a.chainOpen = 0.50f;
        a.lunge = 0.70f, a.lungeStart = 0.14f, a.lungeEnd = 0.48f;
        a.damage = 12.0f, a.hitStop = 0.065f, a.shake = 0.28f;
        a.keys = {
            GuardKey(0.0f),
            K(0.28f, {-0.32f, 1.02f, 0.18f}, {-0.75f, -0.15f, -0.60f}, {0.60f, 0.40f, 0.60f}, -40, 8, -4, 0.10f, 0, Ease::InOut),
            K(0.40f, {0.05f, 1.22f, 0.55f}, {0.55f, 0.25f, 0.80f}, {0.70f, 0.60f, -0.40f}, 5, 10, 0, 0.08f, 0, Ease::In),
            K(0.52f, {0.42f, 1.48f, 0.22f}, {0.45f, 0.75f, -0.50f}, {0.60f, 0.30f, -0.20f}, 35, 0, 6, 0.05f, 0, Ease::OutCubic),
            K(0.76f, {0.28f, 1.15f, 0.30f}, {0.0f, 0.60f, 1.0f}, {0.0f, -1.0f, 0.3f}, 12, 4, 2, 0.06f, 0, Ease::InOut),
            GuardKey(1.0f),
        };
    }

    // Pirouette: full turn to the right with the blade trailing, then a flat cut across.
    {
        AttackDef& a = m[kMovePirouette];
        a.name       = "Pirouette";
        a.kind       = AttackKind::Light;
        a.duration   = 0.95f;
        a.activeStart = 0.58f, a.activeEnd = 0.80f, a.chainOpen = 0.78f;
        a.lunge = 1.35f, a.lungeStart = 0.18f, a.lungeEnd = 0.68f;
        a.spin = 360.0f, a.spinStart = 0.20f, a.spinEnd = 0.66f;
        a.damage = 16.0f, a.hitStop = 0.08f, a.shake = 0.32f;
        a.hitDistance = 1.45f;
        a.keys = {
            GuardKey(0.0f),
            K(0.16f, {0.32f, 1.30f, 0.05f}, {0.85f, 0.25f, -0.45f}, {-0.20f, 0.0f, 1.0f}, 30, 4, 0, 0.12f, 0, Ease::InOut),
            K(0.30f, {0.40f, 1.20f, -0.05f}, {0.80f, 0.05f, -0.60f}, {0.20f, 0.0f, 1.0f}, 20, 8, -8, 0.16f, 0, Ease::InOut),
            K(0.58f, {0.44f, 1.22f, 0.02f}, {0.86f, 0.02f, -0.50f}, {0.20f, 0.0f, 1.0f}, 25, 8, -6, 0.16f, 0, Ease::Linear),
            K(0.70f, {0.05f, 1.20f, 0.62f}, {-0.35f, 0.05f, 0.94f}, {-1.0f, 0.0f, -0.30f}, -15, 12, 0, 0.12f, 0, Ease::In),
            K(0.80f, {-0.36f, 1.05f, 0.30f}, {-0.85f, -0.15f, -0.45f}, {-0.20f, -0.20f, -1.0f}, -40, 14, -4, 0.12f, 0, Ease::OutCubic),
            GuardKey(1.0f),
        };
    }

    // Lunging thrust, a gap closer.
    {
        AttackDef& a = m[kMoveThrust];
        a.name       = "Thrust";
        a.kind       = AttackKind::Thrust;
        a.duration   = 0.74f;
        a.activeStart = 0.42f, a.activeEnd = 0.58f, a.chainOpen = 0.62f;
        a.lunge = 1.6f, a.lungeStart = 0.26f, a.lungeEnd = 0.55f;
        a.damage = 15.0f, a.hitStop = 0.07f, a.shake = 0.3f;
        a.hitDistance = 1.3f;
        a.keys = {
            GuardKey(0.0f),
            K(0.35f, {0.26f, 1.28f, -0.12f}, {-0.02f, 0.06f, 1.0f}, {0.0f, -1.0f, 0.0f}, 25, -4, 2, 0.12f, 0, Ease::InOut),
            K(0.47f, {0.02f, 1.32f, 0.80f}, {-0.04f, 0.02f, 1.0f}, {0.0f, -1.0f, 0.0f}, -18, 14, -3, 0.20f, 0, Ease::In),
            K(0.62f, {0.0f, 1.30f, 0.78f}, {-0.04f, 0.02f, 1.0f}, {0.0f, -1.0f, 0.0f}, -18, 14, -3, 0.18f, 0, Ease::Linear),
            GuardKey(1.0f),
        };
    }

    // Two-handed overhead chop.
    {
        AttackDef& a = m[kMoveOverhead];
        a.name       = "Overhead";
        a.kind       = AttackKind::Heavy;
        a.duration   = 1.10f;
        a.activeStart = 0.53f, a.activeEnd = 0.70f, a.chainOpen = 0.78f;
        a.lunge = 0.9f, a.lungeStart = 0.34f, a.lungeEnd = 0.68f;
        a.damage = 28.0f, a.staminaCost = 18.0f, a.guardBreak = true;
        a.hitStop = 0.11f, a.shake = 0.55f, a.hitDistance = 1.3f;
        a.keys = {
            GuardKey(0.0f),
            K(0.40f, {0.12f, 1.78f, -0.02f}, {0.05f, 0.60f, -0.80f}, {0.0f, 0.80f, 0.60f}, 10, -12, 2, 0.04f, 1, Ease::InOut),
            K(0.48f, {0.12f, 1.82f, -0.06f}, {0.05f, 0.50f, -0.86f}, {0.0f, 0.86f, 0.50f}, 12, -14, 2, 0.03f, 1, Ease::Out),
            K(0.58f, {0.02f, 1.55f, 0.50f}, {-0.04f, 0.75f, 0.66f}, {0.0f, -0.66f, 0.75f}, -5, 18, 0, 0.12f, 1, Ease::In),
            K(0.66f, {0.0f, 0.98f, 0.66f}, {-0.04f, -0.30f, 0.95f}, {0.0f, -0.95f, -0.30f}, -10, 30, 0, 0.24f, 1, Ease::Out),
            K(0.80f, {-0.02f, 0.84f, 0.50f}, {-0.05f, -0.70f, 0.70f}, {0.0f, -0.70f, -0.70f}, -8, 28, 0, 0.22f, 1, Ease::OutCubic),
            GuardKey(1.0f),
        };
    }

    // Two-handed diagonal slash.
    {
        AttackDef& a = m[kMoveHeavySlash];
        a.name       = "HeavySlash";
        a.kind       = AttackKind::Heavy;
        a.duration   = 1.05f;
        a.activeStart = 0.48f, a.activeEnd = 0.68f, a.chainOpen = 0.76f;
        a.lunge = 0.9f, a.lungeStart = 0.30f, a.lungeEnd = 0.64f;
        a.damage = 26.0f, a.staminaCost = 18.0f, a.guardBreak = true;
        a.hitStop = 0.1f, a.shake = 0.5f;
        a.keys = {
            GuardKey(0.0f),
            K(0.38f, {0.40f, 1.55f, -0.12f}, {0.45f, 0.55f, -0.70f}, {-0.40f, 0.50f, 0.75f}, 50, -6, 4, 0.10f, 1, Ease::InOut),
            K(0.55f, {0.05f, 1.25f, 0.58f}, {-0.65f, 0.20f, 0.73f}, {-0.60f, -0.60f, -0.30f}, 0, 14, -2, 0.20f, 1, Ease::In),
            K(0.68f, {-0.40f, 0.90f, 0.30f}, {-0.70f, -0.45f, -0.55f}, {-0.30f, -0.70f, 0.20f}, -50, 22, -6, 0.24f, 1, Ease::OutCubic),
            K(0.84f, {-0.15f, 0.98f, 0.34f}, {-0.30f, 0.20f, 0.90f}, {0.0f, -1.0f, 0.2f}, -15, 10, -2, 0.10f, 0.4f, Ease::InOut),
            GuardKey(1.0f),
        };
    }

    // Riposte after a perfect parry: a fast, deep forehand.
    {
        AttackDef& a = m[kMoveCounter];
        a            = m[kMoveForehand];
        a.name       = "Counter";
        a.duration   = 0.50f;
        a.damage     = 30.0f;
        a.lunge      = 0.6f;
        a.hitStop    = 0.12f;
        a.shake      = 0.5f;
    }

    for (auto& move : m) {
        for (auto& k : move.keys) k.edge = Orthonormal(k.edge, k.blade);
    }
    return m;
}

UpperPose FromKey(const SwordKey& k) {
    UpperPose p;
    p.grip    = k.grip;
    p.blade   = k.blade;
    p.edge    = Orthonormal(k.edge, k.blade);
    p.twoHand = k.twoHand;
    p.twist   = k.twist;
    p.bend    = k.bend;
    p.lean    = k.lean;
    p.crouch  = k.crouch;
    return p;
}

}  // namespace

UpperPose UpperPose::Blend(const UpperPose& a, const UpperPose& b, float t) {
    t = Clamp01(t);
    UpperPose r;
    r.grip       = glm::mix(a.grip, b.grip, t);
    glm::quat qa = glm::quat_cast(MakeFrame(a.blade, a.edge));
    glm::quat qb = glm::quat_cast(MakeFrame(b.blade, b.edge));
    glm::quat q  = glm::slerp(qa, qb, t);
    r.blade      = q * glm::vec3(1, 0, 0);
    r.edge       = q * glm::vec3(0, 1, 0);
    r.twoHand    = glm::mix(a.twoHand, b.twoHand, t);
    r.twist      = glm::mix(a.twist, b.twist, t);
    r.bend       = glm::mix(a.bend, b.bend, t);
    r.lean       = glm::mix(a.lean, b.lean, t);
    r.crouch     = glm::mix(a.crouch, b.crouch, t);
    r.leftReach  = glm::mix(a.leftReach, b.leftReach, t);
    return r;
}

UpperPose AttackDef::Sample(float t) const {
    t = Clamp01(t);
    if (keys.empty()) return GuardPose();
    size_t i = 0;
    while (i + 2 < keys.size() && t > keys[i + 1].t) ++i;
    const SwordKey& k1 = keys[i];
    const SwordKey& k2 = keys[std::min(i + 1, keys.size() - 1)];
    const SwordKey& k0 = keys[i > 0 ? i - 1 : 0];
    const SwordKey& k3 = keys[std::min(i + 2, keys.size() - 1)];

    float span = std::max(k2.t - k1.t, 1e-4f);
    float u    = ApplyEase(k2.ease, (t - k1.t) / span);

    constexpr float kTip = 0.9f;
    UpperPose       p;
    p.grip        = CatmullRom(k0.grip, k1.grip, k2.grip, k3.grip, u);
    glm::vec3 tip = CatmullRom(k0.grip + k0.blade * kTip, k1.grip + k1.blade * kTip, k2.grip + k2.blade * kTip,
                               k3.grip + k3.blade * kTip, u);
    p.blade       = SafeNormalize(tip - p.grip, k2.blade);
    p.edge        = Orthonormal(CatmullRom(k0.edge, k1.edge, k2.edge, k3.edge, u), p.blade);
    p.twoHand     = glm::mix(k1.twoHand, k2.twoHand, u);
    p.twist       = glm::mix(k1.twist, k2.twist, u);
    p.bend        = glm::mix(k1.bend, k2.bend, u);
    p.lean        = glm::mix(k1.lean, k2.lean, u);
    p.crouch      = glm::mix(k1.crouch, k2.crouch, u);
    return p;
}

float AttackDef::LungeProgress(float t) const {
    return ApplyEase(Ease::InOut, (t - lungeStart) / std::max(lungeEnd - lungeStart, 1e-4f));
}

float AttackDef::SpinProgress(float t) const {
    if (spin == 0.0f) return 0.0f;
    return ApplyEase(Ease::InOut, (t - spinStart) / std::max(spinEnd - spinStart, 1e-4f));
}

const AttackDef& GetMove(MoveId id) {
    static const std::array<AttackDef, kMoveCount> moves = BuildMoves();
    return moves[id];
}

UpperPose GuardPose() { return FromKey(GuardKey(0.0f)); }

UpperPose BlockPose() {
    return FromKey(K(0, {0.30f, 1.30f, 0.30f}, {-0.92f, 0.38f, 0.12f}, {0.0f, 0.0f, 1.0f}, 10, 4, 0, 0.12f));
}

UpperPose ParryPose(float t) {
    UpperPose deflect =
        FromKey(K(0, {0.50f, 1.40f, 0.18f}, {0.35f, 0.90f, 0.25f}, {0.90f, -0.30f, 0.30f}, 30, -4, 4, 0.10f));
    float w = t < 0.35f ? ApplyEase(Ease::OutCubic, t / 0.35f) : 1.0f - ApplyEase(Ease::InOut, (t - 0.35f) / 0.65f);
    return UpperPose::Blend(BlockPose(), deflect, w);
}

UpperPose RecoilPose() {
    UpperPose p = FromKey(K(0, {0.38f, 1.55f, -0.05f}, {0.40f, 0.80f, -0.45f}, {0.0f, 0.5f, 0.85f}, 25, -12, 4, 0.05f));
    p.leftReach = 0.6f;
    return p;
}

UpperPose StaggerPose(float side) {
    UpperPose p = FromKey(K(0, {0.45f, 1.05f, -0.05f}, {0.80f, -0.30f, -0.50f}, {0.0f, -0.5f, 0.8f}, 20 * side, -10,
                            8 * side, 0.15f));
    p.leftReach = 1.0f;
    return p;
}

UpperPose HitPose() {
    return FromKey(K(0, {0.25f, 0.98f, 0.20f}, {0.0f, 0.30f, 1.0f}, {0.0f, -1.0f, 0.3f}, 8, -6, 0, 0.10f));
}

UpperPose RunPose() {
    return FromKey(K(0, {0.30f, 0.98f, 0.10f}, {0.10f, -0.20f, 1.0f}, {0.0f, -1.0f, -0.2f}, 0, 10, 0, 0.04f));
}

UpperPose RollPose() {
    return FromKey(K(0, {0.18f, 0.80f, 0.30f}, {0.10f, -0.15f, -1.0f}, {0.0f, -1.0f, 0.15f}, 0, 30, 0, 0.30f));
}

UpperPose DodgePose(const glm::vec3& d) {
    UpperPose p = GuardPose();
    p.crouch    = 0.16f;
    p.bend      = 6.0f - 10.0f * glm::dot(d, kFwd);
    p.lean      = 12.0f * glm::dot(d, kRight);
    p.grip.y -= 0.04f;
    return p;
}

}  // namespace SwordDuel
