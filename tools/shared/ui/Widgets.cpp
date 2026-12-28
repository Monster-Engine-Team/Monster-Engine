#include "ui/Widgets.h"

#include <imgui_internal.h>

#include <cctype>
#include <cmath>

#include "engine/ui/ImGuiTheme.h"

namespace mst::ui {

namespace theme = se::theme;

void DrawIcon(ImDrawList* d, Icon icon, ImVec2 c, float size, ImU32 col) {
    const float u = size / 16.0f;  // the icons are laid out on a 16 x 16 grid, centered
    const float w = std::max(1.0f, 1.4f * u);
    const auto  p = [&](float x, float y) { return ImVec2(c.x + (x - 8) * u, c.y + (y - 8) * u); };
    const auto  line = [&](float x0, float y0, float x1, float y1) {
        d->AddLine(p(x0, y0), p(x1, y1), col, w);
    };
    const auto box = [&](float x0, float y0, float x1, float y1, float r = 1.0f) {
        d->AddRect(p(x0, y0), p(x1, y1), col, r * u, 0, w);
    };
    const auto poly = [&](std::initializer_list<ImVec2> points, bool closed) {
        for (const auto& q : points) d->PathLineTo(p(q.x, q.y));
        d->PathStroke(col, closed ? ImDrawFlags_Closed : 0, w);
    };
    const auto arc = [&](float x, float y, float r, float from, float to) {
        d->PathArcTo(p(x, y), r * u, from, to);
        d->PathStroke(col, 0, w);
    };
    const auto tri = [&](float x0, float y0, float x1, float y1, float x2, float y2) {
        d->AddTriangleFilled(p(x0, y0), p(x1, y1), p(x2, y2), col);
    };
    constexpr float kPi = 3.14159265f;

    switch (icon) {
        case Icon::None:
            break;
        case Icon::Save:
            poly({{2.5f, 2.5f}, {11, 2.5f}, {13.5f, 5}, {13.5f, 13.5f}, {2.5f, 13.5f}}, true),
                box(5, 9, 11, 13.5f, 0), box(5.5f, 2.5f, 10, 5.5f, 0);
            break;
        case Icon::Undo:
            arc(8.5f, 9, 4.5f, -kPi * 0.75f, kPi * 0.6f), tri(2.5f, 7.5f, 3.5f, 2.5f, 7.5f, 6);
            break;
        case Icon::Redo:
            arc(7.5f, 9, 4.5f, kPi * 0.4f, kPi * 1.75f), tri(13.5f, 7.5f, 12.5f, 2.5f, 8.5f, 6);
            break;
        case Icon::Select:
            poly({{4, 2},
                  {4, 13},
                  {7, 10.3f},
                  {9, 14.2f},
                  {10.8f, 13.3f},
                  {8.9f, 9.5f},
                  {12.8f, 9.2f}},
                 true);
            break;
        case Icon::Move:
            line(8, 3, 8, 13), line(3, 8, 13, 8);
            tri(8, 0.8f, 5.8f, 3.8f, 10.2f, 3.8f), tri(8, 15.2f, 5.8f, 12.2f, 10.2f, 12.2f),
                tri(0.8f, 8, 3.8f, 5.8f, 3.8f, 10.2f), tri(15.2f, 8, 12.2f, 5.8f, 12.2f, 10.2f);
            break;
        case Icon::Rotate:
            arc(8, 8.5f, 5, -kPi * 0.2f, kPi * 1.35f), tri(14.8f, 6.8f, 9.6f, 6.4f, 13.2f, 2.4f);
            break;
        case Icon::Scale:
            box(2.5f, 8.5f, 7.5f, 13.5f, 0), line(8, 8, 12, 4), tri(13.8f, 2.2f, 8.8f, 3, 13, 7.2f);
            break;
        case Icon::Play:
            tri(4, 2.5f, 4, 13.5f, 13.5f, 8);
            break;
        case Icon::Pause:
            d->AddRectFilled(p(4, 3), p(6.8f, 13), col),
                d->AddRectFilled(p(9.2f, 3), p(12, 13), col);
            break;
        case Icon::Stop:
            d->AddRectFilled(p(3.5f, 3.5f), p(12.5f, 12.5f), col, u);
            break;
        case Icon::Step:
            tri(3, 3, 3, 13, 10.5f, 8), d->AddRectFilled(p(11, 3), p(13, 13), col);
            break;
        case Icon::Build:
            line(3, 13, 9, 7), arc(10.5f, 5.5f, 3.2f, kPi * 0.05f, kPi * 1.45f),
                line(10.8f, 5.2f, 13.2f, 2.8f);
            break;
        case Icon::Search:
            d->AddCircle(p(7, 7), 4 * u, col, 0, w), line(10, 10, 13.5f, 13.5f);
            break;
        case Icon::Plus:
            line(8, 3, 8, 13), line(3, 8, 13, 8);
            break;
        case Icon::More:
            for (const float x : {3.5f, 8.0f, 12.5f}) d->AddCircleFilled(p(x, 8), 1.3f * u, col);
            break;
        case Icon::Close:
            line(4, 4, 12, 12), line(12, 4, 4, 12);
            break;
        case Icon::Back:
            line(3, 8, 13, 8), poly({{7, 4}, {3, 8}, {7, 12}}, false);
            break;
        case Icon::Forward:
            line(3, 8, 13, 8), poly({{9, 4}, {13, 8}, {9, 12}}, false);
            break;
        case Icon::Up:
            line(8, 3, 8, 13), poly({{4, 7}, {8, 3}, {12, 7}}, false);
            break;
        case Icon::Folder:
            poly({{1.8f, 3.5f},
                  {6, 3.5f},
                  {7.5f, 5.2f},
                  {14.2f, 5.2f},
                  {14.2f, 12.8f},
                  {1.8f, 12.8f}},
                 true);
            break;
        case Icon::File:
            poly({{3.5f, 1.8f}, {9.5f, 1.8f}, {12.5f, 4.8f}, {12.5f, 14.2f}, {3.5f, 14.2f}}, true),
                poly({{9.5f, 1.8f}, {9.5f, 4.8f}, {12.5f, 4.8f}}, false);
            break;
        case Icon::Scene:
            poly({{8, 1.8f}, {14.2f, 5}, {8, 8.2f}, {1.8f, 5}}, true),
                poly({{1.8f, 8}, {8, 11.2f}, {14.2f, 8}}, false),
                poly({{1.8f, 11}, {8, 14.2f}, {14.2f, 11}}, false);
            break;
        case Icon::Cube:
            poly(
                {{8, 1.8f}, {13.8f, 4.8f}, {13.8f, 11.2f}, {8, 14.2f}, {2.2f, 11.2f}, {2.2f, 4.8f}},
                true),
                poly({{2.2f, 4.8f}, {8, 7.8f}, {13.8f, 4.8f}}, false), line(8, 7.8f, 8, 14.2f);
            break;
        case Icon::Model:
            poly({{8, 1.5f}, {14, 8}, {8, 14.5f}, {2, 8}}, true), line(2, 8, 14, 8),
                line(8, 1.5f, 5.8f, 8), line(8, 1.5f, 10.2f, 8), line(5.8f, 8, 8, 14.5f),
                line(10.2f, 8, 8, 14.5f);
            break;
        case Icon::Image:
            box(2, 3, 14, 13), d->AddCircle(p(5.5f, 6.2f), 1.2f * u, col, 0, w),
                poly({{2, 11.5f}, {6.5f, 8.5f}, {9, 10.5f}, {11, 8.8f}, {14, 11.5f}}, false);
            break;
        case Icon::Material:
            d->AddCircle(p(8, 8), 6 * u, col, 0, w), arc(8, 8, 3.6f, kPi, kPi * 1.5f);
            break;
        case Icon::Code:
            poly({{5.5f, 4}, {1.8f, 8}, {5.5f, 12}}, false),
                poly({{10.5f, 4}, {14.2f, 8}, {10.5f, 12}}, false), line(9, 3, 7, 13);
            break;
        case Icon::Sound:
            poly({{2, 6}, {4.5f, 6}, {8, 3}, {8, 13}, {4.5f, 10}, {2, 10}}, true),
                arc(8.5f, 8, 3, -kPi * 0.3f, kPi * 0.3f),
                arc(8.5f, 8, 5.5f, -kPi * 0.3f, kPi * 0.3f);
            break;
        case Icon::Light:
            d->AddCircle(p(8, 8), 2.8f * u, col, 0, w);
            for (int i = 0; i < 8; ++i) {
                const float a = kPi * 0.25f * static_cast<float>(i);
                line(8 + 4.6f * std::cos(a), 8 + 4.6f * std::sin(a), 8 + 6.6f * std::cos(a),
                     8 + 6.6f * std::sin(a));
            }
            break;
        case Icon::Camera:
            box(1.8f, 4.5f, 10.2f, 11.5f),
                poly({{10.2f, 7.2f}, {14.2f, 5}, {14.2f, 11}, {10.2f, 8.8f}}, false);
            break;
        case Icon::Empty:
            line(8, 3, 8, 13), line(3, 8, 13, 8), d->AddCircle(p(8, 8), 2 * u, col, 0, w);
            break;
        case Icon::Person:
            d->AddCircle(p(8, 4.5f), 2.4f * u, col, 0, w), arc(8, 13.5f, 4.8f, kPi, kPi * 2),
                line(3.2f, 13.5f, 12.8f, 13.5f);
            break;
        case Icon::Globe:
            d->AddCircle(p(8, 8), 6 * u, col, 0, w), line(2, 8, 14, 8),
                d->AddEllipse(p(8, 8), {2.6f * u, 6 * u}, col, 0, 0, w);
            break;
        case Icon::Import:
            line(8, 2, 8, 9), tri(8, 11, 5, 7.5f, 11, 7.5f),
                poly({{2.5f, 10}, {2.5f, 13.5f}, {13.5f, 13.5f}, {13.5f, 10}}, false);
            break;
        case Icon::Magnet:
            poly({{3, 2.5f}, {3, 8}}, false), arc(8, 8, 5, 0, kPi),
                poly({{13, 2.5f}, {13, 8}}, false), poly({{6, 2.5f}, {6, 8}}, false),
                arc(8, 8, 2, 0, kPi), poly({{10, 2.5f}, {10, 8}}, false), line(3, 2.5f, 6, 2.5f),
                line(10, 2.5f, 13, 2.5f);
            break;
        case Icon::Layout:
            box(2, 3, 14, 13), line(6, 3, 6, 13), line(6, 9, 14, 9);
            break;
        case Icon::Eye:
            arc(8, 12, 7, -kPi * 0.82f, -kPi * 0.18f), arc(8, 4, 7, kPi * 0.18f, kPi * 0.82f),
                d->AddCircleFilled(p(8, 8), 1.8f * u, col);
            break;
        case Icon::Text:
            line(3, 3.5f, 13, 3.5f), line(3, 3.5f, 3, 5.5f), line(13, 3.5f, 13, 5.5f),
                line(8, 3.5f, 8, 13), line(6, 13, 10, 13);
            break;
        case Icon::Button:
            d->AddRect(p(1.5f, 4.5f), p(14.5f, 11.5f), col, 2 * u, 0, w), line(5, 8, 11, 8);
            break;
        case Icon::Gamepad:
            d->AddRect(p(1.5f, 4.5f), p(14.5f, 12), col, 3.5f * u, 0, w), line(5, 6.5f, 5, 10),
                line(3.3f, 8.2f, 6.7f, 8.2f), d->AddCircleFilled(p(11.3f, 8.2f), 1.2f * u, col);
            break;
    }
}

namespace {

bool Button(const char* id, Icon icon, const char* label, bool on, bool enabled, ImVec2 size,
            bool flat) {
    ImGui::BeginDisabled(!enabled);
    const ImVec2 at      = ImGui::GetCursorScreenPos();
    const bool   pressed = ImGui::InvisibleButton(id, size);
    const bool   over = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImDrawList*  list = ImGui::GetWindowDrawList();
    const ImVec2 end{at.x + size.x, at.y + size.y};
    const float  round = ImGui::GetStyle().FrameRounding;
    const ImVec4 back  = on     ? theme::Selection
                         : held ? theme::BorderHigh
                         : over ? theme::ControlOver
                         : flat ? theme::Fade(theme::Control, 0)
                                : theme::Control;
    list->AddRectFilled(at, end, ImGui::GetColorU32(back), round);
    const ImU32 color = ImGui::GetColorU32(on ? theme::Accent : theme::Text);
    if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible)
        list->AddRect(at, end, ImGui::GetColorU32(theme::Accent), round);
    const float glyph = Em(1.05f);
    float       x     = at.x + (label ? ImGui::GetStyle().FramePadding.x : (size.x - glyph) * 0.5f);
    if (icon != Icon::None) {
        DrawIcon(list, icon, {x + glyph * 0.5f, at.y + size.y * 0.5f}, glyph, color);
        x += glyph + Em(0.4f);
    }
    if (label)
        list->AddText({x, at.y + (size.y - Em()) * 0.5f}, color, label,
                      ImGui::FindRenderedTextEnd(label));
    ImGui::EndDisabled();
    return pressed && enabled;
}

}  // namespace

