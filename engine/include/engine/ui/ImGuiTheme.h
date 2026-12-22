#pragma once
/**
 * The look of the engine's tools: graphite panels, one amber accent. ImGuiLayer applies it.
 */
#include <imgui.h>

namespace se::theme {

constexpr ImVec4 Hex(unsigned rgb, float alpha = 1.0f) {
    return {((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, alpha};
}
constexpr ImVec4 Fade(ImVec4 color, float alpha) {
    return {color.x, color.y, color.z, alpha};
}

inline constexpr ImVec4 Background  = Hex(0x141517);  // behind the panels, inside fields
inline constexpr ImVec4 Bar         = Hex(0x101113);  // menu and tab bars
inline constexpr ImVec4 Panel       = Hex(0x1d1f22);
inline constexpr ImVec4 Header      = Hex(0x282b30);
inline constexpr ImVec4 Control     = Hex(0x2a2d32);
inline constexpr ImVec4 ControlOver = Hex(0x353940);
inline constexpr ImVec4 Border      = Hex(0x2b2e33);
inline constexpr ImVec4 BorderHigh  = Hex(0x3a3e45);
inline constexpr ImVec4 Text        = Hex(0xd6d9de);
inline constexpr ImVec4 TextMuted   = Hex(0x9ca2ab);
inline constexpr ImVec4 Accent      = Hex(0xf2a33c);
inline constexpr ImVec4 OnAccent    = Hex(0x1a1408);
inline constexpr ImVec4 Selection   = Hex(0x3b3223);
inline constexpr ImVec4 Warning     = Hex(0xf2c14e);
inline constexpr ImVec4 Error       = Hex(0xff7d73);
inline constexpr ImVec4 AxisX       = Hex(0xf0554b);
inline constexpr ImVec4 AxisY       = Hex(0x7bd14f);
inline constexpr ImVec4 AxisZ       = Hex(0x4d9bff);

// Colors, spacing and font for the current ImGui context. `scale` is the display's (1.5 = 150%).
void Apply(float scale);

}  // namespace se::theme
