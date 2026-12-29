#include "engine/Window.h"

#include <GLFW/glfw3.h>

#include <stdexcept>
#include <thread>

#include "engine/Log.h"
#include "engine/core/ServiceLocator.h"
#include "engine/events/Events.h"
#include "engine/gfx/VkGl.h"
#include "engine/renderer/GraphicsContext.h"

#ifdef _WIN32
#include <utility>
#include <vector>
#define NOMINMAX
#define NOGDI
#define WIN32_LEAN_AND_MEAN
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
typedef unsigned __int64 QWORD;  // NEXTRAWINPUTBLOCK needs it
#endif

namespace se {

static bool s_GLFWInitialized = false;

static void GLFWErrorCallback(int error, const char* description) {
    SE_LOG_ERROR("GLFW Error ({}): {}", error, description);
}

EventBus* Window::event_bus_ = nullptr;

Window::Window(const WindowSpec& spec) : spec_(spec) {}

Window::~Window() {
    Shutdown();
}

#ifdef _WIN32
namespace {

// Raw mouse input, for the one window there is.
struct RawMouse {
    HWND    hwnd     = nullptr;
    WNDPROC previous = nullptr;
    bool    wanted   = false;  // registered whenever the window has the focus
    bool    moved    = false;
    double  x = 0.0, y = 0.0;  // where the cursor would be if nothing ever stopped it
    long    absX = 0, absY = 0;
    bool    haveAbs = false;
    float   wheel = 0.0f, wheelSide = 0.0f;
    std::vector<std::pair<int, bool>> buttons;  // button, pressed
};
RawMouse s_raw;

void RegisterRawMouse(bool on) {
    const RAWINPUTDEVICE device{0x01, 0x02, static_cast<DWORD>(on ? RIDEV_NOLEGACY : RIDEV_REMOVE), on ? s_raw.hwnd : nullptr};
    if (!RegisterRawInputDevices(&device, 1, sizeof(device)) && on) SE_LOG_WARN("Raw mouse input could not be registered");
    s_raw.haveAbs = false;
}

void FeedRawMouse(const RAWMOUSE& mouse) {
    if (mouse.usFlags & MOUSE_MOVE_ABSOLUTE) {
        // Remote desktops and streaming send positions, not movements.
        const bool all = (mouse.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
        const long x   = MulDiv(mouse.lLastX, GetSystemMetrics(all ? SM_CXVIRTUALSCREEN : SM_CXSCREEN), 65535);
        const long y   = MulDiv(mouse.lLastY, GetSystemMetrics(all ? SM_CYVIRTUALSCREEN : SM_CYSCREEN), 65535);
        if (s_raw.haveAbs && (x != s_raw.absX || y != s_raw.absY)) {
            s_raw.x += x - s_raw.absX;
            s_raw.y += y - s_raw.absY;
            s_raw.moved = true;
        }
        s_raw.absX    = x;
        s_raw.absY    = y;
        s_raw.haveAbs = true;
    } else if (mouse.lLastX != 0 || mouse.lLastY != 0) {
        s_raw.x += mouse.lLastX;
        s_raw.y += mouse.lLastY;
        s_raw.moved = true;
    }
    for (int button = 0; button < 5; ++button) {
        if (mouse.usButtonFlags & (1 << (2 * button))) s_raw.buttons.emplace_back(button, true);
        if (mouse.usButtonFlags & (1 << (2 * button + 1))) s_raw.buttons.emplace_back(button, false);
    }
    if (mouse.usButtonFlags & RI_MOUSE_WHEEL) s_raw.wheel += static_cast<SHORT>(mouse.usButtonData) / static_cast<float>(WHEEL_DELTA);
    if (mouse.usButtonFlags & RI_MOUSE_HWHEEL) s_raw.wheelSide += static_cast<SHORT>(mouse.usButtonData) / static_cast<float>(WHEEL_DELTA);
}

// What has piled up since the last frame, many events to a call.
void DrainRawMouse() {
    static QWORD buffer[4096];
    for (int round = 0; round < 64; ++round) {
        UINT       size  = sizeof(buffer);
        const UINT count = GetRawInputBuffer(reinterpret_cast<RAWINPUT*>(buffer), &size, sizeof(RAWINPUTHEADER));
        if (count == 0 || count == static_cast<UINT>(-1)) break;
        RAWINPUT* input = reinterpret_cast<RAWINPUT*>(buffer);
        for (UINT i = 0; i < count; ++i, input = NEXTRAWINPUTBLOCK(input)) {
            if (input->header.dwType == RIM_TYPEMOUSE) FeedRawMouse(input->data.mouse);
        }
    }
}

// In front of GLFW's: events that arrive while the other messages are being handled, and focus.
LRESULT CALLBACK RawMouseProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (s_raw.wanted) {
        if (message == WM_INPUT) {
            RAWINPUT input;
            UINT     size = sizeof(input);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
                input.header.dwType == RIM_TYPEMOUSE) {
                FeedRawMouse(input.data.mouse);
            }
        } else if (message == WM_KILLFOCUS) {
            RegisterRawMouse(false);
        } else if (message == WM_SETFOCUS) {
            RegisterRawMouse(true);
        }
    }
    return CallWindowProcW(s_raw.previous, hwnd, message, wparam, lparam);
}

}  // namespace
#endif

