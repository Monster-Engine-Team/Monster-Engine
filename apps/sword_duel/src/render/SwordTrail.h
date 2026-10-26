#pragma once
/**
 * SwordTrail - Glowing ribbon left by the blade tip during a strike.
 *
 * Keeps the last few tenths of a second of blade positions, smooths them with
 * Catmull-Rom, and rebuilds a dynamic ribbon mesh every frame. Older samples narrow
 * towards the tip, which reads as a fade without needing transparency.
 */

#include <deque>
#include <memory>

#include "Surfaces.h"

namespace se {
class Scene;
class VertexBuffer;
class VertexArray;
}  // namespace se

namespace SwordDuel {

class SwordTrail {
   public:
    void Init(se::Scene& scene, const Surfaces& surfaces, const SurfaceDesc& look);
    void Clear();
    void Update(float dt, const glm::vec3& base, const glm::vec3& tip, bool emit);
    void Sync(const glm::vec3& cameraPos);

   private:
    struct Sample {
        glm::vec3 base, tip;
        float     age;
    };
    static constexpr int   kMaxSamples = 40;
    static constexpr float kLifetime   = 0.16f;

    std::deque<Sample>                samples_;
    std::shared_ptr<se::VertexBuffer> vertices_;
    std::shared_ptr<se::VertexArray>  mesh_;
    se::Entity                        entity_;
    glm::vec3                         lastBase_{0.0f}, lastTip_{0.0f};
    bool                              wasEmitting_ = false;
};

}  // namespace SwordDuel
