#include "Animation.h"

#include <imgui_internal.h>
#include <imnodes.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "GraphText.h"
#include "Panels.h"
#include "Platform.h"
#include "engine/Log.h"
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/ComponentRegistry.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

constexpr size_t kMaxSteps = 200;

// ---- ids of the pins. A node: its pose, then its inputs. A state: out of it, into it.
constexpr int kPins = 4;
constexpr int kAny  = 1 << 20;  // the box "Any state": no state has this id
int           Out(int node) {
    return node * kPins;
}
int In(int node, int input = 0) {
    return node * kPins + 1 + input;
}

// Places in the file are pixels of a font 16 high.
float Unit() {
    return ui::Em() / 16.0f;
}
ImVec2 OnCanvas(const glm::vec2& place) {
    return {place.x * Unit(), place.y * Unit()};
}

ImU32 Color(const ImVec4& color) {
    return ImGui::GetColorU32(color);
}

ImVec4 ColorOf(se::anim::GraphNode::Kind kind) {
    using Kind = se::anim::GraphNode::Kind;
    switch (kind) {
        case Kind::Output:
            return se::theme::Hex(0x6b4a17);
        case Kind::Clip:
            return se::theme::Hex(0x24466e);
        case Kind::Blend:
            return se::theme::Hex(0x2f5a3a);
        case Kind::BlendSpace1D:
        case Kind::BlendSpace2D:
            return se::theme::Hex(0x265b5a);
        case Kind::StateMachine:
            return se::theme::Hex(0x5a3a6b);
        case Kind::Layer:
            return se::theme::Hex(0x5f4a2f);
    }
    return se::theme::Header;
}

std::string TextOf(const se::anim::GraphAsset& asset, bool places) {
    if (places) return asset.Write();
    auto plain = asset;
    for (auto& n : plain.nodes) {
        n.place = n.anyPlace = {};
        for (auto& s : n.states) s.place = {};
    }
    return plain.Write();
}

bool SameFile(const std::string& a, const fs::path& b) {
    return FromUtf8(a).lexically_normal() == b.lexically_normal();
}

}  // namespace

AnimationPanel::~AnimationPanel() {
    if (!nodes_) return;
    ImNodes::EditorContextFree(graphView_);
    ImNodes::EditorContextFree(stateView_);
    ImNodes::DestroyContext(nodes_);
}

// ---- the file

void AnimationPanel::Open(Editor& editor, const fs::path& path) {
    if (shown_ && editor.graph == path) {
        front_ = true;
        return;
    }
    IfSaved(editor, [this, &editor, path] {
        std::string error;
        if (!Load(editor, path, &error)) SE_LOG_ERROR("{}", error);
    });
}

bool AnimationPanel::Load(Editor& editor, const fs::path& path, std::string* error) {
    se::anim::GraphAsset asset;
    if (!se::anim::GraphAsset::Load(path, asset, error)) return false;
    asset_       = std::move(asset);
    editor.graph = path;
    history_     = {asset_.Write()};
    at_ = 0, touched_ = false, saved_ = history_[0];
    std::error_code ec;
    time_    = fs::last_write_time(path, ec);
    machine_ = 0, Select(0, 0);
    shown_ = front_ = place_ = center_ = true;
    played_                            = TextOf(asset_, false);
    preview_.Show(asset_, true);
    return true;
}

bool AnimationPanel::Save(Editor& editor) {
    if (!shown_) return true;
    Commit();
    std::string error;
    if (!asset_.Save(editor.graph, &error)) {
        SE_LOG_ERROR("{}", error);
        return false;
    }
    std::error_code ec;
    time_  = fs::last_write_time(editor.graph, ec);
    saved_ = history_[at_];
    Reload(editor);
    se::Logger()->info("Saved {}", ToUtf8(editor.graph));
    return true;
}

void AnimationPanel::Reload(Editor& editor) {
    auto&       scene = editor.document.Scene();
    const auto* type  = se::ComponentRegistry::Get().Find("Animator");
    for (const auto entity : scene.GetRegistry().view<se::AnimatorComponent>()) {
        auto& animator = scene.GetRegistry().get<se::AnimatorComponent>(entity);
        if (SameFile(animator.GraphFile, editor.graph))
            type->changed(se::Entity(entity, &scene), &animator);
    }
}

