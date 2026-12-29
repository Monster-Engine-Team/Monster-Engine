#pragma once
/**
 * Widgets.h - the pieces the tools' windows are made of, over Dear ImGui and the engine's theme.
 */
#include <imgui.h>

#include <string>

namespace mst::ui {

// Drawn with lines, so that they are sharp at any size.
enum class Icon {
    None,
    Save,
    Undo,
    Redo,
    Select,
    Move,
    Rotate,
    Scale,
    Play,
    Pause,
    Stop,
    Step,
    Build,
    Search,
    Plus,
    More,
    Close,
    Back,
    Forward,
    Up,
    Folder,
    File,
    Scene,
    Model,
    Image,
    Material,
    Code,
    Sound,
    Light,
    Camera,
    Cube,
    Empty,
    Person,
    Globe,
    Import,
    Magnet,
    Layout,
    Eye,
    Gamepad,
    Text,
    Button
};
void DrawIcon(ImDrawList* list, Icon icon, ImVec2 center, float size, ImU32 color);

inline float Em(float count = 1.0f) {
    return ImGui::GetFontSize() * count;
}

// An icon alone, or with text. `on` paints it as chosen.
bool  IconButton(const char* id, Icon icon, const char* tip, bool on = false, bool enabled = true);
bool  TextButton(const char* label, Icon icon = Icon::None, bool on = false, bool enabled = true);
bool  PrimaryButton(const char* label, ImVec2 size = {0, 0}, bool enabled = true);
float ButtonWidth(const char* label, Icon icon = Icon::None);

void Space(float ems);       // beside, on this line
void VerticalLine();         // a thin divider on this line
void Tip(const char* text);  // for the item before

bool SearchBox(const char* id, std::string& text, const char* hint, float width);

// Input over a std::string. TextField tells when the text was changed and the field left (or Enter
// pressed); until then `text` keeps its value.
bool InputText(const char* label, std::string& text, const char* hint = nullptr,
               ImGuiInputTextFlags flags = 0);
// Several lines, `lines` of them in view. `text` follows what is typed.
bool TextArea(const char* label, std::string& text, float lines);
bool TextField(const char* label, std::string& text, const char* hint = nullptr);

// "castShadows" -> "Cast shadows"
std::string Readable(const std::string& name);

}  // namespace mst::ui
