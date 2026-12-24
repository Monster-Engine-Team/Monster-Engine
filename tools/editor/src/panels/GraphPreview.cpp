#include "GraphPreview.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <gtc/matrix_transform.hpp>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

#include "../assets/AssetFile.h"
#include "../assets/AssetPreviews.h"
#include "Platform.h"
#include "engine/animation/graph/StateMachineNode.h"
#include "engine/resources/ModelData.h"
#include "engine/ui/ImGuiTheme.h"

namespace fs = std::filesystem;

namespace mst {
namespace {

using se::anim::GraphAsset;
using se::anim::GraphParameter;

// The model of the graph; without one, the skeleton of the first clip there is.
std::string FileOf(const GraphAsset& asset) {
    if (!asset.model.empty()) return asset.model;
    const auto file = [](const std::string& clip) { return clip.substr(0, clip.rfind('#')); };
    for (const auto& n : asset.nodes) {
        if (!n.clip.empty()) return file(n.clip);
        for (const auto& s : n.states)
            if (!s.clip.empty()) return file(s.clip);
        for (const auto& s : n.samples)
            if (!s.clip.empty()) return file(s.clip);
    }
    return {};
}

}  // namespace

struct GraphPreview::State {
    // ---- the panel's
    GraphAsset                                           asset;
    std::string                                          file;
    std::shared_ptr<const Shape>                         shape;  // null while it is read
    bool                                                 read = false;
    std::unique_ptr<se::SkinnedModelData>                skeleton;  // (the graph refers to it)
    std::vector<std::string>                             bones;
    std::unique_ptr<se::anim::AnimationGraph>            graph;
    std::unordered_map<int, se::anim::StateMachineNode*> machines;
    std::unordered_map<std::string, float>               values;
    bool                                                 playing = true;
    ShapeView                                            view;
    uint32_t                                             texture = 0;
    int                                                  width = 0, height = 0;

    // ---- the thread's: it reads the file, and draws the last pose it was given
    struct Wanted {
        int       opened = 0, pose = 0;  // other numbers for another file, another pose
        fs::path  path;
        ShapeView view;
        int       width = 0, height = 0;
    };
    std::mutex                   lock;
    std::condition_variable      wake;
    Wanted                       wanted;
    std::shared_ptr<const Shape> ready;
    int                          readyOf = 0;  // the `opened` that `ready` and `drawn` are of
    Pixels                       drawn;
    bool                         stop = false;
    std::thread                  worker;