void AnimationPanel::Changed(Editor& editor) {
    if (ImGui::GetTime() - looked_ < 1.0) return;
    looked_ = ImGui::GetTime();
    std::error_code ec;
    const auto      time = fs::last_write_time(editor.graph, ec);
    if (ec || time == time_ || Unsaved()) return;
    time_ = time;
    se::anim::GraphAsset asset;
    std::string          error;
    if (!se::anim::GraphAsset::Load(editor.graph, asset, &error)) {
        SE_LOG_ERROR("{}", error);
        return;
    }
    asset_ = std::move(asset), touched_ = true, place_ = true;
    Commit();
    saved_ = history_[at_];
    if (!Machine()) machine_ = 0;
    Reload(editor);
}

void AnimationPanel::Closed(Editor& editor) {
    shown_ = focused_ = touched_ = false;
    history_.clear(), saved_.clear(), editor.graph.clear();
    at_ = 0, asset_ = {};
    preview_.Close();
}

void AnimationPanel::IfSaved(Editor& editor, std::function<void()> then) {
    editor.next = [this, then = std::move(then)] {
        if (!Unsaved()) {
            then();
            return;
        }
        afterQuestion_ = then;
        ask_           = true;
    };
}

void AnimationPanel::Questions(Editor& editor) {
    if (std::exchange(ask_, false)) ImGui::OpenPopup("Unsaved animation graph");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            {0.5f, 0.5f});
    if (!ImGui::BeginPopupModal("Unsaved animation graph", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::Text("Save the changes to '%s'?", ToUtf8(editor.graph.stem()).c_str());
    ImGui::Dummy({ui::Em(24), ui::Em(0.5f)});
    const auto end = [this] {
        ImGui::CloseCurrentPopup();
        return std::exchange(afterQuestion_, nullptr);
    };
    if (ui::PrimaryButton("Save", {ui::Em(7), 0}))
        editor.next = [this, &editor, then = end()] {
            if (Save(editor)) then();
        };
    ImGui::SameLine();
    if (ImGui::Button("Don't save", {ui::Em(7), 0})) editor.next = end();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", {ui::Em(7), 0})) end();
    ImGui::EndPopup();
}

// ---- undo

void AnimationPanel::Commit() {
    if (!std::exchange(touched_, false)) return;
    std::string text = asset_.Write();
    if (text != history_[at_]) {
        history_.resize(at_ + 1);
        history_.push_back(std::move(text));
        if (history_.size() > kMaxSteps) history_.erase(history_.begin());
        at_ = history_.size() - 1;
    }
    // (A node that is only moved does not start the figure again.)
    if (std::string plays = TextOf(asset_, false); plays != played_) {
        played_ = std::move(plays);
        preview_.Show(asset_, false);
    }
}

void AnimationPanel::GoTo(size_t step) {
    std::string error;
    if (!se::anim::GraphAsset::Read(history_[step], asset_, &error)) {
        SE_LOG_ERROR("Cannot go back to that state: {}", error);
        return;
    }
    at_ = step, touched_ = false, place_ = true;
    if (!Machine()) machine_ = 0;
    if (std::string plays = TextOf(asset_, false); plays != played_) {
        played_ = std::move(plays);
        preview_.Show(asset_, false);
    }
}

bool AnimationPanel::Shortcuts(Editor& editor) {
    if (!shown_ || !focused_) return false;
    const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    if (ImGui::GetIO().KeyCtrl) {
        const bool redo = ImGui::IsKeyPressed(ImGuiKey_Y) ||
                          (ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z));
        if (redo || ImGui::IsKeyPressed(ImGuiKey_Z)) {
            Commit();
            if (redo ? at_ + 1 < history_.size() : at_ > 0) GoTo(redo ? at_ + 1 : at_ - 1);
            return true;
        }
        if (pressed(ImGuiKey_S)) {
            Save(editor);
            return true;
        }
        if (pressed(ImGuiKey_D)) {
            Duplicate();
            return true;
        }
        return false;
    }
    if (pressed(ImGuiKey_Delete)) Delete();
    if (pressed(ImGuiKey_F)) center_ = true;
    if (pressed(ImGuiKey_Backspace)) Enter(0);
    // (The other letters choose the viewport's tools: they do nothing here.)
    return !pressed(ImGuiKey_F1);
}

// ---- the window

