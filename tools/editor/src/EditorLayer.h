#pragma once
/**
 * EditorLayer.h - the editor's window: menus, toolbar, panels, status bar, shortcuts, and the
 * questions it asks.
 */
#include <functional>
#include <memory>

#include "Editor.h"
#include "engine/Layer.h"
#include "panels/Animation.h"
#include "panels/Panels.h"
#include "remote/Remote.h"
#include "ui/Guide.h"

namespace mst {

class EditorLayer : public se::Layer {
   public:
    EditorLayer() : Layer("Editor") {}

    void OnAttach() override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;
    void OnImGuiRender() override;

   private:
    void Menus();
    void Toolbar();
    void StatusBar();
    void DefaultLayout(unsigned dockspace);
    void LayoutMenu();
    void Shortcuts();
    void Questions();
    void Guide();
    void Title();
    void KeepPicture();  // of the open scene, for the Content Browser
    void PictureOfScene(float dt);

    void IfSaved(std::function<void()> then);  // asks about unsaved changes first
    bool Save();
    bool SaveAs();
    bool SaveTo(const std::filesystem::path& path, std::string* error);
    void Play();
    void Quit();

    std::unique_ptr<ConsolePanel> console_;  // (first: it shows what the rest logs)
    std::unique_ptr<Editor>       editor_;
    HierarchyPanel                hierarchy_;
    InspectorPanel                inspector_;
    ViewportPanel                 viewport_;
    InterfacePanel                interface_;
    AnimationPanel                animation_;
    ContentPanel                  content_;
    std::unique_ptr<Remote>       remote_;
    ui::Guide                     guide_;

    std::function<void()> afterQuestion_;
    bool        ask_ = false, about_ = false, resetLayout_ = false, focusViewport_ = false;
    bool        askLayout_ = false, showGuide_ = false;
    bool        askBuild_ = false, showBuild_ = false;  // showBuild_: the folder, once made
    bool        active_    = true;
    uint32_t    pictured_  = 0;     // the scene PictureOfScene looks after
    float       sinceOpen_ = 0.0f;  // seconds; negative once it is done
    std::string title_, layoutName_, buildFolder_;
};

}  // namespace mst
