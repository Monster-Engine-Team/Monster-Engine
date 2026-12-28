#include "engine/animation/graph/GraphAsset.h"

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <gtc/quaternion.hpp>
#include <gtx/matrix_decompose.hpp>
#include <iterator>
#include <map>
#include <set>

#include "engine/Log.h"
#include "engine/animation/AnimationClip.h"
#include "engine/animation/AnimationLoader.h"
#include "engine/animation/graph/BlendNode.h"
#include "engine/animation/graph/BlendSpaceNode.h"
#include "engine/animation/graph/ClipNode.h"
#include "engine/animation/graph/LayerNode.h"
#include "engine/animation/graph/StateMachineNode.h"
#include "engine/resources/ModelData.h"

// (windows.h, by way of the precompiled header, makes it GetObjectA.)
#undef GetObject

namespace fs = std::filesystem;

namespace se::anim {
namespace {

constexpr int kFormat = 1;

using Json   = rapidjson::Value;
using Writer = rapidjson::PrettyWriter<rapidjson::StringBuffer>;
using Kind   = GraphNode::Kind;
using When   = GraphTransition::When;
using Type   = GraphParameter::Type;

// In the order of the enums.
constexpr const char* kKinds[] = {"output",       "clip",         "blend", "blendSpace1D",
                                  "blendSpace2D", "stateMachine", "layer"};
constexpr const char* kWhens[] = {"always", "on", "off", "above", "below"};
constexpr const char* kTypes[] = {"number", "switch", "trigger"};

std::string ToText(const fs::path& path) {
    const auto text = path.generic_u8string();
    return {text.begin(), text.end()};
}

// ---- writing

void Put(Writer& w, const char* key, const std::string& value) {
    w.Key(key), w.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size()));
}
void Put(Writer& w, const char* key, int value) {
    w.Key(key), w.Int(value);
}
void Put(Writer& w, const char* key, bool value) {
    w.Key(key), w.Bool(value);
}
void PutFloat(Writer& w, float value) {
    // The shortest text that reads back as the same float.
    char       text[32];
    const auto end = std::to_chars(text, text + sizeof(text), std::isfinite(value) ? value : 0.0f);
    w.RawValue(text, static_cast<size_t>(end.ptr - text), rapidjson::kNumberType);
}
void Put(Writer& w, const char* key, float value) {
    w.Key(key), PutFloat(w, value);
}
void Put(Writer& w, const char* key, const glm::vec2& value) {
    w.Key(key), w.StartArray(), PutFloat(w, value.x), PutFloat(w, value.y), w.EndArray();
}

void PutNode(Writer& w, const GraphNode& n) {
    w.StartObject();
    Put(w, "id", n.id), Put(w, "kind", std::string(kKinds[static_cast<int>(n.kind)]));
    Put(w, "name", n.name), Put(w, "place", n.place);
    if (const int count = GraphNode::InputsOf(n.kind)) {
        w.Key("inputs"), w.StartArray();
        for (int i = 0; i < count; ++i) w.Int(n.inputs[static_cast<size_t>(i)]);
        w.EndArray();
    }
    switch (n.kind) {
        case Kind::Output:
            break;
        case Kind::Clip:
            Put(w, "clip", n.clip), Put(w, "speed", n.speed), Put(w, "loop", n.loop);
            break;
        case Kind::Layer:
            Put(w, "bone", n.bone);
            [[fallthrough]];
        case Kind::Blend:
            Put(w, "weight", n.weight), Put(w, "parameter", n.parameter);
            break;
        case Kind::BlendSpace2D:
            Put(w, "parameterY", n.parameterY);
            [[fallthrough]];
        case Kind::BlendSpace1D:
            Put(w, "parameter", n.parameter), Put(w, "speed", n.speed);
            Put(w, "low", n.low), Put(w, "high", n.high);
            w.Key("samples"), w.StartArray();
            for (const auto& s : n.samples)
                w.StartObject(), Put(w, "clip", s.clip), Put(w, "at", s.at), w.EndObject();
            w.EndArray();
            break;
        case Kind::StateMachine:
            Put(w, "start", n.start), Put(w, "anyPlace", n.anyPlace);
            w.Key("states"), w.StartArray();
            for (const auto& s : n.states) {
                w.StartObject();
                Put(w, "id", s.id), Put(w, "name", s.name), Put(w, "place", s.place);
                Put(w, "clip", s.clip), Put(w, "speed", s.speed), Put(w, "loop", s.loop);
                w.EndObject();
            }
            w.EndArray();
            w.Key("transitions"), w.StartArray();
            for (const auto& t : n.transitions) {
                w.StartObject();
                Put(w, "from", t.from), Put(w, "to", t.to);
                Put(w, "when", std::string(kWhens[static_cast<int>(t.when)]));
                Put(w, "parameter", t.parameter), Put(w, "value", t.value);
                Put(w, "duration", t.duration);
                Put(w, "waits", t.waits), Put(w, "exitTime", t.exitTime);
                w.EndObject();
            }
            w.EndArray();
            break;
    }
    w.EndObject();
}

