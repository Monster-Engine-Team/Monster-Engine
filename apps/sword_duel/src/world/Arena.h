#pragma once
/**
 * Arena - Ruined stone courtyard at dusk where the duel happens.
 *
 * Packed earth, a cracked flagstone circle, a ring of broken pillars, low walls and
 * braziers whose flames flicker every frame.
 */

#include <vector>

#include "../core/DuelMath.h"
#include "../render/Surfaces.h"

namespace se {
class Scene;
}

namespace SwordDuel {

class Arena {
   public:
    void  Build(se::Scene& scene, const Surfaces& surfaces);
    void  Update(float dt);
    void  Sync();
    float FightRadius() const { return 11.5f; }
    float WallRadius() const { return 16.5f; }

   private:
    struct Flame {
        se::Entity entity;
        glm::vec3  base{0.0f};
        float      seed = 0.0f;
        float      size = 0.2f;
    };

    se::Entity Static(se::Scene& scene, const Surfaces& surfaces, const char* name, int primitive,
                      const glm::vec3& pos, const glm::vec3& scale, float yawDeg, const SurfaceDesc& desc,
                      bool shadows = true);
    void       Brazier(se::Scene& scene, const Surfaces& surfaces, const glm::vec3& pos);

    std::vector<Flame> flames_;
    float              time_ = 0.0f;
    Rng                rng_{2024u};
};

}  // namespace SwordDuel