bool IconButton(const char* id, Icon icon, const char* tip, bool on, bool enabled) {
    const float side    = ImGui::GetFrameHeight();
    const bool  pressed = Button(id, icon, nullptr, on, enabled, {side * 1.15f, side}, true);
    Tip(tip);
    return pressed;
}

float ButtonWidth(const char* label, Icon icon) {
    return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2 +
           (icon == Icon::None ? 0.0f : Em(1.45f));
}

bool TextButton(const char* label, Icon icon, bool on, bool enabled) {
    return Button(label, icon, label, on, enabled,
                  {ButtonWidth(label, icon), ImGui::GetFrameHeight()}, false);
}

bool PrimaryButton(const char* label, ImVec2 size, bool enabled) {
    ImGui::PushStyleColor(ImGuiCol_Button, theme::Accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::Hex(0xf7b55c));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::Hex(0xd98e2c));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::OnAccent);
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::Button(label, size);
    ImGui::EndDisabled();
    ImGui::PopStyleColor(4);
    return pressed;
}

void Space(float ems) {
    ImGui::SameLine(0, Em(ems));
}

void VerticalLine() {
    ImGui::SameLine(0, Em(0.55f));
    const ImVec2 at   = ImGui::GetCursorScreenPos();
    const float  high = ImGui::GetFrameHeight();
    ImGui::GetWindowDrawList()->AddLine({at.x, at.y + high * 0.15f}, {at.x, at.y + high * 0.85f},
                                        ImGui::GetColorU32(theme::BorderHigh));
    ImGui::Dummy({1, high});
    ImGui::SameLine(0, Em(0.55f));
}