// ---- reading: what is missing keeps its usual value, what is of another type is a mistake

struct Mistake : std::runtime_error {
    using std::runtime_error::runtime_error;
};

const Json* Get(const Json& from, const char* key) {
    const auto it = from.FindMember(key);
    return it == from.MemberEnd() ? nullptr : &it->value;
}
void Take(const Json& from, const char* key, std::string& out) {
    const Json* v = Get(from, key);
    if (!v) return;
    if (!v->IsString()) throw Mistake(std::string("'") + key + "' is not a text");
    out.assign(v->GetString(), v->GetStringLength());
}
void Take(const Json& from, const char* key, int& out) {
    const Json* v = Get(from, key);
    if (!v) return;
    if (!v->IsInt()) throw Mistake(std::string("'") + key + "' is not a whole number");
    out = v->GetInt();
}
void Take(const Json& from, const char* key, bool& out) {
    const Json* v = Get(from, key);
    if (!v) return;
    if (!v->IsBool()) throw Mistake(std::string("'") + key + "' is not true or false");
    out = v->GetBool();
}
void Take(const Json& from, const char* key, float& out) {
    const Json* v = Get(from, key);
    if (!v) return;
    if (!v->IsNumber()) throw Mistake(std::string("'") + key + "' is not a number");
    out = v->GetFloat();
}
void Take(const Json& from, const char* key, glm::vec2& out) {
    const Json* v = Get(from, key);
    if (!v) return;
    if (!v->IsArray() || v->Size() != 2 || !(*v)[0].IsNumber() || !(*v)[1].IsNumber())
        throw Mistake(std::string("'") + key + "' is not two numbers");
    out = {(*v)[0].GetFloat(), (*v)[1].GetFloat()};
}
template <typename E, size_t N>
void Take(const Json& from, const char* key, E& out, const char* const (&names)[N]) {
    std::string name;
    Take(from, key, name);
    if (name.empty()) return;
    const auto it = std::find(std::begin(names), std::end(names), name);
    if (it == std::end(names)) throw Mistake("'" + name + "' is not a known " + key);
    out = static_cast<E>(it - std::begin(names));
}
template <typename F>
void Each(const Json& from, const char* key, F&& run) {
    const Json* v = Get(from, key);
    if (!v) return;
    if (!v->IsArray()) throw Mistake(std::string("'") + key + "' is not a list");
    for (const Json& one : v->GetArray()) {
        if (!one.IsObject()) throw Mistake(std::string("'") + key + "' has something else in it");
        run(one);
    }
}

GraphNode ReadNode(const Json& from) {
    GraphNode n;
    Take(from, "id", n.id), Take(from, "kind", n.kind, kKinds);
    Take(from, "name", n.name), Take(from, "place", n.place);
    if (const Json* inputs = Get(from, "inputs")) {
        if (!inputs->IsArray() || inputs->Size() > n.inputs.size())
            throw Mistake("'inputs' is not a list of up to two nodes");
        for (rapidjson::SizeType i = 0; i < inputs->Size(); ++i) {
            if (!(*inputs)[i].IsInt()) throw Mistake("'inputs' has something else than ids");
            n.inputs[i] = (*inputs)[i].GetInt();
        }
    }
    Take(from, "clip", n.clip), Take(from, "speed", n.speed), Take(from, "loop", n.loop);
    Take(from, "weight", n.weight), Take(from, "bone", n.bone);
    Take(from, "parameter", n.parameter), Take(from, "parameterY", n.parameterY);
    Take(from, "low", n.low), Take(from, "high", n.high), Take(from, "start", n.start);
    Take(from, "anyPlace", n.anyPlace);
    Each(from, "samples", [&](const Json& one) {
        GraphSample s;
        Take(one, "clip", s.clip), Take(one, "at", s.at);
        n.samples.push_back(std::move(s));
    });
    Each(from, "states", [&](const Json& one) {
        GraphState s;
        Take(one, "id", s.id), Take(one, "name", s.name), Take(one, "place", s.place);
        Take(one, "clip", s.clip), Take(one, "speed", s.speed), Take(one, "loop", s.loop);
        n.states.push_back(std::move(s));
    });
    Each(from, "transitions", [&](const Json& one) {
        GraphTransition t;
        Take(one, "from", t.from), Take(one, "to", t.to), Take(one, "when", t.when, kWhens);
        Take(one, "parameter", t.parameter), Take(one, "value", t.value);
        Take(one, "duration", t.duration);
        Take(one, "waits", t.waits), Take(one, "exitTime", t.exitTime);
        n.transitions.push_back(std::move(t));
    });
    return n;
}

