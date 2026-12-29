#include "UIEditorLayer.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <utility>

#include "engine/Application.h"
#include "engine/Log.h"

namespace ued {

UIEditorLayer::UIEditorLayer() : se::Layer("UIEditorLayer") {}

UIEditorLayer::~UIEditorLayer() {}

void UIEditorLayer::OnAttach() {
    SE_LOG_INFO("UIEditorLayer attached");
    
    context_ = se::CreateScope<UIEditorContext>();
    
    palettePanel_ = se::CreateScope<WidgetPalettePanel>();
    canvasPanel_ = se::CreateScope<CanvasPanel>();
    propertyPanel_ = se::CreateScope<PropertyEditorPanel>();
    hierarchyPanel_ = se::CreateScope<HierarchyPanel>();
    stylePanel_ = se::CreateScope<StyleEditorPanel>();
    previewWindowPanel_ = se::CreateScope<PreviewWindowPanel>();
    
    if (!startFile.empty()) Open(startFile);
    se::Application::Get().SetCloseGuard([this] {
        if (!context_->GetDocument().IsDirty()) return true;
        IfSaved([] { se::Application::Get().Close(); });
        return false;
    });
}

void UIEditorLayer::OnDetach() {
    se::Application::Get().SetCloseGuard(nullptr);
    SE_LOG_INFO("UIEditorLayer detached");
}

void UIEditorLayer::OnUpdate(float) {
}


void UIEditorLayer::OnRender() {
    // Preview rendering is now handled by PreviewWindowPanel
}

void UIEditorLayer::OnImGuiRender() {
    SetupDockspace();
    
    MainMenuBar();
    Shortcuts();
    
    if (palettePanel_ && showPalette_) palettePanel_->Render(*context_);
    if (canvasPanel_) canvasPanel_->Render(*context_);
    if (propertyPanel_ && showProperties_) propertyPanel_->Render(*context_);
    if (hierarchyPanel_ && showHierarchy_) hierarchyPanel_->Render(*context_);
    if (stylePanel_ && showStyles_) stylePanel_->Render(*context_);
    if (previewWindowPanel_ && showPreviewWindow_) previewWindowPanel_->Render(*context_);
    
    // Render file dialogs
    fileDialogs_.Render();
    Questions();
    
    // A drag of a value or a word typed is one step to undo.
    if (!ImGui::IsAnyItemActive()) context_->GetDocument().Commit();
    
    ImGui::End(); // End dockspace
}

void UIEditorLayer::SetupDockspace() {
    ImGuiDockNodeFlags dockspaceFlags = ImGuiDockNodeFlags_None;
    ImGuiWindowFlags windowFlags = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking;
    
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::SetNextWindowViewport(viewport->ID);
    
    windowFlags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse;
    windowFlags |= ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove;
    windowFlags |= ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
    
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    
    ImGui::Begin("UI Editor", nullptr, windowFlags);
    ImGui::PopStyleVar(3);
    
    ImGuiID dockspaceId = ImGui::GetID("UIEditorDockspace");
    if (!ImGui::DockBuilderGetNode(dockspaceId)) DefaultLayout(dockspaceId);
    ImGui::DockSpace(dockspaceId, ImVec2(0.0f, 0.0f), dockspaceFlags);
}

// Of the first run; after that the layout is the user's.
void UIEditorLayer::DefaultLayout(ImGuiID dockspace) {
    ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace, ImGui::GetMainViewport()->Size);
    ImGuiID center = dockspace;
    ImGuiID left   = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.2f, nullptr, &center);
    ImGuiID right  = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.28f, nullptr, &center);
    ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.3f, nullptr, &center);
    ImGuiID below  = ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.55f, nullptr, &left);
    ImGui::DockBuilderDockWindow(palettePanel_->GetName(), left);
    ImGui::DockBuilderDockWindow(hierarchyPanel_->GetName(), below);
    ImGui::DockBuilderDockWindow(propertyPanel_->GetName(), right);
    ImGui::DockBuilderDockWindow(stylePanel_->GetName(), bottom);
    ImGui::DockBuilderDockWindow(canvasPanel_->GetName(), center);
    ImGui::DockBuilderDockWindow(previewWindowPanel_->GetName(), center);
    ImGui::DockBuilderFinish(dockspace);
}

