#pragma once
/**
 * Fighter - One duelist: combat state machine, root motion and visuals.
 *
 * The fighter decides *what* the body should do (attack keys, guard, block, dodge, roll,
 * hit reactions) and hands that intent to the ProceduralAnimator, which decides *how*
 * the body does it. Player and enemy share this class; only their input source differs.
 */

#include <memory>
#include <string>
#include <vector>

#include "../anim/HumanoidRig.h"
#include "../anim/ProceduralAnimator.h"
#include "../anim/SwordMoves.h"
#include "../render/MeshBuilder.h"
#include "../render/Surfaces.h"
#include "../render/SwordTrail.h"
#include "engine/ecs/Entity.h"

namespace se {
class Scene;
class SkinnedModel;
}  // namespace se

namespace SwordDuel {

struct FighterLook {
    glm::vec3 body{0.55f}, trim{0.30f};
    bool      helmet    = false;
    bool      backSword = false;
};

struct FighterConfig {
    std::string name = "Fighter";
    float       height     = 1.82f;
    float       maxHealth  = 100.0f;
    float       maxStamina = 100.0f;
    float       walkSpeed  = 2.6f;
    float       runSpeed   = 5.2f;
    MoveId      gapCloser  = kMovePirouette;
    float       attackSpeed = 1.0f;  // < 1 telegraphs the wind-ups
    float       damageScale = 1.0f;
    FighterLook look;
};

struct FighterInput {
    glm::vec3 move{0.0f};  // world-space wish direction, length <= 1
    bool      sprint    = false;
    bool      light     = false;  // pressed this frame
    bool      heavy     = false;
    bool      blockHeld = false;
    bool      dodge     = false;
    bool      roll      = false;
    int       forceMove = -1;     // AI picks a specific move instead of the combo chain
    bool      lockOn    = true;
};

enum class FighterState { Move, Attack, Block, Parry, Dodge, Roll, Hit, Stagger, Recoil, Dead };

struct Capsule {
    glm::vec3 a, b;
    float     r;
};

class Fighter {
   public:
    bool Init(se::Scene& scene, const FighterConfig& config, const std::shared_ptr<se::SkinnedModel>& model,
              const Surfaces& surfaces, const SwordMeshes& sword, uint32_t seed);
    void Spawn(const glm::vec3& position, float yaw);
    void SetOpponent(Fighter* other) { opponent_ = other; }

    void Update(float dt, const FighterInput& input);
    void SyncVisuals(const glm::vec3& cameraPos);  // after Scene::OnUpdate

    // --- State ------------------------------------------------------------------------
    FighterState       State() const { return state_; }
    const char*        StateName() const;
    float              StateTime() const { return stateTime_; }
    bool               IsDead() const { return state_ == FighterState::Dead; }
    bool               IsAttacking() const { return state_ == FighterState::Attack; }
    bool               IsBlocking() const { return state_ == FighterState::Block || state_ == FighterState::Parry; }
    bool               IsInvulnerable() const;
    bool               IsPerfectParry() const;
    bool               IsVulnerable() const { return state_ == FighterState::Recoil || state_ == FighterState::Stagger; }
    const std::string& Name() const { return config_.name; }
    float              Health() const { return health_; }
    float              MaxHealth() const { return config_.maxHealth; }
    void               SetMaxHealth(float hp) { config_.maxHealth = hp; }
    float              Stamina() const { return stamina_; }
    float              MaxStamina() const { return config_.maxStamina; }
    glm::vec3          Position() const { return position_; }
    float              Yaw() const { return yaw_; }
    glm::vec3          Forward() const { return YawForward(yaw_); }
    glm::vec3          Velocity() const { return velocity_; }
    glm::vec3          BonePosition(int bone) const;
    glm::vec3          ChestPosition() const;
    glm::vec3          HeadPosition() const;
    float              DistanceTo(const Fighter& other) const { return glm::length(Flatten(other.position_ - position_)); }
    const HumanoidRig& Rig() const { return rig_; }

    // --- Attacks --------------------------------------------------------------------
    MoveId           CurrentMoveId() const { return moveId_; }
    const AttackDef* CurrentMove() const { return IsAttacking() ? &GetMove(moveId_) : nullptr; }
    float            MoveTime() const;  // normalised
    bool             InActiveWindow() const;
    bool             HitConsumed() const { return hitConsumed_; }
    void             ConsumeHit() { hitConsumed_ = true; }
    void             BladeSegment(glm::vec3& base, glm::vec3& tip, bool previous = false) const;
    glm::vec3        BladeTipVelocity() const;
    std::vector<Capsule> HurtCapsules() const;