void Check(const GraphAsset& asset) {
    std::set<int>         ids;
    std::set<std::string> names;
    int                   outputs = 0;
    for (const auto& p : asset.parameters)
        if (p.name.empty() || !names.insert(p.name).second)
            throw Mistake("two parameters have the name '" + p.name + "', or it is empty");
    for (const auto& n : asset.nodes) {
        const std::string who = "node " + std::to_string(n.id);
        if (n.id < 1 || !ids.insert(n.id).second)
            throw Mistake(who + ": the id is not above 0, or another node has it");
        outputs += n.kind == Kind::Output;
        std::set<int>         states;
        std::set<std::string> stateNames;
        for (const auto& s : n.states)
            if (s.id < 1 || s.name.empty() || !states.insert(s.id).second ||
                !stateNames.insert(s.name).second)
                throw Mistake(who + ": a state has no id or name, or one that another has");
        for (const auto& t : n.transitions)
            if (!states.contains(t.to) ||
                (t.from != GraphTransition::kAny && !states.contains(t.from)))
                throw Mistake(who + ": a transition goes between states that are not there");
        if (n.start != 0 && !states.contains(n.start))
            throw Mistake(who + ": the first state is not there");
    }
    if (outputs != 1)
        throw Mistake("a graph has one output, this one has " + std::to_string(outputs));
    for (const auto& n : asset.nodes)
        for (const int input : n.inputs) {
            if (input == 0) continue;
            const auto* from = asset.Find(input);
            if (!from || from->kind == Kind::Output)
                throw Mistake("node " + std::to_string(n.id) + ": there is no node " +
                              std::to_string(input) + " to take a pose from");
        }
    for (const auto& n : asset.nodes)
        for (const int input : n.inputs)
            if (input != 0 && asset.DependsOn(input, n.id))
                throw Mistake("node " + std::to_string(n.id) + " takes its pose from itself");
}

// ---- playing

// In place of what is missing: the figure as it was made, instead of one with its bones in a heap.
class RestNode : public IAnimationNode {
   public:
    void Evaluate(const AnimationContext& ctx, Pose& outPose) override {
        if (rest_.IsEmpty()) rest_ = RestPose(ctx.skeleton);
        outPose = rest_;
    }
    void        Reset() override {}
    std::string GetName() const override {
        return "Rest";
    }

   private:
    Pose rest_;
};

// The nodes give a bone that a clip does not move no place at all: here it gets the one it has at
// rest. The clip itself when it moves them all.
std::shared_ptr<AnimationClip> WithEveryBone(const std::shared_ptr<AnimationClip>& clip,
                                             const SkinnedModelData*               skeleton) {
    if (!clip || !skeleton) return clip;
    const auto still = [&](const BoneInfo& bone) { return !clip->FindChannel(bone.Name); };
    if (std::none_of(skeleton->Bones.begin(), skeleton->Bones.end(), still)) return clip;

    struct Made {
        std::shared_ptr<AnimationClip> from;  // (kept: another clip never gets its address)
        std::weak_ptr<AnimationClip>   full;
    };
    static std::map<std::pair<const AnimationClip*, const SkinnedModelData*>, Made> made;
    if (const auto it = made.find({clip.get(), skeleton}); it != made.end())
        if (auto full = it->second.full.lock()) return full;
    std::erase_if(made, [](const auto& one) { return one.second.full.expired(); });

    auto full = std::make_shared<AnimationClip>(clip->GetName(), clip->GetDuration(),
                                                clip->GetTicksPerSecond());
    for (const auto& channel : clip->GetChannels()) full->AddChannel(channel);
    const Pose rest = RestPose(skeleton);
    for (size_t i = 0; i < skeleton->Bones.size(); ++i) {
        if (!still(skeleton->Bones[i])) continue;
        AnimationChannel channel;
        channel.BoneName = skeleton->Bones[i].Name;
        channel.PositionKeys.push_back({0.0f, rest[i].position});
        channel.RotationKeys.push_back({0.0f, rest[i].rotation});
        channel.ScaleKeys.push_back({0.0f, rest[i].scale});
        full->AddChannel(std::move(channel));
    }
    made[{clip.get(), skeleton}] = {clip, full};
    return full;
}

