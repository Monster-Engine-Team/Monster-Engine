#pragma once
#include <memory>
#include <string>
#include <vector>

#include "engine/Camera.h"
#include "engine/ImGuiLayer.h"
#include "engine/Layer.h"
#include "engine/ecs/Scene.h"
#include "engine/lightbake/BakedScene.h"
#include "engine/renderer/BakedSceneDrawing.h"

namespace sample {

// The camera where the baked scene says a look at it should start.
void Place(Camera& camera, const se::BakedScene& scene);

// Flies through one baked place: its light with its colours, or the light alone.
class ViewerLayer : public se::Layer {
   public:
    explicit ViewerLayer(std::string path) : Layer("Light bake sample"), path_(std::move(path)) {}

    void OnAttach() override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;

   private:
    void Open(const std::string& path);
    void Fly(float dt);
    void Panel();

    std::unique_ptr<se::ImGuiLayer>        imGui_;
    std::unique_ptr<se::Scene>             scene_;
    std::unique_ptr<se::BakedSceneDrawing> room_;
    Camera                                 camera_, start_;
    std::vector<std::string>               beside_;  // the other .bake files of its folder
    std::string                            path_, why_;
    int                                    meshes_ = 0, width_ = 0, height_ = 0;
    bool                                   lightAlone_ = false;
    float                                  exposure_ = 1.0f, speed_ = 1.5f, ms_ = 0.0f;
};

}  // namespace sample
