#include "HierarchyPanel.h"

#include <utility>

#include "core/UIEditorContext.h"

namespace ued {

void HierarchyPanel::Render(UIEditorContext& ctx) {
    if (!IsVisible()) return;
    
    ImGui::Begin(GetName(), nullptr);
    
    ImGui::Text("Document: %s%s", 
        ctx.GetDocument().GetTitle().c_str(),
        ctx.GetDocument().IsDirty() ? "*" : "");
    ImGui::Separator();
    
    UIWidgetNode* root = ctx.GetWidgetTree().GetRoot();
    if (root) {
        RenderNode(ctx, root);
    }
    if (next_) {
        std::exchange(next_, nullptr)();
        ctx.GetDocument().SetDirty();
    }
    
    // Context menu for adding widgets
    if (ImGui::BeginPopupContextWindow("HierarchyContext", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
        if (ImGui::MenuItem("Add Container")) {
            ctx.GetWidgetTree().AddWidget(ctx.GetWidgetTree().GetSelected(), "div");
            ctx.GetDocument().SetDirty();
        }
        if (ImGui::MenuItem("Add Button")) {
            ctx.GetWidgetTree().AddWidget(ctx.GetWidgetTree().GetSelected(), "button");
            ctx.GetDocument().SetDirty();
        }
        if (ImGui::MenuItem("Add Text")) {
            ctx.GetWidgetTree().AddWidget(ctx.GetWidgetTree().GetSelected(), "p");
            ctx.GetDocument().SetDirty();
        }
        ImGui::EndPopup();
    }
    
    ImGui::End();
}

void HierarchyPanel::RenderNode(UIEditorContext& ctx, UIWidgetNode* node) {
    if (!node || node->IsBlankText()) return;
    
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
                               ImGuiTreeNodeFlags_DefaultOpen;
    
    if (node->children.empty()) {
        flags |= ImGuiTreeNodeFlags_Leaf;
    }
    
    if (ctx.GetWidgetTree().GetSelected() == node) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    
    const bool  element = !node->IsText() && !node->IsRaw();
    std::string label   = node->IsText() ? "text" : node->IsRaw() ? "comment" : node->type;
    if (!node->id.empty()) {
        label += " #" + node->id;
    }
    
    bool nodeOpen = ImGui::TreeNodeEx(reinterpret_cast<void*>(static_cast<intptr_t>(node->uid)), flags, "%s", label.c_str());
    
    // Handle selection
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
        ctx.GetWidgetTree().SetSelected(node);
    }
    
    // Drag source
    if (node->parent && ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload("HIERARCHY_NODE", &node, sizeof(UIWidgetNode*));
        ImGui::Text("Move %s", label.c_str());
        ImGui::EndDragDropSource();
    }
    
    // Drop target
    if (element && ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HIERARCHY_NODE")) {
            UIWidgetNode* draggedNode = *(UIWidgetNode**)payload->Data;
            if (draggedNode != node && draggedNode->parent != node) {
                next_ = [&ctx, draggedNode, node] { ctx.GetWidgetTree().MoveWidget(draggedNode, node); };
            }
        }
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("WIDGET_TYPE")) {
            next_ = [&ctx, node, type = std::string((const char*)payload->Data)] {
                ctx.GetWidgetTree().AddWidget(node, type);
            };
        }
        ImGui::EndDragDropTarget();
    }
    
    // Context menu
    if (ImGui::BeginPopupContextItem()) {
        if (ImGui::MenuItem("Delete", "Del", false, node->parent != nullptr))
            next_ = [&ctx, node] { ctx.GetWidgetTree().RemoveWidget(node); };
        ImGui::Separator();
        const auto add = [&](const char* name, const char* type) {
            if (ImGui::MenuItem(name, nullptr, false, element))
                next_ = [&ctx, node, type] { ctx.GetWidgetTree().AddWidget(node, type); };
        };
        add("Add Child Container", "div");
        add("Add Child Button", "button");
        add("Add Child Text", "p");
        ImGui::EndPopup();
    }
    
    if (nodeOpen) {
        for (auto& child : node->children) {
            RenderNode(ctx, child.get());
        }
        ImGui::TreePop();
    }
}

}  // namespace ued