struct Builder {
    const GraphAsset&                           asset;
    const SkinnedModelData*                     skeleton;
    std::unordered_map<int, StateMachineNode*>* machines;

    std::shared_ptr<AnimationClip> Clip(const std::string& name) const {
        if (name.empty()) return nullptr;
        auto clip = ClipAt(name);
        if (!clip) SE_LOG_WARN("Animation graph: there is no clip '{}'", name);
        return WithEveryBone(clip, skeleton);
    }

    AnimationNodePtr Play(const std::string& name, const std::string& file, float speed,
                          bool loop) const {
        auto clip = Clip(file);
        if (!clip) return std::make_unique<RestNode>();
        auto node = std::make_unique<ClipNode>(name, std::move(clip), loop);
        node->SetPlaybackSpeed(speed);
        return node;
    }

    // A pose that several nodes take is worked out for each of them.
    AnimationNodePtr Input(const GraphNode& n, size_t i) const {
        const auto* from = asset.Find(n.inputs[i]);
        return from ? Node(*from) : nullptr;
    }

    AnimationNodePtr Node(const GraphNode& n) const {
        switch (n.kind) {
            case Kind::Output:
                return Input(n, 0);
            case Kind::Clip:
                return Play(n.name, n.clip, n.speed, n.loop);
            case Kind::Blend: {
                auto node = std::make_unique<BlendNode>(n.name);
                node->SetInputA(Input(n, 0)), node->SetInputB(Input(n, 1));
                if (!node->GetInputA() && !node->GetInputB()) return std::make_unique<RestNode>();
                node->SetBlendWeight(n.weight), node->SetBlendParameter(n.parameter);
                return node;
            }
            case Kind::Layer: {
                auto base = Input(n, 0), over = Input(n, 1);
                if (!base) base = std::make_unique<RestNode>();
                if (!over) return base;
                auto        node = std::make_unique<LayerNode>(n.name);
                LayerConfig layer;
                layer.name = n.name, layer.node = std::move(over);
                layer.weight = n.weight, layer.weightParameter = n.parameter;
                if (n.bone.empty()) {
                    layer.mask.IncludeAll();
                } else {
                    layer.mask = BoneMask::FromBoneAndChildren(skeleton, n.bone);
                }
                node->SetBaseNode(std::move(base)), node->AddLayer(std::move(layer));
                return node;
            }
            case Kind::BlendSpace1D: {
                auto space = std::make_unique<BlendSpace1D>(n.name);
                space->SetBounds(std::min(n.low.x, n.high.x), std::max(n.low.x, n.high.x));
                for (const auto& s : n.samples)
                    if (auto clip = Clip(s.clip)) space->AddSample(std::move(clip), s.at.x);
                if (space->GetSampleCount() == 0) return std::make_unique<RestNode>();
                auto node = std::make_unique<BlendSpace1DNode>(n.name, std::move(space));
                node->SetParameterBinding(n.parameter), node->SetPlaybackSpeed(n.speed);
                return node;
            }
            case Kind::BlendSpace2D: {
                auto space = std::make_unique<BlendSpace2D>(n.name);
                space->SetBounds(glm::min(n.low, n.high), glm::max(n.low, n.high));
                for (const auto& s : n.samples)
                    if (auto clip = Clip(s.clip)) space->AddSample(std::move(clip), s.at);
                if (space->GetSampleCount() == 0) return std::make_unique<RestNode>();
                auto node = std::make_unique<BlendSpace2DNode>(n.name, std::move(space));
                node->SetParameterBindingX(n.parameter), node->SetParameterBindingY(n.parameterY);
                node->SetPlaybackSpeed(n.speed);
                return node;
            }
            case Kind::StateMachine:
                return Machine(n);
        }
        return nullptr;
    }

