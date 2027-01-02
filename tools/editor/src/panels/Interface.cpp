#include <algorithm>
#include <cmath>

#include "../InterfaceTools.h"
#include "Panels.h"
#include "engine/Application.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/ui/ImGuiTheme.h"
#include "engine/ui/native/render/UICanvas2D.h"

namespace mst {
namespace {

struct Screen {
    const char* name;
    float       width, height;
};
constexpr Screen kScreens[] = {
    {"Full HD, 1920 x 1080", 1920, 1080},       {"HD, 1280 x 720", 1280, 720},
    {"QHD, 2560 x 1440", 2560, 1440},           {"4K, 3840 x 2160", 3840, 2160},
    {"16:10, 1920 x 1200", 1920, 1200},         {"Ultrawide, 3440 x 1440", 3440, 1440},
    {"4:3, 1440 x 1080", 1440, 1080},           {"Handheld, 1280 x 800", 1280, 800},
    {"Phone upright, 1080 x 2400", 1080, 2400},
};

float Rounded(float v) {
    return std::round(v * 100.0f) * 0.01f + 0.0f;
}

ImVec2 V(const glm::vec2& v) {
    return {v.x, v.y};
}

// A picture at its own size, or as large as fits.
glm::vec2 SizeOf(const std::string& file) {
    glm::ivec2 size{0};
    if (se::ui::UICanvas2D::ReadImage(file, size).empty()) return {200.0f, 200.0f};
    const float fit = std::min(1.0f, 800.0f / static_cast<float>(std::max(size.x, size.y)));
    return glm::round(glm::vec2(size) * fit);
}

}  // namespace

bool ScreenMenu(se::Vector2& size, bool free) {
    static int typed[2];  // (taken when the field is left: half a number is no size)
    if (ImGui::IsWindowAppearing())
        typed[0] = size.x > 0.0f ? static_cast<int>(size.x) : 1920,
        typed[1] = size.y > 0.0f ? static_cast<int>(size.y) : 1080;
    bool changed = false;
    if (free && ImGui::MenuItem("Free aspect", nullptr, size.x <= 0.0f))
        size = {0.0f, 0.0f}, changed = true;
    for (const auto& s : kScreens)
        if (ImGui::MenuItem(s.name, nullptr, size.x == s.width && size.y == s.height))
            size = {s.width, s.height}, changed = true;
    ImGui::Separator();
    ImGui::SetNextItemWidth(ui::Em(11));
    ImGui::InputInt2("##size", typed);
    if (ImGui::IsItemDeactivatedAfterEdit() && typed[0] > 0 && typed[1] > 0) {
        for (int& side : typed) side = std::clamp(side, 64, 8192);
        size = {static_cast<float>(typed[0]), static_cast<float>(typed[1])}, changed = true;
    }
    ui::Tip("Another size: width and height, in pixels");
    return changed;
}

void InterfacePanel::Render(Editor& editor) {
    if (!shown_ || room_.x < 16 || room_.y < 16) return;
    const auto width = static_cast<uint32_t>(room_.x), height = static_cast<uint32_t>(room_.y);
    if (!target_) target_ = std::make_unique<EditorFramebuffer>(width, height);
    if (target_->GetWidth() != width || target_->GetHeight() != height)
        target_->Resize(width, height);
    target_->Bind();
    glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    glClearColor(0.055f, 0.058f, 0.066f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    // The screen is a lighter sheet.
    const glm::vec2 low  = glm::clamp(pan_, glm::vec2(0.0f), room_),
                    high = glm::clamp(pan_ + glm::vec2(editor.uiScreen) * zoom_, glm::vec2(0.0f),
                                      room_);
    if (high.x > low.x && high.y > low.y) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(static_cast<GLint>(low.x), static_cast<GLint>(room_.y - high.y),
                  static_cast<GLsizei>(high.x - low.x), static_cast<GLsizei>(high.y - low.y));
        glClearColor(0.16f, 0.17f, 0.19f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
    }
    auto& scene = editor.document.Scene();
    scene.GetUI().Draw(scene, editor.uiScreen, se::Vector2(pan_), zoom_, se::Vector2(room_));
    target_->Unbind();
    const auto& window = se::Application::Get().GetWindow();
    glViewport(0, 0, static_cast<GLsizei>(window.GetWidth()),
               static_cast<GLsizei>(window.GetHeight()));
}

void InterfacePanel::Fit(const glm::vec2& screen) {
    zoom_ = std::max(0.02f,
                     std::min((room_.x - ui::Em(3)) / screen.x, (room_.y - ui::Em(6)) / screen.y));
    pan_  = glm::round((room_ - screen * zoom_) * 0.5f + glm::vec2(0.0f, ui::Em(1.3f)));
}

void InterfacePanel::Controls(Editor& editor) {
    ImGui::SetCursorScreenPos({at_.x + ui::Em(0.6f), at_.y + ui::Em(0.6f)});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::Em(0.5f), ui::Em(0.2f)));
    char text[64];
    std::snprintf(text, sizeof(text), "%.0f x %.0f###screen", editor.uiScreen.x, editor.uiScreen.y);
    if (ui::TextButton(text, ui::Icon::Layout)) ImGui::OpenPopup("screens");
    ui::Tip("The size of the player's screen");
    if (ImGui::BeginPopup("screens")) {
        if (ScreenMenu(editor.uiScreen, false)) fit_ = true;
        ImGui::EndPopup();
    }
    ui::Space(0.35f);
    std::snprintf(text, sizeof(text), "%.0f%%###zoom", zoom_ * 100.0f);
    if (ui::TextButton(text)) fit_ = true;
    ui::Tip("Show the whole screen. The wheel zooms; the right or the middle button moves.");
    ui::Space(0.35f);
    if (ui::TextButton("Add", ui::Icon::Plus)) ImGui::OpenPopup("add");
    if (ImGui::BeginPopup("add")) {
        CreateUIMenu(editor);
        ImGui::EndPopup();
    }
    ui::Space(0.35f);
    if (ui::TextButton("Snap", ui::Icon::Magnet, snap_)) snap_ = !snap_;
    ui::Tip(
        "To the edges and middles of the parent and of its other children. Hold Ctrl for the "
        "other way.");
    ImGui::PopStyleVar();
}

