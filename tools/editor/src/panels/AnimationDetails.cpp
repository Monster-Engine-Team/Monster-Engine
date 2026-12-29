#include <imnodes.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <utility>

#include "Animation.h"
#include "GraphText.h"
#include "Panels.h"
#include "Platform.h"
#include "engine/animation/AnimationClip.h"
#include "engine/ui/ImGuiTheme.h"

namespace mst {
namespace {

using se::anim::GraphParameter;
using se::anim::GraphTransition;

// A name at the left; what comes next takes the rest of the line.
void Label(const char* text) {
    const float left = ImGui::GetCursorPosX(), wide = ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(left + wide * 0.36f);
    ImGui::SetNextItemWidth(-FLT_MIN);
}

bool Section(const char* title) {
    ImGui::Spacing();
    return ImGui::CollapsingHeader(title, ImGuiTreeNodeFlags_DefaultOpen);
}

bool Number(const char* label, float& value, float step, float low, float high,
            const char* format = "%.2f") {
    ImGui::PushID(label);
    Label(label);
    const bool changed =
        ImGui::DragFloat("##value", &value, step, low, high, format, ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    return changed;
}

bool Share(const char* label, float& value) {
    float percent = value * 100.0f;
    ImGui::PushID(label);
    Label(label);
    const bool changed = ImGui::SliderFloat("##value", &percent, 0.0f, 100.0f, "%.0f %%",
                                            ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    if (changed) value = percent / 100.0f;
    return changed;
}

bool Switch(const char* label, bool& value) {
    ImGui::PushID(label);
    Label(label);
    const bool changed = ImGui::Checkbox("##value", &value);
    ImGui::PopID();
    return changed;
}

const char* NameOf(GraphParameter::Type type) {
    static constexpr const char* kNames[] = {"Number", "Switch", "Trigger"};
    return kNames[static_cast<int>(type)];
}

}  // namespace

void AnimationPanel::Side(Editor& editor) {
    const ImVec2 room = ImGui::GetContentRegionAvail();
    preview_.Draw(std::max(std::min({room.x * 0.75f, room.y * 0.4f, ui::Em(20)}), ui::Em(8)));
    ImGui::BeginChild("rest");  // (the figure stays in view)
    Label("Shown on");
    ImGui::PushID("model");
    if (FileField(editor, kClipFiles, asset_.model)) Touch();
    ImGui::PopID();
    Parameters();
    Details(editor);
    ImGui::EndChild();
}

// ---- parameters

std::string AnimationPanel::NewParameter(Parameter::Type type) {
    Parameter p;
    p.type = type;
    p.name = FreeName(NameOf(type), [&](const std::string& name) {
        return std::any_of(asset_.parameters.begin(), asset_.parameters.end(),
                           [&](const Parameter& other) { return other.name == name; });
    });
    asset_.parameters.push_back(p);
    Touch();
    return p.name;
}

// `to` empty: the parameter is gone, and what it decided does not happen.
void AnimationPanel::Renamed(const std::string& from, const std::string& to) {
    for (auto& n : asset_.nodes) {
        if (n.parameter == from) n.parameter = to;
        if (n.parameterY == from) n.parameterY = to;
        for (auto& t : n.transitions) {
            if (t.parameter != from || t.when == Transition::When::Always) continue;
            t.parameter = to;
            if (to.empty()) t.when = Transition::When::On;
        }
    }
    if (!to.empty()) preview_.Rename(from, to);
    Touch();
}

void AnimationPanel::Parameters() {
    const float left = ImGui::GetCursorPosX(), wide = ImGui::GetContentRegionAvail().x;
    const float side = ImGui::GetFrameHeight() * 1.15f;
    ImGui::Spacing();
    ImGui::SetNextItemAllowOverlap();
    const bool open = ImGui::CollapsingHeader("Parameters", ImGuiTreeNodeFlags_DefaultOpen);
    ImGui::SameLine(left + wide - side);
    if (ui::IconButton("##new", ui::Icon::Plus, "A value that the game sets"))
        ImGui::OpenPopup("new parameter");
    if (ImGui::BeginPopup("new parameter")) {
        using Type = Parameter::Type;
        for (const auto& [type, about] :
             {std::pair{Type::Number, "SetFloat: a speed, an angle"},
              std::pair{Type::Switch, "SetBool: on the ground or not"},
              std::pair{Type::Trigger,
                        "SetTrigger: jump, attack. Off again once it was followed"}}) {
            if (ImGui::MenuItem(NameOf(type))) NewParameter(type);
            ui::Tip(about);
        }
        ImGui::EndPopup();
    }
    if (!open) return;
    if (asset_.parameters.empty()) ImGui::TextDisabled("What the game sets: a speed, a jump.");

    int gone = -1;
    for (size_t i = 0; i < asset_.parameters.size(); ++i) {
        Parameter& p = asset_.parameters[i];
        ImGui::PushID(static_cast<int>(i));
        Label(p.name.c_str());
        ui::Tip((std::string(NameOf(p.type)) + ": " + p.name).c_str());
        const float room  = ImGui::GetContentRegionAvail().x - side - ui::Em(0.3f);
        float       value = preview_.Value(p.name);
        ImGui::SetNextItemWidth(room);
        const float start = ImGui::GetCursorPosX();
        if (p.type == Parameter::Type::Number) {
            const glm::vec2 ends = Range(p.name);
            if (ImGui::SliderFloat("##live", &value, ends.x, ends.y, "%.2f"))
                preview_.Set(p.name, value);
        } else if (p.type == Parameter::Type::Switch) {
            bool on = value != 0.0f;
            if (ImGui::Checkbox("##live", &on)) preview_.Set(p.name, on ? 1.0f : 0.0f);
        } else if (ImGui::Button("Set", {room, 0})) {
            preview_.Set(p.name, 1.0f);
        }
        ImGui::SameLine(start + room + ui::Em(0.3f));
        if (ui::IconButton("##more", ui::Icon::More, "Name, first value, delete"))
            ImGui::OpenPopup("parameter");
        if (ImGui::BeginPopup("parameter")) {
            ImGui::Dummy({ui::Em(18), 0});
            std::string name = p.name;
            Label("Name");
            if (ui::TextField("##name", name) && !name.empty() &&
                std::none_of(asset_.parameters.begin(), asset_.parameters.end(),
                             [&](const Parameter& other) { return other.name == name; })) {
                const std::string from = std::exchange(p.name, name);
                Renamed(from, name);
            }
            if (p.type == Parameter::Type::Number && Number("At start", p.value, 0.01f, 0, 0))
                Touch();
            if (bool on = p.value != 0.0f;
                p.type == Parameter::Type::Switch && Switch("At start", on))
                p.value = on ? 1.0f : 0.0f, Touch();
            ImGui::Separator();
            if (ImGui::MenuItem("Delete")) gone = static_cast<int>(i);
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (gone >= 0) {
        const std::string name = asset_.parameters[static_cast<size_t>(gone)].name;
        asset_.parameters.erase(asset_.parameters.begin() + gone);
        Renamed(name, {});
    }
}

// The ends of what the graph tells apart by it.
glm::vec2 AnimationPanel::Range(const std::string& parameter) const {
    glm::vec2  ends(0.0f, 1.0f);
    const auto take = [&](float value) {
        ends = {std::min(ends.x, value), std::max(ends.y, value)};
    };
    for (const auto& p : asset_.parameters)
        if (p.name == parameter) take(p.value);
    for (const auto& n : asset_.nodes) {
        const bool space = n.kind == Kind::BlendSpace1D || n.kind == Kind::BlendSpace2D;
        if (space && n.parameter == parameter) take(n.low.x), take(n.high.x);
        if (space && n.parameterY == parameter) take(n.low.y), take(n.high.y);
        for (const auto& t : n.transitions)
            if (t.parameter == parameter) take(t.value * 2.0f);
    }
    return ends;
}

bool AnimationPanel::ParameterField(const char* label, std::string& name, bool numbers,
                                    const char* none) {
    bool changed = false;
    ImGui::PushID(label);
    Label(label);
    if (ImGui::BeginCombo("##parameter", name.empty() ? none : name.c_str())) {
        if (ImGui::Selectable(none, name.empty())) name.clear(), changed = true;
        for (const auto& p : asset_.parameters) {
            if (numbers && p.type != Parameter::Type::Number) continue;
            if (ImGui::Selectable(p.name.c_str(), p.name == name)) name = p.name, changed = true;
        }
        ImGui::Separator();
        if (ImGui::Selectable("New number")) {
            name = NewParameter(Parameter::Type::Number), changed = true;
        }
        if (!numbers && ImGui::Selectable("New switch"))
            name = NewParameter(Parameter::Type::Switch), changed = true;
        if (!numbers && ImGui::Selectable("New trigger"))
            name = NewParameter(Parameter::Type::Trigger), changed = true;
        ImGui::EndCombo();
    }
    ImGui::PopID();
    if (changed) Touch();
    return changed;
}

// ---- what is selected

void AnimationPanel::Clip(Editor& editor, std::string& clip) {
    const size_t hash = clip.rfind('#');
    std::string  file = clip.substr(0, hash);
    ImGui::PushID("clip");
    Label("Clip");
    if (FileField(editor, kClipFiles, file)) {
        clip = file;
        // (Of several, each has to be named.)
        if (const auto& clips = se::anim::ClipsIn(file); clips.size() > 1)
            clip += "#" + clips.front()->GetName();
        Touch();
    }
    if (!file.empty()) {
        const auto& clips = se::anim::ClipsIn(file);
        if (clips.empty()) {
            ImGui::TextColored(se::theme::Warning, "The file has no animation.");
        } else if (clips.size() > 1) {
            const std::string name =
                hash == std::string::npos ? clips.front()->GetName() : clip.substr(hash + 1);
            Label("Which");
            if (ImGui::BeginCombo("##which", name.c_str(), ImGuiComboFlags_HeightLarge)) {
                for (const auto& one : clips) {
                    const bool on = one->GetName() == name;
                    if (ImGui::Selectable(one->GetName().c_str(), on))
                        clip = file + "#" + one->GetName(), Touch();
                    if (on) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }
    }
    ImGui::PopID();
}

void AnimationPanel::Details(Editor& editor) {
    Node* machine = Machine();
    if (machine) {
        const auto state = std::find_if(machine->states.begin(), machine->states.end(),
                                        [this](const State& s) { return s.id == node_; });
        if (state != machine->states.end()) {
            Details(editor, *machine, *state);
        } else if (link_ >= 1 && link_ <= static_cast<int>(machine->transitions.size())) {
            Details(*machine, machine->transitions[static_cast<size_t>(link_) - 1]);
        } else if (Section("States")) {
            ImGui::TextWrapped(
                "Drag from the right side of a state to another to say when it goes there. "
                "Select the line to choose the condition.");
        }
        return;
    }
    if (Node* node = node_ ? asset_.Find(node_) : nullptr; node && node->kind != Kind::Output) {
        Details(editor, *node);
        return;
    }
    if (Section("Graph"))
        ImGui::TextWrapped(
            "What reaches the Output is what the figure does. Add a node with the right button, "
            "or drop a clip here, and drag from its right side to where its pose goes.");
}

void AnimationPanel::Details(Editor& editor, Node& node) {
    if (!Section(mst::NameOf(node.kind))) return;
    ImGui::PushID(node.id);
    Label("Name");
    if (ui::TextField("##name", node.name, mst::NameOf(node.kind))) Touch();
    switch (node.kind) {
        case Kind::Output:
            break;
        case Kind::Clip:
            Clip(editor, node.clip);
            if (Number("Speed", node.speed, 0.01f, 0.0f, 10.0f)) Touch();
            if (Switch("Repeats", node.loop)) Touch();
            break;
        case Kind::Blend:
        case Kind::Layer:
            ParameterField("Weight by", node.parameter, true, "A fixed weight");
            if (node.parameter.empty() && Share("Weight", node.weight)) Touch();
            if (node.kind == Kind::Layer) {
                Label("From the bone");
                if (ImGui::BeginCombo("##bone", node.bone.empty() ? "All bones" : node.bone.c_str(),
                                      ImGuiComboFlags_HeightLarge)) {
                    if (ImGui::Selectable("All bones", node.bone.empty()))
                        node.bone.clear(), Touch();
                    for (const auto& bone : preview_.Bones()) {
                        const bool on = bone == node.bone;
                        if (ImGui::Selectable(bone.c_str(), on)) node.bone = bone, Touch();
                        if (on) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ui::Tip("The second pose moves this bone and the ones after it");
            }
            break;
        case Kind::BlendSpace1D:
        case Kind::BlendSpace2D:
            Space(editor, node);
            break;
        case Kind::StateMachine:
            if (ImGui::Button("Edit the states", {-FLT_MIN, 0}))
                editor.next = [this, id = node.id] { Enter(id); };
            ui::Tip("Or double-click the node");
            break;
    }
    ImGui::PopID();
}

void AnimationPanel::Details(Editor& editor, Node& machine, State& state) {
    if (!Section("State")) return;
    ImGui::PushID(state.id);
    Label("Name");
    std::string name = state.name;
    if (ui::TextField("##name", name) && !name.empty()) {
        state.name.clear();
        state.name = FreeName(name, [&](const std::string& other) {
            return std::any_of(machine.states.begin(), machine.states.end(),
                               [&](const State& s) { return s.name == other; });
        });
        Touch();
    }
    Clip(editor, state.clip);
    if (Number("Speed", state.speed, 0.01f, 0.0f, 10.0f)) Touch();
    if (Switch("Repeats", state.loop)) Touch();
    bool first = machine.start == state.id;
    if (Switch("First", first) && first) machine.start = state.id, Touch();
    ui::Tip("The one the machine starts in");
    if (Section("Goes to")) {
        bool any = false;
        for (size_t i = 0; i < machine.transitions.size(); ++i) {
            const auto& t = machine.transitions[i];
            if (t.from != state.id) continue;
            any = true;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(Condition(t).c_str())) Select(0, static_cast<int>(i) + 1);
            ImGui::PopID();
        }
        if (!any) ImGui::TextDisabled("Nowhere: drag from its right side.");
    }
    ImGui::PopID();
}

std::string AnimationPanel::Condition(const Transition& t) const {
    using When = Transition::When;
    std::string to;
    for (const auto& n : asset_.nodes)
        if (n.id == machine_)
            for (const auto& s : n.states)
                if (s.id == t.to) to = s.name;
    char value[32];
    std::snprintf(value, sizeof(value), "%g", t.value);
    std::string when;
    if (t.when != When::Always && t.parameter.empty()) {
        when = "never: no parameter";
    } else {
        switch (t.when) {
            case When::Always:
                when = t.waits ? "" : "at once";
                break;
            case When::On:
                when = "when " + t.parameter;
                break;
            case When::Off:
                when = "when not " + t.parameter;
                break;
            case When::Above:
                when = "when " + t.parameter + " > " + value;
                break;
            case When::Below:
                when = "when " + t.parameter + " < " + value;
                break;
        }
        if (t.waits) when += when.empty() ? "after the clip" : ", after the clip";
    }
    return to + ": " + when;
}

void AnimationPanel::Details(Node& machine, Transition& t) {
    using When = Transition::When;
    if (!Section("Transition")) return;
    const auto nameOf = [&](int id) -> std::string {
        for (const auto& s : machine.states)
            if (s.id == id) return s.name;
        return "Any state";
    };
    ImGui::PushID(link_);
    ImGui::TextUnformatted((nameOf(t.from) + " to " + nameOf(t.to)).c_str());
    std::string parameter = t.when == When::Always ? "" : t.parameter;
    const bool  missing   = t.when != When::Always && t.parameter.empty();
    if (ParameterField("When", parameter, false, missing ? "Choose a parameter" : "Always")) {
        if (t.when == When::Always) t.waits = false;  // (no longer the only thing it waits for)
        t.parameter = parameter, t.when = When::Always;
        if (parameter.empty()) t.waits = true;
        for (const auto& p : asset_.parameters)
            if (p.name == parameter)
                t.when = p.type == Parameter::Type::Number ? When::Above : When::On;
    }
    const auto type = std::find_if(asset_.parameters.begin(), asset_.parameters.end(),
                                   [&](const Parameter& p) { return p.name == t.parameter; });
    if (t.when != When::Always && type != asset_.parameters.end()) {
        const auto choose = [&](const char* a, When whenA, const char* b, When whenB) {
            Label("Is");
            if (ImGui::BeginCombo("##is", t.when == whenA ? a : b)) {
                if (ImGui::Selectable(a, t.when == whenA)) t.when = whenA, Touch();
                if (ImGui::Selectable(b, t.when == whenB)) t.when = whenB, Touch();
                ImGui::EndCombo();
            }
        };
        if (type->type == Parameter::Type::Number) {
            choose("Above", When::Above, "Below", When::Below);
            if (Number("Value", t.value, 0.01f, 0, 0, "%.3g")) Touch();
        } else if (type->type == Parameter::Type::Switch) {
            choose("On", When::On, "Off", When::Off);
        }
    }
    if (Number("Blend time", t.duration, 0.01f, 0.0f, 10.0f, "%.2f s")) Touch();
    if (Switch("After the clip", t.waits)) Touch();
    ui::Tip("Only once this much of the clip has played");
    if (t.waits && Share("Played", t.exitTime)) Touch();
    if (ImGui::Button("Delete", {-FLT_MIN, 0})) Delete();
    ImGui::PopID();
}

// ---- blend spaces

void AnimationPanel::Space(Editor& editor, Node& node) {
    const bool both = node.kind == Kind::BlendSpace2D;
    ParameterField(both ? "Across by" : "By", node.parameter, true, "Choose a number");
    if (both) ParameterField("Up by", node.parameterY, true, "Choose a number");
    const auto ends = [&](const char* label, float& low, float& high) {
        ImGui::PushID(label);
        Label(label);
        float value[2] = {low, high};
        if (ImGui::DragFloat2("##ends", value, 0.01f, 0, 0, "%.2f"))
            low = value[0], high = std::max(value[1], value[0] + 0.01f), Touch();
        ImGui::PopID();
    };
    ends(both ? "Across, ends" : "Ends", node.low.x, node.high.x);
    if (both) ends("Up, ends", node.low.y, node.high.y);
    if (Number("Speed", node.speed, 0.01f, 0.0f, 10.0f)) Touch();
    ImGui::Spacing();
    Plot(node);
    if (ImGui::Button("Add a clip", {-FLT_MIN, 0})) {
        node.samples.push_back({"", (node.low + node.high) * 0.5f});
        if (!both) node.samples.back().at.y = 0.0f;
        sample_ = static_cast<int>(node.samples.size()) - 1;
        Touch();
    }
    if (sample_ < 0 || sample_ >= static_cast<int>(node.samples.size())) return;
    auto& sample = node.samples[static_cast<size_t>(sample_)];
    ImGui::PushID(sample_);
    ImGui::SeparatorText("Clip of the space");
    Clip(editor, sample.clip);
    if (Number(both ? "Across" : "At", sample.at.x, 0.01f, node.low.x, node.high.x)) Touch();
    if (both && Number("Up", sample.at.y, 0.01f, node.low.y, node.high.y)) Touch();
    if (ImGui::Button("Take it out", {-FLT_MIN, 0})) {
        node.samples.erase(node.samples.begin() + sample_);
        sample_ = -1;
        Touch();
    }
    ImGui::PopID();
}

// The clips where they are, and the values that play: a click in it sets them.
void AnimationPanel::Plot(Node& node) {
    using namespace se::theme;
    const bool      both = node.kind == Kind::BlendSpace2D;
    const float     wide = ImGui::GetContentRegionAvail().x, pad = ui::Em(0.9f);
    const float     high  = both ? std::min(wide, ui::Em(16)) : ui::Em(4.2f);
    const ImVec2    low   = ImGui::GetCursorScreenPos(), end{low.x + wide, low.y + high};
    const glm::vec2 span  = glm::max(node.high - node.low, glm::vec2(0.0001f));
    const auto      place = [&](const glm::vec2& at) {
        const glm::vec2 share = glm::clamp((at - node.low) / span, 0.0f, 1.0f);
        return ImVec2(low.x + pad + share.x * (wide - pad * 2),
                      both ? end.y - pad - share.y * (high - pad * 2) : low.y + high * 0.4f);
    };
    const auto value = [&](const ImVec2& at) {
        glm::vec2 share((at.x - low.x - pad) / std::max(wide - pad * 2, 1.0f),
                        (end.y - pad - at.y) / std::max(high - pad * 2, 1.0f));
        share = glm::clamp(share, 0.0f, 1.0f);
        if (!both) return glm::vec2(node.low.x + share.x * span.x, 0.0f);
        return node.low + share * span;
    };
    const auto color = [](const ImVec4& c) { return ImGui::GetColorU32(c); };

    ImGui::InvisibleButton("##plot", {std::max(wide, 1.0f), high});
    const ImVec2 mouse  = ImGui::GetMousePos();
    const float  radius = ui::Em(0.42f);
    int          over   = -1;
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        for (size_t i = 0; i < node.samples.size(); ++i) {
            const ImVec2 at = place(node.samples[i].at);
            const float  x = at.x - mouse.x, y = at.y - mouse.y;
            if (x * x + y * y < radius * radius * 3.0f) over = static_cast<int>(i);
        }
    if (ImGui::IsItemActivated()) {
        dragging_ = over >= 0;
        if (dragging_) sample_ = over;
    }
    if (ImGui::IsItemActive()) {
        const glm::vec2 now = value(mouse);
        if (!dragging_) {
            if (!node.parameter.empty()) preview_.Set(node.parameter, now.x);
            if (both && !node.parameterY.empty()) preview_.Set(node.parameterY, now.y);
        } else if (ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
                   sample_ < static_cast<int>(node.samples.size())) {
            node.samples[static_cast<size_t>(sample_)].at = now;
            Touch();
        }
    }
    if (ImGui::BeginDragDropTarget()) {
        const auto* payload = ImGui::GetDragDropPayload();
        if (payload && payload->IsDataType(kDragAsset)) {
            const std::string path = static_cast<const char*>(payload->Data);
            if (HasExtension(kClipFiles, FromUtf8(path)) &&
                ImGui::AcceptDragDropPayload(kDragAsset)) {
                node.samples.push_back({path, value(mouse)});
                sample_ = static_cast<int>(node.samples.size()) - 1;
                Touch();
            }
        }
        ImGui::EndDragDropTarget();
    }

    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(low, end, color(Background), ui::Em(0.3f));
    list->PushClipRect(low, end, true);
    for (int i = 0; i <= 4; ++i) {
        const float x = low.x + pad + (wide - pad * 2) * static_cast<float>(i) / 4.0f;
        const float y = low.y + pad + (high - pad * 2) * static_cast<float>(i) / 4.0f;
        list->AddLine({x, low.y}, {x, end.y}, color(Border));
        if (both) list->AddLine({low.x, y}, {end.x, y}, color(Border));
    }
    if (!node.parameter.empty()) {
        const ImVec2 at =
            place({preview_.Value(node.parameter),
                   both && !node.parameterY.empty() ? preview_.Value(node.parameterY) : 0.0f});
        list->AddLine({at.x, low.y}, {at.x, end.y}, color(Fade(Accent, 0.7f)));
        if (both) list->AddLine({low.x, at.y}, {end.x, at.y}, color(Fade(Accent, 0.7f)));
    }
    for (size_t i = 0; i < node.samples.size(); ++i) {
        const auto&  s  = node.samples[i];
        const ImVec2 at = place(s.at);
        const bool   on = static_cast<int>(i) == sample_;
        list->AddCircleFilled(at, radius,
                              color(on                            ? Accent
                                    : s.clip.empty()              ? Warning
                                    : over == static_cast<int>(i) ? Text
                                                                  : TextMuted));
        const std::string name = s.clip.empty() ? "No clip" : NameOfClip(s.clip);
        const float       half = ImGui::CalcTextSize(name.c_str()).x * 0.5f;
        const float       x =
            std::clamp(at.x - half, low.x + 2.0f, std::max(low.x + 2.0f, end.x - half * 2 - 2.0f));
        list->AddText({x, at.y + radius}, color(on ? Text : TextMuted), name.c_str());
    }
    list->PopClipRect();
}

}  // namespace mst
