#include "engine/renderer/GraphicsContext.h"

#include <GLFW/glfw3.h>
#include <glad/glad.h>

#include <stdexcept>

#include "engine/Log.h"
#include "engine/gfx/VkGl.h"

namespace se {

GraphicsContext::GraphicsContext(GLFWwindow* windowHandle) : windowHandle_(windowHandle) {
    if (!windowHandle_) { throw std::runtime_error("Window handle is null!"); }
}

GraphicsContext::~GraphicsContext() { vkgl::Shutdown(); }

void GraphicsContext::Init() {
    if (vkgl::Requested()) {
        // The window was made without a GL context (Window::Init), so there is no GL to fall back to
        // here; Requested() already checked that a device can run the backend.
        if (!vkgl::Install(windowHandle_)) throw std::runtime_error("the Vulkan backend did not start (SE_GFX=gl runs on OpenGL)");
    } else {
        glfwMakeContextCurrent(windowHandle_);
        if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) throw std::runtime_error("Failed to initialize GLAD");
    }


    SE_LOG_INFO("OpenGL Info:");
    SE_LOG_INFO("  Vendor: {}", (const char*)glGetString(GL_VENDOR));
    SE_LOG_INFO("  Renderer: {}", (const char*)glGetString(GL_RENDERER));
    SE_LOG_INFO("  Version: {}", (const char*)glGetString(GL_VERSION));
}

void GraphicsContext::SwapBuffers() {
    if (vkgl::Active()) vkgl::Present();
    else glfwSwapBuffers(windowHandle_);
}

}  // namespace se