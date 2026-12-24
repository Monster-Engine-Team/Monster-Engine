#include "StyleEditorPanel.h"

#include "InputText.h"
#include "core/UIEditorContext.h"

namespace ued {

void StyleEditorPanel::Render(UIEditorContext& ctx) {
    if (!IsVisible()) return;
    
    ImGui::Begin(GetName(), nullptr);
    
    ImGui::Text("RCSS Stylesheet");
    ImGui::Separator();
    
    if (InputTextBox("##rcss", ctx.GetDocument().GetStyleContent(), ImGui::GetContentRegionAvail(),
                     ImGuiInputTextFlags_AllowTabInput))
        ctx.GetDocument().SetDirty();
    
    ImGui::End();
}

}  // namespace ued
