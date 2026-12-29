#include "engine/ui/ImGuiTheme.h"

#include <filesystem>

#include "engine/core/Project.h"

namespace se::theme {

void Apply(float scale) {
    ImGuiStyle& style = ImGui::GetStyle();
    style             = ImGuiStyle();
    ImGui::StyleColorsDark(&style);

    style.WindowPadding            = {8, 8};
    style.FramePadding             = {8, 4};
    style.ItemSpacing              = {8, 5};
    style.ItemInnerSpacing         = {6, 4};
    style.CellPadding              = {6, 3};
    style.IndentSpacing            = 16;
    style.ScrollbarSize            = 11;
    style.GrabMinSize              = 9;
    style.WindowRounding           = 6;
    style.ChildRounding            = 4;
    style.FrameRounding            = 4;
    style.PopupRounding            = 6;
    style.ScrollbarRounding        = 6;
    style.GrabRounding             = 3;
    style.TabRounding              = 4;
    style.WindowBorderSize         = 1;
    style.FrameBorderSize          = 0;
    style.PopupBorderSize          = 1;
    style.TabBarBorderSize         = 0;
    style.TabBarOverlineSize       = 2;
    style.DockingSeparatorSize     = 2;
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.WindowTitleAlign         = {0.0f, 0.5f};
    style.SeparatorTextBorderSize  = 1;

    ImVec4* c                             = style.Colors;
    c[ImGuiCol_Text]                      = Text;
    c[ImGuiCol_TextDisabled]              = TextMuted;
    c[ImGuiCol_TextLink]                  = Accent;
    c[ImGuiCol_TextSelectedBg]            = Fade(Accent, 0.35f);
    c[ImGuiCol_WindowBg]                  = Panel;
    c[ImGuiCol_ChildBg]                   = Fade(Panel, 0.0f);
    c[ImGuiCol_PopupBg]                   = Hex(0x202226);
    c[ImGuiCol_Border]                    = Border;
    c[ImGuiCol_BorderShadow]              = {0, 0, 0, 0};
    c[ImGuiCol_FrameBg]                   = Background;
    c[ImGuiCol_FrameBgHovered]            = Header;
    c[ImGuiCol_FrameBgActive]             = Control;
    c[ImGuiCol_TitleBg]                   = Bar;
    c[ImGuiCol_TitleBgActive]             = Bar;
    c[ImGuiCol_TitleBgCollapsed]          = Bar;
    c[ImGuiCol_MenuBarBg]                 = Bar;
    c[ImGuiCol_ScrollbarBg]               = Fade(Background, 0.0f);
    c[ImGuiCol_ScrollbarGrab]             = Control;
    c[ImGuiCol_ScrollbarGrabHovered]      = ControlOver;
    c[ImGuiCol_ScrollbarGrabActive]       = BorderHigh;
    c[ImGuiCol_CheckMark]                 = Accent;
    c[ImGuiCol_SliderGrab]                = Accent;
    c[ImGuiCol_SliderGrabActive]          = Accent;
    c[ImGuiCol_Button]                    = Control;
    c[ImGuiCol_ButtonHovered]             = ControlOver;
    c[ImGuiCol_ButtonActive]              = BorderHigh;
    c[ImGuiCol_Header]                    = Header;
    c[ImGuiCol_HeaderHovered]             = ControlOver;
    c[ImGuiCol_HeaderActive]              = Selection;
    c[ImGuiCol_Separator]                 = Border;
    c[ImGuiCol_SeparatorHovered]          = Fade(Accent, 0.6f);
    c[ImGuiCol_SeparatorActive]           = Accent;
    c[ImGuiCol_ResizeGrip]                = {0, 0, 0, 0};
    c[ImGuiCol_ResizeGripHovered]         = Fade(Accent, 0.6f);
    c[ImGuiCol_ResizeGripActive]          = Accent;
    c[ImGuiCol_InputTextCursor]           = Text;
    c[ImGuiCol_Tab]                       = Bar;
    c[ImGuiCol_TabHovered]                = ControlOver;
    c[ImGuiCol_TabSelected]               = Panel;
    c[ImGuiCol_TabSelectedOverline]       = Accent;
    c[ImGuiCol_TabDimmed]                 = Bar;
    c[ImGuiCol_TabDimmedSelected]         = Panel;
    c[ImGuiCol_TabDimmedSelectedOverline] = BorderHigh;
    c[ImGuiCol_DockingPreview]            = Fade(Accent, 0.4f);
    c[ImGuiCol_DockingEmptyBg]            = Background;
    c[ImGuiCol_PlotLines]                 = Accent;
    c[ImGuiCol_PlotLinesHovered]          = Text;
    c[ImGuiCol_PlotHistogram]             = Accent;
    c[ImGuiCol_PlotHistogramHovered]      = Text;
    c[ImGuiCol_TableHeaderBg]             = Header;
    c[ImGuiCol_TableBorderStrong]         = Border;
    c[ImGuiCol_TableBorderLight]          = Border;
    c[ImGuiCol_TableRowBgAlt]             = Fade(Text, 0.02f);
    c[ImGuiCol_DragDropTarget]            = Accent;
    c[ImGuiCol_NavCursor]                 = Accent;
    c[ImGuiCol_ModalWindowDimBg]          = {0, 0, 0, 0.55f};

    style.ScaleAllSizes(scale);
    style.FontSizeBase = 14.0f;
    style.FontScaleDpi = scale;

    ImFontAtlas*      fonts = ImGui::GetIO().Fonts;
    const std::string file  = ResolveAsset("assets/fonts/Roboto-Regular.ttf").string();
    std::error_code   ec;
    if (fonts->Fonts.empty() && std::filesystem::exists(file, ec))
        fonts->AddFontFromFileTTF(file.c_str());
}

}  // namespace se::theme
