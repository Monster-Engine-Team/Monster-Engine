#pragma once
/**
 * Ragdoll - Verlet particle ragdoll over the main joints of a HumanoidRig.
 *
 * Bones are distance constraints, the torso is cross-braced so it stays a rigid box,
 * and every particle collides with the arena floor with friction. The rig rebuilds
 * bone rotations from the particle positions each frame (HumanoidRig::SolveFromRagdoll).
 */

#include <vector>

#include "HumanoidRig.h"

namespace SwordDuel {

class Ragdoll {
   public:
    // Points are in world space. `previous` is the pose one frame earlier (for velocity).
    void Start(const RagdollPoints& current, const RagdollPoints& previous, float previousDt,
               const glm::vec3& impulse, const glm::vec3& impulsePoint);
    void Step(float dt);

    bool                 IsActive() const { return active_; }
    const RagdollPoints& Points() const { return p_; }
    void                 Stop() { active_ = false; }

   private:
    struct Constraint {
        int   a, b;
        float rest;
        float stiffness;
    };

    void AddConstraint(int a, int b, float stiffness);
    void SubStep(float dt);

    bool                    active_ = false;
    RagdollPoints           p_{}, prev_{}, startVel_{};
    bool                    velocityPending_ = false;
    std::array<float, kRjCount> radius_{};
    std::array<float, kRjCount> invMass_{};
    std::vector<Constraint> constraints_;
    float                   time_ = 0.0f;
};

}  // namespace SwordDuel
