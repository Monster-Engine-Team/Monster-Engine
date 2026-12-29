#include "Viewer.h"

#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <filesystem>

#include "engine/Application.h"
#include "engine/input/InputManager.h"
#include "engine/renderer/PostProcessPipeline.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/TonemappingPass.h"

namespace sample {

namespace {
se::SceneRenderer& Renderer() { return se::Application::Get().GetRenderer().GetSceneRenderer(); }
}  // namespace

void Place(Camera& camera, const se::BakedScene& scene) {
    const glm::vec3 way = glm::normalize(scene.at - scene.from);
    camera.SetPosition(scene.from);
    camera.SetYaw(glm::degrees(std::atan2(way.z, way.x)));
    camera.SetPitch(glm::degrees(std::asin(way.y)));
    camera.SetZoom(scene.fov);
    camera.SetClip(0.03f, 300.0f);
}

void ViewerLayer::OnAttach() {
    if (!ImGui::GetCurrentContext()) {  // (the application draws ImGui in Debug builds only)
        imGui_ = std::make_unique<se::ImGuiLayer>("light_bake_sample");
        imGui_->SetWindow(static_cast<GLFWwindow*>(se::Application::Get().GetWindow().GetNativeWindow()));
        imGui_->OnAttach();
    }
    scene_ = std::make_unique<se::Scene>("Baked place", se::SceneSettings{.EnablePhysics = false});
    se::Application::Get().SetActiveScene(scene_.get());
    scene_->SetActiveCamera(&camera_);
    Renderer().SetOcclusionCullingEnabled(false);
    Renderer().SetSubmitHook([this](se::SceneRenderer& r) {
        if (room_) room_->Submit(r);
    });
    Open(path_);
}

void ViewerLayer::OnDetach() {
    Renderer().SetSubmitHook(nullptr);
    Renderer().SetEnvironmentLighting({});
    room_.reset();
    se::Application::Get().SetActiveScene(nullptr);
    scene_.reset();
    if (imGui_) imGui_->OnDetach();
}

void ViewerLayer::Open(const std::string& path) {
    se::BakedScene read;
    why_ = se::ReadBakedScene(path, read) ? "" : "Not a baked scene of this version: " + path;
    if (!why_.empty()) return;
    path_   = path;
    room_   = std::make_unique<se::BakedSceneDrawing>(read);
    meshes_ = static_cast<int>(read.meshes.size()), width_ = read.width, height_ = read.height;
    room_->GiveSky(Renderer());
    Place(start_, read);
    camera_ = start_;
    beside_.clear();
    std::error_code none;
    for (const auto& file : std::filesystem::directory_iterator(std::filesystem::absolute(path).parent_path(), none))
        if (file.path().extension() == ".bake") beside_.push_back(file.path().string());
}

void ViewerLayer::Fly(float dt) {
    auto& input = se::InputManager::Get();
    if (input.IsMouseButtonDown(1)) {
        const se::Vector2 d = input.GetMouseDelta();
        camera_.SetYaw(camera_.GetYaw() + d.x * 0.12f);
        camera_.SetPitch(std::clamp(camera_.GetPitch() - d.y * 0.12f, -89.0f, 89.0f));
    }
    glm::vec3 way(0.0f);
    if (input.IsKeyDown(se::Key::W)) way += camera_.GetFront();
    if (input.IsKeyDown(se::Key::S)) way -= camera_.GetFront();
    if (input.IsKeyDown(se::Key::D)) way += camera_.GetRight();
    if (input.IsKeyDown(se::Key::A)) way -= camera_.GetRight();
    if (input.IsKeyDown(se::Key::E)) way.y += 1.0f;
    if (input.IsKeyDown(se::Key::Q)) way.y -= 1.0f;
    if (glm::length(way) > 0.0f) camera_.SetPosition(camera_.GetPosition() + glm::normalize(way) * speed_ * (input.IsKeyDown(se::Key::LeftShift) ? 4.0f : 1.0f) * dt);
}

void ViewerLayer::OnUpdate(float dt) {
    ms_ += (dt * 1000.0f - ms_) * (ms_ > 0.0f ? 0.05f : 1.0f);
    if (!ImGui::GetIO().WantTextInput) Fly(dt);
    Renderer().SetDebugMode(lightAlone_ ? 13 : 0);
    if (auto* post = Renderer().GetPostProcessPipeline())
        if (auto* tone = post->GetPass<se::TonemappingPass>()) tone->SetOutputSrgb(true), tone->SetOperator(se::TonemapOperator::PbrNeutral), tone->SetAutoExposure(false), tone->SetExposure(exposure_);
    scene_->OnUpdate(dt);
}

void ViewerLayer::OnRender() {
    scene_->OnRender();
    if (!imGui_) return Panel();
    imGui_->Begin();
    Panel();
    imGui_->End();
}

void ViewerLayer::Panel() {
    ImGui::SetNextWindowPos({12.0f, 12.0f}, ImGuiCond_FirstUseEver);
    ImGui::Begin("Baked place", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    if (ImGui::BeginCombo("File", std::filesystem::path(path_).filename().string().c_str())) {
        for (size_t i = 0; i < beside_.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(std::filesystem::path(beside_[i]).filename().string().c_str(), beside_[i] == path_)) Open(std::string(beside_[i]));
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!why_.empty()) ImGui::TextUnformatted(why_.c_str());
    if (room_) {
        ImGui::Text("%d meshes, %zu triangles, map %d x %d", meshes_, room_->Triangles(), width_, height_);
        ImGui::Text("%.1f ms a frame", ms_);
        ImGui::Checkbox("Light alone", &lightAlone_);
        ImGui::Checkbox("Reflections", &room_->Light().Reflections);
        ImGui::Checkbox("Cubic read", &room_->Light().Cubic);
        ImGui::SliderFloat("Exposure", &exposure_, 0.1f, 10.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("Speed, m/s", &speed_, 0.2f, 10.0f, "%.1f");
        if (ImGui::Button("Back to the start")) camera_ = start_;
    }
    ImGui::TextUnformatted("Right button turns, WASD moves, Q/E down and up, Shift faster");
    ImGui::End();
}

}  // namespace sample
