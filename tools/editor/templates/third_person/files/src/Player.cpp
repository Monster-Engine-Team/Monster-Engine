#include "Player.h"

#include "engine/animation/AnimationClip.h"
#include "engine/animation/AnimationLoader.h"
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/gameplay/Character.h"
#include "engine/gameplay/PlayerController.h"
#include "engine/input/InputManager.h"

void Player::Start() {
    if (auto* controller = GetEntity().FindComponent<se::PlayerController>())
        controller->SetMouseCaptured(true);
    for (se::Entity child : GetEntity().GetChildren())
        if (child.HasComponent<se::SkinnedModelComponent>())
            for (auto& clip : se::AnimationLoader::LoadFromModel(
                     child.GetComponent<se::SkinnedModelComponent>().File))
                clips_.push_back(std::move(clip));
}

void Player::Update(float) {
    auto* character = GetEntity().FindComponent<se::Character>();
    if (!character) return;
    const bool run = se::InputManager::Get().IsKeyDown(se::Key::LeftShift);
    character->GetMovementConfig().maxWalkSpeed = run ? runSpeed : walkSpeed;

    const se::Vector3 velocity = character->GetVelocity();
    const float       speed    = glm::length(se::Vector3(velocity.x, 0.0f, velocity.z));
    Play(speed < 0.3f ? "idle" : speed < 2.0f ? "walk" : speed < 4.5f ? "jog" : "sprint");
}

void Player::Play(const std::string& name) {
    if (name == playing_) return;
    playing_ = name;
    for (const auto& clip : clips_) {
        if (clip->GetName() != name) continue;
        for (se::Entity child : GetEntity().GetChildren())
            if (child.HasComponent<se::AnimatorComponent>())
                child.GetComponent<se::AnimatorComponent>().CrossfadeTo(clip, 0.2f);
    }
}