void Window::SetRawMouse(bool enabled) {
#ifdef _WIN32
    if (!window_handle_ || enabled == s_raw.wanted) return;
    if (!s_raw.previous) {
        s_raw.hwnd     = glfwGetWin32Window(window_handle_);
        s_raw.previous = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(s_raw.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&RawMouseProc)));
        if (!s_raw.previous) return;
    }
    s_raw.wanted = enabled;
    if (!enabled) {
        RegisterRawMouse(false);
        return;
    }
    glfwGetCursorPos(window_handle_, &s_raw.x, &s_raw.y);
    if (event_bus_) event_bus_->Invoke<MouseMovedEvent>(static_cast<float>(s_raw.x), static_cast<float>(s_raw.y));  // to move from
    if (GetForegroundWindow() == s_raw.hwnd) RegisterRawMouse(true);
#else
    (void)enabled;
#endif
}

void Window::PublishRawMouse() {
#ifdef _WIN32
    if (!event_bus_) return;
    if (s_raw.moved) event_bus_->Invoke<MouseMovedEvent>(static_cast<float>(s_raw.x), static_cast<float>(s_raw.y));
    for (const auto& [button, pressed] : s_raw.buttons) {
        if (pressed) event_bus_->Invoke<MouseButtonPressedEvent>(static_cast<MouseButton>(button));
        else event_bus_->Invoke<MouseButtonReleasedEvent>(static_cast<MouseButton>(button));
    }
    if (s_raw.wheel != 0.0f || s_raw.wheelSide != 0.0f) event_bus_->Invoke<MouseScrolledEvent>(s_raw.wheelSide, s_raw.wheel);
    s_raw.moved = false;
    s_raw.buttons.clear();
    s_raw.wheel = s_raw.wheelSide = 0.0f;
#endif
}

void Window::OnUpdate() {
#ifdef _WIN32
    if (s_raw.wanted) DrainRawMouse();
#endif
    glfwPollEvents();
    PublishRawMouse();
}

void Window::SetVSync(bool enabled) {
    if (vkgl::Active())
        vkgl::SetSwapInterval(enabled ? 1 : 0);
    else if (enabled)
        glfwSwapInterval(1);
    else
        glfwSwapInterval(0);

    vsync_ = enabled;
}

void Window::SetTitle(const std::string& title) {
    spec_.Title = title;
    glfwSetWindowTitle(window_handle_, spec_.Title.c_str());
}

bool Window::ShouldClose() const {
    return glfwWindowShouldClose(window_handle_);
}

void Window::RequestClose() const {
    if (event_bus_) { event_bus_->Invoke<WindowCloseEvent>(); }
    glfwSetWindowShouldClose(window_handle_, GLFW_TRUE);
}

void Window::SetTargetFPS(int fps) {
    target_fps_ = fps;
    if (fps > 0) {
        // Disable VSync when using manual FPS limiting
        SetVSync(false);
    }
}

void Window::ApplyFrameRateLimit() {
    if (target_fps_ <= 0) return;
    
    auto now = std::chrono::high_resolution_clock::now();
    auto frame_duration = std::chrono::duration<double>(1.0 / target_fps_);
    auto elapsed = now - last_frame_time_;
    
    if (elapsed < frame_duration) {
        auto sleep_time = frame_duration - elapsed;
        auto sleep_ms = std::chrono::duration_cast<std::chrono::milliseconds>(sleep_time);
        if (sleep_ms.count() > 0) {
            std::this_thread::sleep_for(sleep_ms);
        }
    }
    
    last_frame_time_ = std::chrono::high_resolution_clock::now();
}

void Window::SwapBuffers() const {
    context_->SwapBuffers();
}

Window* Window::Create(const WindowSpec& specification) {
    return new Window(specification);
}

