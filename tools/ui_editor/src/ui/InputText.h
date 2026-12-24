#pragma once

#include <imgui.h>

#include <string>

namespace ued {

// A text field of any length, on a std::string.
inline int GrowText(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto& text = *static_cast<std::string*>(data->UserData);
        text.resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = text.data();
    }
    return 0;
}

inline bool InputText(const char* label, std::string& text) {
    return ImGui::InputText(label, text.data(), text.capacity() + 1,
                            ImGuiInputTextFlags_CallbackResize, GrowText, &text);
}

inline bool InputTextBox(const char* label, std::string& text, ImVec2 size,
                         ImGuiInputTextFlags flags = 0) {
    return ImGui::InputTextMultiline(label, text.data(), text.capacity() + 1, size,
                                     flags | ImGuiInputTextFlags_CallbackResize, GrowText, &text);
}

}  // namespace ued
