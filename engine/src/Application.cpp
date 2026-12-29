#include "engine/Application.h"

#include <GLFW/glfw3.h>

#include <cstdlib>
#include <glm.hpp>

#include "Engine.h"
#include "engine/Log.h"
#include "engine/console/ConsoleSystem.h"
#include "engine/console/DeveloperConsoleLayer.h"
#include "engine/core/Build.h"
#include "engine/core/ServiceLocator.h"
#include "engine/core/Time.h"
#include "engine/debug/DebugConfig.h"
#include "engine/debug/DebugTools.h"
#include "engine/perf/FrameLog.h"
#include "engine/renderer/OverdrawView.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/events/Events.h"
#include "engine/input/InputManager.h"
#include "engine/perf/PerfOverlay.h"
#include "engine/ui/native/NativeUiLayer.h"
#include "engine/ui/native/NativeUiRenderer.h"
#include "engine/ui/native/retained/RetainedUi.h"
#include "engine/ui/scene/SceneUI.h"

namespace se {
Application* Application::s_Instance = nullptr;

Application::Application(const ApplicationSpecification& specification) : specification_(specification) {
    if (s_Instance) {
        SE_LOG_ERROR("Application already exists!");
        return;
    }
    s_Instance = this;

#ifdef DEBUG
    LogInit(true);
#endif

    if (Logger()) Logger()->info("Monster Engine {}", BuildName());

    InputManager::Get().Init(event_bus_.get());

    WindowSpec windowSpec;
    windowSpec.Title      = specification.Name;
    windowSpec.Width      = specification.WindowWidth;
    windowSpec.Height     = specification.WindowHeight;
    windowSpec.Decorated  = specification.WindowDecorated;
    windowSpec.Fullscreen = specification.Fullscreen;
    windowSpec.VSync      = specification.VSync;
    windowSpec.Resizable  = specification.Resizable;
    windowSpec.Visible     = specification.Visible;
    windowSpec.IconPath   = specification.IconPath;
    windowSpec.event_bus   = event_bus_.get();

    // Create window
    window_ = std::unique_ptr<Window>(Window::Create(windowSpec));
    window_->Init();

    // Create and initialize renderer
    renderer_ = std::make_unique<Renderer>();
    renderer_->Init();

    // Register services with ServiceLocator
    ServiceLocator::Get().ProvideRenderer(renderer_.get());
    ServiceLocator::Get().ProvideInputManager(&InputManager::Get());
    ServiceLocator::Get().ProvideEventBus(event_bus_.get());

    // Set default clear color
    renderer_->SetClearColor(0.1f, 0.1f, 0.15f, 1.0f);

    // Console render switches (r_*) drive the scene renderer.
    render_settings_system_ = std::make_unique<RenderSettingsSystem>();
    render_settings_system_->Init(&renderer_->GetSceneRenderer());
    ServiceLocator::Get().ProvideRenderSettingsSystem(render_settings_system_.get());

    // Native UI (console, retained widgets) lays out in window points; the framebuffer size is
    // corrected on the first resize check of the main loop.
    {
        int winW = static_cast<int>(specification.WindowWidth);
        int winH = static_cast<int>(specification.WindowHeight);
        glfwGetWindowSize(window_->GetNativeWindow(), &winW, &winH);
        ui::NativeUiRenderer::Get().Init(static_cast<uint32_t>(winW), static_cast<uint32_t>(winH));
        ui::retained::RetainedUiContext::Get().Init();
        ui::retained::RetainedUiContext::Get().SetViewport(static_cast<float>(winW),
                                                           static_cast<float>(winH));
    }

    // One layout file per app name
    if (specification.EnableImGui) {
        imguiLayer_ = std::make_shared<ImGuiLayer>(specification.Name);
        imguiLayer_->SetWindow(window_->GetNativeWindow());
        imguiLayer_->OnAttach();
    }

    // Register event listeners with the new EventBus
    event_bus_->AddListener<WindowResizeEvent>(SE_BIND_EVENT_FN(OnWindowResize));
    event_bus_->AddListener<WindowMinimizeEvent>(SE_BIND_EVENT_FN(OnWindowMinimize));
    event_bus_->AddListener<WindowCloseEvent>(SE_BIND_EVENT_FN(OnWindowClose));

    event_bus_->AddListener<WindowFocusEvent>(
        [](const WindowFocusEvent& e) { InputManager::Get().OnWindowFocusChanged(e.focused); });

    // Forward input events to InputManager
    event_bus_->AddListener<KeyPressedEvent>(
        [](const KeyPressedEvent& e) { InputManager::Get().OnKeyPressed(e.keyCode, e.IsRepeat()); });
    event_bus_->AddListener<KeyReleasedEvent>(
        [](const KeyReleasedEvent& e) { InputManager::Get().OnKeyReleased(e.keyCode); });
    event_bus_->AddListener<MouseButtonPressedEvent>([](const MouseButtonPressedEvent& e) {
        InputManager::Get().OnMouseButtonPressed(e.button);
    });
    event_bus_->AddListener<MouseButtonReleasedEvent>([](const MouseButtonReleasedEvent& e) {
        InputManager::Get().OnMouseButtonReleased(e.button);
    });
    event_bus_->AddListener<MouseMovedEvent>(
        [](const MouseMovedEvent& e) { InputManager::Get().OnMouseMoved(e.x, e.y); });
    event_bus_->AddListener<MouseScrolledEvent>(
        [](const MouseScrolledEvent& e) { InputManager::Get().OnMouseScrolled(e.yOffset); });
    event_bus_->AddListener<TextInputEvent>(
        [](const TextInputEvent& e) { InputManager::Get().OnTextInput(e.codepoint); });

    ConsoleSystem::Get().Init();
    ServiceLocator::Get().ProvideConsoleSystem(&ConsoleSystem::Get());
    PushOverlay<ui::NativeUiLayer>();
    if (specification.DeveloperConsole) {
        PushOverlay<DeveloperConsoleLayer>();
        if (const char* open = std::getenv("SE_CONSOLE_OPEN"); open && open[0] == '1') {
            ConsoleSystem::Get().SetVisible(true);
        }
    }

    SE_LOG_INFO("Application initialized successfully");
}

Application::~Application() {
    SE_LOG_INFO("Shutting down Simple Engine");

    if (imguiLayer_) { imguiLayer_->OnDetach(); }
    
    // Shutdown console before input, because it persists bindings through InputManager.
    ConsoleSystem::Get().Shutdown();

    // Shutdown input manager
    InputManager::Get().Shutdown();

    // Shutdown performance overlay
    perf::PerfOverlay::Shutdown();

    // Cleanup layers
    for (auto& layer : layer_stack_) { layer->OnDetach(); }
    layer_stack_.clear();

    // Cleanup systems (the GL context is still alive here)
    ui::retained::RetainedUiContext::Get().Shutdown();
    ui::NativeUiRenderer::Get().Shutdown();
    SceneUI::Shutdown();
    if (render_settings_system_) render_settings_system_->Shutdown();
    render_settings_system_.reset();
    renderer_.reset();

    // Reset ServiceLocator
    ServiceLocator::Get().Reset();

    // The window goes before GLFW itself, or GLFW reports it is not initialized.
    window_.reset();
    glfwTerminate();

    s_Instance = nullptr;
}

namespace {
// SE_FRAME_LOG=<file>: every frame's times, the GPU's passes with them.
void StartFrameLog(Renderer& renderer) {
    perf::FrameLog::Get().NameThread("main");
    const char* file = std::getenv("SE_FRAME_LOG");
    if (!file || !*file) return;
    const char* detail = std::getenv("SE_FRAME_DETAIL");
    if (perf::FrameLog::Get().Start({.file = file, .detail = detail && detail[0] == '1'})) renderer.GetSceneRenderer().GiMarks().On = true;
    else SE_LOG_ERROR("SE_FRAME_LOG: cannot write {}", file);
}
}  // namespace

int Application::Run() {
    running_        = true;
    double lastTime = glfwGetTime();

    SE_LOG_INFO("Application main loop started");

    StartFrameLog(*renderer_);
    OverdrawView::Get().Start(*renderer_);
    while (running_) {
        perf::FrameLog::Get().NextFrame();
        // Check for window close
        if (specification_.CloseOnEscape && !ConsoleSystem::Get().IsVisible() && InputManager::Get().IsKeyDown(Key::Escape)) {
            window_->RequestClose();
        }

        // Calculate timestep
        const double currentTime = glfwGetTime();
        const float  frameTime   = static_cast<float>(currentTime - lastTime);
        const float  timestep    = specification_.FixedTimestep > 0.0f
                                       ? specification_.FixedTimestep
                                       : glm::clamp(frameTime, 0.0f, 0.1f);
        lastTime                 = currentTime;

        // Update global time
        Time::Update(timestep);

        // Update Input Manager
        InputManager::Get().Update();

        {
            SE_FRAME_SCOPE("Window events");
            // Poll events
            window_->OnUpdate();

            // Dispatch events from the EventBus
            event_bus_->dispatch();
        }

        // Skip rendering if minimized
        if (minimized_) continue;
        
        // Begin debug profiling frame
        SE_DEBUG_TOOLS_FRAME_BEGIN();

        // IMPORTANT: Update viewport BEFORE BeginFrame
        // BeginFrame reads GL_VIEWPORT to determine HDR framebuffer size.
        // We must ensure glViewport reflects the actual framebuffer size first.
        int width, height;
        glfwGetFramebufferSize(window_->GetNativeWindow(), &width, &height);
        if (width > 0 && height > 0) {
            glViewport(0, 0, width, height);
            int winWidth = width, winHeight = height;
            glfwGetWindowSize(window_->GetNativeWindow(), &winWidth, &winHeight);
            auto& nativeUi = ui::NativeUiRenderer::Get();
            if (window_->GetWidth() != static_cast<uint32_t>(width) ||
                window_->GetHeight() != static_cast<uint32_t>(height) ||
                nativeUi.GetViewportWidth() != static_cast<float>(winWidth) ||
                nativeUi.GetViewportHeight() != static_cast<float>(winHeight)) {
                window_->SetWidth(width);
                window_->SetHeight(height);
                nativeUi.OnResize(static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                  static_cast<uint32_t>(winWidth), static_cast<uint32_t>(winHeight));
                ui::retained::RetainedUiContext::Get().SetViewport(static_cast<float>(winWidth),
                                                                   static_cast<float>(winHeight));
            }
        }

        if (render_settings_system_ && render_settings_system_->IsDirty()) {
            render_settings_system_->Apply();
        }

        {
            SE_PROFILE_SCOPE_COLOR("BeginFrame", ProfilerColors::Clouds);
            renderer_->BeginFrame();
        }

        {
            SE_PROFILE_SCOPE_COLOR("Clear", ProfilerColors::Clouds);
            renderer_->Clear();
        }

        {
            SE_PROFILE_SCOPE_COLOR("Layers Update", ProfilerColors::Turquoise);
            // While the console is open, only the console reads input.
            for (const std::unique_ptr<Layer>& layer : layer_stack_) {
                InputManager::Get().SetInputSuppressed(ConsoleSystem::Get().IsVisible() &&
                                                       layer->GetName() != "DeveloperConsoleLayer");
                layer->OnUpdate(timestep);
            }
            InputManager::Get().SetInputSuppressed(false);
        }

        {
            SE_PROFILE_SCOPE_COLOR("Layers Render", ProfilerColors::Emerald);
            ui::NativeUiRenderer::Get().BeginFrame();
            for (const std::unique_ptr<Layer>& layer : layer_stack_) {
                InputManager::Get().SetInputSuppressed(ConsoleSystem::Get().IsVisible() &&
                                                       layer->GetName() != "DeveloperConsoleLayer");
                layer->OnRender();
            }
            InputManager::Get().SetInputSuppressed(false);
            ui::NativeUiRenderer::Get().EndFrame();
        }
        
        // Update and render performance overlay (works in both Debug and Release)
        perf::PerfOverlay::Update(frameTime);
        perf::PerfOverlay::Render();

        {
            SE_PROFILE_SCOPE_COLOR("EndFrame", ProfilerColors::Clouds);
            renderer_->EndFrame();
        }
        OverdrawView::Get().Draw(width, height);

        // Native UI (console, retained widgets) over the finished frame, under ImGui.
        ui::NativeUiRenderer::Get().Render();

        if (imguiLayer_) {
            SE_PROFILE_SCOPE_COLOR("ImGui", ProfilerColors::SunFlower);
            
            {
                SE_PROFILE_SCOPE_COLOR("ImGui::Begin", ProfilerColors::Carrot);
                imguiLayer_->Begin();
            }

            {
                SE_PROFILE_SCOPE_COLOR("ImGui::Layers", ProfilerColors::Alizarin);
                // Let layers draw their ImGui
                for (const std::unique_ptr<Layer>& layer : layer_stack_) { layer->OnImGuiRender(); }
            }
            
            // Render debug tools (only in Debug builds)
            // Note: This includes the profiler itself - timing here is recursive
            SE_DEBUG_TOOLS_RENDER();

            {
                SE_PROFILE_SCOPE_COLOR("ImGui::End", ProfilerColors::Amethyst);
                imguiLayer_->End();
            }
        }
        
        // End debug profiling frame
        SE_DEBUG_TOOLS_FRAME_END();
        
        // Apply FPS limiting if set
        {
            SE_FRAME_SCOPE("Frame rate limit");
            window_->ApplyFrameRateLimit();
        }

        // Swap buffers
        {
            SE_FRAME_SCOPE("Present");
            window_->SwapBuffers();
        }

        if (window_->ShouldClose()) {
            if (!may_close_ || may_close_()) {
                Close();
                break;
            }
            glfwSetWindowShouldClose(window_->GetNativeWindow(), GLFW_FALSE);
        }
    }

    OverdrawView::Get().Stop();
    perf::FrameLog::Get().Stop();
    SE_LOG_INFO("Application main loop ended");
    return 0;
}

void Application::Close() {
    running_ = false;
}

Application& Application::Get() {
    return *s_Instance;
}

float Application::GetTime() {
    return static_cast<float>(glfwGetTime());
}

bool Application::OnWindowResize(const WindowResizeEvent& e) {
    if (e.width == 0 || e.height == 0) {
        minimized_ = true;
        return false;
    }
    minimized_ = false;
    return false;
}

bool Application::OnWindowMinimize(const WindowMinimizeEvent& e) {
    minimized_ = e.minimized;
    return false;
}

bool Application::OnWindowClose(const WindowCloseEvent& e) {
    if (!may_close_) Close();  // (else the main loop asks, at the end of the frame)
    return false;
}

}  // namespace se