void AnimationPanel::Toolbar(Editor& editor) {
    if (ui::IconButton("##save", ui::Icon::Save, "Save the graph (Ctrl+S)", false, Unsaved()))
        Save(editor);
    ui::Space(0.1f);
    if (ui::IconButton("##undo", ui::Icon::Undo, "Undo (Ctrl+Z)", false, at_ > 0)) GoTo(at_ - 1);
    ui::Space(0.1f);
    if (ui::IconButton("##redo", ui::Icon::Redo, "Redo (Ctrl+Y)", false, at_ + 1 < history_.size()))
        GoTo(at_ + 1);
    ui::VerticalLine();
    Node* machine = Machine();
    if (ui::TextButton(machine ? "State###add" : "Node###add", ui::Icon::Plus)) {
        addFrom_ = 0;
        addAt_   = PlaceUnder({corner_.x + size_.x * 0.35f, corner_.y + size_.y * 0.35f});
        if (machine) {
            select_ = AddState(*machine, "", addAt_);
        } else {
            ImGui::OpenPopup("add");
        }
    }
    ui::Tip(machine ? "Or drop a clip on the states"
                    : "Or drop a clip on the graph, or let a line go over nothing");
    if (ImGui::BeginPopup("add")) {
        if (const auto kind = KindMenu(); kind != Kind::Output) select_ = Add(kind, addAt_);
        ImGui::EndPopup();
    }
    ui::VerticalLine();
    const std::string name = ToUtf8(editor.graph.stem()) + (Unsaved() ? "*" : "");
    if (machine) {
        if (ui::TextButton((name + "###graph").c_str(), ui::Icon::Back)) Enter(0);
        ui::Tip("Back to the graph (Backspace)");
        ui::Space(0.5f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(machine->name.c_str());
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name.c_str());
    }
}