void UIEditorLayer::MainMenuBar() {
    auto& document = context_->GetDocument();
    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("New", "Ctrl+N")) IfSaved([&document] { document.New(); });
            if (ImGui::MenuItem("Open...", "Ctrl+O")) IfSaved([this] { AskToOpen(); });
            if (ImGui::MenuItem("Save", "Ctrl+S")) Save();
            if (ImGui::MenuItem("Save As...", "Ctrl+Shift+S")) SaveAs();
            ImGui::Separator();
            if (ImGui::MenuItem("Exit")) IfSaved([] { se::Application::Get().Close(); });
            ImGui::EndMenu();
        }
        
        if (ImGui::BeginMenu("Edit")) {
            if (ImGui::MenuItem("Undo", "Ctrl+Z", false, document.CanUndo())) document.Undo();
            if (ImGui::MenuItem("Redo", "Ctrl+Y", false, document.CanRedo())) document.Redo();
            ImGui::EndMenu();
        }
        
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Widget Palette", nullptr, &showPalette_);
            ImGui::MenuItem("Hierarchy", nullptr, &showHierarchy_);
            ImGui::MenuItem("Properties", nullptr, &showProperties_);
            ImGui::MenuItem("Style Editor", nullptr, &showStyles_);
            ImGui::MenuItem("Preview", nullptr, &showPreviewWindow_);
            ImGui::EndMenu();
        }
        
        ImGui::EndMenuBar();
    }
}

void UIEditorLayer::Shortcuts() {
    if (fileDialogs_.IsDialogOpen() || waiting_ || !error_.empty() || ImGui::GetDragDropPayload()) return;
    auto&          document = context_->GetDocument();
    const ImGuiIO& io       = ImGui::GetIO();
    const auto     pressed  = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    if (io.KeyCtrl) {
        if (pressed(ImGuiKey_S)) io.KeyShift ? SaveAs() : Save();
        if (pressed(ImGuiKey_N)) IfSaved([&document] { document.New(); });
        if (pressed(ImGuiKey_O)) IfSaved([this] { AskToOpen(); });
        if (io.WantTextInput) return;  // (a text field has an undo of its own)
        if (ImGui::IsKeyPressed(ImGuiKey_Z)) io.KeyShift ? document.Redo() : document.Undo();
        if (ImGui::IsKeyPressed(ImGuiKey_Y)) document.Redo();
    } else if (pressed(ImGuiKey_Delete) && !io.WantTextInput) {
        auto& tree = context_->GetWidgetTree();
        if (auto* selected = tree.GetSelected(); selected && selected->parent) {
            tree.RemoveWidget(selected);
            document.SetDirty();
        }
    }
}

void UIEditorLayer::Open(const std::string& file) {
    std::string error;
    if (!context_->GetDocument().Load(file, &error)) error_ = error;
}

void UIEditorLayer::AskToOpen() {
    fileDialogs_.ShowOpenDialog([this](const FileDialogResult& result) {
        if (result.confirmed) Open(result.filename);
    });
}

void UIEditorLayer::Save(std::function<void()> then) {
    auto& document = context_->GetDocument();
    if (document.GetFilePath().empty()) {
        SaveAs(std::move(then));
    } else if (std::string error; !document.Save(&error)) {
        error_ = error;
    } else if (then) {
        then();
    }
}

void UIEditorLayer::SaveAs(std::function<void()> then) {
    fileDialogs_.ShowSaveDialog([this, then = std::move(then)](const FileDialogResult& result) {
        if (!result.confirmed) return;
        std::string error;
        if (!context_->GetDocument().SaveAs(result.filename, &error)) {
            error_ = error;
        } else if (then) {
            then();
        }
    });
}

void UIEditorLayer::IfSaved(std::function<void()> then) {
    if (context_->GetDocument().IsDirty()) {
        waiting_ = std::move(then);
    } else {
        then();
    }
}

void UIEditorLayer::Questions() {
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    if (waiting_) ImGui::OpenPopup("Unsaved changes");
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Save the changes to %s?", context_->GetDocument().GetTitle().c_str());
        const bool save = ImGui::Button("Save", ImVec2(120, 0));
        ImGui::SameLine();
        const bool discard = ImGui::Button("Don't save", ImVec2(120, 0));
        ImGui::SameLine();
        const bool cancel = ImGui::Button("Cancel", ImVec2(120, 0));
        if (save || discard || cancel) {
            const auto then = std::exchange(waiting_, nullptr);
            ImGui::CloseCurrentPopup();
            if (save) Save(then);
            if (discard) then();
        }
        ImGui::EndPopup();
    }
    if (!error_.empty()) ImGui::OpenPopup("Error");
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Error", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(error_.c_str());
        if (ImGui::Button("OK", ImVec2(120, 0))) {
            error_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

}  // namespace ued
