// The game's own components. "Compile game code" in the editor compiles this folder and loads it.
#include "engine/core/GameModule.h"
#include "engine/ecs/Component.h"
#include "engine/ecs/SimpleComponents.h"

// An example: turns its entity while the game plays.
class Spin : public se::Component {
   public:
    float speed = 90.0f;  // degrees a second

    void Update(float dt) override {
        auto& transform = GetEntity().GetComponent<se::TransformComponent>();
        transform.SetRotation(transform.Rotation + se::Vector3(0.0f, speed * dt, 0.0f));
    }
};

SE_GAME_MODULE(registry) {
    registry.Register<Spin>("Spin").Field("speed", &Spin::speed).Range(-720, 720);
}
