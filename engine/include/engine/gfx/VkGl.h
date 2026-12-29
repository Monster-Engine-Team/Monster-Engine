#pragma once
// The GL calls the engine makes, carried out on Vulkan (the default; SE_GFX=gl for OpenGL). The engine, the game and
// ImGui keep calling GL through glad; Install() points glad's function pointers at this backend
// instead of a GL driver. Only the part of GL the engine uses is there: a call outside it is
// logged once by name and does nothing. docs/renderer/vulkan_port.md has the mapping.

#include <cstdint>

struct GLFWwindow;

namespace se::vkgl {

// Run on Vulkan: the engine was built with the Vulkan SDK, SE_GFX is not "gl" and a Vulkan 1.4
// device with what the backend needs is there. Decided at the first call (after glfwInit).
bool Requested();
// Window hints for a window without a GL context. Call before glfwCreateWindow.
void SetWindowHints();
// Device, swapchain and glad's pointers. False (with the reason logged) when Vulkan cannot run;
// the caller then falls back to GL with a new window.
bool Install(GLFWwindow* window);
bool Active();
// glfwSwapBuffers: the frame's picture to the window.
void Present();
// A texture (rows as GL draws them, bottom first) to a window beside the main one, made without a GL
// context: a panel dragged out of the program. On the thread the windows were made on, before Present.
void PresentTexture(GLFWwindow* window, unsigned texture);
// Before such a window is destroyed.
void ForgetWindow(GLFWwindow* window);
// glfwSwapInterval.
void SetSwapInterval(int interval);
void Shutdown();

// The dispatches between the two run at the same time on the GPU: none may read or write what another of
// them writes. Outside, each waits for all before it. A change to a buffer in between makes the
// next one wait. Does nothing on OpenGL. SE_VK_OVERLAP=0: they wait as the others do.
void BeginOverlap();
void EndOverlap();
struct Overlap {
    Overlap() { BeginOverlap(); }
    ~Overlap() { EndOverlap(); }
    Overlap(const Overlap&)            = delete;
    Overlap& operator=(const Overlap&) = delete;
};

// For the frame log, on Vulkan: what was recorded since the last of these two is the pass `name`'s. Its draws, triangles,
// dispatches and uploads are counted and the worker's time on it; with SE_FRAME_DETAIL=1 the GPU counts too what it ran
// (primitives, pixels shaded, compute invocations), which breaks the render passes at each mark and so costs time.
void PassesBegin(uint32_t frame);
void PassEnd(const char* name);  // a literal
// Who holds the video memory: into the frame log. `last`: names not yet looked up are waited for.
void LogMemory(bool last);

}  // namespace se::vkgl
