#include "Combat.h"

namespace SwordDuel {

float SegmentSegmentDistanceSq(const glm::vec3& p1, const glm::vec3& q1, const glm::vec3& p2, const glm::vec3& q2,
                               glm::vec3& c1, glm::vec3& c2) {
    // Ericson, Real-Time Collision Detection 5.1.9.
    glm::vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    float     a = glm::dot(d1, d1), e = glm::dot(d2, d2), f = glm::dot(d2, r);
    float     s = 0.0f, t = 0.0f;
    const float eps = 1e-8f;
    if (a <= eps && e <= eps) {
        c1 = p1;
        c2 = p2;
        return glm::dot(c1 - c2, c1 - c2);
    }
    if (a <= eps) {
        t = Clamp01(f / e);
    } else {
        float c = glm::dot(d1, r);
        if (e <= eps) {
            s = Clamp01(-c / a);
        } else {
            float b     = glm::dot(d1, d2);
            float denom = a * e - b * b;
            s           = denom != 0.0f ? Clamp01((b * f - c * e) / denom) : 0.0f;
            t           = (b * s + f) / e;
            if (t < 0.0f) {
                t = 0.0f;
                s = Clamp01(-c / a);
            } else if (t > 1.0f) {
                t = 1.0f;
                s = Clamp01((b - c) / a);
            }
        }
    }
    c1 = p1 + d1 * s;
    c2 = p2 + d2 * t;
    return glm::dot(c1 - c2, c1 - c2);
}

void ResolveSwing(Fighter& attacker, Fighter& defender, Rng& rng, std::vector<CombatEvent>& events) {
    if (!attacker.InActiveWindow() || attacker.HitConsumed() || defender.IsDead() || attacker.IsDead()) return;
    const AttackDef* move = attacker.CurrentMove();
    if (!move) return;

    glm::vec3 b0, t0, b1, t1;
    attacker.BladeSegment(b0, t0, true);
    attacker.BladeSegment(b1, t1, false);
    auto caps = defender.HurtCapsules();

    bool      contact = false;
    glm::vec3 point(0.0f), bladeA(0.0f), bladeB(0.0f);
    const int steps = 6;
    for (int k = 0; k <= steps && !contact; ++k) {
        float     s = float(k) / steps;
        glm::vec3 a = glm::mix(b0, b1, s), b = glm::mix(t0, t1, s);
        for (const auto& cap : caps) {
            glm::vec3 onBlade, onBody;
            float     d2 = SegmentSegmentDistanceSq(a, b, cap.a, cap.b, onBlade, onBody);
            if (d2 < cap.r * cap.r) {
                contact = true;
                point   = onBody + SafeNormalize(onBlade - onBody, kUp) * cap.r;
                bladeA  = a;
                bladeB  = b;
                break;
            }
        }
    }
    if (!contact) return;
    attacker.ConsumeHit();

    glm::vec3 push  = SafeNormalize(Flatten(defender.Position() - attacker.Position()), attacker.Forward());
    glm::vec3 swing = SafeNormalize(attacker.BladeTipVelocity(), push);
    CombatEvent ev;
    ev.attacker = &attacker;
    ev.defender = &defender;
    ev.point    = point;
    ev.dir      = SafeNormalize(swing * 0.6f + push * 0.4f, push);
    ev.heavy    = move->kind == AttackKind::Heavy;
    ev.hitStop  = move->hitStop;
    ev.shake    = move->shake;

    if (defender.IsInvulnerable()) {
        ev.type = CombatEvent::Type::Dodged;
        events.push_back(ev);
        return;
    }

    bool facing = glm::dot(defender.Forward(), -push) > std::cos(Radians(80.0f));
    if (defender.IsBlocking() && facing) {
        // Sparks where the two blades meet.
        glm::vec3 db, dt, onAtt, onDef;
        defender.BladeSegment(db, dt);
        float d2 = SegmentSegmentDistanceSq(bladeA, bladeB, db, dt, onAtt, onDef);
        ev.point = d2 < 0.35f * 0.35f ? (onAtt + onDef) * 0.5f : glm::mix(bladeA, bladeB, 0.55f);

        if (defender.IsPerfectParry()) {
            ev.type = CombatEvent::Type::Parry;
            defender.OnParrySuccess(push);
            attacker.OnAttackDeflected(true, -push);
        } else if (move->guardBreak) {
            ev.type   = CombatEvent::Type::GuardBreak;
            ev.damage = move->damage * 0.35f;
            defender.OnGuardBroken(push);
            defender.TakeHit(ev.damage, push, point, true, false);
            if (defender.IsDead()) ev.type = CombatEvent::Type::Kill;
        } else {
            ev.type = CombatEvent::Type::Block;
            defender.OnBlockedHit(push, 14.0f);
            attacker.OnAttackDeflected(false, -push);
        }
        events.push_back(ev);
        return;
    }

    float damage = move->damage * attacker.DamageScale() * rng.Range(0.9f, 1.1f);
    ev.crit      = rng.Chance(0.12f);
    if (ev.crit) damage *= 1.6f;
    if (defender.IsVulnerable()) damage *= 1.25f;
    ev.damage = damage;
    defender.TakeHit(damage, ev.dir, point, ev.heavy || ev.crit, true);
    ev.type = defender.IsDead() ? CombatEvent::Type::Kill : CombatEvent::Type::Hit;
    events.push_back(ev);
}

}  // namespace SwordDuel
