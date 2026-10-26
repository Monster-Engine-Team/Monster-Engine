#include "ProceduralAnimator.h"

namespace SwordDuel {

namespace {

glm::vec3 StanceOffset(int side, float stance) {
    return side == kLeftSide ? glm::mix(CharVec(-0.11f, 0.0f, 0.0f), CharVec(-0.13f, 0.0f, 0.17f), stance)
                         : glm::mix(CharVec(0.11f, 0.0f, 0.0f), CharVec(0.17f, 0.0f, -0.15f), stance);
}

// Toe-out angle (radians, positive turns the toe to the left).
float StanceYaw(int side, float stance) {
    return side == kLeftSide ? Radians(glm::mix(6.0f, 12.0f, stance)) : -Radians(glm::mix(6.0f, 38.0f, stance));
}

}  // namespace

void ProceduralAnimator::Init(HumanoidRig* rig, uint32_t seed) {
    rig_  = rig;
    rng_  = Rng(seed);
    seed_ = float(seed % 997) * 0.173f;
    lean_.Configure(1.4f, 0.55f, 0.0f);
    hit_.Configure(2.1f, 0.30f, 0.0f);
    headHit_.Configure(2.8f, 0.28f, 0.0f);
    swordLag_.Configure(2.4f, 0.42f, 0.0f);
}

void ProceduralAnimator::Reset(const glm::vec3& rootPos, float rootYaw) {
    rootPos_     = rootPos;
    rootYaw_     = rootYaw;
    time_        = 0.0f;
    lastVelChar_ = glm::vec3(0.0f);
    accel_       = glm::vec3(0.0f);
    settleTimer_ = 0.0f;
    footsteps_   = 0;
    glm::quat rootRot = YawRotation(rootYaw);
    for (int s = 0; s < 2; ++s) {
        Foot& f      = feet_[s];
        f            = Foot{};
        f.plant      = Flatten(rootPos + rootRot * StanceOffset(s, 1.0f));
        f.plantYaw   = rootYaw + StanceYaw(s, 1.0f);
        f.current    = f.plant;
        f.currentYaw = f.plantYaw;
    }
    lean_.Reset(glm::vec3(0.0f));
    hit_.Reset(glm::vec3(0.0f));
    headHit_.Reset(glm::vec3(0.0f));
    swordLag_.Reset(glm::vec3(0.0f));
    pelvisShift_.Reset(glm::vec3(0.0f));
    pelvisBob_.Reset(0.0f);
    neckRot_    = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    havePoints_ = false;
    ragdoll_.Stop();
}

void ProceduralAnimator::AddHitImpulse(const glm::vec3& worldDir, float strength) {
    glm::vec3 d    = glm::inverse(YawRotation(rootYaw_)) * worldDir;
    float     sign = rng_.Chance(0.5f) ? 1.0f : -1.0f;
    hit_.AddImpulse(glm::vec3(glm::dot(d, kFwd), glm::dot(d, kRight), 0.6f * sign) * (150.0f * strength));
    headHit_.AddImpulse(glm::vec3(glm::dot(d, kFwd), glm::dot(d, kRight), -0.8f * sign) * (220.0f * strength));
}

void ProceduralAnimator::AddSwordImpulse(const glm::vec3& charVelocity) { swordLag_.AddImpulse(charVelocity); }

void ProceduralAnimator::StartRagdoll(const glm::vec3& worldImpulse, const glm::vec3& worldPoint) {
    if (!havePoints_) {
        RagdollPoints pts = rig_->CurrentRagdollPoints();
        glm::quat     rot = YawRotation(rootYaw_);
        for (auto& p : pts) p = rootPos_ + rot * p;
        lastWorldPoints_ = prevWorldPoints_ = pts;
    }
    ragdoll_.Start(lastWorldPoints_, prevWorldPoints_, lastDt_, worldImpulse, worldPoint);
}

void ProceduralAnimator::ToCharSpace(RagdollPoints& pts) const {
    glm::quat inv = glm::inverse(YawRotation(rootYaw_));
    for (auto& p : pts) p = inv * (p - rootPos_);
}

void ProceduralAnimator::StartStep(int s, const glm::vec3& target, float targetYaw, float duration) {
    Foot& f    = feet_[s];
    f.swing    = true;
    f.from     = f.plant;
    f.to       = target;
    f.fromYaw  = f.plantYaw;
    f.toYaw    = targetYaw;
    f.t        = 0.0f;
    f.duration = duration;
    float dist = glm::length(Flatten(target - f.plant));
    f.height   = std::clamp(0.03f + dist * 0.16f, 0.03f, 0.15f);
    lastStepped_ = s;
}

void ProceduralAnimator::UpdateFeet(float dt, const LocomotionInput& in, float speed, const glm::vec3& rootDelta,
                                    float yawDelta) {
    glm::quat rootRot = YawRotation(in.rootYaw);
    float     stance  = in.combatStance * (1.0f - SmoothStep(2.8f, 4.2f, speed));

    const float stepDur      = std::clamp(0.30f - speed * 0.035f, 0.13f, 0.30f);
    const float lead         = stepDur * 0.6f;
    const float threshold    = 0.11f + std::min(speed, 5.0f) * 0.075f;
    const float yawThreshold = Radians(30.0f);

    glm::vec3 desired[2];
    float     desiredYaw[2];
    for (int s = 0; s < 2; ++s) {
        desired[s]    = Flatten(in.rootPos + rootRot * StanceOffset(s, stance) + Flatten(in.velocity) * lead);
        desiredYaw[s] = in.rootYaw + StanceYaw(s, stance);
    }

    // A planted foot the hip can no longer reach slides behind the body (trailing-foot drag)
    // instead of dragging the pelvis to the floor.
    for (int s = 0; s < 2; ++s) {
        Foot&     f       = feet_[s];
        glm::vec3 hip     = Flatten(in.rootPos + rootRot * Flatten(rig_->BindPos(rig_->GetJoints().thigh[s])));
        glm::vec3 offset  = Flatten(f.plant - hip);
        float     maxReach = rig_->LegLength(static_cast<Side>(s)) * 0.72f;
        float     dist     = glm::length(offset);
        if (!f.swing && dist > maxReach) f.plant = hip + offset * (maxReach / dist);
    }

    if (in.pivotFeet) {
        // Feet ride along with the body: spinning on the balls of the feet, or a hop.
        glm::vec3 prevRoot = in.rootPos - rootDelta;
        glm::quat dq       = YawRotation(yawDelta);
        auto      carry    = [&](glm::vec3& p) { p = Flatten(in.rootPos + dq * (p - prevRoot)); };
        for (auto& f : feet_) {
            carry(f.plant);
            carry(f.from);
            carry(f.to);
            f.plantYaw += yawDelta;
            f.fromYaw += yawDelta;
            f.toYaw += yawDelta;
        }
        settleTimer_ = 0.0f;
    } else {
        float err[2];
        for (int s = 0; s < 2; ++s) {
            const Foot& f = feet_[s];
            err[s]        = std::max(glm::length(Flatten(f.plant - desired[s])) / threshold,
                                     std::abs(WrapAngle(f.plantYaw - desiredYaw[s])) / yawThreshold);
        }
        settleTimer_ = speed < 0.1f ? settleTimer_ + dt : 0.0f;
        bool settle  = settleTimer_ > 0.3f;

        int   best    = -1;
        float bestErr = 1.0f;
        for (int s = 0; s < 2; ++s) {
            const Foot& f = feet_[s];
            const Foot& o = feet_[1 - s];
            bool otherOk  = !o.swing || (speed > 2.6f && o.t > 0.5f) || err[s] > 1.8f;
            if (f.swing || !otherOk) continue;
            float e = err[s];
            if (settle && glm::length(Flatten(f.plant - desired[s])) > 0.04f) e = std::max(e, 1.05f);
            if (s == lastStepped_) e *= 0.92f;
            if (e > bestErr) {
                bestErr = e;
                best    = s;
            }
        }
        if (best >= 0) StartStep(best, desired[best], desiredYaw[best], stepDur);
    }

    glm::vec3 moveDir = SafeNormalize(Flatten(in.velocity), YawForward(in.rootYaw));
    for (int s = 0; s < 2; ++s) {
        Foot& f = feet_[s];
        if (f.swing) {
            if (!in.pivotFeet && f.t < 0.75f) {
                float k = Damp(8.0f, dt);
                f.to    = glm::mix(f.to, desired[s], k);
                f.toYaw += WrapAngle(desiredYaw[s] - f.toYaw) * k;
            }
            f.t += dt / f.duration;
            if (f.t >= 1.0f) {
                f.swing    = false;
                f.t        = 1.0f;
                f.plant    = f.to;
                f.plantYaw = f.toYaw;
                ++footsteps_;
                lastFootstep_ = f.plant;
            }
        }
        if (f.swing) {
            float e      = ApplyEase(Ease::InOut, f.t);
            f.current    = glm::mix(f.from, f.to, e);
            f.currentYaw = f.fromYaw + WrapAngle(f.toYaw - f.fromYaw) * e;
            f.lift       = f.height * std::pow(std::sin(kPi * f.t), 0.8f);
            f.pitch      = 16.0f * (1.0f - SmoothStep(0.0f, 0.35f, f.t)) -
                      12.0f * SmoothStep(0.45f, 0.8f, f.t) * (1.0f - SmoothStep(0.85f, 1.0f, f.t));
        } else {
            f.current    = f.plant;
            f.currentYaw = f.plantYaw;
            f.lift       = 0.0f;
            // The heel peels off while this foot trails behind a moving body.
            float behind = -glm::dot(f.plant - Flatten(in.rootPos), moveDir);
            float target = std::clamp((behind - 0.12f) * 70.0f, 0.0f, 20.0f) * SmoothStep(0.4f, 1.6f, speed);
            f.pitch      = glm::mix(f.pitch, target, Damp(12.0f, dt));
        }
    }
}

FootTarget ProceduralAnimator::BuildFootTarget(int s, const LocomotionInput& in, const glm::quat& invRoot) const {
    const Foot& f   = feet_[s];
    FootTarget  t;
    glm::vec3   p   = invRoot * (f.current - in.rootPos);
    p.y             = 0.0f;
    float     yaw   = WrapAngle(f.currentYaw - in.rootYaw);
    glm::vec3 toe   = YawForward(yaw);
    float     ankleH = rig_->AnkleHeight(static_cast<Side>(s));
    float     ballF  = rig_->BallForward(static_cast<Side>(s));
    float     lift   = f.lift + in.hop;
    glm::vec3 ankle  = p + kUp * (ankleH + lift);
    glm::vec3 up     = kUp;
    float     toeBend = 0.0f;

    if (f.pitch > 0.01f) {
        // Heel lift: rotate the foot about the ball of the foot.
        float     a    = Radians(f.pitch);
        glm::vec3 ball = p + toe * ballF + kUp * (0.025f + lift);
        glm::vec3 toe2 = toe * std::cos(a) - kUp * std::sin(a);
        glm::vec3 up2  = kUp * std::cos(a) + toe * std::sin(a);
        ankle          = ball - toe2 * ballF + up2 * (ankleH - 0.025f);
        toe            = toe2;
        up             = up2;
        toeBend        = f.pitch;
    } else if (f.pitch < -0.01f) {
        // Toe lift before heel strike: rotate about the heel.
        float     a    = Radians(-f.pitch);
        glm::vec3 heel = p - toe * 0.05f + kUp * lift;
        glm::vec3 toe2 = toe * std::cos(a) + kUp * std::sin(a);
        glm::vec3 up2  = kUp * std::cos(a) - toe * std::sin(a);
        ankle          = heel + toe2 * 0.05f + up2 * ankleH;
        toe            = toe2;
        up             = up2;
    }

    t.ankle            = ankle;
    t.toeDir           = toe;
    t.up               = up;
    t.toeBend          = toeBend;
    glm::vec3 outward  = s == kRightSide ? kRight : -kRight;
    t.pole             = glm::normalize(YawForward(yaw) + outward * 0.15f);
    return t;
}

void ProceduralAnimator::Update(float dt, const LocomotionInput& in, const UpperPose& upper) {
    if (!rig_ || !rig_->IsValid()) return;
    dt = std::max(dt, 1e-5f);

    if (ragdoll_.IsActive()) {
        ragdoll_.Step(dt);
        RagdollPoints pts = ragdoll_.Points();
        ToCharSpace(pts);
        rig_->SolveFromRagdoll(pts, 0.3f);
        return;
    }
    time_ += dt;

    glm::quat rootRot   = YawRotation(in.rootYaw);
    glm::quat invRoot   = glm::inverse(rootRot);
    glm::vec3 rootDelta = in.rootPos - rootPos_;
    float     yawDelta  = WrapAngle(in.rootYaw - rootYaw_);
    rootPos_            = in.rootPos;
    rootYaw_            = in.rootYaw;

    glm::vec3 velChar  = invRoot * Flatten(in.velocity);
    float     speed    = glm::length(velChar);
    glm::vec3 rawAccel = (velChar - lastVelChar_) / dt;
    lastVelChar_       = velChar;
    accel_             = glm::mix(accel_, rawAccel, Damp(10.0f, dt));
    float moving       = SmoothStep(0.15f, 1.2f, speed);

    UpdateFeet(dt, in, speed, rootDelta, yawDelta);

    // --- Secondary motion -------------------------------------------------------------
    glm::vec3 leanTarget(std::clamp(glm::dot(accel_, kFwd) * 1.3f + std::min(speed, 5.0f) * 1.5f, -12.0f, 16.0f),
                         std::clamp(glm::dot(accel_, kRight) * 1.3f, -12.0f, 12.0f), 0.0f);
    glm::vec3 lean     = lean_.Update(leanTarget, dt);
    glm::vec3 hit      = hit_.Update(glm::vec3(0.0f), dt);
    glm::vec3 headHit  = headHit_.Update(glm::vec3(0.0f), dt);
    glm::vec3 swordLag = swordLag_.Update(-accel_ * 0.0035f, dt);

    breathPhase_ += dt * kTwoPi / 3.4f * in.breathRate;
    float breath = std::sin(breathPhase_) * in.idleSway;

    float swingL   = feet_[kLeftSide].swing ? std::sin(kPi * feet_[kLeftSide].t) : 0.0f;
    float swingR   = feet_[kRightSide].swing ? std::sin(kPi * feet_[kRightSide].t) : 0.0f;
    float armSwing = (swingR - swingL) * moving;
    float stance   = in.combatStance * (1.0f - SmoothStep(2.8f, 4.2f, speed));

    RigPose pose;

    // --- Pelvis ----------------------------------------------------------------------------
    float     bob = pelvisBob_.Update(moving * 0.032f * (std::max(swingL, swingR) - 0.55f), 0.06f, dt);
    glm::vec3 shiftTarget(0.0f);
    if (feet_[kLeftSide].swing != feet_[kRightSide].swing) {
        int       support = feet_[kLeftSide].swing ? kRightSide : kLeftSide;
        glm::vec3 sc      = invRoot * (feet_[support].current - in.rootPos);
        shiftTarget       = kRight * (glm::dot(sc, kRight) * 0.3f);
    }
    glm::vec3 shift  = pelvisShift_.Update(shiftTarget, 0.1f, dt);
    float     crouch = upper.crouch + 0.045f * stance + 0.02f * moving - 0.006f * breath;
    pose.pelvisOffset = shift + kUp * (bob - crouch);

    float pelvisYaw  = 16.0f * stance + 0.4f * upper.twist + hit.z * 0.3f;
    float pelvisRoll = (swingR - swingL) * 3.0f * moving;
    pose.pelvisRot   = TurnRight(pelvisYaw) * BendForward(upper.bend * 0.22f + lean.x * 0.3f) * LeanRight(pelvisRoll);

    // --- Feet, and drop the pelvis if a foot would be out of reach --------------------------
    for (int s = 0; s < 2; ++s) pose.feet[s] = BuildFootTarget(s, in, invRoot);
    float drop = 0.0f;
    for (int s = 0; s < 2; ++s) {
        glm::vec3 hip = rig_->BindPos(rig_->GetJoints().thigh[s]) + pose.pelvisOffset;
        glm::vec3 d   = pose.feet[s].ankle - hip;
        float     h2  = d.x * d.x + d.z * d.z;
        float     L   = rig_->LegLength(static_cast<Side>(s)) * 0.985f;
        float     allowed = h2 < L * L ? d.y + std::sqrt(L * L - h2) : d.y;
        drop          = std::min(drop, allowed);
    }
    pose.pelvisOffset.y += std::max(drop, -0.2f);

    // --- Torso -------------------------------------------------------------------------------
    float twist   = upper.twist + hit.z;
    float bend    = upper.bend * 0.78f + lean.x * 0.7f + hit.x + breath * 0.9f;
    float side    = upper.lean + lean.y + hit.y;
    pose.spineRot = TurnRight(twist - pelvisYaw) * BendForward(bend) * LeanRight(side);
    glm::quat chestDelta = pose.pelvisRot * pose.spineRot;

    // --- Head look-at -----------------------------------------------------------------------
    glm::vec3 chestFwd = chestDelta * kFwd;
    glm::vec3 lookDir  = chestFwd;
    if (in.hasLookTarget) {
        glm::vec3 headWorld = in.rootPos + rootRot * rig_->BonePos(rig_->GetJoints().head);
        lookDir             = SafeNormalize(invRoot * (in.lookTarget - headWorld), chestFwd);
    }
    glm::quat   turn     = FromTo(chestFwd, lookDir);
    float       angle    = glm::angle(turn);
    const float maxAngle = Radians(70.0f);
    if (angle > maxAngle) turn = glm::slerp(glm::quat(1, 0, 0, 0), turn, maxAngle / angle);
    glm::quat neckTarget = glm::inverse(chestDelta) * turn * chestDelta;
    neckRot_             = glm::normalize(glm::slerp(neckRot_, neckTarget, Damp(9.0f, dt)));
    pose.neckRot         = neckRot_ * BendForward(headHit.x) * LeanRight(headHit.y) * TurnRight(headHit.z);

    // --- Sword hand -------------------------------------------------------------------------
    glm::vec3 grip  = upper.grip + swordLag + kFwd * (-0.06f * armSwing);
    glm::vec3 blade = upper.blade, edge = upper.edge;
    if (in.idleSway > 0.0f) {
        float     sway   = in.idleSway;
        glm::quat wobble = glm::angleAxis(Radians(3.0f * WobbleNoise(time_ * 0.8f, seed_)) * sway, kUp) *
                           glm::angleAxis(Radians(2.2f * WobbleNoise(time_ * 0.6f, seed_ + 4.0f)) * sway, kRight);
        blade = wobble * blade;
        edge  = wobble * edge;
        grip += CharVec(0.008f * WobbleNoise(time_ * 0.5f, seed_ + 8.0f), 0.01f * breath, 0.0f) * sway;
    }
    HandTarget& rh = pose.hands[kRightSide];
    rh.grip        = grip;
    rh.across      = blade;
    rh.knuckles    = edge;
    rh.curl        = 1.0f;
    float raiseR   = Clamp01((grip.y - 1.30f) / 0.5f);
    rh.pole        = glm::normalize(CharVec(0.65f, -1.0f + 1.7f * raiseR, -0.45f));

    // --- Off hand: balances against the sword, or joins the hilt for two-handed moves ---------
    float     tL       = Clamp01((glm::dot(grip, kRight) + 0.35f) / 0.75f);
    glm::vec3 freeGrip = glm::mix(CharVec(-0.42f, 1.00f, -0.04f), CharVec(-0.17f, 1.22f, 0.40f), tL);
    freeGrip           = glm::mix(freeGrip, CharVec(-0.62f, 1.32f, -0.12f), upper.leftReach);
    freeGrip += kFwd * (0.08f * armSwing);
    glm::vec3 chestPivot = CharVec(0.0f, 1.25f, 0.0f);
    freeGrip             = chestPivot + chestDelta * (freeGrip - chestPivot);
    glm::quat qHang      = glm::quat_cast(MakeFrame(CharDir(0.3f, 0.0f, 1.0f), CharDir(0.1f, -1.0f, 0.2f)));
    glm::quat qReach     = glm::quat_cast(MakeFrame(CharDir(1.0f, 0.35f, 0.1f), CharDir(-0.1f, -0.15f, 1.0f)));
    glm::quat qFree      = chestDelta * glm::slerp(qHang, qReach, tL);
    glm::quat qHilt      = glm::quat_cast(MakeFrame(blade, edge));

    float       w2  = upper.twoHand;
    HandTarget& lh  = pose.hands[kLeftSide];
    lh.grip         = glm::mix(freeGrip, grip - blade * 0.10f, w2);
    glm::quat ql    = glm::slerp(qFree, qHilt, w2);
    lh.across       = ql * glm::vec3(1, 0, 0);
    lh.knuckles     = ql * glm::vec3(0, 1, 0);
    lh.curl         = glm::mix(0.35f, 1.0f, w2);
    float raiseL    = Clamp01((lh.grip.y - 1.30f) / 0.5f);
    lh.pole = glm::normalize(glm::mix(CharVec(-0.65f, -1.0f + 1.7f * raiseL, -0.45f), CharVec(-0.5f, -1.0f, -0.2f), w2));

    auto shrug = [&](int s, const glm::vec3& hand) {
        glm::vec3 out = s == kRightSide ? kRight : -kRight;
        float     up  = std::clamp((hand.y - 1.30f) * 45.0f, -4.0f, 20.0f) + breath * 1.2f;
        float     fwd = std::clamp((glm::dot(hand, kFwd) - 0.25f) * 25.0f, -8.0f, 12.0f);
        return glm::angleAxis(Radians(up), glm::normalize(glm::cross(out, kUp))) *
               glm::angleAxis(Radians(fwd), glm::normalize(glm::cross(out, kFwd)));
    };
    pose.clavicleRot[kRightSide] = shrug(kRightSide, rh.grip);
    pose.clavicleRot[kLeftSide]  = shrug(kLeftSide, lh.grip);

    // --- Dodge roll: curl up and rotate the whole body about its centre ---------------------
    if (in.rollTuck > 0.0f || in.rollAngle != 0.0f) {
        for (int s = 0; s < 2; ++s) {
            FootTarget& f  = pose.feet[s];
            float       sx = s == kRightSide ? 0.12f : -0.12f;
            f.ankle        = glm::mix(f.ankle, CharVec(sx, 0.40f, 0.14f), in.rollTuck);
            f.toeDir       = glm::normalize(glm::mix(f.toeDir, CharDir(0.0f, -0.7f, 0.7f), in.rollTuck));
            f.toeBend *= 1.0f - in.rollTuck;
        }
        glm::quat R    = BendForward(in.rollAngle);
        glm::vec3 C    = CharVec(0.0f, 0.5f, 0.0f);
        auto      rp   = [&](const glm::vec3& p) { return C + R * (p - C); };
        glm::vec3 pelvisBind = rig_->BindPos(rig_->GetJoints().pelvis);
        pose.pelvisOffset    = rp(pelvisBind + pose.pelvisOffset) - pelvisBind;
        pose.pelvisRot       = R * pose.pelvisRot;
        for (int s = 0; s < 2; ++s) {
            HandTarget& h = pose.hands[s];
            h.grip        = rp(h.grip);
            h.across      = R * h.across;
            h.knuckles    = R * h.knuckles;
            h.pole        = R * h.pole;
            FootTarget& f = pose.feet[s];
            f.ankle       = rp(f.ankle);
            f.toeDir      = R * f.toeDir;
            f.up          = R * f.up;
            f.pole        = R * f.pole;
        }
    }

    rig_->Solve(pose);

    // World-space joint history, so a ragdoll can inherit the current motion.
    RagdollPoints pts = rig_->CurrentRagdollPoints();
    for (auto& p : pts) p = in.rootPos + rootRot * p;
    prevWorldPoints_ = havePoints_ ? lastWorldPoints_ : pts;
    lastWorldPoints_ = pts;
    lastDt_          = dt;
    havePoints_      = true;
}

}  // namespace SwordDuel
