#include "engine/ImGuiLayer.h"

#include <GLFW/glfw3.h>
#include <glad/glad.h>
#include <imgui.h>

#include "engine/Log.h"
#include "engine/core/Project.h"
#include "engine/ui/ImGuiTheme.h"
#include "backends/imgui_impl_glfw.h"
#include "engine/gfx/VkGl.h"
#include "backends/imgui_impl_opengl3.h"

namespace se {

namespace {
// On Vulkan a window outside the main one has no GL context to draw in: it is drawn in a texture,
// which the backend then shows in the window.
struct Picture {
    GLuint framebuffer = 0, texture = 0;
    int    width = 0, height = 0;
};

void DrawOutside(ImGuiViewport* viewport, void*) {
    auto* picture = static_cast<Picture*>(viewport->RendererUserData);
    if (!picture) {
        viewport->RendererUserData = picture = new Picture();
        glGenFramebuffers(1, &picture->framebuffer);
        glGenTextures(1, &picture->texture);
    }
    const ImDrawData* data = viewport->DrawData;
    const int         w    = static_cast<int>(data->DisplaySize.x * data->FramebufferScale.x);
    const int         h    = static_cast<int>(data->DisplaySize.y * data->FramebufferScale.y);
    if (w <= 0 || h <= 0) return;
    glBindFramebuffer(GL_FRAMEBUFFER, picture->framebuffer);
    if (w != picture->width || h != picture->height) {
        GLint bound = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        glBindTexture(GL_TEXTURE_2D, picture->texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, picture->texture, 0);
        picture->width = w, picture->height = h;
    }
    if (!(viewport->Flags & ImGuiViewportFlags_NoRendererClear)) {
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    ImGui_ImplOpenGL3_RenderDrawData(viewport->DrawData);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void ShowOutside(ImGuiViewport* viewport, void*) {
    if (const auto* picture = static_cast<Picture*>(viewport->RendererUserData); picture && picture->width)
        vkgl::PresentTexture(static_cast<GLFWwindow*>(viewport->PlatformHandle), picture->texture);
}

void ForgetOutside(ImGuiViewport* viewport) {
    auto* picture = static_cast<Picture*>(viewport->RendererUserData);
    if (!picture) return;
    vkgl::ForgetWindow(static_cast<GLFWwindow*>(viewport->PlatformHandle));
    glDeleteFramebuffers(1, &picture->framebuffer);
    glDeleteTextures(1, &picture->texture);
    delete picture;
    viewport->RendererUserData = nullptr;
}
}  // namespace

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
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;

    float scale = 1.0f;
    glfwGetWindowContentScale(window_, &scale, nullptr);
    theme::Apply(scale);
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
        ImGui::GetStyle().WindowRounding = 0.0f;  // (as the windows outside the main one)
    }

    // Setup Platform/Renderer backends
    const char* glsl_version = "#version 330 core";
    if (vkgl::Active()) ImGui_ImplGlfw_InitForOther(window_, true);
    else ImGui_ImplGlfw_InitForOpenGL(window_, true);
    ImGui_ImplOpenGL3_Init(glsl_version);
    if (vkgl::Active()) {
        ImGuiPlatformIO& platform       = ImGui::GetPlatformIO();
        platform.Renderer_RenderWindow  = DrawOutside;
        platform.Renderer_SwapBuffers   = ShowOutside;
        platform.Renderer_DestroyWindow = ForgetOutside;
    }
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