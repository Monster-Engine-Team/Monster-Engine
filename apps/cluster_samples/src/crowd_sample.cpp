// A crowd of animated figures drawn as skinned cluster geometry: hundreds of BodyKuns that stand,
// walk, jog and sprint in place, each from its own point in its clip.
//
// Two things keep it cheap:
//  - every figure is cluster geometry (AutoClusters::SetSkinnedEnabled), so the GPU picks its
//    detail cluster by cluster;
//  - poses come from a bank (PoseBank): each clip's frames are worked out once at 30 a second, and
//    figures on the same frame share one set of bone matrices (AnimatorComponent::sharedPose).
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "SampleBase.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/animation/AnimationClip.h"
#include "engine/animation/AnimationLoader.h"
#include "engine/animation/Animator.h"
#include "engine/animation/PoseBank.h"
#include "engine/animation/SkinnedModel.h"
#include "engine/animation/SkinnedModelManager.h"
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/TextureMaterial.h"

namespace {

constexpr char  kModel[]   = "assets/models/bodykun/BodyKun.glb";
constexpr int   kPerRow    = 25;
constexpr float kGap       = 1.4f;   // metres between figures
constexpr int   kMost      = 2000;

// The same crowd on every run.
float Random(uint32_t x) {
    x ^= x >> 16, x *= 0x7feb352dU;
    x ^= x >> 15, x *= 0x846ca68bU;
    return static_cast<float>((x ^ (x >> 16)) & 0xFFFFFF) / 16777216.0f;
}

class CrowdLayer : public samples::SampleLayer {
   public:
    CrowdLayer() : SampleLayer("Crowd") {}

   private:
    struct Figure {
        se::Entity entity;
        size_t     clip  = 0;
        float      phase = 0.0f;  // 0..1 of its clip
    };

    void Build() override {
        se::AutoClusters::SetSkinnedEnabled(true);  // before the models are loaded: they keep their bind pose for it

        // One model a tint, each loaded afresh for materials of its own.
        for (const glm::vec3& tint : {glm::vec3(0.55f, 0.30f, 0.22f), glm::vec3(0.25f, 0.33f, 0.45f), glm::vec3(0.62f, 0.60f, 0.52f), glm::vec3(0.30f, 0.40f, 0.26f)}) {
            auto model = se::SkinnedModelManager::Load(kModel);
            se::SkinnedModelManager::Unload("BodyKun");
            if (!model) {
                SE_LOG_ERROR("[crowd] cannot read {}", kModel);
                return;
            }
            for (auto& mesh : model->GetMeshes()) {
                auto look             = std::make_shared<se::TextureMaterial>();
                look->BaseColor       = glm::vec4(tint, 1.0f);
                look->RoughnessFactor = 0.58f;
                mesh.SetMaterialInstance(nullptr);
                mesh.SetMaterial(look);
            }
            models_.push_back(model);
        }

        animator_ = std::make_unique<se::Animator>(models_[0]->GetModelData().get());
        for (auto& clip : se::AnimationLoader::LoadFromModel(kModel)) clips_.push_back(std::move(clip));
        if (samples::Args().count > 0) count_ = std::min(samples::Args().count, kMost);
        Resize();
    }

    void Resize() {
        if (models_.empty() || clips_.empty()) return;
        while (figures_.size() > static_cast<size_t>(count_)) scene_->DestroyEntity(figures_.back().entity), figures_.pop_back();
        while (figures_.size() < static_cast<size_t>(count_)) {
            const auto  i     = static_cast<uint32_t>(figures_.size());
            const auto& model = models_[i % models_.size()];
            Figure      f;
            f.entity = scene_->CreateEntity("Figure " + std::to_string(i));
            f.entity.AddComponent<se::SkinnedModelComponent>(model);
            f.entity.AddComponent<se::AnimatorComponent>().Init(model->GetModelData());
            auto& at = f.entity.GetComponent<se::TransformComponent>();
            at.SetPosition({(static_cast<float>(i % kPerRow) - 0.5f * (kPerRow - 1)) * kGap + 0.3f * (Random(5 * i) - 0.5f), 0.0f,
                            -5.0f - static_cast<float>(i / kPerRow) * kGap + 0.3f * (Random(5 * i + 1) - 0.5f)});
            at.SetRotation({0.0f, 360.0f * Random(5 * i + 2), 0.0f});
            f.clip  = std::min(static_cast<size_t>(Random(5 * i + 3) * static_cast<float>(clips_.size())), clips_.size() - 1);
            f.phase = Random(5 * i + 4);
            figures_.push_back(f);
        }
    }

    void Frame(float dt) override {
        if (!paused_) clock_ += dt;
        for (Figure& f : figures_) {
            const auto& clip = clips_[f.clip];
            const float time = static_cast<float>(clock_) + f.phase * clip->GetDurationInSeconds();
            f.entity.GetComponent<se::AnimatorComponent>().sharedPose = poses_.At(*animator_, clip, time);
        }
    }

    void Submit(se::SceneRenderer& r) override { Floor(r, 0.0f, 4000.0f, glm::vec3(0.25f)); }

    void Panel() override {
        if (figures_.empty()) ImGui::Text("Cannot read %s", kModel);
        if (ImGui::SliderInt("Figures", &count_, 1, kMost, "%d", ImGuiSliderFlags_AlwaysClamp)) Resize();
        ImGui::Checkbox("Pause", &paused_);
        ImGui::Text("%zu poses in the bank", poses_.Size());
    }

    int  Views() const override { return 3; }
    void GoTo(int view) override {
        if (view == 0) Look({0.0f, 1.7f, 0.0f}, -90.0f, -8.0f);
        if (view == 1) Look({0.0f, 9.0f, 6.0f}, -90.0f, -28.0f);
        if (view == 2) Look({0.0f, 1.1f, -1.8f}, -90.0f, -3.0f);
    }

    std::vector<std::shared_ptr<se::SkinnedModel>> models_;
    std::vector<std::shared_ptr<se::AnimationClip>> clips_;
    std::unique_ptr<se::Animator>                  animator_;  // makes the bank's poses
    std::vector<Figure>                            figures_;
    se::PoseBank                                   poses_;
    int                                            count_  = 400;
    double                                         clock_  = 0.0;
    bool                                           paused_ = false;
};

}  // namespace

int main(int argc, char** argv) {
    if (!samples::ParseArgs(argc, argv)) return 1;
    samples::HideWhileOpening();
    se::Application app({.Name = "Crowd sample", .WindowWidth = 1600, .WindowHeight = 900, .WindowDecorated = true, .VSync = false, .StartMaximized = false});
    samples::PlaceWindow();
    app.PushLayer<CrowdLayer>();
    return app.Run();
}
