#pragma once
// What the cluster samples share: a scene lit by a sky and a sun, a camera that flies, a panel with
// the cluster views and counts, and a run that takes a picture and ends (--capture).
#include <memory>
#include <string>

#include "engine/Camera.h"
#include "engine/ImGuiLayer.h"
#include "engine/Layer.h"
#include "engine/ecs/Entity.h"
#include "engine/ecs/Scene.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/SceneRenderer.h"

namespace samples {

// The command line, for both samples:
//   --count n         figures, or copies along each side of the field
//   --view n          the camera's place (the panel's buttons)
//   --at x,y,z,yaw,pitch   the camera anywhere else
//   --clusters n      the cluster view: 1 triangles, 2 clusters, 3 groups, 4 levels
//   --model file      the scene file to open (sponza_sample)
//   --capture x.bmp   saves the window after --after seconds (8), prints the counts and ends;
//                     the window opens on the second monitor and does not take the keyboard
struct Options {
    int         count = 0, view = 0, clusters = 0;
    float       after = 8.0f;
    std::string model, capture;
    bool        placed = false;  // --at: the camera from `at`, turned by yaw and pitch, in place of a view
    glm::vec3   at{0.0f};
    float       yaw = 0.0f, pitch = 0.0f;
};
Options& Args();

class SampleLayer : public se::Layer {
   public:
    explicit SampleLayer(const char* name) : Layer(name) {}

    void OnAttach() override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;
    void OnImGuiRender() override;

   protected:
    virtual void Build()              = 0;                 // the scene's contents, once
    virtual void Frame(float)           {}                 // before the scene's own update
    virtual void Submit(se::SceneRenderer&) {}             // what is drawn without an entity
    virtual void Panel()                {}                 // the sample's own controls
    virtual bool ShowsClusters() const  { return true; }   // the panel has the cluster views and counts
    virtual int  Views() const          { return 1; }
    virtual glm::vec3 ToSun() const     { return {0.5f, 1.0f, 0.45f}; }
    virtual void GoTo(int view)         = 0;
    void         Look(const glm::vec3& from, float yaw, float pitch);

    // A flat floor with its top at `top`, `half` metres to each side.
    void Floor(se::SceneRenderer& r, float top, float half, const glm::vec3& color);

    std::unique_ptr<se::Scene>    scene_;
    Camera                        camera_;
    std::shared_ptr<se::Material> material_;  // the scene's model shader, what reads cluster geometry
    float                         speed_ = 6.0f;

   private:
    std::unique_ptr<se::ImGuiLayer> ownImGui_;  // where the application draws no ImGui

    void DrawPanel();
    void ClusterControls();
    void Light();
    void Fly(float dt);
    void Capture();

    std::shared_ptr<se::TextureMaterial> floor_;
    se::ClusterRenderer::Stats           stats_;
    bool                                 counting_ = false, turning_ = false;
    float                                yaw_ = -90.0f, pitch_ = 0.0f, time_ = 0.0f, sinceCount_ = 1.0f;
    float                                ms_ = 0.0f;
};

// main() calls these: the command line (false: a wrong one, explained), then round the Application.
bool ParseArgs(int argc, char** argv);
void HideWhileOpening();
void PlaceWindow();

}  // namespace samples
