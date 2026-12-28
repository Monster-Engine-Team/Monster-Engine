#pragma once
#include <memory>
#include <string>
#include <vector>

#include "engine/ecs/Component.h"

namespace se {
class AnimationClip;
}

// Beside a Character and a PlayerController: runs while Shift is held, and plays on the model (a
// child of this entity) the clip that goes with the speed.
//
// W A S D to move, the mouse to look, Space to jump, Tab to free the mouse.
class Player : public se::Component {
   public:
    float walkSpeed = 3.0f;
    float runSpeed  = 6.0f;

    void Start() override;
    void Update(float dt) override;

   private:
    void Play(const std::string& clip);

    std::vector<std::shared_ptr<se::AnimationClip>> clips_;
    std::string                                     playing_;
};
