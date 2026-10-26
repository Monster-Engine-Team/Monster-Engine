#pragma once
/**
 * CombatCamera - Over-the-shoulder orbit camera that frames the duel.
 *
 * The mouse orbits freely. While locked on, the pivot slides towards the midpoint of the
 * two fighters, the arm lengthens with their distance, and the yaw is gently steered so the
 * opponent never leaves the frame. Impacts add trauma-based shake and an FOV kick.
 */

#include "../core/DuelMath.h"
#include "engine/Camera.h"

namespace SwordDuel {

struct CameraTargets {
    glm::vec3 player{0.0f};     // chest height
    glm::vec3 opponent{0.0f};
    bool      locked = false;
    bool      focusOpponent = false;  // finisher close-up
};

class CombatCamera {
   public:
    void Reset(const glm::vec3& playerChest, float yaw);
    void Update(float dt, const glm::vec2& mouseDelta, const CameraTargets& targets);

    // Pins the camera (inspection shots); call after Update.
    void Pin(const glm::vec3& eye, const glm::vec3& target);

    void AddTrauma(float amount) { trauma_ = std::min(1.0f, trauma_ + amount); }
    void KickFov(float degrees) { fovKick_ += degrees; }

    ::Camera&  GetCamera() { return camera_; }
    glm::vec3  Position() const { return position_; }
    glm::vec3  Forward() const { return forward_; }
    float      Yaw() const { return yaw_; }        // radians, world yaw the camera looks along
    glm::vec3  FlatForward() const { return YawForward(yaw_); }
    glm::vec3  FlatRight() const { return glm::normalize(glm::cross(FlatForward(), kUp)); }

    float sensitivity = 0.0022f;
    float arenaRadius = 17.0f;

   private:
    ::Camera  camera_;
    float     yaw_ = 0.0f, pitch_ = -0.15f;
    float     mouseIdle_ = 0.0f;
    float     trauma_ = 0.0f, fovKick_ = 0.0f, time_ = 0.0f;
    float     armLength_ = 3.0f, fov_ = 56.0f;
    float     focusBlend_ = 0.0f;
    glm::vec3 position_{0.0f}, forward_{kFwd};
    CriticalSpring<glm::vec3> pivot_;
};

}  // namespace SwordDuel
