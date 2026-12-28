#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/UIEditorContext.h"
#include "ui/WidgetPalettePanel.h"
#include "ui/CanvasPanel.h"
#include "ui/PropertyEditorPanel.h"
#include "ui/HierarchyPanel.h"
#include "ui/StyleEditorPanel.h"
#include "ui/PreviewWindowPanel.h"
#include "ui/FileDialogManager.h"
#include "engine/Layer.h"

namespace ued {

class UIEditorLayer : public se::Layer {
public:
    UIEditorLayer();

    static inline std::string startFile;  // opened at the start
    ~UIEditorLayer() override;

    void OnAttach() override;
    void OnDetach() override;
    void OnUpdate(float ts) override;
    void OnRender() override;
    void OnImGuiRender() override;

private:
    void SetupDockspace();
    void DefaultLayout(unsigned dockspace);
    void MainMenuBar();
    void Shortcuts();
    void Questions();

    void Open(const std::string& file);
    void Save(std::function<void()> then = nullptr);
    void SaveAs(std::function<void()> then = nullptr);
    void AskToOpen();
    // Does it, after asking what to do with unsaved changes.
    void IfSaved(std::function<void()> then);
    
    se::Scope<UIEditorContext> context_;
    
    // UI Panels
    se::Scope<WidgetPalettePanel> palettePanel_;
    se::Scope<CanvasPanel> canvasPanel_;
    se::Scope<PropertyEditorPanel> propertyPanel_;
    se::Scope<HierarchyPanel> hierarchyPanel_;
    se::Scope<StyleEditorPanel> stylePanel_;
    se::Scope<PreviewWindowPanel> previewWindowPanel_;
    
    // Panel visibility
    bool showPalette_ = true;
    bool showHierarchy_ = true;
    bool showProperties_ = true;
    bool showStyles_ = true;
    bool showPreviewWindow_ = true;
    
    FileDialogManager fileDialogs_;
    
    std::string           error_;    // shown until the user closes it
    std::function<void()> waiting_;  // for the answer about unsaved changes
};

}  // namespace ued
