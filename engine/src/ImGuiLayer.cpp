#include "engine/ImGuiLayer.h"

#include <GLFW/glfw3.h>
#include <imgui.h>

#include "engine/Log.h"
#include "engine/core/Project.h"
#include "backends/imgui_impl_glfw.h"
#include "engine/gfx/VkGl.h"
#include "backends/imgui_impl_opengl3.h"

namespace se {

ImGuiLayer::ImGuiLayer() : Layer("ImGuiLayer") {}

ImGuiLayer::ImGuiLayer(const std::string& appName) : Layer("ImGuiLayer"), appName_(appName) {}

ImGuiLayer::~ImGuiLayer() {}

void ImGuiLayer::SetWindow(GLFWwindow* window) {
    window_ = window;
}

void ImGuiLayer::SetAppName(const std::string& appName) {
    appName_ = appName;
}

void ImGuiLayer::OnAttach() {
    SE_LOG_INFO("ImGuiLayer::OnAttach for app: {}", appName_);

    // Setup Dear ImGui context
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    (void)io;

    // One layout file per application, in the project when there is one
    iniFilePath_ = (Project::IsOpen() ? Project::SavedDir() : std::filesystem::path("assets")).string() + "/imgui_" + appName_ + ".ini";
    io.IniFilename = iniFilePath_.c_str();
    SE_LOG_INFO("ImGui ini file: {}", iniFilePath_);

    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    // Windows outside the main one need a GL context each; the Vulkan backend has a single swapchain.
    if (!vkgl::Active()) io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;

    // Setup Dear ImGui style
    ImGui::StyleColorsDark();

    // When viewports are enabled we tweak WindowRounding/WindowBg so platform windows can look
    // identical to regular ones.
    ImGuiStyle& style = ImGui::GetStyle();
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
        style.WindowRounding              = 0.0f;
        style.Colors[ImGuiCol_WindowBg].w = 1.0f;
    }

    // Setup Platform/Renderer backends
    const char* glsl_version = "#version 330 core";
    ImGui_ImplGlfw_InitForOpenGL(window_, true);
    ImGui_ImplOpenGL3_Init(glsl_version);
}

void ImGuiLayer::OnDetach() {
    SE_LOG_INFO("ImGuiLayer::OnDetach");

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
}

void ImGuiLayer::OnUpdate(float ts) {
    // ImGui doesn't need per-frame update logic here
}

void ImGuiLayer::OnRender() {
    // Rendering is handled by Begin/End
}

void ImGuiLayer::Begin() {
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

void ImGuiLayer::End() {
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

    ImGuiIO& io = ImGui::GetIO();
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
        GLFWwindow* backup_current_context = glfwGetCurrentContext();
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
        glfwMakeContextCurrent(backup_current_context);
    }
}

}  // namespace se