void AnimationPanel::Draw(Editor& editor) {
    focused_ = false;
    if (!shown_) return;
    if (std::exchange(front_, false)) ImGui::SetNextWindowFocus();
    ImGui::SetNextWindowSize({ui::Em(72), ui::Em(42)}, ImGuiCond_FirstUseEver);
    bool open = true;
    if (ImGui::Begin(kTitle, &open)) {
        focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        Style();
        Changed(editor);
        Toolbar(editor);
        if (ImGui::BeginTable("split", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
                              ImGui::GetContentRegionAvail())) {
            ImGui::TableSetupColumn("canvas");
            ImGui::TableSetupColumn("side", ImGuiTableColumnFlags_WidthFixed, ui::Em(25));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            Canvas(editor);
            ImGui::TableNextColumn();
            if (ImGui::BeginChild("side")) Side(editor);
            ImGui::EndChild();
            ImGui::EndTable();
        }
        if (touched_ && !ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            Commit();
    }
    ImGui::End();
    if (!open) IfSaved(editor, [this, &editor] { Closed(editor); });
    Questions(editor);
}

// ---- the canvas

void AnimationPanel::Style() {
    if (!nodes_) {
        nodes_     = ImNodes::CreateContext();
        graphView_ = ImNodes::EditorContextCreate();
        stateView_ = ImNodes::EditorContextCreate();
        // For a mouse without a middle button.
        ImNodes::GetIO().EmulateThreeButtonMouse.Modifier = &ImGui::GetIO().KeyAlt;
    }
    ImNodes::SetCurrentContext(nodes_);
    ImNodesStyle& style       = ImNodes::GetStyle();
    style.GridSpacing         = 24.0f * Unit();
    style.NodeCornerRounding  = ui::Em(0.3f);
    style.NodePadding         = {ui::Em(0.6f), ui::Em(0.35f)};
    style.NodeBorderThickness = 1.0f;
    style.LinkThickness       = ui::Em(0.15f);
    style.LinkHoverDistance   = ui::Em(0.6f);
    style.PinCircleRadius     = ui::Em(0.28f);
    style.PinHoverRadius      = ui::Em(0.75f);
    style.PinOffset           = 0.0f;
    const auto set            = [&](ImNodesCol which, const ImVec4& color) {
        style.Colors[which] = Color(color);
    };
    using namespace se::theme;
    set(ImNodesCol_NodeBackground, Panel), set(ImNodesCol_NodeBackgroundHovered, Panel);
    set(ImNodesCol_NodeBackgroundSelected, Header), set(ImNodesCol_NodeOutline, BorderHigh);
    set(ImNodesCol_TitleBar, Header), set(ImNodesCol_TitleBarHovered, ControlOver);
    set(ImNodesCol_TitleBarSelected, ControlOver);
    set(ImNodesCol_Link, Fade(TextMuted, 0.8f)), set(ImNodesCol_LinkHovered, Text);
    set(ImNodesCol_LinkSelected, Accent);
    set(ImNodesCol_Pin, TextMuted), set(ImNodesCol_PinHovered, Accent);
    set(ImNodesCol_BoxSelector, Fade(Accent, 0.12f));
    set(ImNodesCol_BoxSelectorOutline, Fade(Accent, 0.6f));
    set(ImNodesCol_GridBackground, Background), set(ImNodesCol_GridLine, Fade(Border, 0.6f));
    set(ImNodesCol_GridLinePrimary, Border);
}

AnimationPanel::Node* AnimationPanel::Machine() {
    Node* node = machine_ ? asset_.Find(machine_) : nullptr;
    return node && node->kind == Kind::StateMachine ? node : nullptr;
}

bool AnimationPanel::Enter(int machine) {
    const int before = std::exchange(machine_, machine);
    if (machine != 0 && !Machine()) {
        machine_ = before;
        return false;
    }
    if (before == machine) return true;
    Select(before, 0);  // (coming back, the machine is what was being worked on)
    if (machine != 0) Select(0, 0);
    place_ = center_ = true;
    return true;
}

void AnimationPanel::Select(int node, int link) {
    node_ = node, link_ = link, select_ = node ? node : -1, sample_ = -1;
}

glm::vec2 AnimationPanel::PlaceUnder(ImVec2 screen) const {
    if (!nodes_) return {0.0f, 0.0f};
    ImNodes::EditorContextSet(machine_ ? stateView_ : graphView_);
    const ImVec2 pan = ImNodes::EditorContextGetPanning();
    return glm::round(glm::vec2(screen.x - corner_.x - pan.x, screen.y - corner_.y - pan.y) /
                      Unit());
}

void AnimationPanel::Center(Node* machine) {
    glm::vec2  low(1e9f), high(-1e9f);
    const auto add = [&](const glm::vec2& place) {
        low = glm::min(low, place), high = glm::max(high, place + glm::vec2(170, 70));
    };
    if (machine) {
        add(machine->anyPlace);
        for (const auto& s : machine->states) add(s.place);
    } else {
        for (const auto& n : asset_.nodes) add(n.place);
    }
    // In the middle; when there is no room for them all, from the left and the top.
    const glm::vec2 room = glm::vec2(size_.x, size_.y) / Unit();
    const glm::vec2 pan  = glm::max((room - (high - low)) * 0.5f, glm::vec2(24.0f)) - low;
    ImNodes::EditorContextResetPanning({std::round(pan.x * Unit()), std::round(pan.y * Unit())});
}

void AnimationPanel::Canvas(Editor& editor) {
    Node* machine = Machine();
    if (!machine) machine_ = 0;
    corner_ = ImGui::GetCursorScreenPos(), size_ = ImGui::GetContentRegionAvail();
    ImNodes::EditorContextSet(machine ? stateView_ : graphView_);
    if (std::exchange(center_, false)) Center(machine);
    if (std::exchange(place_, false)) {
        ImNodes::ClearNodeSelection(), ImNodes::ClearLinkSelection();
        if (select_ == 0) select_ = node_;
        if (machine) {
            ImNodes::SetNodeGridSpacePos(kAny, OnCanvas(machine->anyPlace));
            for (const auto& s : machine->states)
                ImNodes::SetNodeGridSpacePos(s.id, OnCanvas(s.place));
        } else {
            for (const auto& n : asset_.nodes)
                ImNodes::SetNodeGridSpacePos(n.id, OnCanvas(n.place));
        }
    }
    ImNodes::BeginNodeEditor();
    machine ? States(*machine) : Nodes();
    ImNodes::EndNodeEditor();

    if (const int wanted = std::exchange(select_, 0)) {
        ImNodes::ClearNodeSelection(), ImNodes::ClearLinkSelection();
        const bool there = machine ? std::any_of(machine->states.begin(), machine->states.end(),
                                                 [&](const State& s) { return s.id == wanted; })
                                   : asset_.Find(wanted) != nullptr;
        if (there) ImNodes::SelectNode(wanted);
    }
    Moved(machine);
    Links(machine);
    Drop(machine);
    Menus(editor, machine);

    // What the panel beside it shows.
    if (select_ != 0) return;  // (chosen just now: selected at the next frame)
    const int before = std::exchange(node_, 0);
    if (ImNodes::NumSelectedNodes() == 1) ImNodes::GetSelectedNodes(&node_);
    if (ImNodes::NumSelectedNodes() > 0) link_ = 0;
    if (node_ != before) sample_ = -1;
}

void AnimationPanel::Box(const Node& n) {
    const ImVec4 color = ColorOf(n.kind);
    ImNodes::PushColorStyle(ImNodesCol_TitleBar, Color(color));
    ImNodes::PushColorStyle(ImNodesCol_TitleBarHovered, Color(se::theme::Fade(color, 0.85f)));
    ImNodes::PushColorStyle(ImNodesCol_TitleBarSelected, Color(color));
    ImNodes::PushColorStyle(ImNodesCol_NodeOutline,
                            Color(n.id == node_ ? se::theme::Accent : se::theme::BorderHigh));
    ImNodes::BeginNode(n.id);
    ImNodes::BeginNodeTitleBar();
    ImGui::TextUnformatted(n.name.empty() ? NameOf(n.kind) : n.name.c_str());
    ImNodes::EndNodeTitleBar();
    static constexpr const char* kInputs[][2] = {{"A", "B"}, {"Base", "Over it"}};
    for (int i = 0; i < Node::InputsOf(n.kind); ++i) {
        ImNodes::PushAttributeFlag(ImNodesAttributeFlags_EnableLinkDetachWithDragClick);
        ImNodes::BeginInputAttribute(In(n.id, i), n.inputs[static_cast<size_t>(i)]
                                                      ? ImNodesPinShape_CircleFilled
                                                      : ImNodesPinShape_Circle);
        ImGui::TextUnformatted(n.kind == Kind::Output ? "Pose of the figure"
                                                      : kInputs[n.kind == Kind::Layer][i]);
        ImNodes::EndInputAttribute();
        ImNodes::PopAttributeFlag();
    }
    if (n.kind != Kind::Output) {
        ImNodes::BeginOutputAttribute(Out(n.id));
        const auto [text, wrong] = SummaryOf(n);
        ImGui::PushStyleColor(ImGuiCol_Text, wrong ? se::theme::Warning : se::theme::TextMuted);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
        if (const std::string state = preview_.StateOf(n.id); !state.empty())
            ImGui::TextColored(se::theme::Accent, "%s", state.c_str());
        ImNodes::EndOutputAttribute();
    }
    ImNodes::EndNode();
    for (int i = 0; i < 4; ++i) ImNodes::PopColorStyle();
}

void AnimationPanel::Nodes() {
    for (const auto& n : asset_.nodes) Box(n);
    for (const auto& n : asset_.nodes)
        for (int i = 0; i < Node::InputsOf(n.kind); ++i)
            if (const int from = n.inputs[static_cast<size_t>(i)])
                ImNodes::Link(In(n.id, i), Out(from), In(n.id, i));
}

// From box to box, each a little to its right: one there and one back are two lines.
void AnimationPanel::Arrows(const Node& machine) {
    ImDrawList*  list  = ImGui::GetWindowDrawList();
    const ImVec2 mouse = ImGui::GetMousePos();
    const auto   boxOf = [](int id) {
        const ImVec2 at = ImNodes::GetNodeScreenSpacePos(id), size = ImNodes::GetNodeDimensions(id);
        return ImRect(at.x, at.y, at.x + size.x, at.y + size.y);
    };
    const bool inside =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
        ImGui::IsMouseHoveringRect(corner_, {corner_.x + size_.x, corner_.y + size_.y});
    float nearest = ui::Em(0.6f);
    over_         = 0;
    for (size_t i = 0; i < machine.transitions.size(); ++i) {
        const auto&     t    = machine.transitions[i];
        const ImRect    from = boxOf(t.from == Transition::kAny ? kAny : t.from), to = boxOf(t.to);
        const ImVec2    p = from.GetCenter(), q = to.GetCenter();
        const glm::vec2 a(p.x, p.y), b(q.x, q.y);
        const float     length = glm::length(b - a);
        if (length < 1.0f) continue;
        const glm::vec2 along = (b - a) / length, side(-along.y, along.x);
        // (More than one between the same two: beside each other.)
        const auto lane = std::count_if(
            machine.transitions.begin(), machine.transitions.begin() + static_cast<ptrdiff_t>(i),
            [&](const Transition& o) { return o.from == t.from && o.to == t.to; });
        const glm::vec2 aside = side * ui::Em(0.45f + 0.9f * static_cast<float>(lane));
        // What is seen of it, between the two boxes.
        const auto edge = [&](const ImRect& box) {
            const float x =
                std::abs(along.x) > 0.001f ? box.GetWidth() * 0.5f / std::abs(along.x) : 1e9f;
            const float y =
                std::abs(along.y) > 0.001f ? box.GetHeight() * 0.5f / std::abs(along.y) : 1e9f;
            return std::min(x, y);
        };
        const glm::vec2 start = a + aside + along * std::min(edge(from), length * 0.5f);
        const glm::vec2 end   = b + aside - along * std::min(edge(to), length * 0.5f);
        const glm::vec2 m(mouse.x, mouse.y);
        const float     share = glm::clamp(
            glm::dot(m - start, end - start) / std::max(glm::dot(end - start, end - start), 1.0f),
            0.0f, 1.0f);
        const float away = glm::length(m - (start + (end - start) * share));
        if (inside && away < nearest) nearest = away, over_ = static_cast<int>(i) + 1;
        const bool  chosen = link_ == static_cast<int>(i) + 1;
        const ImU32 color  = Color(chosen                             ? se::theme::Accent
                                   : over_ == static_cast<int>(i) + 1 ? se::theme::Text
                                                                      : se::theme::TextMuted);
        const auto  point  = [](const glm::vec2& v) { return ImVec2(v.x, v.y); };
        list->AddLine(point(start), point(end), color, ui::Em(chosen ? 0.18f : 0.12f));
        const glm::vec2 middle = (start + end) * 0.5f;
        const float     head   = ui::Em(0.42f);
        list->AddTriangleFilled(point(middle + along * head),
                                point(middle - along * head + side * head),
                                point(middle - along * head - side * head), color);
    }
}

void AnimationPanel::States(Node& machine) {
    Arrows(machine);
    const std::string now = preview_.StateOf(machine.id);
    const auto        box = [&](int id, const std::string& name, const ImVec4& title, bool plays,
                         const auto& body) {
        ImNodes::PushColorStyle(ImNodesCol_TitleBar, Color(title));
        ImNodes::PushColorStyle(ImNodesCol_TitleBarHovered, Color(se::theme::Fade(title, 0.85f)));
        ImNodes::PushColorStyle(ImNodesCol_TitleBarSelected, Color(title));
        ImNodes::PushColorStyle(
            ImNodesCol_NodeOutline,
            Color(id == node_ || plays ? se::theme::Accent : se::theme::BorderHigh));
        ImNodes::BeginNode(id);
        ImNodes::BeginNodeTitleBar();
        ImGui::TextUnformatted(name.c_str());
        ImNodes::EndNodeTitleBar();
        body();
        ImNodes::EndNode();
        for (int i = 0; i < 4; ++i) ImNodes::PopColorStyle();
    };
    box(kAny, "Any state", se::theme::Hex(0x265b5a), false, [&] {
        ImNodes::BeginOutputAttribute(Out(kAny));
        ImGui::TextDisabled("From every state");
        ImNodes::EndOutputAttribute();
    });
    for (const auto& s : machine.states) {
        const bool first = s.id == machine.start, plays = s.name == now;
        box(s.id, s.name, ColorOf(first ? Kind::Output : Kind::StateMachine), plays, [&] {
            ImNodes::BeginInputAttribute(In(s.id));
            ImGui::TextDisabled("%s", first ? "First" : "In");
            ImNodes::EndInputAttribute();
            ImGui::SameLine(0, ui::Em());
            ImNodes::BeginOutputAttribute(Out(s.id));
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  s.clip.empty() ? se::theme::Warning : se::theme::TextMuted);
            ImGui::TextUnformatted(s.clip.empty() ? "No clip" : ShortClip(s.clip).c_str());
            ImGui::PopStyleColor();
            ImNodes::EndOutputAttribute();
        });
    }
}

