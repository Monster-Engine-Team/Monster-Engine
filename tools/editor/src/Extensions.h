#pragma once
/**
 * Extensions.h - runs what the project's code adds to the editor: windows, menu entries,
 * inspectors. A mistake in there is reported and does not take the editor down.
 */
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "engine/ecs/ComponentRegistry.h"
#include "engine/editor/EditorExtensions.h"

namespace mst {

struct Editor;

class Extensions : public se::EditorContext {
   public:
    explicit Extensions(Editor& editor) : editor_(editor) {}

    void Load(const se::GameModule& module);
    void Unload();  // before the code goes

    void DrawWindows();
    void WindowMenu();                          // entries for the View menu
    void MenuEntries(const std::string& menu);  // those of one menu of the bar
    void OtherMenus();                          // menus that the editor does not have
    void Shortcuts();

    // The component is drawn by the project. `fields` draws the usual ones: all, or the one named.
    bool Inspect(se::Entity entity, const se::ComponentType& type, void* component,
                 const std::function<bool(const std::string& only)>& fields);

    const se::EditorExtensions& All() const {
        return all_;
    }
    bool RunMenu(const std::string& path);  // between frames; false: no such entry, or it is off

    // ---- se::EditorContext
    se::Scene& GetScene() override;
    bool       Playing() const override;
    se::Entity Selected() const override;
    void       Select(se::Entity entity) override;
    void       Changed() override;
    void       Changed(se::Entity entity) override;
    void       Later(std::function<void()> action) override;
    void       OpenWindow(const std::string& title) override;
    void       DrawFields() override;
    void       DrawField(const std::string& name) override;

   private:
    struct Open {
        std::unique_ptr<se::EditorWindow> window;
        std::string                       error;
        bool                              front = false;
    };
    // Runs the project's code; what went wrong, or empty.
    static std::string Guarded(const std::function<void()>& code);
    static bool        Failed(const std::string& error);  // draws it; true to try again

    void Submenu(const std::string& prefix);
    bool Enabled(const se::EditorExtensions::MenuEntry& entry) const;
    void Remember() const;

    Editor&                            editor_;
    se::EditorExtensions               all_;
    std::map<std::string, Open>        open_;           // by title
    std::map<std::string, std::string> inspectErrors_;  // by component

    const std::function<bool(const std::string&)>* fields_  = nullptr;  // while in an inspector
    bool                                           changed_ = false;
};

}  // namespace mst
