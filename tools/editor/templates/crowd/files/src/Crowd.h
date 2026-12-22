#pragma once
#include <memory>
#include <string>
#include <vector>

#include "engine/animation/Animator.h"
#include "engine/animation/PoseBank.h"
#include "engine/ecs/Component.h"
#include "engine/ecs/Entity.h"

// Fills the space in front of its entity with animated figures when the game starts.
//
// They stay cheap in two ways: the model is drawn as cluster geometry, whose detail the GPU picks,
// and figures on the same frame of a clip share one pose (PoseBank).
class Crowd : public se::Component {
   public:
    std::string model  = "assets/models/bodykun/BodyKun.glb";
    int         count  = 400;
    int         perRow = 25;
    float       gap    = 1.4f;  // metres between figures

    void Start() override;
    void Update(float dt) override;

   private:
    struct Figure {
        se::Entity entity;
        size_t     clip  = 0;
        float      phase = 0.0f;  // 0..1 of its clip
    };

    std::vector<std::shared_ptr<se::AnimationClip>> clips_;
    std::unique_ptr<se::Animator>                   animator_;  // makes the bank's poses
    se::PoseBank                                    poses_;
    std::vector<Figure>                             figures_;
    float                                           time_ = 0.0f;
};
