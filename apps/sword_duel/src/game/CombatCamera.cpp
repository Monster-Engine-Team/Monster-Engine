#include "CombatCamera.h"

namespace SwordDuel {

void CombatCamera::Reset(const glm::vec3& playerChest, float yaw) {
    yaw_       = yaw;
    pitch_     = -0.15f;
    trauma_    = 0.0f;
    fovKick_   = 0.0f;
    armLength_ = 3.0f;
    mouseIdle_ = 0.0f;
    pivot_.Reset(playerChest);
}

void CombatCamera::Update(float dt, const glm::vec2& mouseDelta, const CameraTargets& t) {
    time_ += dt;
    yaw_   = WrapAngle(yaw_ - mouseDelta.x * sensitivity);
    pitch_ = std::clamp(pitch_ - mouseDelta.y * sensitivity, -0.85f, 0.35f);
    mouseIdle_ = glm::length(mouseDelta) > 0.5f ? 0.0f : mouseIdle_ + dt;

    glm::vec3 toOpp = Flatten(t.opponent - t.player);
    float     dist  = glm::length(toOpp);

    if (t.locked && dist > 0.5f) {
        // Keep the opponent inside a comfortable cone in front of the camera.
        float       diff = WrapAngle(YawFromDirection(toOpp) - yaw_);
        const float soft = Radians(20.0f), hard = Radians(50.0f);
        float       sign = diff >= 0.0f ? 1.0f : -1.0f;
        if (std::abs(diff) > soft) yaw_ += (diff - sign * soft) * Damp(mouseIdle_ > 0.6f ? 3.0f : 1.4f, dt);
        diff = WrapAngle(YawFromDirection(toOpp) - yaw_);
        if (std::abs(diff) > hard) yaw_ += diff - (diff >= 0.0f ? hard : -hard);
        if (mouseIdle_ > 1.2f) {
            yaw_ += WrapAngle(YawFromDirection(toOpp) - yaw_) * Damp(0.7f, dt);
            pitch_ = glm::mix(pitch_, -0.16f, Damp(0.8f, dt));
        }
        yaw_ = WrapAngle(yaw_);
    }

    glm::vec3 pivotTarget = t.player + kUp * 0.08f;
    float     armTarget   = 2.7f;
    float     fovTarget   = 55.0f;
    if (t.locked) {
        pivotTarget += toOpp * 0.28f;
        armTarget = std::clamp(2.9f + 0.3f * std::max(0.0f, dist - 2.5f), 2.9f, 4.8f);
        fovTarget = 56.0f;
    }
    glm::vec3 pivot = pivot_.Update(pivotTarget, 0.12f, dt);
    armLength_      = glm::mix(armLength_, armTarget, Damp(3.0f, dt));

    // Trauma shake: squared falloff feels punchy without long wobble.
    trauma_       = std::max(0.0f, trauma_ - 1.5f * dt);
    float shake   = trauma_ * trauma_;
    float shakeYaw   = shake * Radians(3.0f) * WobbleNoise(time_ * 23.0f, 1.0f);
    float shakePitch = shake * Radians(2.5f) * WobbleNoise(time_ * 27.0f, 7.0f);
    fovKick_ *= std::exp(-6.0f * dt);

    float     yaw   = yaw_ + shakeYaw;
    float     pitch = pitch_ + shakePitch;
    glm::vec3 dir   = YawForward(yaw) * std::cos(pitch) + kUp * std::sin(pitch);
    glm::vec3 right = glm::normalize(glm::cross(YawForward(yaw), kUp));

    position_ = pivot - dir * armLength_ + right * 0.42f + kUp * 0.05f;
    position_ += glm::vec3(WobbleNoise(time_ * 31.0f, 3.0f), WobbleNoise(time_ * 29.0f, 5.0f), 0.0f) * (shake * 0.06f);
    // Finisher: glide to a three-quarter view beside the two fighters, framing the opponent.
    focusBlend_ = glm::mix(focusBlend_, t.focusOpponent ? 1.0f : 0.0f, Damp(t.focusOpponent ? 4.0f : 2.5f, dt));
    if (focusBlend_ > 0.001f) {
        glm::vec3 line   = SafeNormalize(toOpp, YawForward(yaw_));
        glm::vec3 side   = glm::cross(kUp, line);
        if (glm::dot(side, position_ - t.player) < 0.0f) side = -side;
        glm::vec3 eye    = t.opponent - line * 1.3f + side * 2.4f + kUp * 0.25f;
        glm::vec3 look   = SafeNormalize(t.opponent - kUp * 0.3f - eye, dir);
        float     w      = ApplyEase(Ease::InOut, focusBlend_);
        position_        = glm::mix(position_, eye, w);
        dir              = SafeNormalize(glm::mix(dir, look, w), look);
        fovTarget        = glm::mix(fovTarget, 44.0f, w);
    }
    fov_ = glm::mix(fov_, fovTarget, Damp(4.0f, dt));

    // Never sit inside a fighter.
    for (const glm::vec3& body : {t.player, t.opponent}) {
        glm::vec3 d    = Flatten(position_ - body);
        float     dist = glm::length(d);
        if (dist < 0.55f && std::abs(position_.y - body.y) < 0.9f) {
            position_ += (dist > 1e-3f ? d / dist : -Flatten(dir)) * (0.55f - dist);
        }
    }

    position_.y = std::max(position_.y, 0.35f);
    float flat  = glm::length(Flatten(position_));
    if (flat > arenaRadius) {
        float k = arenaRadius / flat;
        position_.x *= k;
        position_.z *= k;
    }
    forward_ = dir;

    camera_.SetPosition(position_);
    camera_.SetYaw(Degrees(std::atan2(dir.z, dir.x)));
    camera_.SetPitch(Degrees(std::asin(std::clamp(dir.y, -1.0f, 1.0f))));
    camera_.SetZoom(fov_ + fovKick_);
}

void CombatCamera::Pin(const glm::vec3& eye, const glm::vec3& target) {
    glm::vec3 dir = SafeNormalize(target - eye, kFwd);
    position_     = eye;
    forward_      = dir;
    camera_.SetPosition(eye);
    camera_.SetYaw(Degrees(std::atan2(dir.z, dir.x)));
    camera_.SetPitch(Degrees(std::asin(std::clamp(dir.y, -1.0f, 1.0f))));
    camera_.SetZoom(45.0f);
}

}  // namespace SwordDuel