    void Work() {
        Wanted                       now;
        std::shared_ptr<const Shape> model;
        Framing                      framing;
        glm::vec3                    middle{0.0f};
        bool                         framed = false;
        std::unique_lock             guard(lock);
        for (;;) {
            wake.wait(guard, [&] {
                return stop || now.opened != wanted.opened || now.pose != wanted.pose;
            });
            if (stop) return;
            const bool other = now.opened != wanted.opened;
            now              = wanted;
            guard.unlock();
            if (other) {
                framed = false;
                model  = now.path.empty() ? nullptr : ReadAsset(now.path, 64).shape;
                guard.lock();
                ready = model, readyOf = now.opened, drawn = {};
                guard.unlock();
            }
            Pixels pixels;
            if (model && now.view.pose && now.view.pose->size() == model->bones.size() &&
                now.width > 0 && now.height > 0) {
                if (!std::exchange(framed, true))
                    framing = FrameOf(*model, now.view), middle = MiddleOf(*model, now.view);
                // The camera goes along with a figure that walks away.
                Framing here = framing;
                here.center += (MiddleOf(*model, now.view) - middle) * glm::vec3(1, 0, 1);
                pixels = DrawShape(*model, here, now.view, now.width, now.height, false);
            }
            guard.lock();
            if (pixels && now.opened == wanted.opened) drawn = std::move(pixels);
        }
    }
};

GraphPreview::GraphPreview() : state_(std::make_unique<State>()) {}

GraphPreview::~GraphPreview() {
    Close();
    {
        std::lock_guard guard(state_->lock);
        state_->stop = true;
    }
    state_->wake.notify_all();
    if (state_->worker.joinable()) state_->worker.join();
}

void GraphPreview::Close() {
    State& s = *state_;
    if (s.texture) glDeleteTextures(1, &s.texture);
    s.texture = 0, s.width = s.height = 0;
    s.graph.reset(), s.machines.clear(), s.skeleton.reset(), s.shape.reset();
    s.bones.clear(), s.values.clear(), s.file.clear(), s.asset = {}, s.read = false;
    std::lock_guard guard(s.lock);
    s.wanted = {.opened = s.wanted.opened + 1, .pose = s.wanted.pose};
    s.ready.reset(), s.drawn = {};
    s.wake.notify_one();
}

void GraphPreview::Show(const GraphAsset& asset, bool fresh) {
    State& s = *state_;
    if (!s.worker.joinable()) s.worker = std::thread([state = &s] { state->Work(); });
    s.asset = asset;
    if (fresh) s.values.clear(), s.playing = true, s.view = {};
    for (const auto& p : asset.parameters)
        s.values.try_emplace(p.name, p.type == GraphParameter::Type::Trigger ? 0.0f : p.value);
    const std::string file = FileOf(asset);
    if (file != s.file || fresh) {
        s.file = file, s.read = false;
        s.graph.reset(), s.machines.clear(), s.skeleton.reset(), s.shape.reset(), s.bones.clear();
        s.width = 0;  // (the picture is of another model)
        std::lock_guard guard(s.lock);
        ++s.wanted.opened;
        s.wanted.path = FromUtf8(file), s.wanted.view.pose.reset();
        s.wake.notify_one();
        return;
    }
    Build();
}

void GraphPreview::Build() {
    State& s = *state_;
    s.machines.clear();
    if (!s.skeleton) return;
    s.graph = se::anim::BuildGraph(s.asset, s.skeleton.get(), &s.machines);
    for (const auto& p : s.asset.parameters)
        if (p.type != GraphParameter::Type::Trigger) Set(p.name, s.values[p.name]);
}

float GraphPreview::Value(const std::string& parameter) const {
    const auto it = state_->values.find(parameter);
    return it == state_->values.end() ? 0.0f : it->second;
}

void GraphPreview::Set(const std::string& parameter, float value) {
    State& s = *state_;
    for (const auto& p : s.asset.parameters) {
        if (p.name != parameter) continue;
        if (p.type == GraphParameter::Type::Trigger) {
            if (s.graph) s.graph->SetTrigger(parameter);
            return;
        }
        if (!s.graph) break;
        if (p.type == GraphParameter::Type::Number) {
            s.graph->SetFloat(parameter, value);
        } else {
            s.graph->SetBool(parameter, value != 0.0f);
        }
    }
    s.values[parameter] = value;
}

void GraphPreview::Rename(const std::string& from, const std::string& to) {
    if (auto value = state_->values.extract(from)) {
        value.key() = to;
        state_->values.insert(std::move(value));
    }
}

std::string GraphPreview::StateOf(int machine) const {
    const auto it = state_->machines.find(machine);
    return it == state_->machines.end() ? std::string() : it->second->GetCurrentState();
}

const std::vector<std::string>& GraphPreview::Bones() const {
    return state_->bones;
}

void GraphPreview::Step() {
    State& s = *state_;
    if (!s.read) {
        {
            std::lock_guard guard(s.lock);
            if (s.readyOf != s.wanted.opened) return;
            s.shape = s.ready;
        }
        s.read = true;
        if (s.shape && !s.shape->bones.empty()) {
            s.skeleton                         = std::make_unique<se::SkinnedModelData>();
            s.skeleton->Bones                  = s.shape->bones;
            s.skeleton->GlobalInverseTransform = s.shape->rootInverse;
            for (const auto& bone : s.skeleton->Bones) {
                const int index = static_cast<int>(s.bones.size());
                s.skeleton->BoneNameToIndex.try_emplace(bone.Name, index);
                s.bones.push_back(bone.Name);
            }
            Build();
        }
    }
    if (!s.graph) return;
    se::anim::Pose pose(s.skeleton.get());
    s.graph->Update(s.playing ? std::min(ImGui::GetIO().DeltaTime, 0.1f) : 0.0f);
    s.graph->Evaluate(pose);
    auto locals = std::make_shared<std::vector<glm::mat4>>();
    locals->reserve(pose.GetBoneCount());
    for (const auto& t : pose.GetTransforms())
        locals->push_back(glm::translate(glm::mat4(1.0f), t.position) * glm::mat4_cast(t.rotation) *
                          glm::scale(glm::mat4(1.0f), t.scale));
    if (!s.view.pose || *s.view.pose != *locals) s.view.pose = std::move(locals);
}

void GraphPreview::Draw(float height) {
    State& s = *state_;
    Step();
    const float  width = ImGui::GetContentRegionAvail().x;
    const ImVec2 low   = ImGui::GetCursorScreenPos(), high{low.x + width, low.y + height};
    ImDrawList*  list  = ImGui::GetWindowDrawList();
    ImGui::SetNextItemAllowOverlap();  // (by the buttons in its corner)
    ImGui::InvisibleButton("##preview", {std::max(width, 1.0f), height});
    const bool     over = ImGui::IsItemHovered();
    const ImGuiIO& io   = ImGui::GetIO();
    if (ImGui::IsItemActive()) {
        s.view.yaw   = std::fmod(s.view.yaw - io.MouseDelta.x * 0.5f, 360.0f);
        s.view.pitch = std::clamp(s.view.pitch + io.MouseDelta.y * 0.5f, -89.0f, 89.0f);
    }
    if (over) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        s.view.zoom = std::clamp(s.view.zoom * std::pow(1.15f, io.MouseWheel), 0.5f, 12.0f);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            s.view.yaw = ShapeView{}.yaw, s.view.pitch = ShapeView{}.pitch, s.view.zoom = 1.0f;
    }
    list->AddRectFilled(low, high, ImGui::GetColorU32(se::theme::Background), ui::Em(0.3f));