void AnimationPanel::Moved(Node* machine) {
    const auto take = [&](int id, glm::vec2& place) {
        const ImVec2    at = ImNodes::GetNodeGridSpacePos(id);
        const glm::vec2 now(at.x / Unit(), at.y / Unit());
        if (glm::length(now - place) < 0.6f) return;
        place = glm::round(now);
        Touch();
    };
    if (machine) {
        take(kAny, machine->anyPlace);
        for (auto& s : machine->states) take(s.id, s.place);
    } else {
        for (auto& n : asset_.nodes) take(n.id, n.place);
    }
}

void AnimationPanel::Connect(int from, int to) {
    const int source = from / kPins, target = to / kPins;
    if (Node* machine = Machine()) {
        if (source == target) return;
        Transition t;
        t.from = source == kAny ? Transition::kAny : source, t.to = target;
        t.waits = t.from != Transition::kAny;  // (until it is told when: at the end of the clip)
        if (t.from == Transition::kAny) t.when = Transition::When::On;
        machine->transitions.push_back(t);
        Select(0, static_cast<int>(machine->transitions.size()));
        Touch();
        return;
    }
    if (asset_.DependsOn(source, target)) {
        SE_LOG_WARN("A node cannot take its pose from itself");
        return;
    }
    Node* node = asset_.Find(target);
    if (!node) return;
    node->inputs[static_cast<size_t>(to % kPins - 1)] = source;
    Touch();
}

