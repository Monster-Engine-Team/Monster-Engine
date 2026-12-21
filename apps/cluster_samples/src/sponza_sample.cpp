// A field of Sponza copies drawn as cluster geometry: 20 by 20 of them are 105 million triangles,
// of which the GPU draws the few its clusters choose.
//
// The model is Khronos' glTF sample Sponza. Its licence (Crytek's) keeps it out of the repository:
// download Models/Sponza from github.com/KhronosGroup/glTF-Sample-Assets into assets/models/sponza,
// or give its path with --model.
#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <gtc/matrix_transform.hpp>

#include "SampleBase.h"
#include "engine/Application.h"
#include "engine/Log.h"
#include "engine/renderer/ClusterScene.h"

namespace {

constexpr int   kMost  = 32;
constexpr float kStepX = 34.0f, kStepZ = 22.0f;  // a copy is 29.8 by 18.3 m: streets 4 m wide

class SponzaLayer : public samples::SampleLayer {
   public:
    SponzaLayer() : SampleLayer("Sponza") {}

   private:
    void Build() override {
        file_ = samples::Args().model.empty() ? "assets/models/sponza/glTF/Sponza.gltf" : samples::Args().model;
        if (samples::Args().count > 0) side_ = std::min(samples::Args().count, kMost);
        if (!std::filesystem::exists(file_)) why_ = "file not found";
        else loaded_ = model_.Load(file_, {}, why_);
        if (!loaded_) SE_LOG_ERROR("[sponza] cannot read {}: {}", file_, why_);

        se::SceneRenderer& r = se::Application::Get().GetRenderer().GetSceneRenderer();
        r.SetScreenProbeGi(bounce_);
    }

    void OnDetach() override {
        model_.Remove();
        SampleLayer::OnDetach();
    }

    // Every copy each frame: the GPU leaves out what is not seen.
    void Submit(se::SceneRenderer& r) override {
        Floor(r, -0.05f, 4000.0f, {0.30f, 0.28f, 0.25f});
        if (!loaded_) return;
        for (int i = 0; i < side_; ++i) {
            for (int k = 0; k < side_; ++k) {
                glm::mat4 at = glm::translate(glm::mat4(1.0f), {static_cast<float>(i - side_ / 2) * kStepX, 0.0f, static_cast<float>(k - side_ / 2) * kStepZ});
                if ((i + k) % 2) at = glm::rotate(at, glm::pi<float>(), {0.0f, 1.0f, 0.0f});
                model_.Place(r.Clusters(), material_, at);
            }
        }
    }

    void Panel() override {
        if (!loaded_) {
            ImGui::Text("Cannot read %s: %s", file_.c_str(), why_.c_str());
            ImGui::TextUnformatted("Download Models/Sponza from github.com/KhronosGroup/glTF-Sample-Assets\ninto assets/models/sponza and build again, or give its path with --model.");
            return;
        }
        ImGui::SliderInt("Copies a side", &side_, 1, kMost, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::Text("%d copies, %.1f M triangles", side_ * side_, static_cast<double>(model_.Triangles()) * side_ * side_ * 1e-6);
        if (ImGui::Checkbox("Bounced light", &bounce_)) se::Application::Get().GetRenderer().GetSceneRenderer().SetScreenProbeGi(bounce_);
    }

    int       Views() const override { return 3; }
    glm::vec3 ToSun() const override { return {0.35f, 1.0f, 0.22f}; }  // down into the atrium
    void GoTo(int view) override {
        if (view == 0) Look({-9.0f, 1.7f, 0.0f}, 0.0f, 4.0f);        // the middle copy's atrium
        if (view == 1) Look({60.0f, 45.0f, 60.0f}, -125.0f, -28.0f);  // over the field
        if (view == 2) Look({9.0f, 6.0f, -0.5f}, 180.0f, -12.0f);    // the atrium from above
    }

    se::ClusterScene model_;
    std::string      file_, why_;
    int              side_   = 20;
    bool             loaded_ = false, bounce_ = true;
};

}  // namespace

int main(int argc, char** argv) {
    if (!samples::ParseArgs(argc, argv)) return 1;
    samples::HideWhileOpening();
    se::Application app({.Name = "Sponza sample", .WindowWidth = 1600, .WindowHeight = 900, .WindowDecorated = true, .VSync = false, .StartMaximized = false});
    samples::PlaceWindow();
    app.PushLayer<SponzaLayer>();
    return app.Run();
}