    Pixels drawn;
    {
        std::lock_guard guard(s.lock);
        if (s.graph) {
            const float scale = std::min(1.0f, 480.0f / std::max({width, height, 1.0f}));
            const int   w = static_cast<int>(width * scale), h = static_cast<int>(height * scale);
            auto&       now = s.wanted;
            if (now.view.pose != s.view.pose || now.view.yaw != s.view.yaw ||
                now.view.pitch != s.view.pitch || now.view.zoom != s.view.zoom || now.width != w ||
                now.height != h)
                now.view = s.view, now.width = w, now.height = h, ++now.pose;
        }
        if (s.readyOf == s.wanted.opened) drawn = std::exchange(s.drawn, {});
    }
    s.wake.notify_one();
    if (drawn)
        s.width = drawn.width, s.height = drawn.height, s.texture = ToTexture(s.texture, drawn);
    const char* why = s.file.empty() ? "Choose a model, or put a clip in the graph"
                      : !s.read      ? "Loading..."
                      : !s.shape     ? "The model cannot be read"
                      : !s.skeleton  ? "The model has no bones"
                                     : nullptr;
    if (why) {
        const ImVec2 size = ImGui::CalcTextSize(why, nullptr, false, width * 0.9f);
        list->AddText(nullptr, 0.0f,
                      {low.x + (width - size.x) * 0.5f, low.y + (height - size.y) * 0.5f},
                      ImGui::GetColorU32(ImGuiCol_TextDisabled), why, nullptr, width * 0.9f);
    } else if (s.texture && s.width > 0) {
        DrawFitted(list, s.texture, s.width, s.height, low, high);
    }

    // Over the picture, in its corner.
    const ImVec2 after = ImGui::GetCursorScreenPos();
    const float  pad = ui::Em(0.35f), side = ImGui::GetFrameHeight() * 1.15f;
    ImGui::SetCursorScreenPos({low.x + pad, high.y - ImGui::GetFrameHeight() - pad});
    if (ui::IconButton("##play", s.playing ? ui::Icon::Pause : ui::Icon::Play,
                       s.playing ? "Pause" : "Play", s.playing))
        s.playing = !s.playing;
    ImGui::SameLine(0, side * 0.1f);
    if (ui::IconButton("##again", ui::Icon::Undo, "From the start")) {
        for (const auto& p : s.asset.parameters)
            s.values[p.name] = p.type == GraphParameter::Type::Trigger ? 0.0f : p.value;
        Build();
    }
    ImGui::SetCursorScreenPos(after);
    ImGui::Dummy({0, 0});
}

}  // namespace mst