// Moves `low`..`high`, in the parent's units, onto a line close by.
glm::vec2 InterfacePanel::Snapped(const std::vector<se::UINode>& nodes, int index,
                                  const glm::vec2& low, const glm::vec2& high,
                                  const glm::vec2& use) {
    const auto& node   = nodes[static_cast<size_t>(index)];
    const auto& parent = nodes[static_cast<size_t>(node.parent)];
    glm::vec2   best(0.0f), found(1e9f);
    float       line[2]{};
    const float reach = ui::Em(0.5f) / std::max(1e-4f, parent.Scale());
    const auto  to    = [&](const glm::vec2& a, const glm::vec2& b) {
        for (int axis = 0; axis < 2; ++axis) {
            if (use[axis] == 2.0f) continue;
            const float mid = (low[axis] + high[axis]) * 0.5f;
            for (const float target : {a[axis], (a[axis] + b[axis]) * 0.5f, b[axis]}) {
                for (int k = 0; k < 3; ++k) {
                    // `use`: which edges move: -1 the low one, 1 the high one, 0 all together, 2
                    // none.
                    if ((use[axis] < 0 && k != 0) || (use[axis] > 0 && k != 2)) continue;
                    const float edge = k == 0 ? low[axis] : k == 1 ? mid : high[axis];
                    const float by   = target - edge;
                    if (std::abs(by) < reach && std::abs(by) < found[axis])
                        found[axis] = std::abs(by), best[axis] = by, line[axis] = target;
                }
            }
        }
    };
    to(glm::vec2(0.0f), parent.size);
    for (const auto& other : nodes) {
        if (other.parent != node.parent || &other == &node) continue;
        const glm::vec2 a = parent.FromScreen(other.ToScreen({0, 0})),
                        b = parent.FromScreen(other.ToScreen(other.size));
        to(glm::min(a, b), glm::max(a, b));
    }
    guides_.clear();
    for (int axis = 0; axis < 2; ++axis) {
        if (found[axis] > 1e8f) continue;
        glm::vec2 a(0.0f), b = parent.size;
        a[axis] = b[axis] = line[axis];
        guides_.push_back({parent.ToScreen(a), parent.ToScreen(b)});
    }
    return best;
}

