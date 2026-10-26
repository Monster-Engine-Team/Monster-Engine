#pragma once
/**
 * ProceduralAnimator - Turns gameplay intent into a full-body pose every frame.
 *
 * Layers, from the ground up:
 *   1. Foot planting: each foot stays nailed to the floor in world space and only steps
 *      when the body drifts too far from it (distance or twist), with a lifted arc, toe-off
 *      and heel-strike. Root motion from lunges, spins and stagger produces real steps.
 *   2. Pelvis: stance height, bob over the swing leg, weight shift onto the support foot,
 *      automatic drop when a foot would be out of reach.
 *   3. Torso: twist/bend/lean from the move data, plus springs for acceleration lean,
 *      hit reactions and breathing.
 *   4. Head look-at on the opponent, clavicle shrug, sword-hand inertia and idle sway.
 *   5. Whole-body roll for the dodge roll, and a verlet ragdoll on death.
 */

#include "HumanoidRig.h"
#include "Ragdoll.h"
#include "SwordMoves.h"

namespace SwordDuel {

struct LocomotionInput {
    glm::vec3 rootPos{0.0f};
    float     rootYaw = 0.0f;
    glm::vec3 velocity{0.0f};
    float     combatStance = 1.0f;  // 0 = neutral feet, 1 = fencing stance
    bool      pivotFeet    = false; // feet follow the body (spins, hops)
    float     hop          = 0.0f;  // metres both feet leave the ground
    float     rollAngle    = 0.0f;  // degrees of forward roll
    float     rollTuck     = 0.0f;  // 0..1 how curled up the body is
    float     idleSway     = 1.0f;  // blade sway and breathing amount
    float     breathRate   = 1.0f;
    bool      hasLookTarget = false;
    glm::vec3 lookTarget{0.0f};
};

class ProceduralAnimator {
   public:
    void Init(HumanoidRig* rig, uint32_t seed);
    void Reset(const glm::vec3& rootPos, float rootYaw);
    void Update(float dt, const LocomotionInput& in, const UpperPose& upper);

    void AddHitImpulse(const glm::vec3& worldDir, float strength);
    void AddSwordImpulse(const glm::vec3& charVelocity);
    void StartRagdoll(const glm::vec3& worldImpulse, const glm::vec3& worldPoint);
    bool IsRagdoll() const { return ragdoll_.IsActive(); }

    glm::vec3 FootWorld(Side s) const { return feet_[s].current; }
    bool      FootSwinging(Side s) const { return feet_[s].swing; }
    int       ConsumeFootsteps() {
        int n      = footsteps_;
        footsteps_ = 0;
        return n;
    }
    glm::vec3 LastFootstepPos() const { return lastFootstep_; }

   private:
    struct Foot {
        glm::vec3 plant{0.0f};
        float     plantYaw = 0.0f;
        bool      swing    = false;
        glm::vec3 from{0.0f}, to{0.0f};
        float     fromYaw = 0.0f, toYaw = 0.0f;
        float     t = 0.0f, duration = 0.3f, height = 0.08f;
        glm::vec3 current{0.0f};
        float     currentYaw = 0.0f;
        float     lift = 0.0f, pitch = 0.0f;
    };

    void UpdateFeet(float dt, const LocomotionInput& in, float speed, const glm::vec3& rootDelta, float yawDelta);
    void StartStep(int s, const glm::vec3& target, float targetYaw, float duration);
    FootTarget BuildFootTarget(int s, const LocomotionInput& in, const glm::quat& invRoot) const;
    void       ToCharSpace(RagdollPoints& pts) const;

    HumanoidRig* rig_ = nullptr;
    Rng          rng_;
    float        seed_ = 0.0f;
    float        time_ = 0.0f;

    glm::vec3 rootPos_{0.0f};
    float     rootYaw_ = 0.0f;
    glm::vec3 lastVelChar_{0.0f};
    glm::vec3 accel_{0.0f};
    float     settleTimer_ = 0.0f;
    int       lastStepped_ = 0;
    Foot      feet_[2];
    int       footsteps_ = 0;
    glm::vec3 lastFootstep_{0.0f};

    SecondOrder<glm::vec3> lean_;       // x = bend forward, y = lean right (degrees)
    SecondOrder<glm::vec3> hit_;        // x = bend, y = lean, z = twist (degrees)
    SecondOrder<glm::vec3> headHit_;    // x = nod, y = tilt, z = turn
    SecondOrder<glm::vec3> swordLag_;   // grip offset (metres, character space)
    CriticalSpring<glm::vec3> pelvisShift_;
    CriticalSpring<float>     pelvisBob_;
    glm::quat neckRot_{1.0f, 0.0f, 0.0f, 0.0f};
    float     breathPhase_ = 0.0f;

    Ragdoll       ragdoll_;
    RagdollPoints lastWorldPoints_{};
    RagdollPoints prevWorldPoints_{};
    float         lastDt_ = 1.0f / 60.0f;
    bool          havePoints_ = false;
};

}  // namespace SwordDuel
