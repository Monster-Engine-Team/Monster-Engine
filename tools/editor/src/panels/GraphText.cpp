#include "GraphText.h"

#include <imgui.h>

#include <cstdio>

#include "Platform.h"
#include "ui/Widgets.h"

namespace mst {

using se::anim::GraphNode;
using Kind = GraphNode::Kind;

const char* NameOf(Kind kind) {
    switch (kind) {
        case Kind::Output:
            return "Output";
        case Kind::Clip:
            return "Clip";
        case Kind::Blend:
            return "Blend";
        case Kind::BlendSpace1D:
            return "Blend space 1D";
        case Kind::BlendSpace2D:
            return "Blend space 2D";
        case Kind::StateMachine:
            return "State machine";
        case Kind::Layer:
            return "Layer";
    }
    return "";
}

Kind KindMenu() {
    static constexpr std::pair<Kind, const char*> kKinds[] = {
        {Kind::Clip, "Plays an animation"},
        {Kind::Blend, "Two poses, mixed by a weight"},
        {Kind::BlendSpace1D, "Clips along a line, by a number: walk to run, by speed"},
        {Kind::BlendSpace2D, "Clips on a plane, by two numbers: steps in every direction"},
        {Kind::StateMachine, "One clip at a time, and when to go to another: idle, jump, fall"},
        {Kind::Layer, "A pose over another, from a bone down: wave while walking"}};
    Kind chosen = Kind::Output;
    for (const auto& [kind, about] : kKinds) {
        if (ImGui::MenuItem(NameOf(kind))) chosen = kind;
        ui::Tip(about);
    }
    return chosen;
}

std::string ShortClip(const std::string& clip) {
    if (const size_t hash = clip.rfind('#'); hash != std::string::npos)
        return clip.substr(hash + 1);
    return ToUtf8(FromUtf8(clip).filename());
}

std::string NameOfClip(const std::string& clip) {
    if (clip.rfind('#') != std::string::npos) return ShortClip(clip);
    return ToUtf8(FromUtf8(clip).stem());
}

std::pair<std::string, bool> SummaryOf(const GraphNode& n) {
    const auto by = [&](const std::string& otherwise) {
        return n.parameter.empty() ? otherwise : "by " + n.parameter;
    };
    char percent[16];
    std::snprintf(percent, sizeof(percent), "%.0f %%", n.weight * 100.0f);
    const auto count = [](size_t many, const char* one) {
        return std::to_string(many) + " " + one + (many == 1 ? "" : "s");
    };
    switch (n.kind) {
        case Kind::Output:
            return {};
        case Kind::Clip:
            return n.clip.empty() ? std::pair{std::string("No clip"), true}
                                  : std::pair{ShortClip(n.clip), false};
        case Kind::Blend:
            return {"B " + by(percent), false};
        case Kind::Layer:
            return {(n.bone.empty() ? "All bones" : "From " + n.bone) + ", " + by(percent), false};
        case Kind::BlendSpace1D:
        case Kind::BlendSpace2D: {
            const bool both = n.kind == Kind::BlendSpace2D;
            if (n.samples.empty()) return {"No clips", true};
            if (n.parameter.empty() || (both && n.parameterY.empty()))
                return {count(n.samples.size(), "clip") + ", no parameter", true};
            return {count(n.samples.size(), "clip") + ", by " + n.parameter +
                        (both ? " and " + n.parameterY : ""),
                    false};
        }
        case Kind::StateMachine:
            return {n.states.empty() ? "No states" : count(n.states.size(), "state"),
                    n.states.empty()};
    }
    return {};
}

std::string FreeName(const std::string&                             name,
                     const std::function<bool(const std::string&)>& taken) {
    std::string free = name;
    for (int i = 2; taken(free); ++i) free = name + " " + std::to_string(i);
    return free;
}

}  // namespace mst