    AnimationNodePtr Machine(const GraphNode& n) const {
        if (n.states.empty()) return std::make_unique<RestNode>();
        auto       node   = std::make_unique<StateMachineNode>(n.name);
        const auto nameOf = [&](int id) {
            const auto it = std::find_if(n.states.begin(), n.states.end(),
                                         [id](const GraphState& s) { return s.id == id; });
            return it == n.states.end() ? std::string() : it->name;
        };
        for (const auto& s : n.states)
            node->AddState({s.name, Play(s.name, s.clip, s.speed, s.loop), s.speed, s.loop});
        for (const auto& t : n.transitions) {
            StateTransition to;
            to.fromState = nameOf(t.from), to.toState = nameOf(t.to);  // ("" for every state)
            to.duration = t.duration, to.hasExitTime = t.waits, to.exitTime = t.exitTime;
            const auto parameter =
                std::find_if(asset.parameters.begin(), asset.parameters.end(),
                             [&](const GraphParameter& p) { return p.name == t.parameter; });
            if (t.when == When::On && parameter != asset.parameters.end() &&
                parameter->type == Type::Trigger)
                to.trigger = t.parameter;
            to.condition = [when = t.when, name = t.parameter,
                            value = t.value](const AnimationGraph& graph) {
                switch (when) {
                    case When::Always:
                        return true;
                    case When::On:
                        return graph.GetBool(name);
                    case When::Off:
                        return !graph.GetBool(name);
                    case When::Above:
                        return graph.GetFloat(name) > value;
                    case When::Below:
                        return graph.GetFloat(name) < value;
                }
                return false;
            };
            node->AddTransition(to);
        }
        if (n.start != 0) node->SetDefaultState(nameOf(n.start)), node->Reset();
        if (machines) machines->try_emplace(n.id, node.get());
        return node;
    }
};

}  // namespace

int GraphNode::InputsOf(Kind kind) {
    if (kind == Kind::Output) return 1;
    return kind == Kind::Blend || kind == Kind::Layer ? 2 : 0;
}

GraphAsset GraphAsset::New() {
    GraphAsset asset;
    GraphNode  output;
    output.id = 1, output.kind = Kind::Output, output.name = "Output", output.place = {560, 160};
    asset.nodes.push_back(std::move(output));
    return asset;
}

const GraphNode* GraphAsset::Find(int id) const {
    const auto it =
        std::find_if(nodes.begin(), nodes.end(), [id](const GraphNode& n) { return n.id == id; });
    return it == nodes.end() ? nullptr : &*it;
}

GraphNode* GraphAsset::Find(int id) {
    return const_cast<GraphNode*>(std::as_const(*this).Find(id));
}

bool GraphAsset::DependsOn(int node, int other) const {
    std::set<int>    seen;
    std::vector<int> left{node};
    while (!left.empty()) {
        const int id = left.back();
        left.pop_back();
        if (id == other) return true;
        const auto* n = Find(id);
        if (!n || !seen.insert(id).second) continue;
        for (const int input : n->inputs)
            if (input != 0) left.push_back(input);
    }
    return false;
}

std::string GraphAsset::Write() const {
    rapidjson::StringBuffer out;
    Writer                  w(out);
    w.SetIndent(' ', 2);
    w.SetFormatOptions(rapidjson::kFormatSingleLineArray);
    w.StartObject();
    Put(w, "animgraph", kFormat), Put(w, "model", model);
    w.Key("parameters"), w.StartArray();
    for (const auto& p : parameters) {
        w.StartObject();
        Put(w, "name", p.name), Put(w, "type", std::string(kTypes[static_cast<int>(p.type)]));
        Put(w, "value", p.value);
        w.EndObject();
    }
    w.EndArray();
    w.Key("nodes"), w.StartArray();
    for (const auto& n : nodes) PutNode(w, n);
    w.EndArray();
    w.EndObject();
    return std::string(out.GetString(), out.GetSize()) + "\n";
}

