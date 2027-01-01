#pragma once
// The GL calls the engine makes, carried out on Vulkan (the default; SE_GFX=gl for OpenGL). The engine, the game and
// ImGui keep calling GL through glad; Install() points glad's function pointers at this backend
// instead of a GL driver. Only the part of GL the engine uses is there: a call outside it is
// logged once by name and does nothing. docs/renderer/vulkan_port.md has the mapping.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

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

// What is drawn, dispatched and cleared between the two is left out by the GPU where the 32-bit number `at` bytes into the
// buffer is 0 as the first is reached; copies and uploads are not. Not one inside another. Without the extension, on OpenGL
// and after a flush in between, all of it runs. SE_VK_CONDITIONAL=0: it always does.
void BeginIfAny(unsigned buffer, std::size_t at);
void EndIfAny();
// Runs whatever that number is: what is made in between and read after EndIfAny too.
struct EvenIfNone {
    EvenIfNone();
    ~EvenIfNone();
    EvenIfNone(const EvenIfNone&)            = delete;
    EvenIfNone& operator=(const EvenIfNone&) = delete;
};

// For the frame log, on Vulkan: what was recorded since the last of these two is the pass `name`'s. Its draws, triangles,
// dispatches and uploads are counted and the worker's time on it; with SE_FRAME_DETAIL=1 the GPU counts too what it ran
// (primitives, pixels shaded, compute invocations), which breaks the render passes at each mark and so costs time.
void PassesBegin(uint32_t frame);
void PassEnd(const char* name);  // a literal
// What a buffer's contents arrive in: written by the thread of the backend, which then sets `there`.
struct Arrival {
    std::vector<uint8_t> bytes;
    std::atomic<bool>    there{false};
};
// A GL buffer copied as the commands before leave it, into `out` (as many bytes as it has room for) once the GPU has done
// that frame: two frames later, and nobody waits. For LateReadback.
void ReadLater(unsigned buffer, const std::shared_ptr<Arrival>& out);
// The mips of what is drawn on surfaces (textures with anisotropy) taken this much finer (below 0) or coarser: for a
// picture drawn smaller than it is shown. Does nothing on OpenGL.
void SetSurfaceLodBias(float bias);
// The card's memory this program holds and may hold before the system starts to move it out, in bytes; asked every few frames,
// from any thread. Zeros on OpenGL.
struct MemoryUse {
    uint64_t used = 0, budget = 0;
};
MemoryUse MemoryBudget();
// Who holds the video memory: into the frame log. `last`: names not yet looked up are waited for.
void LogMemory(bool last);

}  // namespace se::vkgl