void Tip(const char* text) {
    if (text && *text) ImGui::SetItemTooltip("%s", text);
}

namespace {
int Grow(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = s->data();
    }
    return 0;
}
}  // namespace

bool TextArea(const char* label, std::string& text, float lines) {
    const float high = ImGui::GetTextLineHeight() * lines + ImGui::GetStyle().FramePadding.y * 2;
    return ImGui::InputTextMultiline(label, text.data(), text.capacity() + 1, {-1, high},
                                     ImGuiInputTextFlags_CallbackResize, Grow, &text);
}

bool InputText(const char* label, std::string& text, const char* hint, ImGuiInputTextFlags flags) {
    return ImGui::InputTextWithHint(label, hint ? hint : "", text.data(), text.capacity() + 1,
                                    flags | ImGuiInputTextFlags_CallbackResize, Grow, &text);
}

bool TextField(const char* label, std::string& text, const char* hint) {
    static ImGuiID     active = 0;
    static std::string typed;
    const ImGuiID      id  = ImGui::GetID(label);
    std::string        now = active == id ? typed : text;
    InputText(label, now, hint);
    if (ImGui::IsItemActivated()) active = id;
    if (active == id) typed = now;
    if (active == id && ImGui::IsItemDeactivated()) {
        active = 0;
        if (typed != text) {
            text = typed;
            return true;
        }
    }
    return false;
}

