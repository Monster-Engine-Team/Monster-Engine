#pragma once

#include "IPanel.h"

#include <imgui.h>

#include <functional>

namespace ued {

struct UIWidgetNode;

class HierarchyPanel : public IPanel {
public:
    void Render(UIEditorContext& ctx) override;
    const char* GetName() const override { return "Hierarchy"; }

private:
    void RenderNode(UIEditorContext& ctx, UIWidgetNode* node);

    std::function<void()> next_;  // a change of the tree, for after it is drawn
};

}  // namespace ued
