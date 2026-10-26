#include "EnemyBrain.h"

namespace SwordDuel {

void EnemyBrain::Reset(uint32_t seed) {
    rng_            = Rng(seed);
    mode_           = Mode::Approach;
    modeTimer_      = 0.0f;
    attackTimer_    = 1.2f;
    circleDir_      = 1.0f;
    circleSwitch_   = 1.5f;
    comboLeft_      = 0;
    pendingMove_    = -1;
    reacted_        = false;
    lastPlayerMove_ = -1;
    lastPlayerTime_ = 0.0f;
    blockUntil_     = 0.0f;
    blockAt_        = -1.0f;
    dodgeQueued_    = false;
    guardHold_      = 0.0f;
    time_           = 0.0f;
}

const char* EnemyBrain::Intent() const {
    switch (mode_) {
        case Mode::Approach: return "Approach";
        case Mode::Circle: return "Circle";
        case Mode::Attack: return "Attack";
        case Mode::Defend: return "Defend";
        case Mode::Evade: return "Evade";
        case Mode::Recover: return "Recover";
    }
    return "?";
}

FighterInput EnemyBrain::Think(float dt, const Fighter& self, const Fighter& player) {
    FighterInput in;
    in.lockOn = true;
    time_ += dt;
    modeTimer_ += dt;
    attackTimer_ -= dt;
    circleSwitch_ -= dt;
    guardHold_ -= dt;
    if (self.IsDead() || player.IsDead()) return in;

    glm::vec3 toP  = Flatten(player.Position() - self.Position());
    float     dist = glm::length(toP);
    glm::vec3 dirP = dist > 1e-3f ? toP / dist : self.Forward();
    glm::vec3 side = glm::cross(kUp, dirP);
    bool      free = self.State() == FighterState::Move || self.State() == FighterState::Block;

    // --- Read the player's swing ------------------------------------------------------------
    bool wantsBlock = time_ < blockUntil_;
    if (player.IsAttacking() && player.CurrentMove()) {
        const AttackDef& m      = *player.CurrentMove();
        int              pm     = player.CurrentMoveId();
        float            pt     = player.MoveTime();
        bool             newSwing = pm != lastPlayerMove_ || pt < lastPlayerTime_;
        lastPlayerMove_         = pm;
        lastPlayerTime_         = pt;
        if (newSwing) {
            reacted_     = false;
            dodgeQueued_ = false;
            blockAt_     = -1.0f;
        }
        if (!reacted_ && dist < 4.8f && free) {
            reacted_      = true;
            bool  heavy   = m.guardBreak;
            float dodgeP  = settings.dodgeChance + (heavy ? 0.45f : 0.0f);
            float r       = rng_.Float01();
            bool  guarded = self.IsBlocking();
            if (r < dodgeP) {
                dodgeQueued_ = true;
                dodgeAt_     = std::max(0.0f, m.activeStart - 0.14f / m.duration);
            } else if (!heavy && r < dodgeP + settings.parryChance) {
                // Perfect parry: raise the guard just before the blade arrives.
                blockAt_ = std::max(0.0f, m.activeStart - 0.09f / m.duration);
            } else if (!heavy && (guarded || r < dodgeP + settings.parryChance + settings.blockChance)) {
                blockAt_ = 0.0f;
            }
        }
        float elapsed = pt * m.duration;
        if (dodgeQueued_ && elapsed >= settings.reactionTime && pt >= dodgeAt_) {
            dodgeQueued_ = false;
            in.dodge     = true;
            in.move      = glm::normalize(side * circleDir_ - dirP * 0.35f);
            mode_        = Mode::Evade;
            modeTimer_   = 0.0f;
        }
        if (blockAt_ >= 0.0f && elapsed >= settings.reactionTime && pt >= blockAt_) {
            // Re-press the guard so the parry timer starts now.
            bool repress = blockAt_ > 0.0f && self.IsBlocking();
            blockUntil_  = time_ + std::max(0.0f, (m.activeEnd - pt) * m.duration) + 0.3f;
            blockAt_     = -1.0f;
            wantsBlock   = !repress;
        }
    } else {
        lastPlayerMove_ = -1;
        lastPlayerTime_ = 0.0f;
        reacted_        = false;
    }

    // --- Punish an opening ----------------------------------------------------------------
    if (player.IsVulnerable() && dist < 3.4f && free && pendingMove_ < 0 && !self.IsAttacking()) {
        mode_      = Mode::Attack;
        comboLeft_ = player.State() == FighterState::Stagger ? 1 : 2;
        pendingHeavy_ = player.State() == FighterState::Stagger;
        pendingMove_  = pendingHeavy_ ? kMoveOverhead : kMoveForehand;
        blockUntil_   = 0.0f;
        wantsBlock    = false;
    }

    // --- Behaviour modes --------------------------------------------------------------------
    switch (mode_) {
        case Mode::Approach: {
            in.move   = dirP;
            in.sprint = dist > 7.0f;
            if (dist < 3.3f) {
                mode_      = Mode::Circle;
                modeTimer_ = 0.0f;
            } else if (dist < 6.0f && attackTimer_ <= 0.0f && rng_.Chance(settings.aggression * dt * 1.5f)) {
                mode_         = Mode::Attack;
                comboLeft_    = 1;
                pendingMove_  = kMoveThrust;
                pendingHeavy_ = false;
            }
            break;
        }
        case Mode::Circle: {
            if (circleSwitch_ <= 0.0f) {
                circleDir_    = rng_.Chance(0.5f) ? -circleDir_ : circleDir_;
                circleSwitch_ = rng_.Range(1.2f, 2.8f);
                if (rng_.Chance(0.45f)) guardHold_ = rng_.Range(0.8f, 2.0f);
            }
            float approach = dist > 3.0f ? 0.45f : (dist < 2.1f ? -0.6f : 0.0f);
            in.move        = side * (circleDir_ * 0.6f) + dirP * approach;
            if (glm::length(in.move) > 1.0f) in.move = glm::normalize(in.move);
            if (guardHold_ > 0.0f && dist < 3.4f) wantsBlock = true;
            if (dist > 4.2f) {
                mode_ = Mode::Approach;
            } else if (attackTimer_ <= 0.0f) {
                mode_         = Mode::Attack;
                pendingHeavy_ = rng_.Chance(0.25f);
                comboLeft_    = pendingHeavy_ ? 1 + (rng_.Chance(0.3f) ? 1 : 0) : 1 + int(rng_.Range(0.0f, 2.99f));
                pendingMove_  = pendingHeavy_ ? kMoveOverhead : (dist > 2.9f ? kMoveThrust : kMoveForehand);
            }
            break;
        }
        case Mode::Attack: {
            wantsBlock = false;
            in.move    = dist > 2.2f ? dirP * 0.5f : glm::vec3(0.0f);
            if (pendingMove_ >= 0 && free) {
                if (pendingHeavy_) in.heavy = true;
                else in.light = true;
                in.forceMove = pendingMove_;
                pendingMove_ = -1;
                --comboLeft_;
            } else if (self.IsAttacking() && comboLeft_ > 0 && self.CurrentMove() &&
                       self.MoveTime() > self.CurrentMove()->chainOpen - 0.05f) {
                if (pendingHeavy_) in.heavy = true;
                else in.light = true;
                --comboLeft_;
            } else if (!self.IsAttacking() && comboLeft_ <= 0 && pendingMove_ < 0 && free) {
                mode_        = Mode::Recover;
                modeTimer_   = 0.0f;
                attackTimer_ = rng_.Range(0.9f, 2.4f) * (1.3f - settings.aggression);
            }
            break;
        }
        case Mode::Evade:
        case Mode::Defend: {
            if (modeTimer_ > 0.6f) {
                mode_ = Mode::Circle;
                // After surviving a swing, answer it half of the time.
                if (rng_.Chance(0.5f) && dist < 3.2f) {
                    mode_         = Mode::Attack;
                    comboLeft_    = 1 + (rng_.Chance(0.4f) ? 1 : 0);
                    pendingHeavy_ = false;
                    pendingMove_  = kMoveBackhand;
                }
            }
            break;
        }
        case Mode::Recover: {
            in.move = glm::normalize(-dirP * 0.6f + side * circleDir_ * 0.5f);
            if (rng_.Chance(0.5f * dt)) wantsBlock = true;
            if (modeTimer_ > 0.7f) {
                mode_      = Mode::Circle;
                modeTimer_ = 0.0f;
            }
            break;
        }
    }

    // Blocking right after absorbing a hit: counter-attack.
    if (wasBlocking_ && self.State() == FighterState::Move && player.State() == FighterState::Recoil) {
        mode_         = Mode::Attack;
        comboLeft_    = 1;
        pendingHeavy_ = false;
        pendingMove_  = kMoveForehand;
    }

    in.blockHeld = wantsBlock && mode_ != Mode::Attack;
    wasBlocking_ = self.IsBlocking();
    return in;
}

}  // namespace SwordDuel