bool SearchBox(const char* id, std::string& text, const char* hint, float width) {
    const float  pad = Em(1.7f);
    const ImVec2 at  = ImGui::GetCursorScreenPos();
    ImGui::SetNextItemWidth(width);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad, ImGui::GetStyle().FramePadding.y));
    const bool changed = InputText(id, text, hint);
    ImGui::PopStyleVar();
    DrawIcon(ImGui::GetWindowDrawList(), Icon::Search,
             {at.x + pad * 0.52f, at.y + ImGui::GetFrameHeight() * 0.5f}, Em(0.95f),
             ImGui::GetColorU32(theme::TextMuted));
    return changed;
}

std::string Readable(const std::string& name) {
    std::string out;
    for (size_t i = 0; i < name.size(); ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (c == '_') {
            out += ' ';
        } else if (i > 0 && std::isupper(c) &&
                   !std::isupper(static_cast<unsigned char>(name[i - 1]))) {
            out += ' ';
            // A letter by itself at the end stays large: "freezeRotationX".
            out += i + 1 == name.size() || std::isupper(static_cast<unsigned char>(name[i + 1]))
                       ? static_cast<char>(c)
                       : static_cast<char>(std::tolower(c));
        } else {
            out += i == 0 ? static_cast<char>(std::toupper(c)) : static_cast<char>(c);
        }
    }
    return out;
}

}  // namespace mst::ui
