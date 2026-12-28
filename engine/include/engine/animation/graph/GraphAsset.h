#pragma once
/**
 * GraphAsset.h - an animation graph as a file (.animgraph, JSON): what the editor's Animation
 * panel draws, and what an Animator plays.
 *
 *   se::anim::GraphAsset asset;
 *   if (se::anim::GraphAsset::Load("assets/hero.animgraph", asset, &error))
 *       graph = se::anim::BuildGraph(asset, skeleton);
 */
#include <array>
#include <filesystem>
#include <glm.hpp>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/animation/graph/AnimationGraph.h"

namespace se {

class AnimationClip;
struct SkinnedModelData;

namespace anim {

class StateMachineNode;

// What the game sets, by name: AnimatorComponent::SetFloat, SetBool, SetTrigger.
struct GraphParameter {
    enum class Type { Number, Switch, Trigger };  // a trigger is off again once it was followed
    std::string name;
    Type        type  = Type::Number;
    float       value = 0.0f;  // at start; of a switch: 0 or 1
};

// A clip and where it is in a blend space. A clip is "file", or "file#name" for one of several.
struct GraphSample {
    std::string clip;
    glm::vec2   at{0.0f};
};

struct GraphState {
    int         id = 0;  // from 1
    std::string name;    // no other state of the machine has it
    std::string clip;
    float       speed = 1.0f;
    bool        loop  = true;
    glm::vec2   place{0.0f};  // on the editor's canvas
};

struct GraphTransition {
    enum class When { Always, On, Off, Above, Below };  // what the parameter has to be
    static constexpr int kAny = 0;                      // `from` every state

    int         from = 0, to = 0;
    When        when = When::Always;
    std::string parameter;
    float       value    = 0.0f;   // of Above and Below
    float       duration = 0.25f;  // seconds to blend
    bool        waits    = false;  // for the clip to have played this much of its length
    float       exitTime = 1.0f;
};

struct GraphNode {
    enum class Kind { Output, Clip, Blend, BlendSpace1D, BlendSpace2D, StateMachine, Layer };

    int                id   = 0;  // from 1
    Kind               kind = Kind::Clip;
    std::string        name;
    glm::vec2          place{0.0f};
    std::array<int, 2> inputs{};  // ids of nodes, 0 for none; how many: InputsOf

    std::string clip;
    float       speed = 1.0f;
    bool        loop  = true;

    // Blend: 0 is the first input, 1 the second. Layer: how much of the second is seen.
    float       weight = 0.5f;
    std::string parameter;  // takes the place of `weight`; the x of a blend space
    std::string parameterY;

    std::string bone;  // Layer: from this one down; all of them if empty

    std::vector<GraphSample> samples;
    glm::vec2                low{0.0f}, high{1.0f};  // the ends of a blend space

    std::vector<GraphState>      states;
    std::vector<GraphTransition> transitions;
    int                          start = 0;             // id of the first state
    glm::vec2                    anyPlace{0.0f, 160.0f};  // of the box "Any state", on the canvas

    static int InputsOf(Kind kind);
};

struct GraphAsset {
    static constexpr const char* kExtension = ".animgraph";

    std::string                 model;  // the one the editor shows it on
    std::vector<GraphParameter> parameters;
    std::vector<GraphNode>      nodes;  // one of them is the Output

    static GraphAsset New();  // an Output alone

    GraphNode*       Find(int id);
    const GraphNode* Find(int id) const;
    // Whether `node` takes its pose from `other`, itself or by way of others.
    bool DependsOn(int node, int other) const;

    std::string Write() const;
    // False, with `out` as it was, when the text is no graph or one that cannot be played.
    static bool Read(const std::string& text, GraphAsset& out, std::string* error = nullptr);

    bool        Save(const std::filesystem::path& path, std::string* error = nullptr) const;
    static bool Load(const std::filesystem::path& path, GraphAsset& out,
                     std::string* error = nullptr);
};

// The clips of a file, kept for the next time. Empty when it has none. From the main thread.
const std::vector<std::shared_ptr<AnimationClip>>& ClipsIn(const std::string& file);
// "file" or "file#name"; null when there is no such clip.
std::shared_ptr<AnimationClip> ClipAt(const std::string& clip);

// The graph, ready to play on a skeleton, which has to outlive it. A clip that is missing is
// logged, and the figure stands at rest in its place. `machines`: by the id of their node.
std::unique_ptr<AnimationGraph> BuildGraph(
    const GraphAsset& asset, const SkinnedModelData* skeleton,
    std::unordered_map<int, StateMachineNode*>* machines = nullptr);

// Every bone as the model was made.
Pose RestPose(const SkinnedModelData* skeleton);

}  // namespace anim
}  // namespace se
