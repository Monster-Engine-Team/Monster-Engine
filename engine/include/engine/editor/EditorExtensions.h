#pragma once
/**
 * EditorExtensions - a project's own windows, menu entries and inspectors in the editor.
 *
 * In one source file of the game's code, beside SE_GAME_MODULE:
 *
 *   #include <imgui.h>
 *   #include "engine/editor/EditorExtensions.h"
 *
 *   SE_GAME_EDITOR(editor) {
 *       editor.Window<LevelWindow>("Level tools");
 *       editor.Menu("Tools/Count entities", [](se::EditorContext& e) { ... });
 *       editor.Inspector<Health>("Health", [](se::EditorContext& e, Health& health) { ... });
 *   }
 *
 * The editor runs it each time it loads the code. A game without the editor never does.
 */
#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/core/GameModule.h"
#include "engine/ecs/Scene.h"

#define SE_GAME_EDITOR(editor) SE_GAME_EXPORT void SE_GameEditor(se::EditorExtensions& editor)

namespace se {

// The editor, as a project's code sees it. Entities do not outlive an undo: keep none from one
// frame to the next, ask for them again.
class EditorContext {
   public:
    virtual ~EditorContext() = default;

    // The scene on screen: while the game plays, the running copy.
    virtual Scene& GetScene()      = 0;
    virtual bool   Playing() const = 0;

    virtual Entity Selected() const      = 0;  // may be invalid: nothing is selected
    virtual void   Select(Entity entity) = 0;

    // Call after changing something in the scene: it can then be undone, and has to be saved.
    virtual void Changed() = 0;
    // After writing fields of an entity's components: loads the meshes and files they name.
    virtual void Changed(Entity entity) = 0;
    // Runs it between two frames. For what takes away the entity or component being drawn.
    virtual void Later(std::function<void()> action) = 0;

    virtual void OpenWindow(const std::string& title) = 0;  // one of the project's

    // In an inspector: the component's fields as the editor draws them, or one of them. They call
    // Changed themselves.
    virtual void DrawFields()                       = 0;
    virtual void DrawField(const std::string& name) = 0;
};

// Lives while it is open.
class EditorWindow {
   public:
    virtual ~EditorWindow() = default;

    virtual void OnGUI(
        EditorContext& editor) = 0;  // every frame, inside the window, with Dear ImGui
};

class EditorExtensions {
   public:
    struct WindowType {
        std::string                                    title;
        std::function<std::unique_ptr<EditorWindow>()> make;
    };
    struct MenuEntry {
        std::string                               path;  // "Tools/Count entities"
        std::function<void(EditorContext&)>       action;
        std::string                               shortcut;  // "Ctrl+Shift+K"
        std::function<bool(const EditorContext&)> enabled;
    };
    struct InspectorType {
        std::string                                component;
        std::function<void(EditorContext&, void*)> draw;
    };

    // Listed in the View menu.
    template <typename T>
    void Window(const std::string& title) {
        std::erase_if(windows, [&](const WindowType& w) { return w.title == title; });
        windows.push_back({title, [] { return std::make_unique<T>(); }});
    }

    // The first part of the path is a menu of the bar, a new one if there is none.
    void Menu(const std::string& path, std::function<void(EditorContext&)> action,
              const std::string&                        shortcut = "",
              std::function<bool(const EditorContext&)> enabled  = {}) {
        menus.push_back({path, std::move(action), shortcut, std::move(enabled)});
    }

    // Draws a component in the Inspector in place of its fields. `component` is the name it is
    // registered with, T its type.
    template <typename T>
    void Inspector(const std::string& component, std::function<void(EditorContext&, T&)> draw) {
        std::erase_if(inspectors, [&](const InspectorType& i) { return i.component == component; });
        inspectors.push_back({component, [draw = std::move(draw)](EditorContext& editor, void* c) {
                                  draw(editor, *static_cast<T*>(c));
                              }});
    }

    std::vector<WindowType>    windows;
    std::vector<MenuEntry>     menus;
    std::vector<InspectorType> inspectors;
};

}  // namespace se