void Window::Init() {
    event_bus_ = spec_.event_bus;

    if (!s_GLFWInitialized) {
        int success = glfwInit();
        if (!success) { throw std::runtime_error("Could not initialize GLFW!"); }
        glfwSetErrorCallback(GLFWErrorCallback);
        s_GLFWInitialized = true;
    }

    // Set OpenGL version hints (4.3 required for compute shaders)
    if (vkgl::Requested()) {
        vkgl::SetWindowHints();
    } else {
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    }
    glfwWindowHint(GLFW_DECORATED, spec_.Decorated);
    glfwWindowHint(GLFW_RESIZABLE, spec_.Resizable);
    glfwWindowHint(GLFW_VISIBLE, spec_.Visible);

#ifdef __APPLE__
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#endif

    SE_LOG_INFO("Creating window {} ({}, {})", spec_.Title, spec_.Width, spec_.Height);

    if (spec_.Fullscreen) {
        glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
        GLFWmonitor* primary_monitor = glfwGetPrimaryMonitor();

        int width, height;
        glfwGetMonitorWorkarea(primary_monitor, nullptr, nullptr, &width, &height);

        window_handle_ =
            glfwCreateWindow(width, height, spec_.Title.c_str(), primary_monitor, nullptr);
    }

    else {
        window_handle_ =
            glfwCreateWindow(spec_.Width, spec_.Height, spec_.Title.c_str(), nullptr, nullptr);

        // None where nobody is signed in at a screen (a run over ssh).
        int width = 1920, height = 1080;
        if (GLFWmonitor* primary_monitor = glfwGetPrimaryMonitor()) glfwGetMonitorWorkarea(primary_monitor, nullptr, nullptr, &width, &height);

        // to open in the center of screen
        glfwSetWindowPos(window_handle_, width / 2 - spec_.Width / 2,
                         height / 2 - spec_.Height / 2);
    }

    if (!window_handle_) {
        glfwTerminate();
        throw std::runtime_error("Failed to create GLFW window");
    }

    // Create graphics context
    context_ = std::make_unique<GraphicsContext>(window_handle_);
    context_->Init();

    glfwSetWindowUserPointer(window_handle_, this);

    // Set callbacks
    glfwSetFramebufferSizeCallback(window_handle_, FramebufferSizeCallback);

    glfwSetKeyCallback(
        window_handle_, [](WindowHandle window, int key, int scancode, int action, int mods) {
            if (!event_bus_) return;
            if (key < 0) return;

            switch (action) {
                case GLFW_PRESS: {
                    event_bus_->Invoke<KeyPressedEvent>(static_cast<KeyCode>(key), 0);
                    break;
                }
                case GLFW_RELEASE: {
                    event_bus_->Invoke<KeyReleasedEvent>(static_cast<KeyCode>(key));
                    break;
                }
                case GLFW_REPEAT: {
                    event_bus_->Invoke<KeyPressedEvent>(static_cast<KeyCode>(key), 1);
                    break;
                }
            }
        });

    glfwSetCharCallback(window_handle_, [](WindowHandle window, unsigned int codepoint) {
        if (!event_bus_) return;
        event_bus_->Invoke<TextInputEvent>(codepoint);
        if (codepoint <= 0xFFFFu) {
            event_bus_->Invoke<KeyTypedEvent>(static_cast<KeyCode>(codepoint));
        }
    });

    glfwSetMouseButtonCallback(
        window_handle_, [](WindowHandle window, int button, int action, int mods) {
            if (!event_bus_) return;
            if (button < 0) return;

            switch (action) {
                case GLFW_PRESS: {
                    event_bus_->Invoke<MouseButtonPressedEvent>(static_cast<MouseButton>(button));
                    break;
                }
                case GLFW_RELEASE: {
                    event_bus_->Invoke<MouseButtonReleasedEvent>(static_cast<MouseButton>(button));
                    break;
                }
            }
        });

    glfwSetCursorPosCallback(window_handle_, [](WindowHandle window, double xpos, double ypos) {
        if (!event_bus_) return;
#ifdef _WIN32
        if (s_raw.wanted) return;  // (GLFW putting the locked cursor back: PublishRawMouse tells the moves)
#endif
        event_bus_->Invoke<MouseMovedEvent>(static_cast<float>(xpos), static_cast<float>(ypos));
    });

    glfwSetScrollCallback(window_handle_, [](WindowHandle window, double xoffset, double yoffset) {
        if (!event_bus_) return;
        event_bus_->Invoke<MouseScrolledEvent>(static_cast<float>(xoffset),
                                               static_cast<float>(yoffset));
    });

    glfwSetWindowFocusCallback(window_handle_, [](WindowHandle window, int focused) {
        if (!event_bus_) return;
        event_bus_->Invoke<WindowFocusEvent>(focused == GLFW_TRUE);
    });

    // Set initial viewport
    int frame_buffer_width, frame_buffer_height;
    glfwGetFramebufferSize(window_handle_, &frame_buffer_width, &frame_buffer_height);
    glViewport(0, 0, frame_buffer_width, frame_buffer_height);
    
    // Apply VSync setting from WindowSpec
    SetVSync(spec_.VSync);
    SE_LOG_INFO("VSync: {}", spec_.VSync ? "enabled" : "disabled");
}

void Window::Shutdown() {
    context_.reset();  // the Vulkan backend's surface belongs to the window
    if (window_handle_) {
        glfwDestroyWindow(window_handle_);
        window_handle_ = nullptr;
    }
}

void Window::FramebufferSizeCallback(WindowHandle window, int width, int height) {
    int h = std::max(1, height);
    int w = std::max(1, width);

    if (event_bus_) {
        event_bus_->Invoke<WindowResizeEvent>(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    }

    glViewport(0, 0, w, h);
}

}  // namespace se