    // --- Combat events -------------------------------------------------------------
    void TakeHit(float damage, const glm::vec3& dir, const glm::vec3& point, bool heavy, bool react = true);
    float DamageScale() const { return config_.damageScale; }
    void OnBlockedHit(const glm::vec3& dir, float staminaCost);
    void OnGuardBroken(const glm::vec3& dir);
    void OnParrySuccess(const glm::vec3& dir);
    void OnAttackDeflected(bool parried, const glm::vec3& dir);
    void PushBy(const glm::vec3& delta) { position_ += Flatten(delta); }
    void ClampToArena(float radius);
    float LastHitTime() const { return lastHitTime_; }

    int ConsumeFootsteps() { return animator_.ConsumeFootsteps(); }

   private:
    struct Attachment {
        se::Entity entity;
        int        bone = -1;
        glm::mat4  offset{1.0f};
    };
    struct DroppedSword {
        bool      active = false;
        glm::vec3 a{0.0f}, b{0.0f}, pa{0.0f}, pb{0.0f};  // grip and tip, current and previous
        glm::vec3 edge{kFwd};
    };

    void SetState(FighterState state, float blendTime);
    bool TryStartAction(const FighterInput& input, bool allowBlock);
    void StartAttack(MoveId id);
    void StartDodge(const glm::vec3& dir);
    void StartRoll(const glm::vec3& dir);
    void TurnTowards(float targetYaw, float sharpness, float dt);
    bool HasTarget() const;
    float YawToOpponent() const;
    MoveId NextLight() const;
    MoveId NextHeavy() const;
    void   UpdateDroppedSword(float dt);
    void   Die(const glm::vec3& impulse, const glm::vec3& point);
    glm::mat4 SwordWorld() const;
    glm::mat4 CharWorld() const;
    void AddAttachment(se::Entity entity, int bone, const glm::mat4& charSpaceBind);

    FighterConfig config_;
    Fighter*      opponent_ = nullptr;

    HumanoidRig                       rig_;
    ProceduralAnimator                animator_;
    std::shared_ptr<se::SkinnedModel> model_;
    se::Entity                        visual_;
    std::vector<se::Entity>           swordParts_;
    std::vector<Attachment>           attachments_;
    DroppedSword                      dropped_;
    SwordTrail                        trail_;

    // Gameplay state.
    FighterState state_     = FighterState::Move;
    float        stateTime_ = 0.0f;
    float        time_      = 0.0f;
    glm::vec3    position_{0.0f};
    glm::vec3    velocity_{0.0f};
    glm::vec3    pushVel_{0.0f};
    float        yaw_       = 0.0f;
    float        renderYaw_ = 0.0f;
    float        health_    = 100.0f;
    float        stamina_   = 100.0f;
    float        staminaDelay_ = 0.0f;
    float        lastHitTime_  = -10.0f;
    bool         lockOn_       = true;
    bool         sprinting_    = false;

    // Input buffering.
    float lightBuffer_ = 0.0f, heavyBuffer_ = 0.0f, dodgeBuffer_ = 0.0f, rollBuffer_ = 0.0f;
    int   forcedMove_  = -1;
    bool  blockHeldPrev_ = false;
    float blockPressTime_ = -10.0f;

    // Current action.
    MoveId    moveId_      = kMoveForehand;
    float     moveTimer_   = 0.0f;
    bool      hitConsumed_ = false;
    float     lungeDistance_ = 0.0f, lungeDone_ = 0.0f;
    glm::vec3 actionDir_{0.0f};
    float     actionDistance_ = 0.0f, actionDone_ = 0.0f, actionDuration_ = 0.5f;
    float     staggerSide_ = 1.0f;

    // Pose blending between actions.
    UpperPose upper_;
    UpperPose blendFrom_;
    float     blendTime_ = 0.0f, blendDuration_ = 0.0f;

    // Blade sweep history (world space).
    glm::vec3 bladeBase_{0.0f}, bladeTip_{0.0f}, prevBladeBase_{0.0f}, prevBladeTip_{0.0f};
    float     lastDt_ = 1.0f / 60.0f;
};

}  // namespace SwordDuel
