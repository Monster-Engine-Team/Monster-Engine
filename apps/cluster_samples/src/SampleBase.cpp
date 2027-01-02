#include "SampleBase.h"

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtc/matrix_transform.hpp>
#include <vector>

#include "engine/Application.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/input/InputManager.h"
#include "engine/renderer/PostProcessPipeline.h"
#include "engine/renderer/SkyLight.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/TonemappingPass.h"
#include "engine/resources/MaterialManager.h"
#include "engine/resources/MeshManager.h"

namespace samples {

namespace {
se::SceneRenderer& Renderer() { return se::Application::Get().GetRenderer().GetSceneRenderer(); }
}  // namespace

Options& Args() {
    static Options options;
    return options;
}

bool ParseArgs(int argc, char** argv) {
    Options& o = Args();
    for (int i = 1; i < argc; i += 2) {
        const std::string key = argv[i];
        const char*       v   = i + 1 < argc ? argv[i + 1] : nullptr;
        if (v && key == "--count") o.count = std::atoi(v);
        else if (v && key == "--view") o.view = std::atoi(v) - 1;
        else if (v && key == "--at") o.placed = std::sscanf(v, "%f,%f,%f,%f,%f", &o.at.x, &o.at.y, &o.at.z, &o.yaw, &o.pitch) == 5;
        else if (v && key == "--clusters") o.clusters = std::clamp(std::atoi(v), 0, se::ClusterRenderer::kViewModes - 1);
        else if (v && key == "--after") o.after = static_cast<float>(std::atof(v));
        else if (v && key == "--model") o.model = v;
        else if (v && key == "--capture") o.capture = v;
        else {
            std::printf("usage: %s [--count n] [--view n] [--at x,y,z,yaw,pitch] [--clusters 0-4] [--model file] [--capture x.bmp] [--after seconds]\n", argv[0]);
            return false;
        }
    }
    return true;
}

void HideWhileOpening() {
    if (Args().capture.empty() || !glfwInit()) return;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
}

void PlaceWindow() {
    if (Args().capture.empty()) return;
    auto*         window   = static_cast<GLFWwindow*>(se::Application::Get().GetWindow().GetNativeWindow());
    int           monitors = 0, x = 0, y = 0;
    GLFWmonitor** all      = glfwGetMonitors(&monitors);
    if (monitors > 1) {
        glfwGetMonitorWorkarea(all[1], &x, &y, nullptr, nullptr);
        glfwSetWindowPos(window, x + 40, y + 60);
    }
    glfwShowWindow(window);
}

void SampleLayer::OnAttach() {
    // The application draws ImGui in Debug builds only: in the others the sample does.
    if (!ImGui::GetCurrentContext()) {
        ownImGui_ = std::make_unique<se::ImGuiLayer>("cluster_samples");
        ownImGui_->SetWindow(static_cast<GLFWwindow*>(se::Application::Get().GetWindow().GetNativeWindow()));
        ownImGui_->OnAttach();
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;  // the panels stay inside the window, and in its capture
    }
    scene_ = std::make_unique<se::Scene>(GetName(), se::SceneSettings{.EnablePhysics = false});
    se::Application::Get().SetActiveScene(scene_.get());
    scene_->SetActiveCamera(&camera_);
    camera_.SetClip(0.1f, 5000.0f);

    const std::filesystem::path core = "assets/shaders/core";
    material_ = se::MaterialManager::CreateMaterial(se::MaterialManager::GetShader("ModelShader", core / "model.vert", core / "model.frag"));
    floor_    = std::make_shared<se::TextureMaterial>();
    floor_->RoughnessFactor = 0.9f;

    if (Args().clusters) se::ClusterRenderer::View() = Args().clusters;
    Light();
    Build();
    GoTo(std::clamp(Args().view, 0, Views() - 1));
    if (Args().placed) Look(Args().at, Args().yaw, Args().pitch);
    // Called once a frame, before the renderer chooses what it draws.
    Renderer().SetSubmitHook([this](se::SceneRenderer& r) { Submit(r); });
}

void SampleLayer::OnDetach() {
    Renderer().SetSubmitHook(nullptr);
    se::Application::Get().SetActiveScene(nullptr);
    scene_.reset();
    if (ownImGui_) ownImGui_->OnDetach();
    ownImGui_.reset();
}

// A clear day: the atmosphere drawn, and the scene lit by the same air.
void SampleLayer::Light() {
    se::SceneRenderer& r = Renderer();
    se::ClearDay       day;
    day.ToSun             = ToSun();
    const glm::vec3 toSun = glm::normalize(day.ToSun);
    r.SetAtmosphere(se::ClearDayAir(day));
    r.SetEnvironmentLighting(se::MakeSkyIbl(day));
    r.SetPhysicalShading(true);
    r.SetShadowStrength(1.0f);
    r.SetCSMEnabled(true);
    r.SetTaa(true);

    se::Entity sun = scene_->CreateEntity("Sun");
    sun.GetComponent<se::TransformComponent>().SetRotation({glm::degrees(std::asin(toSun.y)), glm::degrees(std::atan2(-toSun.x, -toSun.z)), 0.0f});
    auto& light       = sun.AddComponent<se::DirectionalLightComponent>();
    light.Color       = day.SunLight / 3.6f;
    light.Intensity   = 3.6f;
    light.CastShadows = true;
}

void SampleLayer::Look(const glm::vec3& from, float yaw, float pitch) {
    yaw_ = yaw, pitch_ = pitch;
    camera_.SetPosition(from);
    camera_.SetYaw(yaw);
    camera_.SetPitch(pitch);
}

void SampleLayer::Fly(float dt) {
    auto& input = se::InputManager::Get();
    // Held, the mouse is kept in place: it turns the camera past the window's border. (The frame it is caught in has no turn.)
    const bool turns = input.IsMouseButtonDown(1) && (turning_ || !ImGui::GetIO().WantCaptureMouse);
    if (turns != turning_) input.SetCursorMode(turns ? se::CursorMode::Locked : se::CursorMode::Normal);
    if (turns && turning_) {
        const se::Vector2 d = input.GetMouseDelta();
        yaw_ += d.x * 0.15f;
        pitch_ = std::clamp(pitch_ - d.y * 0.15f, -89.0f, 89.0f);
        camera_.SetYaw(yaw_);
        camera_.SetPitch(pitch_);
    }
    turning_ = turns;
    glm::vec3 way(0.0f);
    if (input.IsKeyDown(se::Key::W)) way += camera_.GetFront();
    if (input.IsKeyDown(se::Key::S)) way -= camera_.GetFront();
    if (input.IsKeyDown(se::Key::D)) way += camera_.GetRight();
    if (input.IsKeyDown(se::Key::A)) way -= camera_.GetRight();
    if (input.IsKeyDown(se::Key::E)) way.y += 1.0f;
    if (input.IsKeyDown(se::Key::Q)) way.y -= 1.0f;
    const float fast = input.IsKeyDown(se::Key::LeftShift) ? 6.0f : 1.0f;
    if (glm::length(way) > 0.0f) camera_.SetPosition(camera_.GetPosition() + glm::normalize(way) * speed_ * fast * dt);
}

void SampleLayer::OnUpdate(float dt) {
    time_ += dt;
    ms_ += (dt * 1000.0f - ms_) * (ms_ > 0.0f ? 0.05f : 1.0f);
    if (Args().capture.empty()) Fly(dt);
    Frame(dt);
    scene_->OnUpdate(dt);
    // (Each frame: the render settings put their own back when they are applied.)
    if (auto* post = Renderer().GetPostProcessPipeline())
        if (auto* tone = post->GetPass<se::TonemappingPass>()) {
            tone->SetOutputSrgb(true);
            tone->SetOperator(se::TonemapOperator::PbrNeutral);
            tone->SetAutoExposure(true, 0.22f, 0.45f, 8.0f);
            tone->SetLocalExposure(0.8f, 0.6f);  // shade beside sunlit ground stays readable
        }

    // The counts are read back from the GPU, which waits for it: once a second, and only if asked.
    se::ClusterRenderer& clusters = Renderer().Clusters();
    clusters.TakeReport(stats_);
    sinceCount_ += dt;
    if ((counting_ || !Args().capture.empty()) && sinceCount_ >= 1.0f) sinceCount_ = 0.0f, clusters.RequestReport();
}

void SampleLayer::OnRender() {
    scene_->OnRender();
    if (ownImGui_) {
        ownImGui_->Begin();
        DrawPanel();
        ownImGui_->End();
    }
    if (!Args().capture.empty() && time_ >= Args().after) Capture();
}

void SampleLayer::Floor(se::SceneRenderer& r, float top, float half, const glm::vec3& color) {
    floor_->BaseColor     = glm::vec4(color, 1.0f);
    const glm::mat4 place = glm::scale(glm::translate(glm::mat4(1.0f), {0.0f, top - 0.5f, 0.0f}), {2.0f * half, 1.0f, 2.0f * half});
    r.Submit(se::MeshManager::GetPrimitive(se::PrimitiveMeshType::Cube), material_, place, true, true, 2.0f * half, floor_);
}

void SampleLayer::OnImGuiRender() {
    if (!ownImGui_) DrawPanel();
}

void SampleLayer::ClusterControls() {
    ImGui::SeparatorText("Clusters");
    static const char* const kViews[] = {"Shaded", "Triangles", "Clusters", "Groups", "Levels"};
    ImGui::Combo("View", &se::ClusterRenderer::View(), kViews, IM_ARRAYSIZE(kViews));
    ImGui::Checkbox("Count what is drawn", &counting_);
    if (counting_ && stats_.Copies) {
        ImGui::Text("%u copies, %.1f M triangles whole", stats_.Copies, static_cast<double>(stats_.FullTriangles) * 1e-6);
        ImGui::Text("%.2f M triangles drawn, %u clusters", static_cast<double>(stats_.Triangles) * 1e-6, stats_.Clusters);
    }
}

void SampleLayer::DrawPanel() {
    ImGui::SetNextWindowPos({12.0f, 12.0f}, ImGuiCond_FirstUseEver);
    ImGui::Begin(GetName().c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::Text("%.1f ms a frame (%.0f a second)", ms_, 1000.0f / std::max(ms_, 0.01f));
    Panel();
    if (ShowsClusters()) ClusterControls();
    ImGui::SeparatorText("Camera");
    for (int i = 0; i < Views(); ++i) {
        ImGui::PushID(i);
        if (i) ImGui::SameLine();
        char label[8];
        std::snprintf(label, sizeof(label), "%d", i + 1);
        if (ImGui::Button(label)) GoTo(i);
        ImGui::PopID();
    }
    ImGui::TextUnformatted("Right button turns, WASD moves, Q/E down and up, Shift faster");
    ImGui::End();
}

// The window as a 24-bit BMP (rows from the bottom up, as OpenGL reads them), and the counts.
void SampleLayer::Capture() {
    int viewport[4] = {};
    glGetIntegerv(GL_VIEWPORT, viewport);
    const int            w = viewport[2], h = viewport[3], row = (w * 3 + 3) & ~3;
    std::vector<uint8_t> bgr(static_cast<size_t>(row) * h);
    glReadBuffer(GL_FRONT);  // the frame shown last
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, bgr.data());
    glReadBuffer(GL_BACK);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) std::swap(bgr[static_cast<size_t>(y) * row + x * 3], bgr[static_cast<size_t>(y) * row + x * 3 + 2]);
    uint8_t head[54] = {'B', 'M'};
    auto    put      = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) head[at + i] = static_cast<uint8_t>(v >> (8 * i)); };
    put(2, static_cast<uint32_t>(54 + bgr.size())), put(10, 54), put(14, 40), put(18, static_cast<uint32_t>(w)), put(22, static_cast<uint32_t>(h));
    head[26] = 1, head[28] = 24;
    std::ofstream out(Args().capture, std::ios::binary);
    out.write(reinterpret_cast<const char*>(head), sizeof(head));
    out.write(reinterpret_cast<const char*>(bgr.data()), static_cast<std::streamsize>(bgr.size()));
    std::printf("## %s: %.2f ms a frame, %u copies (%u skinned), %llu triangles whole, %u drawn in %u clusters, overflow %d\n", GetName().c_str(), ms_, stats_.Copies,
                stats_.SkinnedCopies, static_cast<unsigned long long>(stats_.FullTriangles), stats_.Triangles, stats_.Clusters, stats_.Overflow ? 1 : 0);
    std::fflush(stdout);
    se::Application::Get().Close();
}

}  // namespace samples