void AnimationPanel::Links(Node* machine) {
    int link = 0, from = 0, to = 0;
    if (!machine && ImNodes::IsLinkDestroyed(&link)) {
        if (Node* n = asset_.Find(link / kPins))
            n->inputs[static_cast<size_t>(link % kPins - 1)] = 0, Touch();
    }
    if (ImNodes::IsLinkCreated(&from, &to)) Connect(from, to);
    if (ImNodes::IsLinkDropped(&from, false)) {
        const ImVec2 mouse = ImGui::GetMousePos();
        addFrom_ = from, addAt_ = PlaceUnder(mouse);
        if (!machine) {
            ImGui::OpenPopup("add here");
        } else if (from % kPins == 0) {
            const int state = AddState(*machine, "", addAt_);
            Connect(from, In(state));
        }
    }
    if (!machine) return;
    if (ImNodes::IsNodeHovered(&link) || ImNodes::IsPinHovered(&link)) over_ = 0;
    if (over_ != 0)
        ImGui::SetTooltip("%s",
                          Condition(machine->transitions[static_cast<size_t>(over_) - 1]).c_str());
    if (ImNodes::IsEditorHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        over_ ? Select(0, over_) : void(link_ = 0);
}

void AnimationPanel::Drop(Node* machine) {
    const ImRect room({corner_.x, corner_.y}, {corner_.x + size_.x, corner_.y + size_.y});
    if (!ImGui::BeginDragDropTargetCustom(room, ImGui::GetID("canvas drop"))) return;
    const auto* payload = ImGui::GetDragDropPayload();
    if (payload && payload->IsDataType(kDragAsset)) {
        const std::string path = static_cast<const char*>(payload->Data);
        if (HasExtension(kClipFiles, FromUtf8(path)) && ImGui::AcceptDragDropPayload(kDragAsset)) {
            const glm::vec2 place = PlaceUnder(ImGui::GetMousePos());
            if (machine) {
                select_ = AddState(*machine, path, place);
            } else {
                select_    = Add(Kind::Clip, place);
                Node& node = *asset_.Find(select_);
                node.clip = path, node.name = NameOfClip(path);
            }
        }
    }
    ImGui::EndDragDropTarget();
}

void AnimationPanel::Menus(Editor&, Node* machine) {
    int over = 0;
    if (ImNodes::IsNodeHovered(&over)) {
        const Node* n = machine ? nullptr : asset_.Find(over);
        if (n && n->kind == Kind::StateMachine &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            Enter(over);
            return;
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
            if (!ImNodes::IsNodeSelected(over))
                ImNodes::ClearNodeSelection(), ImNodes::SelectNode(over);
            ImGui::OpenPopup("node");
        }
    } else if (machine ? over_ != 0 : ImNodes::IsLinkHovered(&over)) {
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
            ImNodes::ClearNodeSelection(), ImNodes::ClearLinkSelection();
            machine ? Select(0, over_) : ImNodes::SelectLink(over);
            ImGui::OpenPopup("link");
        }
    } else if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
               ImGui::IsMouseHoveringRect(corner_, {corner_.x + size_.x, corner_.y + size_.y}) &&
               ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
        addFrom_ = 0, addAt_ = PlaceUnder(ImGui::GetMousePos());
        ImGui::OpenPopup("add here");
    }
    if (ImGui::BeginPopup("add here")) {
        if (machine) {
            if (ImGui::MenuItem("State")) select_ = AddState(*machine, "", addAt_);
        } else if (const auto kind = KindMenu(); kind != Kind::Output) {
            select_ = Add(kind, addAt_);
            // The line that was let go comes to the new node.
            if (addFrom_ && addFrom_ % kPins) Connect(Out(select_), addFrom_);
            if (addFrom_ && addFrom_ % kPins == 0 && Node::InputsOf(kind))
                Connect(addFrom_, In(select_));
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("node")) {
        int id = 0;
        if (ImNodes::NumSelectedNodes() == 1) ImNodes::GetSelectedNodes(&id);
        const Node* n = machine ? nullptr : asset_.Find(id);
        if (n && n->kind == Kind::StateMachine && ImGui::MenuItem("Edit the states")) {
            Enter(id);
        } else {
            if (machine && id && id != kAny &&
                ImGui::MenuItem("Start here", nullptr, machine->start == id))
                machine->start = id, Touch();
            if (ImGui::MenuItem("Duplicate", "Ctrl+D")) Duplicate();
            if (ImGui::MenuItem("Delete", "Del")) Delete();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("link")) {
        if (ImGui::MenuItem("Delete", "Del")) Delete();
        ImGui::EndPopup();
    }
}

// ---- changes

int AnimationPanel::Add(Kind kind, const glm::vec2& place) {
    Node n;
    for (const auto& other : asset_.nodes) n.id = std::max(n.id, other.id);
    ++n.id;
    n.kind = kind, n.name = NameOf(kind), n.place = place;
    if (kind == Kind::BlendSpace2D) n.low = {-1, -1};
    if (kind == Kind::Layer) n.weight = 1.0f;
    asset_.nodes.push_back(n);
    // The first one is most likely what the figure does.
    for (auto& output : asset_.nodes)
        if (output.kind == Kind::Output && output.inputs[0] == 0 && asset_.nodes.size() == 2)
            output.inputs[0] = n.id;
    place_ = true;
    Touch();
    return n.id;
}

int AnimationPanel::AddState(Node& machine, const std::string& clip, const glm::vec2& place) {
    State s;
    for (const auto& other : machine.states) s.id = std::max(s.id, other.id);
    ++s.id;
    s.name = FreeName(clip.empty() ? "State" : NameOfClip(clip), [&](const std::string& name) {
        return std::any_of(machine.states.begin(), machine.states.end(),
                           [&](const State& other) { return other.name == name; });
    });
    s.clip = clip, s.place = place;
    machine.states.push_back(s);
    if (machine.start == 0) machine.start = s.id;
    place_ = true;
    Touch();
    return s.id;
}

void AnimationPanel::Delete() {
    std::vector<int> nodes(static_cast<size_t>(ImNodes::NumSelectedNodes()));
    std::vector<int> links(static_cast<size_t>(ImNodes::NumSelectedLinks()));
    if (!nodes.empty()) ImNodes::GetSelectedNodes(nodes.data());
    if (!links.empty()) ImNodes::GetSelectedLinks(links.data());
    if (Machine()) links.assign(link_ ? 1 : 0, link_);
    if (nodes.empty() && links.empty()) return;
    const auto gone = [&](int id) {
        return std::find(nodes.begin(), nodes.end(), id) != nodes.end();
    };
    if (Node* machine = Machine()) {
        for (const int link : links)
            if (link >= 1 && link <= static_cast<int>(machine->transitions.size()))
                machine->transitions.erase(machine->transitions.begin() + link - 1);
        std::erase_if(machine->states, [&](const State& s) { return gone(s.id); });
        std::erase_if(machine->transitions,
                      [&](const Transition& t) { return gone(t.from) || gone(t.to); });
        if (gone(machine->start))
            machine->start = machine->states.empty() ? 0 : machine->states.front().id;
    } else {
        for (const int link : links)
            if (Node* n = asset_.Find(link / kPins))
                n->inputs[static_cast<size_t>(link % kPins - 1)] = 0;
        std::erase_if(asset_.nodes,
                      [&](const Node& n) { return n.kind != Kind::Output && gone(n.id); });
        for (auto& n : asset_.nodes)
            for (int& input : n.inputs)
                if (input && !asset_.Find(input)) input = 0;
    }
    Select(0, 0);
    place_ = true;
    Touch();
}

void AnimationPanel::Duplicate() {
    std::vector<int> ids(static_cast<size_t>(ImNodes::NumSelectedNodes()));
    if (ids.empty()) return;
    ImNodes::GetSelectedNodes(ids.data());
    const glm::vec2 aside(24, 24);
    Node*           machine = Machine();
    for (const int id : ids) {
        if (machine) {
            const auto it = std::find_if(machine->states.begin(), machine->states.end(),
                                         [id](const State& s) { return s.id == id; });
            if (it == machine->states.end()) continue;
            State copy  = *it;
            select_     = AddState(*machine, copy.clip, copy.place + aside);
            State& made = machine->states.back();
            made.speed = copy.speed, made.loop = copy.loop;
        } else if (const Node* n = asset_.Find(id); n && n->kind != Kind::Output) {
            Node copy = *n;
            copy.id = select_ = Add(copy.kind, copy.place + aside);
            copy.place += aside;
            *asset_.Find(copy.id) = std::move(copy);
        }
    }
}

}  // namespace mst