void InterfacePanel::Edit(Editor& editor, const std::vector<se::UINode>& nodes) {
    auto&           document = editor.document;
    ImDrawList*     list     = ImGui::GetWindowDrawList();
    const ImGuiIO&  io       = ImGui::GetIO();
    const glm::vec2 mouse    = glm::vec2(io.MousePos.x - at_.x, io.MousePos.y - at_.y);
    const auto      at       = [&](const glm::vec2& p) { return V(p + glm::vec2(at_.x, at_.y)); };
    const ImU32     accent   = ImGui::GetColorU32(se::theme::Accent);
    const auto      outline  = [&](const se::UINode& node, ImU32 color, float width) {
        const ImVec2 corner[4] = {at(node.ToScreen({0, 0})), at(node.ToScreen({node.size.x, 0})),
                                  at(node.ToScreen(node.size)),
                                  at(node.ToScreen({0, node.size.y}))};
        list->AddPolyline(corner, 4, color, ImDrawFlags_Closed, width);
    };
    const auto is = [&](const se::UINode& node) {
        return node.parent >= 0 && node.entity.HasComponent<se::UIRectComponent>();
    };

    // What is under the mouse, from the front to the back. A button's text is the button's first.
    std::vector<int> under;
    if (hovered_ || drag_ != Drag::None) {
        for (int i = static_cast<int>(nodes.size()) - 1; i >= 0; --i)
            if (is(nodes[static_cast<size_t>(i)]) && nodes[static_cast<size_t>(i)].Contains(mouse))
                under.push_back(i);
        if (under.size() > 1) {
            const auto& front = nodes[static_cast<size_t>(under[0])];
            if (front.parent == under[1] && front.entity.HasComponent<se::UITextComponent>() &&
                nodes[static_cast<size_t>(under[1])].entity.HasComponent<se::UIButtonComponent>())
                std::swap(under[0], under[1]);
        }
    }

    int chosen = -1;
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].entity == document.Selected()) chosen = static_cast<int>(i);
    if (hovered_ && drag_ == Drag::None && !under.empty() && under[0] != chosen)
        outline(nodes[static_cast<size_t>(under[0])],
                ImGui::GetColorU32(se::theme::Fade(se::theme::Accent, 0.45f)), 1.0f);

    // ---- the handles of the selected element
    glm::vec2 grip(0.5f);
    bool      onGrip = false, onKnob = false, movable = false;
    if (chosen >= 0 && is(nodes[static_cast<size_t>(chosen)])) {
        const auto& node = nodes[static_cast<size_t>(chosen)];
        movable          = !node.inLayout;
        outline(node, accent, 1.5f);
        const float r = ui::Em(0.28f);
        if (movable) {
            const glm::vec2 top  = node.ToScreen({node.size.x * 0.5f, 0.0f});
            glm::vec2       away = top - node.ToScreen(node.size * 0.5f);
            away = glm::length(away) > 1e-3f ? glm::normalize(away) : glm::vec2(0, -1);
            const glm::vec2 knob = top + away * ui::Em(1.5f);
            list->AddLine(at(top), at(knob), accent, 1.0f);
            list->AddCircleFilled(at(knob), r, accent);
            onKnob = glm::distance(mouse, knob) < r * 2.0f;
            for (int i = 0; i < 9; ++i) {
                const glm::vec2 part(static_cast<float>(i % 3) * 0.5f,
                                     static_cast<float>(i / 3) * 0.5f);
                if (i == 4) continue;
                const glm::vec2 p = node.ToScreen(node.size * part);
                list->AddRectFilled(at(p - r), at(p + r), ImGui::GetColorU32(se::theme::Text));
                list->AddRect(at(p - r), at(p + r), accent);
                if (!onKnob && glm::all(glm::lessThan(glm::abs(mouse - p), glm::vec2(r * 1.8f))))
                    grip = part, onGrip = true;
            }
            // Where it is anchored, in its parent.
            const auto& parent = nodes[static_cast<size_t>(node.parent)];
            const auto& rect   = document.Selected().GetComponent<se::UIRectComponent>();
            for (int i = 0; i < 4; ++i) {
                const glm::vec2 p = parent.ToScreen(
                    parent.size * glm::vec2(i % 2 ? rect.AnchorMax.x : rect.AnchorMin.x,
                                            i / 2 ? rect.AnchorMax.y : rect.AnchorMin.y));
                const float s = ui::Em(0.55f), x = i % 2 ? s : -s, y = i / 2 ? s : -s;
                list->AddTriangleFilled(at(p), at(p + glm::vec2(x, y * 0.45f)),
                                        at(p + glm::vec2(x * 0.45f, y)),
                                        ImGui::GetColorU32(se::theme::AxisZ));
            }
        }
        if (hovered_ && (onKnob || onGrip)) {
            const glm::vec2 d =
                glm::abs(glm::vec2(se::ui::Along(node.toScreen, node.size * 0.5f) * (grip - 0.5f)));
            ImGui::SetMouseCursor(onKnob          ? ImGuiMouseCursor_Hand
                                  : d.x > 2 * d.y ? ImGuiMouseCursor_ResizeEW
                                  : d.y > 2 * d.x ? ImGuiMouseCursor_ResizeNS
                                  : (grip.x < 0.5f) == (grip.y < 0.5f)
                                      ? ImGuiMouseCursor_ResizeNWSE
                                      : ImGuiMouseCursor_ResizeNESW);
        }
    }

    // ---- a press: a handle, the selected element, or another one
    if (hovered_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        ImGui::SetWindowFocus();
        from_ = mouse, moved_ = false, again_ = false;
        const bool inside = std::find(under.begin(), under.end(), chosen) != under.end();
        if (onKnob) {
            drag_ = Drag::Turn;
        } else if (onGrip) {
            drag_ = Drag::Size, grip_ = grip;
        } else if (inside) {
            drag_ = Drag::Move, again_ = true;
        } else {
            chosen = under.empty() ? -1 : under[0];
            document.Select(chosen < 0 ? se::Entity() : nodes[static_cast<size_t>(chosen)].entity);
            drag_ = chosen < 0 ? Drag::None : Drag::Move;
        }
        if (drag_ != Drag::None) start_ = document.Selected().GetComponent<se::UIRectComponent>();
    }
    if (drag_ != Drag::None && (chosen < 0 || !is(nodes[static_cast<size_t>(chosen)])))
        drag_ = Drag::None;
    guides_.clear();
    if (drag_ != Drag::None) {
        const auto& node   = nodes[static_cast<size_t>(chosen)];
        const auto& parent = nodes[static_cast<size_t>(node.parent)];
        auto        entity = document.Selected();
        auto&       rect   = entity.GetComponent<se::UIRectComponent>();
        if (!moved_ && glm::distance(mouse, from_) > ImGui::GetIO().MouseDragThreshold * 0.6f)
            moved_ = true;
        const bool snap = snap_ != io.KeyCtrl;
        if (moved_ && !node.inLayout) {
            const glm::mat2 out = se::ui::Along(
                parent.toScreen, parent.size * 0.5f);  // from the parent's units to pixels
            const glm::vec2 by = std::abs(glm::determinant(out)) > 1e-9f
                                     ? glm::inverse(out) * (mouse - from_)
                                     : glm::vec2(0.0f);
            const glm::vec2 pivot(rect.Pivot), scale(start_.Scale);
            const float     angle = glm::radians(start_.Rotation);
            const glm::mat2 turn(std::cos(angle) * scale.x, std::sin(angle) * scale.x,
                                 -std::sin(angle) * scale.y, std::cos(angle) * scale.y);
            const bool      upright = start_.Rotation == 0.0f && scale.x > 0 && scale.y > 0;
            const glm::vec2 min(rect.AnchorMin), max(rect.AnchorMax);
            const glm::vec2 anchor = glm::mix(min, max, pivot) * parent.size;
            if (drag_ == Drag::Move) {
                glm::vec2 to = glm::vec2(start_.Position) + by;
                if (io.KeyShift)
                    to[std::abs(by.x) > std::abs(by.y) ? 1 : 0] =
                        glm::vec2(start_.Position)[std::abs(by.x) > std::abs(by.y) ? 1 : 0];
                if (snap) {
                    to = glm::round(to);
                    if (upright) {
                        const glm::vec2 low = anchor + to - node.size * scale * pivot;
                        to += Snapped(nodes, chosen, low, low + node.size * scale, {0, 0});
                    }
                }
                rect.Position = {Rounded(to.x), Rounded(to.y)};
            } else if (drag_ == Drag::Size) {
                const glm::vec2 whole = (max - min) * parent.size + glm::vec2(start_.Size);
                glm::vec2 local = std::abs(glm::determinant(turn)) > 1e-9f ? glm::inverse(turn) * by
                                                                           : glm::vec2(0.0f);
                const glm::vec2 way = grip_ * 2.0f - 1.0f;  // -1, 0 or 1
                if (snap && upright) {
                    const glm::vec2 low =
                                        anchor + glm::vec2(start_.Position) - whole * scale * pivot,
                                    high  = low + whole * scale;
                    glm::vec2       moved = local * scale;
                    const glm::vec2 l(way.x < 0 ? low.x + moved.x : low.x,
                                      way.y < 0 ? low.y + moved.y : low.y),
                        h(way.x > 0 ? high.x + moved.x : high.x,
                          way.y > 0 ? high.y + moved.y : high.y);
                    local += Snapped(nodes, chosen, l, h,
                                     {way.x == 0 ? 2.0f : way.x, way.y == 0 ? 2.0f : way.y}) /
                             scale;
                }
                glm::vec2 more = local * way;
                if (io.KeyShift && way.x != 0 && way.y != 0 && whole.x > 0 && whole.y > 0) {
                    const float part = std::max(more.x / whole.x, more.y / whole.y);
                    more             = whole * part;
                }
                if (snap) more = glm::round(more + whole) - whole;
                more = glm::max(more, 1.0f - whole);
                // The opposite side stays: the pivot moves with its part of what is added.
                more *= glm::abs(way);
                const glm::vec2 move = turn * (more * glm::mix(pivot - 1.0f, pivot, grip_));
                rect.Size     = {Rounded(start_.Size.x + more.x), Rounded(start_.Size.y + more.y)};
                rect.Position = {Rounded(start_.Position.x + move.x),
                                 Rounded(start_.Position.y + move.y)};
            } else {
                const glm::vec2 center = parent.ToScreen(anchor + glm::vec2(rect.Position));
                const glm::vec2 a = from_ - center, b = mouse - center;
                float           degrees =
                    start_.Rotation + glm::degrees(std::atan2(b.y, b.x) - std::atan2(a.y, a.x));
                degrees = std::remainder(degrees, 360.0f);
                if (snap) degrees = std::round(degrees / 15.0f) * 15.0f;
                rect.Rotation = Rounded(degrees);
            }
            document.Touch();
        }
        if (moved_ && node.inLayout) ImGui::SetTooltip("Its parent's Layout places it");
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            // A click on what was selected already: what is behind it.
            if (!moved_ && again_ && under.size() > 1) {
                const auto it   = std::find(under.begin(), under.end(), chosen);
                const auto next = (static_cast<size_t>(it - under.begin()) + 1) % under.size();
                document.Select(nodes[static_cast<size_t>(under[next])].entity);
            }
            drag_ = Drag::None;
        }
    }
    for (const auto& [a, b] : guides_)
        list->AddLine(at(a), at(b), ImGui::GetColorU32(se::theme::AxisX), 1.0f);

    if (focused_ && movable && drag_ == Drag::None && !io.WantTextInput) {
        const float step = io.KeyShift ? 10.0f : 1.0f;
        glm::vec2   by(0.0f);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) by.x = -step;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) by.x = step;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) by.y = -step;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) by.y = step;
        if (by != glm::vec2(0.0f)) {
            auto  entity  = document.Selected();
            auto& rect    = entity.GetComponent<se::UIRectComponent>();
            rect.Position = se::Vector2(glm::vec2(rect.Position) + by);
            document.Touch();
        }
    }
}

