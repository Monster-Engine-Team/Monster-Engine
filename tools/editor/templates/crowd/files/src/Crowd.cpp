#include "Crowd.h"

#include <random>

#include "engine/Log.h"
#include "engine/animation/AnimationClip.h"
#include "engine/animation/AnimationLoader.h"
#include "engine/animation/SkinnedModel.h"
#include "engine/animation/SkinnedModelManager.h"
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/TextureMaterial.h"

void Crowd::Start() {
    se::AutoClusters::SetSkinnedEnabled(true);  // before the models are loaded

    // One model a colour, each with materials of its own.
    std::vector<std::shared_ptr<se::SkinnedModel>> models;
    for (const glm::vec3& color :
         {glm::vec3(0.55f, 0.30f, 0.22f), glm::vec3(0.25f, 0.33f, 0.45f),
          glm::vec3(0.62f, 0.60f, 0.52f), glm::vec3(0.30f, 0.40f, 0.26f)}) {
        se::SkinnedModelManager::ClearCache();
        auto one = se::SkinnedModelManager::Load(model);
        if (!one) {
            SE_LOG_ERROR("Crowd: cannot read {}", model);
            return;
        }
        for (auto& mesh : one->GetMeshes()) {
            auto look             = std::make_shared<se::TextureMaterial>();
            look->BaseColor       = glm::vec4(color, 1.0f);
            look->RoughnessFactor = 0.58f;
            mesh.SetMaterialInstance(nullptr);
            mesh.SetMaterial(look);
        }
        models.push_back(std::move(one));
    }
    se::SkinnedModelManager::ClearCache();  // (these are the crowd's alone)

    animator_ = std::make_unique<se::Animator>(models[0]->GetModelData().get());
    for (auto& clip : se::AnimationLoader::LoadFromModel(model)) clips_.push_back(std::move(clip));
    if (clips_.empty()) return;

    std::mt19937                          random(1);  // the same crowd every time
    std::uniform_real_distribution<float> chance(0.0f, 1.0f);
    const se::Vector3 from = GetEntity().GetComponent<se::TransformComponent>().Position;
    for (int i = 0; i < count; ++i) {
        const auto& body = models[static_cast<size_t>(i) % models.size()];
        Figure      figure;
        figure.entity = GetScene()->CreateEntity("Figure " + std::to_string(i));
        figure.entity.AddComponent<se::SkinnedModelComponent>(body);
        figure.entity.AddComponent<se::AnimatorComponent>().Init(body->GetModelData());
        auto&      transform = figure.entity.GetComponent<se::TransformComponent>();
        const auto column = static_cast<float>(i % perRow), row = static_cast<float>(i / perRow);
        transform.SetPosition(from +
                              se::Vector3((column - 0.5f * static_cast<float>(perRow - 1)) * gap +
                                              0.3f * (chance(random) - 0.5f),
                                          0.0f, -row * gap + 0.3f * (chance(random) - 0.5f)));
        transform.SetRotation({0.0f, 360.0f * chance(random), 0.0f});
        figure.clip =
            static_cast<size_t>(chance(random) * static_cast<float>(clips_.size())) % clips_.size();
        figure.phase = chance(random);
        figures_.push_back(figure);
    }
}

void Crowd::Update(float dt) {
    time_ += dt;
    for (Figure& figure : figures_) {
        const auto& clip = clips_[figure.clip];
        figure.entity.GetComponent<se::AnimatorComponent>().sharedPose =
            poses_.At(*animator_, clip, time_ + figure.phase * clip->GetDurationInSeconds());
    }
}