bool GraphAsset::Read(const std::string& text, GraphAsset& out, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    rapidjson::Document json;
    json.Parse(text.data(), text.size());
    if (json.HasParseError())
        return fail(std::string("not an animation graph: ") +
                    rapidjson::GetParseError_En(json.GetParseError()));
    try {
        int format = 0;
        if (json.IsObject()) Take(json, "animgraph", format);
        if (format < 1) return fail("not an animation graph");
        if (format > kFormat) return fail("made by a newer engine");
        GraphAsset asset;
        Take(json, "model", asset.model);
        Each(json, "parameters", [&](const Json& one) {
            GraphParameter p;
            Take(one, "name", p.name), Take(one, "type", p.type, kTypes);
            Take(one, "value", p.value);
            asset.parameters.push_back(std::move(p));
        });
        Each(json, "nodes", [&](const Json& one) { asset.nodes.push_back(ReadNode(one)); });
        Check(asset);
        out = std::move(asset);
        return true;
    } catch (const Mistake& mistake) { return fail(mistake.what()); }
}

bool GraphAsset::Save(const fs::path& path, std::string* error) const {
    // Beside it first: a disk that is full does not cost the graph that was there.
    fs::path fresh = path;
    fresh += ".new";
    const std::string text = Write();
    std::ofstream     file(fresh, std::ios::binary);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
    std::error_code ec;
    if (file) fs::rename(fresh, path, ec);
    if (file && !ec) return true;
    fs::remove(fresh, ec);
    if (error) *error = "cannot write " + ToText(path);
    return false;
}

bool GraphAsset::Load(const fs::path& path, GraphAsset& out, std::string* error) {
    std::ifstream     file(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    std::string       why;
    if (!file) {
        why = "cannot read it";
    } else if (Read(text, out, &why)) {
        return true;
    }
    if (error) *error = ToText(path) + ": " + why;
    return false;
}

const std::vector<std::shared_ptr<AnimationClip>>& ClipsIn(const std::string& file) {
    struct Kept {
        fs::file_time_type                          time{};
        std::vector<std::shared_ptr<AnimationClip>> clips;
    };
    static std::map<std::string, Kept> kept;
    std::error_code                    ec;
    const auto time = fs::last_write_time(std::u8string(file.begin(), file.end()), ec);
    auto       it   = kept.find(file);
    if (it == kept.end() || (!ec && it->second.time != time)) {
        Kept fresh{time, {}};
        if (!ec)
            for (auto& clip : AnimationLoader::LoadAll(file))
                if (clip) fresh.clips.push_back(std::move(clip));
        it = kept.insert_or_assign(file, std::move(fresh)).first;
    }
    return it->second.clips;
}

std::shared_ptr<AnimationClip> ClipAt(const std::string& clip) {
    const size_t hash  = clip.rfind('#');
    const auto   whole = [](const std::string& file) {
        const auto& clips = ClipsIn(file);
        return clips.empty() ? nullptr : clips.front();
    };
    if (hash == std::string::npos) return whole(clip);
    const std::string name = clip.substr(hash + 1);
    for (const auto& one : ClipsIn(clip.substr(0, hash)))
        if (one->GetName() == name) return one;
    std::error_code ec;  // (the name of a file may have a # itself)
    return fs::exists(std::u8string(clip.begin(), clip.end()), ec) ? whole(clip) : nullptr;
}

Pose RestPose(const SkinnedModelData* skeleton) {
    Pose rest(skeleton);
    for (size_t i = 0; i < rest.GetBoneCount(); ++i) {
        glm::vec3 skew;
        glm::vec4 perspective;
        glm::decompose(skeleton->Bones[i].LocalTransform, rest[i].scale, rest[i].rotation,
                       rest[i].position, skew, perspective);
    }
    return rest;
}

std::unique_ptr<AnimationGraph> BuildGraph(const GraphAsset&                           asset,
                                           const SkinnedModelData*                     skeleton,
                                           std::unordered_map<int, StateMachineNode*>* machines) {
    auto graph = std::make_unique<AnimationGraph>(skeleton);
    for (const auto& p : asset.parameters) {
        if (p.type == Type::Number) {
            graph->SetFloat(p.name, p.value);
        } else {
            graph->SetBool(p.name, p.type == Type::Switch && p.value != 0.0f);
        }
    }
    AnimationNodePtr root;
    for (const auto& n : asset.nodes)
        if (n.kind == Kind::Output) root = Builder{asset, skeleton, machines}.Node(n);
    graph->SetRootNode(root ? std::move(root) : std::make_unique<RestNode>());
    return graph;
}

}  // namespace se::anim