void InterfacePanel::Drop(Editor& editor, const std::vector<se::UINode>& nodes) {
    if (!ImGui::BeginDragDropTarget()) return;
    const auto* payload = ImGui::GetDragDropPayload();
    if (payload && payload->IsDataType(kDragAsset)) {
        const std::string file      = static_cast<const char*>(payload->Data);
        std::string       extension = ToUtf8(FromUtf8(file).extension());
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const bool picture = extension == ".png" || extension == ".jpg" || extension == ".jpeg" ||
                             extension == ".tga" || extension == ".bmp";
        if (picture && ImGui::AcceptDragDropPayload(kDragAsset)) {
            const ImVec2    m = ImGui::GetMousePos();
            const glm::vec2 mouse(m.x - at_.x, m.y - at_.y);
            // In the panel under it, if there is one.
            se::Entity parent;
            for (const auto& node : nodes)
                if (node.Contains(mouse) && !node.entity.HasComponent<se::UITextComponent>())
                    parent = node.entity;
            editor.next = [&editor, file, parent, mouse, pan = pan_, zoom = zoom_] {
                auto& scene  = editor.document.Scene();
                auto  entity = CreateUI(scene, "Image", parent);
                auto& rect   = entity.GetComponent<se::UIRectComponent>();
                entity.GetComponent<se::NameComponent>().Name    = ToUtf8(FromUtf8(file).stem());
                entity.GetComponent<se::UIImageComponent>().File = file;
                rect.Size                                        = se::Vector2(SizeOf(file));
                for (const auto& node : scene.GetUI().Layout(scene, editor.uiScreen))
                    if (node.entity == entity.GetParent())
                        rect.Position = se::Vector2(
                            glm::round(node.FromScreen((mouse - pan) / zoom) - node.size * 0.5f));
                editor.document.Touch();
                editor.document.Select(entity);
            };
        }
    }
    ImGui::EndDragDropTarget();
}

