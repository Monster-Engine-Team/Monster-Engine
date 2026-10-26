#pragma once
/**
 * Combat - Resolves sword contact between two fighters.
 *
 * During a move's active window the blade is swept from last frame's pose to this
 * frame's pose (sub-stepped) against the defender's hurt capsules, so fast swings never
 * tunnel through. A contact then becomes a hit, a block, a perfect parry, a guard break
 * or a dodge depending on the defender's state and facing.
 */

#include <vector>

#include "../core/DuelMath.h"
#include "Fighter.h"

namespace SwordDuel {

struct CombatEvent {
    enum class Type { Hit, Kill, Block, Parry, GuardBreak, Dodged };
    Type      type     = Type::Hit;
    Fighter*  attacker = nullptr;
    Fighter*  defender = nullptr;
    glm::vec3 point{0.0f};
    glm::vec3 dir{0.0f};
    float     damage = 0.0f;
    bool      crit   = false;
    bool      heavy  = false;
    float     hitStop = 0.06f;
    float     shake   = 0.25f;
};

void ResolveSwing(Fighter& attacker, Fighter& defender, Rng& rng, std::vector<CombatEvent>& events);

// Squared distance between segments p1q1 and p2q2; c1/c2 receive the closest points.
float SegmentSegmentDistanceSq(const glm::vec3& p1, const glm::vec3& q1, const glm::vec3& p2, const glm::vec3& q2,
                               glm::vec3& c1, glm::vec3& c2);

}  // namespace SwordDuel
