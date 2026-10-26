#pragma once
/**
 * EnemyBrain - Duelist AI that produces FighterInput, exactly like a player would.
 *
 * It keeps a fencing distance and circles, closes in with gap closers, throws light
 * combos or committed heavy blows, and reads the player's wind-ups to block, parry
 * (raising the guard right before the blade lands) or dodge. Reaction times and odds
 * come from the difficulty settings.
 */

#include "../core/DuelMath.h"
#include "Fighter.h"

namespace SwordDuel {

struct BrainSettings {
    float blockChance   = 0.42f;
    float parryChance   = 0.30f;  // of the blocks, how many are timed perfectly
    float dodgeChance   = 0.20f;
    float aggression    = 0.55f;
    float reactionTime  = 0.16f;
};

class EnemyBrain {
   public:
    void Reset(uint32_t seed);
    FighterInput Think(float dt, const Fighter& self, const Fighter& player);
    const char*  Intent() const;

    BrainSettings settings;

   private:
    enum class Mode { Approach, Circle, Attack, Defend, Evade, Recover };

    Rng   rng_;
    Mode  mode_          = Mode::Approach;
    float modeTimer_     = 0.0f;
    float attackTimer_   = 1.0f;
    float circleDir_     = 1.0f;
    float circleSwitch_  = 1.5f;
    int   comboLeft_     = 0;
    int   pendingMove_   = -1;
    bool  pendingHeavy_  = false;
    bool  reacted_       = false;   // already decided how to answer the current player swing
    int   lastPlayerMove_ = -1;
    float lastPlayerTime_ = 0.0f;
    float blockUntil_    = 0.0f;
    float blockAt_       = -1.0f;   // player's normalised move time at which to raise the guard
    bool  dodgeQueued_   = false;
    float dodgeAt_       = -1.0f;
    float guardHold_     = 0.0f;
    bool  wasBlocking_   = false;
    float time_          = 0.0f;
};

}  // namespace SwordDuel
