#pragma once
/**
 * PickDrag - Where a body held by the mouse is aimed, as Unreal's Physics Asset Editor drags one
 * (FPhysicsAssetEditorEditMode::SimMouseMove with UPhysicsHandleComponent; our own code).
 *
 * The point grabbed moves with the mouse in the plane through it that faces the eye; the wheel
 * pushes that plane away along the view or pulls it nearer (never nearer the eye than minHold).
 * The handle follows the aim at interpolationSpeed (a share of the way each second, as Unreal's
 * bInterpolateTarget), and the physics pulls the body to the handle with a spring (the Settings'
 * stiffness and damping, Chaos acceleration-mode drives: 1/s^2 and 1/s). Engine-neutral: the
 * physics world that does the pulling is the caller's.
 */

#include <algorithm>
#include <glm.hpp>

namespace se {

class PickDrag {
   public:
    // Unreal's defaults (UPhysicsHandleComponent, UPhysicsAssetEditorOptions; lengths in m).
    struct Settings {
        float linearStiffness  = 750.0f;   // 1/s^2: 4.4 Hz
        float linearDamping    = 200.0f;   // 1/s
        float angularStiffness = 1500.0f;  // 1/s^2: the body kept turned as it was grabbed
        float angularDamping   = 500.0f;   // 1/s
        float interpolationSpeed = 50.0f;  // per s
        float holdStep = 0.20f;            // m the wheel moves the plane per notch
        float minHold  = 0.10f;            // m: never nearer the eye than this
    };

    // Grabbed at `point`, seen from `eye` looking along `forward`.
    void Begin(const glm::vec3& point, const glm::vec3& eye, const glm::vec3& forward) {
        grab_ = handle_ = target_ = point;
        view_  = glm::normalize(forward);
        push_  = 0.0f;
        // As near as the eye allows: the plane may come back to minHold in front of it.
        minPush_ = settings.minHold - glm::dot(point - eye, view_);
        active_  = true;
    }
    void End() { active_ = false; }
    bool Active() const { return active_; }

    // Wheel notches: up pushes the plane away, down pulls it nearer.
    void Wheel(float notches) { push_ = std::max(push_ + notches * settings.holdStep, minPush_); }

    // Where the mouse ray meets the plane now (the aim); the handle then moves towards it.
    void Aim(const glm::vec3& rayFrom, const glm::vec3& rayDir) {
        const glm::vec3 centre = grab_ + view_ * push_;
        const float     along  = glm::dot(rayDir, view_);
        if (std::abs(along) < 1e-5f) return;  // the ray runs along the plane
        const float t = glm::dot(centre - rayFrom, view_) / along;
        if (t > 0.0f) target_ = rayFrom + rayDir * t;
    }
    // The handle, `dt` s on: a share of the way to the aim (all of it at interpolationSpeed * dt >= 1).
    const glm::vec3& Step(float dt) {
        handle_ += (target_ - handle_) * std::clamp(dt * settings.interpolationSpeed, 0.0f, 1.0f);
        return handle_;
    }
    const glm::vec3& Handle() const { return handle_; }
    const glm::vec3& Target() const { return target_; }

    Settings settings;

   private:
    glm::vec3 grab_{0.0f}, handle_{0.0f}, target_{0.0f}, view_{0.0f, 0.0f, 1.0f};
    float     push_ = 0.0f, minPush_ = 0.0f;
    bool      active_ = false;
};

}  // namespace se
