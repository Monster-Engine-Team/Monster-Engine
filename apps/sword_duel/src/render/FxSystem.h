#pragma once
/**
 * FxSystem - Pooled particles for the duel: blood, sparks, dust and blood stains.
 *
 * Every particle is a pre-spawned entity whose world matrix is written each frame
 * (stretched along its velocity); dead particles are simply hidden.
 */

#include <vector>

#include "../core/DuelMath.h"
#include "Surfaces.h"

namespace se {
class Scene;
}

namespace SwordDuel {

class FxSystem {
   public:
    void Init(se::Scene& scene, const Surfaces& surfaces);
    void Clear();
    void Update(float dt);
    void Sync();

    void Blood(const glm::vec3& point, const glm::vec3& dir, int count, float force);
    void Sparks(const glm::vec3& point, const glm::vec3& dir, int count);
    void Dust(const glm::vec3& point, int count, float spread);

   private:
    enum class Kind : uint8_t { Blood, Spark, Dust };
    struct Particle {
        se::Entity entity;
        Kind       kind;
        bool       alive = false;
        glm::vec3  pos{0.0f}, vel{0.0f};
        float      life = 0.0f, maxLife = 1.0f, size = 0.02f;
    };
    struct Stain {
        se::Entity entity;
        bool       alive = false;
        glm::vec3  pos{0.0f};
        float      size = 0.1f, grow = 0.0f, yaw = 0.0f;
    };

    Particle* Acquire(Kind kind);
    void      AddStain(const glm::vec3& pos, float size);

    std::vector<Particle> particles_;
    std::vector<Stain>    stains_;
    size_t                nextStain_ = 0;
    Rng                   rng_{91u};
};

}  // namespace SwordDuel
