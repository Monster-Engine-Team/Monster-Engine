#pragma once

#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "Engine.h"
#include "engine/ImGuiLayer.h"
#include "engine/Layer.h"
#include "engine/Renderer.h"
#include "engine/Window.h"
#include "engine/debug/DebugConfig.h"
#include "engine/events/EventBus.h"
#include "engine/events/Events.h"
#include "engine/renderer/RenderSettingsSystem.h"

namespace se {

struct ApplicationSpecification {
    std::string           Name        = "Simple-Engine";
    uint32_t              WindowWidth = 800, WindowHeight = 600;
    bool                  WindowDecorated = false;
    bool                  Fullscreen      = false;
    bool                  VSync           = true;
    std::string           WorkingDirectory;
    bool                  StartMaximized = true;
    bool                  Resizable      = true;
    bool                  EnableImGui    = SE_DEBUG != 0;  // debug windows; a tool sets it for every build
    bool                  CloseOnEscape  = true;
    bool                  DeveloperConsole = true;  // the ` key opens the console
    bool                  Visible          = true;  // false: no window on the screen, for tests
    float                 FixedTimestep =
        0.0f;  // seconds that each frame counts as, however long it took; 0: real time
    std::filesystem::path IconPath;
};

class Application {
   public:
    Application(const ApplicationSpecification& specification);
    ~Application();

    int  Run();
    void Close();

    // Asked when the user closes the window; false keeps it open. For a tool with unsaved work,
    // which asks first and then calls Close.
    void SetCloseGuard(std::function<bool()> mayClose) {
        may_close_ = std::move(mayClose);
    }

    template <typename T, typename... Args>
    void PushLayer(Args&&... args) {
        static_assert(std::is_base_of<Layer, T>::value, "T must inherit from Layer");
        auto layer = std::make_unique<T>(std::forward<Args>(args)...);
        layer->OnAttach();
        layer_stack_.emplace(layer_stack_.begin() + layer_insert_index_, std::move(layer));
        layer_insert_index_++;
    }

    template <typename T>
    void PushOverlay() {
        static_assert(std::is_base_of<Layer, T>::value, "T must inherit from Layer");
        auto layer = std::make_unique<T>();
        layer->OnAttach();
        layer_stack_.emplace_back(std::move(layer));
    }

    Window& GetWindow() {
        return *window_;
    }
    Renderer& GetRenderer() {
        return *renderer_;
    }
    EventBus& GetEventBus() {
        return *event_bus_;
    }

    // Active scene management
    void SetActiveScene(Scene* scene) {
        active_scene_ = scene;
    }
    Scene* GetActiveScene() {
        return active_scene_;
    }
    const Scene* GetActiveScene() const {
        return active_scene_;
    }

    static Application& Get();

    float GetTime();

   private:
    // Event handlers for the new EventBus system
    bool OnWindowResize(const WindowResizeEvent& e);
    bool OnWindowMinimize(const WindowMinimizeEvent& e);
    bool OnWindowClose(const WindowCloseEvent& e);

    std::unique_ptr<Window>     window_;
    std::unique_ptr<Renderer>   renderer_;
    std::shared_ptr<ImGuiLayer> imguiLayer_;
    std::unique_ptr<RenderSettingsSystem> render_settings_system_;

    ApplicationSpecification specification_;

    std::vector<std::unique_ptr<Layer>> layer_stack_;
    unsigned int                        layer_insert_index_ = 0;

    std::function<bool()> may_close_;

    bool running_   = false;
    bool minimized_ = false;

    static Application* s_Instance;
    Scene*              active_scene_ = nullptr;

    std::unique_ptr<EventBus> event_bus_ = std::make_unique<EventBus>();
};

}  // namespace se