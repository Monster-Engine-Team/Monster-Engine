#include "FileDialogManager.h"

#include <imgui.h>

#include <filesystem>

namespace ued {

static std::string WithExtension(const std::string& name) {
    return std::filesystem::path(name).extension() == ".rml" ? name : name + ".rml";
}

void FileDialogManager::ShowSaveDialog(DialogCallback callback) {
    showSave_ = true;
    saveCallback_ = std::move(callback);
}

void FileDialogManager::ShowOpenDialog(DialogCallback callback) {
    showOpen_ = true;
    openCallback_ = std::move(callback);
}

void FileDialogManager::Render() {
    if (showSave_) RenderSaveDialog();
    if (showOpen_) RenderOpenDialog();
}

void FileDialogManager::RenderSaveDialog() {
    ImGui::OpenPopup("Save UI Document");
    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    
    if (ImGui::BeginPopupModal("Save UI Document", &showSave_, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Save UI document as .rml file");
        ImGui::Separator();
        
        ImGui::InputText("File Name", saveFileName_, sizeof(saveFileName_));
        if (std::error_code ec; std::filesystem::exists(WithExtension(saveFileName_), ec))
            ImGui::TextUnformatted("This file exists. Saving replaces it, and its .rcss.");
        
        ImGui::Separator();
        
        if (ImGui::Button("Save", ImVec2(120, 0))) {
            FileDialogResult result;
            result.confirmed = true;
            result.filename = WithExtension(saveFileName_);
            
            if (saveCallback_) {
                saveCallback_(result);
            }
            
            showSave_ = false;
        }
        
        ImGui::SameLine();
        
        if (ImGui::Button("Cancel", ImVec2(120, 0))) {
            if (saveCallback_) {
                saveCallback_(FileDialogResult{});
            }
            showSave_ = false;
        }
        
        ImGui::EndPopup();
    }
}

void FileDialogManager::RenderOpenDialog() {
    ImGui::OpenPopup("Open UI Document");
    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    
    if (ImGui::BeginPopupModal("Open UI Document", &showOpen_, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Open a .rml file");
        ImGui::Separator();
        
        ImGui::InputText("File Name", openFileName_, sizeof(openFileName_));
        ImGui::TextDisabled("(From the folder the editor runs in, or a whole path)");
        
        ImGui::Separator();
        
        if (ImGui::Button("Open", ImVec2(120, 0))) {
            FileDialogResult result;
            result.confirmed = true;
            result.filename = WithExtension(openFileName_);
            
            if (openCallback_) {
                openCallback_(result);
            }
            
            showOpen_ = false;
        }
        
        ImGui::SameLine();
        
        if (ImGui::Button("Cancel", ImVec2(120, 0))) {
            if (openCallback_) {
                openCallback_(FileDialogResult{});
            }
            showOpen_ = false;
        }
        
        ImGui::EndPopup();
    }
}

}  // namespace ued
