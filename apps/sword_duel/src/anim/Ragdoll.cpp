#include "Ragdoll.h"

namespace SwordDuel {

void Ragdoll::AddConstraint(int a, int b, float stiffness) {
    constraints_.push_back({a, b, glm::length(p_[a] - p_[b]), stiffness});
}

void Ragdoll::Start(const RagdollPoints& current, const RagdollPoints& previous, float previousDt,
                    const glm::vec3& impulse, const glm::vec3& impulsePoint) {
    p_     = current;
    active_ = true;
    time_  = 0.0f;

    // Carry over the animated velocity, then add the blow around the impact point.
    float dt = std::max(previousDt, 1.0f / 240.0f);
    for (int i = 0; i < kRjCount; ++i) {
        glm::vec3 v = (current[i] - previous[i]) / dt;
        if (glm::length(v) > 8.0f) v = glm::normalize(v) * 8.0f;
        float falloff = 1.0f / (1.0f + 4.0f * glm::length(current[i] - impulsePoint));
        v += impulse * (0.35f + 0.65f * falloff);
        startVel_[i] = v;
    }
    velocityPending_ = true;

    radius_.fill(0.06f);
    radius_[kRjHead]   = 0.11f;
    radius_[kRjChest]  = 0.14f;
    radius_[kRjPelvis] = 0.12f;
    radius_[kRjHipL] = radius_[kRjHipR] = 0.09f;
    radius_[kRjShoulderL] = radius_[kRjShoulderR] = 0.07f;
    radius_[kRjToeL] = radius_[kRjToeR] = 0.03f;
    radius_[kRjAnkleL] = radius_[kRjAnkleR] = 0.05f;
    radius_[kRjWristL] = radius_[kRjWristR] = 0.04f;

    invMass_.fill(1.0f);
    invMass_[kRjPelvis] = invMass_[kRjChest] = 0.5f;
    invMass_[kRjHead]                         = 0.8f;

    constraints_.clear();
    // Bones.
    AddConstraint(kRjPelvis, kRjChest, 1.0f);
    AddConstraint(kRjChest, kRjHead, 1.0f);
    for (int s = 0; s < 2; ++s) {
        AddConstraint(kRjChest, kRjShoulderL + s, 1.0f);
        AddConstraint(kRjShoulderL + s, kRjElbowL + s, 1.0f);
        AddConstraint(kRjElbowL + s, kRjWristL + s, 1.0f);
        AddConstraint(kRjPelvis, kRjHipL + s, 1.0f);
        AddConstraint(kRjHipL + s, kRjKneeL + s, 1.0f);
        AddConstraint(kRjKneeL + s, kRjAnkleL + s, 1.0f);
        AddConstraint(kRjAnkleL + s, kRjToeL + s, 1.0f);
        // Braces: keep the torso a box, the neck firm and the feet at a right angle.
        AddConstraint(kRjPelvis, kRjShoulderL + s, 1.0f);
        AddConstraint(kRjChest, kRjHipL + s, 1.0f);
        AddConstraint(kRjHead, kRjShoulderL + s, 0.6f);
        AddConstraint(kRjKneeL + s, kRjToeL + s, 0.5f);
    }
    AddConstraint(kRjShoulderL, kRjShoulderR, 1.0f);
    AddConstraint(kRjHipL, kRjHipR, 1.0f);
    AddConstraint(kRjShoulderL, kRjHipR, 1.0f);
    AddConstraint(kRjShoulderR, kRjHipL, 1.0f);
}

void Ragdoll::SubStep(float dt) {
    const glm::vec3 gravity(0.0f, -9.81f, 0.0f);
    const float     damping = 0.995f;
    for (int i = 0; i < kRjCount; ++i) {
        glm::vec3 v = (p_[i] - prev_[i]) * damping;
        prev_[i]    = p_[i];
        p_[i] += v + gravity * dt * dt;
    }

    for (int iter = 0; iter < 10; ++iter) {
        for (const auto& c : constraints_) {
            glm::vec3 d    = p_[c.b] - p_[c.a];
            float     len  = glm::length(d);
            if (len < 1e-6f) continue;
            float     wa   = invMass_[c.a], wb = invMass_[c.b];
            glm::vec3 corr = d * ((len - c.rest) / (len * (wa + wb))) * c.stiffness;
            p_[c.a] += corr * wa;
            p_[c.b] -= corr * wb;
        }
        // Knees and elbows must not fold through: keep a minimum span across each hinge.
        for (int s = 0; s < 2; ++s) {
            auto minSpan = [&](int a, int c, float minLen) {
                glm::vec3 d   = p_[c] - p_[a];
                float     len = glm::length(d);
                if (len < minLen && len > 1e-5f) {
                    glm::vec3 corr = d * ((len - minLen) / len) * 0.5f;
                    p_[a] += corr;
                    p_[c] -= corr;
                }
            };
            minSpan(kRjHipL + s, kRjAnkleL + s, 0.22f);
            minSpan(kRjShoulderL + s, kRjWristL + s, 0.12f);
        }
        for (int i = 0; i < kRjCount; ++i) {
            if (p_[i].y < radius_[i]) {
                p_[i].y = radius_[i];
                // Ground friction: kill most of the sliding velocity.
                glm::vec3 v = p_[i] - prev_[i];
                prev_[i].x  = p_[i].x - v.x * 0.55f;
                prev_[i].z  = p_[i].z - v.z * 0.55f;
            }
        }
    }
}

void Ragdoll::Step(float dt) {
    if (!active_ || dt <= 0.0f) return;
    time_ += dt;
    const int   substeps = 3;
    const float h        = dt / substeps;
    if (velocityPending_) {
        for (int i = 0; i < kRjCount; ++i) prev_[i] = p_[i] - startVel_[i] * h;
        velocityPending_ = false;
    }
    for (int i = 0; i < substeps; ++i) SubStep(h);
}

}  // namespace SwordDuel