bool InterfacePanel::SavePicture(Editor& editor, std::vector<uint8_t>& rgba, int& width,
                                 int& height) const {
    width = static_cast<int>(editor.uiScreen.x), height = static_cast<int>(editor.uiScreen.y);
    EditorFramebuffer target(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    target.Bind();
    glViewport(0, 0, width, height);
    glClearColor(0.16f, 0.17f, 0.19f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    auto& scene = editor.document.Scene();
    scene.GetUI().Draw(scene, editor.uiScreen);
    rgba.resize(static_cast<size_t>(width) * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    target.Unbind();
    const auto& window = se::Application::Get().GetWindow();
    glViewport(0, 0, static_cast<GLsizei>(window.GetWidth()),
               static_cast<GLsizei>(window.GetHeight()));
    return true;
}

void InterfacePanel::Draw(Editor& editor) {
    auto selected = editor.document.Selected();
    if (editor.focusSelected && IsUI(selected)) {
        editor.focusSelected = false, editor.showUI = true, fit_ = true;
    }
    if (std::exchange(editor.showUI, false)) ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    shown_ = ImGui::Begin(kTitle, nullptr,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    focused_          = shown_ && ImGui::IsWindowFocused();
    const ImVec2 room = ImGui::GetContentRegionAvail();
    if (!shown_ || room.x < 16 || room.y < 16) {
        drag_ = Drag::None, shown_ = false;
        ImGui::End();
        return;
    }
    at_ = ImGui::GetCursorScreenPos();
    if (room_ != glm::vec2(room.x, room.y)) room_ = {room.x, room.y}, fit_ = true;
    if (std::exchange(fit_, false)) Fit(editor.uiScreen);

    auto&       scene = editor.document.Scene();
    ImDrawList* list  = ImGui::GetWindowDrawList();
    list->ChannelsSplit(2);
    list->ChannelsSetCurrent(1);
    Controls(editor);
    list->ChannelsSetCurrent(0);
    ImGui::SetCursorScreenPos(at_);
    if (target_) {
        ImGui::Image(static_cast<ImTextureID>(target_->GetColorAttachment()), room, {0, 1}, {1, 0});
    } else {
        ImGui::Dummy(room);
    }
    hovered_ = ImGui::IsItemHovered() && !ImGui::IsAnyItemHovered();

    auto       nodes = scene.GetUI().Layout(scene, editor.uiScreen);
    const auto view  = [&] {
        glm::mat3 m(zoom_);
        m[2] = {pan_, 1.0f};
        return m;
    }();
    for (auto& node : nodes) {
        node.toScreen = view * node.toScreen;
        node.clip     = node.clip * zoom_ + glm::vec4(pan_, pan_);
    }
    if (!editor.document.Playing()) Drop(editor, nodes);

    // ---- the view
    const ImGuiIO& io = ImGui::GetIO();
    if (hovered_ && (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                     ImGui::IsMouseClicked(ImGuiMouseButton_Middle)))
        panning_ = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(ImGuiMouseButton_Middle))
        panning_ = false;
    if (panning_) pan_ += glm::vec2(io.MouseDelta.x, io.MouseDelta.y);
    if (hovered_ && io.MouseWheel != 0.0f) {
        const float     to = std::clamp(zoom_ * std::pow(1.15f, io.MouseWheel), 0.02f, 16.0f);
        const glm::vec2 mouse(io.MousePos.x - at_.x, io.MousePos.y - at_.y);
        pan_  = mouse - (mouse - pan_) * (to / zoom_);
        zoom_ = to;
    }

    list->PushClipRect(at_, {at_.x + room.x, at_.y + room.y}, true);
    const glm::vec2 low  = pan_ + glm::vec2(at_.x, at_.y),
                    high = low + glm::vec2(editor.uiScreen) * zoom_;
    list->AddRect(V(low), V(high), ImGui::GetColorU32(se::theme::BorderHigh));
    if (nodes.empty()) {
        const char*  text = "Add puts the first element of an interface here.";
        const ImVec2 wide = ImGui::CalcTextSize(text);
        list->AddText({(low.x + high.x - wide.x) * 0.5f, (low.y + high.y) * 0.5f},
                      ImGui::GetColorU32(se::theme::TextMuted), text);
    }
    Edit(editor, nodes);
    list->PopClipRect();
    list->ChannelsMerge();
    ImGui::End();
}

void CreateUIMenu(Editor& editor) {
    for (const auto& kind : KindsOfUI()) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (ImGui::MenuItem(("      " + kind).c_str())) {
            editor.next = [&editor, kind] {
                auto entity = CreateUI(editor.document.Scene(), kind, editor.document.Selected());
                editor.document.Touch();
                editor.document.Select(entity);
                editor.showUI = true;
            };
        }
        const auto icon =
            kind == "Canvas" || kind == "List" || kind == "Grid" || kind == "Scroll view"
                ? ui::Icon::Layout
            : kind == "Text" || kind == "Input field" ? ui::Icon::Text
            : kind == "Image" || kind == "Panel"      ? ui::Icon::Image
                                                      : ui::Icon::Button;
        ui::DrawIcon(ImGui::GetWindowDrawList(), icon, {at.x + ui::Em(0.6f), at.y + ui::Em(0.5f)},
                     ui::Em(), ImGui::GetColorU32(se::theme::TextMuted));
        if (kind == "Canvas") ImGui::Separator();
    }
}

}  // namespace mst
