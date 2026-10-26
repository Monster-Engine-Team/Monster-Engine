// TextureMaterial is how skinned meshes get their base colour in this renderer.
#pragma warning(disable : 4996)

#include "Fighter.h"

#include "engine/Log.h"
#include "engine/animation/SkinnedModel.h"
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/renderer/TextureMaterial.h"

namespace SwordDuel {

namespace {

constexpr float kSwordGuardY = 0.10f;
constexpr float kSwordTipY   = 1.02f;
constexpr float kParryWindow = 0.25f;

glm::mat4 FrameMatrix(const glm::vec3& origin, const glm::vec3& yAxis, const glm::vec3& zHint) {
    glm::vec3 y = glm::normalize(yAxis);
    glm::vec3 z = SafeNormalize(zHint - y * glm::dot(zHint, y), glm::cross(y, kRight));
    glm::vec3 x = glm::cross(y, z);
    glm::mat4 m(1.0f);
    m[0] = glm::vec4(x, 0.0f);
    m[1] = glm::vec4(y, 0.0f);
    m[2] = glm::vec4(z, 0.0f);
    m[3] = glm::vec4(origin, 1.0f);
    return m;
}

}  // namespace

bool Fighter::Init(se::Scene& scene, const FighterConfig& config, const std::shared_ptr<se::SkinnedModel>& model,
                   const Surfaces& surfaces, const SwordMeshes& sword, uint32_t seed) {
    config_ = config;
    model_  = model;
    if (!model_ || !model_->HasSkeleton()) {
        SE_LOG_ERROR("[Fighter] '{}': model has no skeleton", config_.name);
        return false;
    }
    if (!rig_.Build(*model_->GetModelData(), config_.height)) return false;
    animator_.Init(&rig_, seed);

    // Each fighter owns its model instance, so the tint below is per fighter.
    int index = 0;
    for (auto& mesh : model_->GetMeshes()) {
        mesh.SetMaterialInstance(nullptr);
        auto tm = mesh.GetMaterial();
        if (!tm) {
            tm = std::make_shared<se::TextureMaterial>();
            mesh.SetMaterial(tm);
        }
        glm::vec3 color     = index == 0 ? config_.look.body : config_.look.trim;
        tm->BaseColor       = glm::vec4(color, 1.0f);
        tm->RoughnessFactor = 0.62f;
        tm->MetallicFactor  = 0.05f;
        ++index;
    }

    visual_ = scene.CreateEntity(config_.name);
    visual_.AddComponent<se::SkinnedModelComponent>(model_);
    auto& anim = visual_.AddComponent<se::AnimatorComponent>();
    anim.Init(model_->GetModelData());

    swordParts_.push_back(
        surfaces.Spawn(scene, config_.name + "_Blade", sword.blade, {{0.80f, 0.82f, 0.86f}, 0.95f, 0.22f}));
    swordParts_.push_back(
        surfaces.Spawn(scene, config_.name + "_Hilt", sword.hilt, {{0.22f, 0.20f, 0.18f}, 0.85f, 0.4f}));
    swordParts_.push_back(
        surfaces.Spawn(scene, config_.name + "_Grip", sword.grip, {{0.20f, 0.11f, 0.06f}, 0.0f, 0.8f}));

    trail_.Init(scene, surfaces, {{0.9f, 0.92f, 1.0f}, 0.0f, 0.3f, {3.2f, 3.3f, 3.8f}});

    const auto& j = rig_.GetJoints();
    if (config_.look.helmet) {
        MeshBuilder helmet;
        helmet.Dome({0.0f, 0.0f, 0.0f}, {0.125f, 0.15f, 0.14f}, 18, 7);           // kettle-hat crown
        helmet.Cylinder({0.0f, -0.014f, 0.0f}, 0.016f, 0.205f, 0.185f, 20);   // wide brim
        helmet.Box({0.0f, 0.13f, 0.0f}, {0.008f, 0.025f, 0.10f});             // riveted ridge
        se::Entity e = surfaces.Spawn(scene, config_.name + "_Helmet", helmet.Build(), {{0.30f, 0.29f, 0.27f}, 0.8f, 0.45f});
        glm::vec3 headTop = rig_.BindPos(j.head) + CharVec(0.0f, 0.085f, 0.0f);
        AddAttachment(e, j.head, FrameMatrix(headTop, kUp, kFwd));
    }
    if (config_.look.backSword) {
        MeshBuilder scabbard;
        scabbard.Box({0.0f, 0.56f, 0.0f}, {0.016f, 0.47f, 0.036f});
        scabbard.Box({0.0f, 1.03f, 0.0f}, {0.018f, 0.012f, 0.038f});
        SurfaceDesc leather{{0.12f, 0.08f, 0.05f}, 0.0f, 0.7f};
        SurfaceDesc silver{{0.70f, 0.70f, 0.74f}, 0.9f, 0.3f};
        glm::vec3   chest  = rig_.BindPos(j.chest);
        glm::vec3   origin = CharVec(0.19f, chest.y + 0.20f, -0.14f);
        glm::mat4   frame  = FrameMatrix(origin, CharDir(-0.42f, -1.0f, 0.0f), glm::cross(CharDir(-0.42f, -1.0f, 0.0f), kFwd));
        AddAttachment(surfaces.Spawn(scene, config_.name + "_Scabbard", scabbard.Build(), leather), j.chest, frame);
        AddAttachment(surfaces.Spawn(scene, config_.name + "_BackHilt", sword.hilt, silver), j.chest, frame);
        AddAttachment(surfaces.Spawn(scene, config_.name + "_BackGrip", sword.grip, leather), j.chest, frame);
    }
    return true;
}

void Fighter::AddAttachment(se::Entity entity, int bone, const glm::mat4& charSpaceBind) {
    attachments_.push_back({entity, bone, glm::inverse(rig_.BindMatrix(bone)) * charSpaceBind});
}

void Fighter::Spawn(const glm::vec3& position, float yaw) {
    position_ = Flatten(position);
    yaw_ = renderYaw_ = yaw;
    velocity_ = pushVel_ = glm::vec3(0.0f);
    health_           = config_.maxHealth;
    stamina_          = config_.maxStamina;
    staminaDelay_     = 0.0f;
    lastHitTime_      = -10.0f;
    state_            = FighterState::Move;
    stateTime_        = 0.0f;
    lightBuffer_ = heavyBuffer_ = dodgeBuffer_ = rollBuffer_ = 0.0f;
    forcedMove_       = -1;
    hitConsumed_      = false;
    dropped_.active   = false;
    trail_.Clear();
    upper_ = blendFrom_ = GuardPose();
    blendTime_ = blendDuration_ = 0.0f;

    animator_.Reset(position_, yaw_);
    LocomotionInput li;
    li.rootPos = position_;
    li.rootYaw = yaw_;
    animator_.Update(1.0f / 60.0f, li, upper_);
    auto& anim = visual_.GetComponent<se::AnimatorComponent>();
    if (anim.animator) rig_.WriteTo(*anim.animator);

    auto& tc = visual_.GetComponent<se::TransformComponent>();
    tc.SetPosition(position_);
    tc.SetRotation({0.0f, Degrees(renderYaw_), 0.0f});

    glm::mat4 sw   = SwordWorld();
    bladeBase_     = glm::vec3(sw * glm::vec4(0, kSwordGuardY, 0, 1));
    bladeTip_      = glm::vec3(sw * glm::vec4(0, kSwordTipY, 0, 1));
    prevBladeBase_ = bladeBase_;
    prevBladeTip_  = bladeTip_;
}

const char* Fighter::StateName() const {
    switch (state_) {
        case FighterState::Move: return "Move";
        case FighterState::Attack: return GetMove(moveId_).name;
        case FighterState::Block: return "Block";
        case FighterState::Parry: return "Parry";
        case FighterState::Dodge: return "Dodge";
        case FighterState::Roll: return "Roll";
        case FighterState::Hit: return "Hit";
        case FighterState::Stagger: return "Stagger";
        case FighterState::Recoil: return "Recoil";
        case FighterState::Dead: return "Dead";
    }
    return "?";
}

bool Fighter::IsInvulnerable() const {
    switch (state_) {
        case FighterState::Dodge: return stateTime_ > 0.02f && stateTime_ < 0.32f;
        case FighterState::Roll: return stateTime_ > 0.05f && stateTime_ < 0.60f;
        case FighterState::Dead: return true;
        default: return false;
    }
}

bool Fighter::IsPerfectParry() const { return IsBlocking() && (time_ - blockPressTime_) <= kParryWindow; }

float Fighter::MoveTime() const {
    if (!IsAttacking()) return 0.0f;
    return moveTimer_ / GetMove(moveId_).duration;
}

bool Fighter::InActiveWindow() const { return IsAttacking() && GetMove(moveId_).IsActive(MoveTime()); }

bool Fighter::HasTarget() const {
    return lockOn_ && opponent_ && !opponent_->IsDead() && DistanceTo(*opponent_) < 25.0f;
}

float Fighter::YawToOpponent() const { return YawFromDirection(opponent_->position_ - position_); }

void Fighter::TurnTowards(float targetYaw, float sharpness, float dt) {
    yaw_ = WrapAngle(yaw_ + WrapAngle(targetYaw - yaw_) * Damp(sharpness, dt));
}

void Fighter::SetState(FighterState state, float blendTime) {
    blendFrom_     = upper_;
    blendTime_     = 0.0f;
    blendDuration_ = blendTime;
    state_         = state;
    stateTime_     = 0.0f;
}

MoveId Fighter::NextLight() const {
    if (IsAttacking()) {
        switch (moveId_) {
            case kMoveForehand: return kMoveBackhand;
            case kMoveBackhand: return kMovePirouette;
            case kMoveThrust:
            case kMoveCounter: return kMoveBackhand;
            default: return kMoveForehand;
        }
    }
    if (HasTarget()) {
        float d = DistanceTo(*opponent_);
        if (d > 3.2f && d < 7.0f) return config_.gapCloser;
    }
    return kMoveForehand;
}

MoveId Fighter::NextHeavy() const {
    if (IsAttacking() && moveId_ == kMoveOverhead) return kMoveHeavySlash;
    return kMoveOverhead;
}

bool Fighter::TryStartAction(const FighterInput& input, bool allowBlock) {
    if (dodgeBuffer_ > 0.0f && stamina_ >= 10.0f) {
        dodgeBuffer_ = 0.0f;
        StartDodge(input.move);
        return true;
    }
    if (rollBuffer_ > 0.0f && stamina_ >= 15.0f) {
        rollBuffer_ = 0.0f;
        StartRoll(input.move);
        return true;
    }
    if (heavyBuffer_ > 0.0f) {
        heavyBuffer_ = 0.0f;
        StartAttack(forcedMove_ >= 0 ? static_cast<MoveId>(forcedMove_) : NextHeavy());
        forcedMove_ = -1;
        return true;
    }
    if (lightBuffer_ > 0.0f) {
        lightBuffer_ = 0.0f;
        StartAttack(forcedMove_ >= 0 ? static_cast<MoveId>(forcedMove_) : NextLight());
        forcedMove_ = -1;
        return true;
    }
    if (allowBlock && input.blockHeld) {
        SetState(FighterState::Block, 0.12f);
        return true;
    }
    return false;
}

void Fighter::StartAttack(MoveId id) {
    const AttackDef& m       = GetMove(id);
    bool             chained = IsAttacking();
    SetState(FighterState::Attack, chained ? 0.16f : 0.07f);
    moveId_      = id;
    moveTimer_   = 0.0f;
    hitConsumed_ = false;
    lungeDone_   = 0.0f;
    if (HasTarget()) {
        float d        = DistanceTo(*opponent_);
        lungeDistance_ = d < 7.0f ? std::clamp(d - m.hitDistance, 0.0f, m.lunge * 1.4f) : m.lunge * 0.6f;
    } else {
        lungeDistance_ = m.lunge * 0.6f;
    }
    if (m.staminaCost > 0.0f) {
        stamina_      = std::max(0.0f, stamina_ - m.staminaCost);
        staminaDelay_ = 0.9f;
    }
}

void Fighter::StartDodge(const glm::vec3& dir) {
    glm::vec3 d = Flatten(dir);
    d           = glm::length(d) < 0.2f ? -Forward() : glm::normalize(d);
    SetState(FighterState::Dodge, 0.08f);
    actionDir_      = d;
    actionDistance_ = 2.4f;
    actionDone_     = 0.0f;
    actionDuration_ = 0.46f;
    velocity_       = glm::vec3(0.0f);
    stamina_ -= 10.0f;
    staminaDelay_ = 0.7f;
}

void Fighter::StartRoll(const glm::vec3& dir) {
    glm::vec3 d = Flatten(dir);
    d           = glm::length(d) < 0.2f ? Forward() : glm::normalize(d);
    SetState(FighterState::Roll, 0.1f);
    actionDir_      = d;
    actionDistance_ = 4.2f;
    actionDone_     = 0.0f;
    actionDuration_ = 0.82f;
    velocity_       = glm::vec3(0.0f);
    stamina_ -= 15.0f;
    staminaDelay_ = 0.8f;
}

void Fighter::Update(float dt, const FighterInput& input) {
    lastDt_ = dt;
    time_ += dt;
    stateTime_ += dt;
    lockOn_ = input.lockOn;

    if (!IsDead()) {
        lightBuffer_ = input.light ? 0.4f : std::max(0.0f, lightBuffer_ - dt);
        heavyBuffer_ = input.heavy ? 0.4f : std::max(0.0f, heavyBuffer_ - dt);
        dodgeBuffer_ = input.dodge ? 0.25f : std::max(0.0f, dodgeBuffer_ - dt);
        rollBuffer_  = input.roll ? 0.25f : std::max(0.0f, rollBuffer_ - dt);
        if (input.light || input.heavy) forcedMove_ = input.forceMove;
        if (input.blockHeld && !blockHeldPrev_) blockPressTime_ = time_;
        blockHeldPrev_ = input.blockHeld;

        staminaDelay_ -= dt;
        if (staminaDelay_ <= 0.0f) {
            stamina_ = std::min(config_.maxStamina, stamina_ + dt * (IsBlocking() ? 12.0f : 26.0f));
        }
    }

    LocomotionInput li;
    li.hasLookTarget = HasTarget();
    if (li.hasLookTarget) li.lookTarget = opponent_->HeadPosition();
    UpperPose target     = GuardPose();
    float     spinOffset = 0.0f;
    sprinting_           = false;

    switch (state_) {
        case FighterState::Move: {
            if (TryStartAction(input, true)) break;
            sprinting_     = input.sprint && glm::length(input.move) > 0.3f;
            float     speed = sprinting_ ? config_.runSpeed : config_.walkSpeed;
            glm::vec3 wish  = Flatten(input.move) * speed;
            velocity_       = glm::mix(velocity_, wish, Damp(sprinting_ ? 5.0f : 9.0f, dt));
            position_ += velocity_ * dt;
            if (HasTarget() && !sprinting_) TurnTowards(YawToOpponent(), 9.0f, dt);
            else if (glm::length(input.move) > 0.1f) TurnTowards(YawFromDirection(input.move), 8.0f, dt);
            float run   = SmoothStep(3.0f, 4.6f, glm::length(velocity_));
            target      = UpperPose::Blend(GuardPose(), RunPose(), run);
            li.idleSway = 1.0f - run;
            break;
        }
        case FighterState::Block: {
            if (!input.blockHeld) {
                SetState(FighterState::Move, 0.15f);
                break;
            }
            if (TryStartAction(input, false)) break;
            velocity_ = glm::mix(velocity_, Flatten(input.move) * (config_.walkSpeed * 0.5f), Damp(9.0f, dt));
            position_ += velocity_ * dt;
            if (HasTarget()) TurnTowards(YawToOpponent(), 12.0f, dt);
            target      = BlockPose();
            li.idleSway = 0.3f;
            break;
        }
        case FighterState::Parry: {
            const float duration = 0.42f;
            if (lightBuffer_ > 0.0f && stateTime_ > 0.06f) {
                lightBuffer_ = 0.0f;
                StartAttack(kMoveCounter);
                break;
            }
            if (HasTarget()) TurnTowards(YawToOpponent(), 12.0f, dt);
            velocity_ = glm::mix(velocity_, glm::vec3(0.0f), Damp(10.0f, dt));
            position_ += velocity_ * dt;
            target = ParryPose(stateTime_ / duration);
            if (stateTime_ >= duration) SetState(input.blockHeld ? FighterState::Block : FighterState::Move, 0.12f);
            break;
        }
        case FighterState::Attack: {
            const AttackDef& m = GetMove(moveId_);
            moveTimer_ += dt * config_.attackSpeed;
            float t = moveTimer_ / m.duration;
            if (HasTarget()) {
                if (t < m.activeStart) TurnTowards(YawToOpponent(), 12.0f, dt);
                else if (t < m.activeEnd) TurnTowards(YawToOpponent(), 2.5f, dt);
            }
            float lp   = m.LungeProgress(t);
            float step = (lp - lungeDone_) * lungeDistance_;
            lungeDone_ = lp;
            if (opponent_ && !opponent_->IsDead() && DistanceTo(*opponent_) < 0.95f) step = std::min(step, 0.0f);
            position_ += Forward() * step;
            velocity_   = Forward() * (step / dt);
            spinOffset  = -Radians(m.spin * m.SpinProgress(t));
            li.pivotFeet = m.spin != 0.0f && t > m.spinStart - 0.04f && t < m.spinEnd + 0.04f;
            li.idleSway  = 0.0f;
            target       = m.Sample(t);

            if (t >= m.chainOpen) {
                if ((dodgeBuffer_ > 0.0f || rollBuffer_ > 0.0f) && TryStartAction(input, false)) break;
                if (lightBuffer_ > 0.0f || heavyBuffer_ > 0.0f) {
                    bool heavy = heavyBuffer_ > 0.0f;
                    lightBuffer_ = heavyBuffer_ = 0.0f;
                    MoveId next  = forcedMove_ >= 0 ? static_cast<MoveId>(forcedMove_) : (heavy ? NextHeavy() : NextLight());
                    forcedMove_  = -1;
                    StartAttack(next);
                    break;
                }
            }
            if (t >= 1.0f) SetState(input.blockHeld ? FighterState::Block : FighterState::Move, 0.2f);
            break;
        }
        case FighterState::Dodge: {
            float t     = stateTime_ / actionDuration_;
            float p     = ApplyEase(Ease::OutCubic, std::min(t / 0.8f, 1.0f));
            float step  = (p - actionDone_) * actionDistance_;
            actionDone_ = p;
            position_ += actionDir_ * step;
            velocity_ = actionDir_ * (step / dt);
            if (HasTarget()) TurnTowards(YawToOpponent(), 10.0f, dt);
            li.hop       = std::sin(kPi * Clamp01(t / 0.7f)) * 0.10f;
            li.pivotFeet = t < 0.7f;
            li.idleSway  = 0.0f;
            target       = DodgePose(glm::inverse(YawRotation(yaw_)) * actionDir_);
            if (t >= 1.0f) SetState(FighterState::Move, 0.15f);
            break;
        }
        case FighterState::Roll: {
            float t     = stateTime_ / actionDuration_;
            float p     = ApplyEase(Ease::InOut, Clamp01((t - 0.04f) / 0.82f));
            float step  = (p - actionDone_) * actionDistance_;
            actionDone_ = p;
            position_ += actionDir_ * step;
            velocity_ = actionDir_ * (step / dt);
            TurnTowards(YawFromDirection(actionDir_), t < 0.2f ? 22.0f : 6.0f, dt);
            float tuck       = SmoothStep(0.0f, 0.16f, t) * (1.0f - SmoothStep(0.72f, 0.95f, t));
            li.rollTuck      = tuck;
            li.rollAngle     = 360.0f * ApplyEase(Ease::InOut, Clamp01((t - 0.12f) / 0.6f));
            li.pivotFeet     = tuck > 0.25f;
            li.hasLookTarget = false;
            li.idleSway      = 0.0f;
            target           = UpperPose::Blend(GuardPose(), RollPose(), tuck);
            if (t >= 1.0f) SetState(FighterState::Move, 0.2f);
            break;
        }
        case FighterState::Hit:
        case FighterState::Stagger:
        case FighterState::Recoil: {
            float duration = state_ == FighterState::Hit ? 0.42f : actionDuration_;
            velocity_      = glm::mix(velocity_, glm::vec3(0.0f), Damp(8.0f, dt));
            position_ += velocity_ * dt;
            if (state_ == FighterState::Hit) target = HitPose();
            else if (state_ == FighterState::Stagger) target = StaggerPose(staggerSide_);
            else target = RecoilPose();
            li.idleSway = 0.0f;
            if (stateTime_ >= duration) SetState(FighterState::Move, 0.25f);
            break;
        }
        case FighterState::Dead: break;
    }

    if (!IsDead()) {
        if (blendTime_ < blendDuration_) {
            blendTime_ += dt;
            upper_ = UpperPose::Blend(blendFrom_, target, ApplyEase(Ease::InOut, blendTime_ / blendDuration_));
        } else {
            upper_ = target;
        }
        position_ += pushVel_ * dt;
        pushVel_ *= std::exp(-7.0f * dt);
        renderYaw_ = yaw_ + spinOffset;
    }

    li.rootPos  = position_;
    li.rootYaw  = renderYaw_;
    li.velocity = velocity_ + pushVel_;
    li.breathRate = 1.0f + 1.2f * (1.0f - stamina_ / config_.maxStamina);
    animator_.Update(dt, li, upper_);
    auto& anim = visual_.GetComponent<se::AnimatorComponent>();
    if (anim.animator) rig_.WriteTo(*anim.animator);

    auto& tc = visual_.GetComponent<se::TransformComponent>();
    tc.SetPosition(position_);
    tc.SetRotation({0.0f, Degrees(renderYaw_), 0.0f});

    if (dropped_.active) UpdateDroppedSword(dt);
    prevBladeBase_ = bladeBase_;
    prevBladeTip_  = bladeTip_;
    glm::mat4 sw   = SwordWorld();
    bladeBase_     = glm::vec3(sw * glm::vec4(0, kSwordGuardY, 0, 1));
    bladeTip_      = glm::vec3(sw * glm::vec4(0, kSwordTipY, 0, 1));

    bool trail = false;
    if (IsAttacking()) {
        const AttackDef& m = GetMove(moveId_);
        float            t = MoveTime();
        trail              = t > m.activeStart - 0.1f && t < m.activeEnd + 0.04f;
    }
    trail_.Update(dt, bladeBase_, bladeTip_, trail);
}

glm::mat4 Fighter::CharWorld() const {
    glm::mat4 m = glm::toMat4(YawRotation(renderYaw_));
    m[3]        = glm::vec4(position_, 1.0f);
    return m;
}

glm::mat4 Fighter::SwordWorld() const {
    if (dropped_.active) return FrameMatrix(dropped_.a, dropped_.b - dropped_.a, dropped_.edge);
    return CharWorld() * rig_.SwordMatrix(kRightSide);
}

void Fighter::SyncVisuals(const glm::vec3& cameraPos) {
    glm::mat4 sw = SwordWorld();
    for (auto& e : swordParts_) SetWorldMatrix(e, sw);
    glm::mat4 cw = CharWorld();
    for (auto& a : attachments_) SetWorldMatrix(a.entity, cw * rig_.BoneMatrix(a.bone) * a.offset);
    trail_.Sync(cameraPos);
}

glm::vec3 Fighter::BonePosition(int bone) const { return position_ + YawRotation(renderYaw_) * rig_.BonePos(bone); }
glm::vec3 Fighter::ChestPosition() const { return BonePosition(rig_.GetJoints().chest); }
glm::vec3 Fighter::HeadPosition() const { return BonePosition(rig_.GetJoints().head) + kUp * 0.08f; }

void Fighter::BladeSegment(glm::vec3& base, glm::vec3& tip, bool previous) const {
    base = previous ? prevBladeBase_ : bladeBase_;
    tip  = previous ? prevBladeTip_ : bladeTip_;
}

glm::vec3 Fighter::BladeTipVelocity() const { return (bladeTip_ - prevBladeTip_) / std::max(lastDt_, 1e-4f); }

std::vector<Capsule> Fighter::HurtCapsules() const {
    const auto&          j = rig_.GetJoints();
    std::vector<Capsule> caps;
    caps.reserve(11);
    caps.push_back({BonePosition(j.pelvis), BonePosition(j.chest), 0.16f});
    glm::vec3 head = HeadPosition();
    caps.push_back({head, head, 0.12f});
    for (int s = 0; s < 2; ++s) {
        caps.push_back({BonePosition(j.upperArm[s]), BonePosition(j.lowerArm[s]), 0.055f});
        caps.push_back({BonePosition(j.lowerArm[s]), BonePosition(j.hand[s]), 0.045f});
        caps.push_back({BonePosition(j.thigh[s]), BonePosition(j.calf[s]), 0.085f});
        caps.push_back({BonePosition(j.calf[s]), BonePosition(j.foot[s]), 0.065f});
    }
    return caps;
}

void Fighter::TakeHit(float damage, const glm::vec3& dir, const glm::vec3& point, bool heavy, bool react) {
    if (IsDead()) return;
    health_      = std::max(0.0f, health_ - damage);
    lastHitTime_ = time_;
    animator_.AddHitImpulse(dir, heavy ? 1.5f : 0.9f);
    if (health_ <= 0.0f) {
        Die(Flatten(dir) * (heavy ? 5.0f : 3.5f) + kUp * 1.2f, point);
        return;
    }
    if (!react) return;
    pushVel_ += Flatten(dir) * (heavy ? 5.0f : 2.4f);
    const AttackDef& m = GetMove(moveId_);
    bool armored = IsAttacking() && m.kind == AttackKind::Heavy && MoveTime() > 0.4f && MoveTime() < m.activeEnd;
    if (armored) return;
    glm::vec3 right = YawRotation(yaw_) * kRight;
    staggerSide_    = glm::dot(dir, right) > 0.0f ? 1.0f : -1.0f;
    velocity_       = glm::vec3(0.0f);
    if (heavy) {
        SetState(FighterState::Stagger, 0.06f);
        actionDuration_ = 0.95f;
    } else {
        SetState(FighterState::Hit, 0.05f);
    }
}

void Fighter::OnBlockedHit(const glm::vec3& dir, float staminaCost) {
    stamina_ -= staminaCost;
    staminaDelay_ = 0.8f;
    if (stamina_ < 0.0f) {
        OnGuardBroken(dir);
        return;
    }
    glm::vec3 local = glm::inverse(YawRotation(renderYaw_)) * dir;
    animator_.AddSwordImpulse(local * 1.3f + kUp * 0.4f);
    animator_.AddHitImpulse(dir, 0.3f);
    pushVel_ += Flatten(dir) * 1.6f;
}

void Fighter::OnGuardBroken(const glm::vec3& dir) {
    stamina_ = 0.0f;
    SetState(FighterState::Stagger, 0.06f);
    actionDuration_ = 1.1f;
    staggerSide_    = 1.0f;
    pushVel_ += Flatten(dir) * 4.0f;
    animator_.AddHitImpulse(dir, 1.2f);
}

void Fighter::OnParrySuccess(const glm::vec3& dir) {
    SetState(FighterState::Parry, 0.05f);
    pushVel_ += Flatten(dir) * 0.8f;
    animator_.AddSwordImpulse(CharVec(0.8f, 1.0f, 0.0f));
}

void Fighter::OnAttackDeflected(bool parried, const glm::vec3& dir) {
    SetState(FighterState::Recoil, 0.06f);
    actionDuration_ = parried ? 1.25f : 0.5f;
    velocity_       = glm::vec3(0.0f);
    pushVel_ += Flatten(dir) * (parried ? 3.2f : 1.8f);
    animator_.AddSwordImpulse(CharVec(0.5f, 1.2f, -1.5f) * (parried ? 1.6f : 1.0f));
    animator_.AddHitImpulse(dir, parried ? 0.8f : 0.4f);
}

void Fighter::Die(const glm::vec3& impulse, const glm::vec3& point) {
    glm::vec3 tipVel = BladeTipVelocity();
    glm::mat4 sw     = SwordWorld();
    SetState(FighterState::Dead, 0.0f);
    animator_.StartRagdoll(impulse, point);

    dropped_.active = true;
    dropped_.a      = glm::vec3(sw[3]);
    dropped_.b      = dropped_.a + glm::vec3(sw[1]);
    dropped_.edge   = glm::vec3(sw[2]);
    float h         = 1.0f / 60.0f;
    glm::vec3 fling = impulse * 0.4f + kUp * 1.5f;
    dropped_.pa     = dropped_.a - (fling)*h;
    dropped_.pb     = dropped_.b - (fling + tipVel * 0.3f) * h;
}

void Fighter::UpdateDroppedSword(float dt) {
    if (dt <= 0.0f) return;
    const glm::vec3 g(0.0f, -9.81f, 0.0f);
    auto integrate = [&](glm::vec3& p, glm::vec3& prev) {
        glm::vec3 v = (p - prev) * 0.995f;
        prev        = p;
        p += v + g * dt * dt;
    };
    integrate(dropped_.a, dropped_.pa);
    integrate(dropped_.b, dropped_.pb);
    for (int iter = 0; iter < 4; ++iter) {
        glm::vec3 d   = dropped_.b - dropped_.a;
        float     len = glm::length(d);
        if (len > 1e-5f) {
            glm::vec3 corr = d * ((len - 1.0f) / len) * 0.5f;
            dropped_.a += corr;
            dropped_.b -= corr;
        }
        auto ground = [](glm::vec3& p, glm::vec3& prev, float r) {
            if (p.y < r) {
                p.y          = r;
                glm::vec3 v  = p - prev;
                prev.x       = p.x - v.x * 0.4f;
                prev.z       = p.z - v.z * 0.4f;
                prev.y       = p.y + v.y * 0.2f;
            }
        };
        ground(dropped_.a, dropped_.pa, 0.03f);
        ground(dropped_.b, dropped_.pb, 0.01f);
    }
}

void Fighter::ClampToArena(float radius) {
    float d = glm::length(Flatten(position_));
    if (d > radius) position_ = Flatten(position_) * (radius / d);
}

}  // namespace SwordDuel
