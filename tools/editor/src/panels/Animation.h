#pragma once
/**
 * Animation.h - the panel of an animation graph (.animgraph): the nodes, the states of a state
 * machine, what is selected, and the figure that plays it. It has undo steps of its own.
 */
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../Editor.h"
#include "GraphPreview.h"

struct ImNodesContext;
struct ImNodesEditorContext;

namespace mst {

class AnimationPanel {
   public:
    static constexpr const char* kTitle = "Animation";

    AnimationPanel() = default;
    ~AnimationPanel();

    // Shows the graph of a file, asking about unsaved changes of the one before first.
    void Open(Editor& editor, const std::filesystem::path& path);
    // The same without asking. False, with what was there still there, when it cannot be read.
    bool Load(Editor& editor, const std::filesystem::path& path, std::string* error);
    bool Save(Editor& editor);
    // Runs `then` once there is nothing unsaved, or the user gives it up.
    void IfSaved(Editor& editor, std::function<void()> then);

    void Draw(Editor& editor);
    // True when the key that was pressed is the panel's.
    bool Shortcuts(Editor& editor);

    bool Focused() const {
        return focused_;
    }
    bool Unsaved() const {
        return shown_ && (touched_ || (!history_.empty() && history_[at_] != saved_));
    }
    const se::anim::GraphAsset& Asset() const {
        return asset_;
    }

    bool Enter(int machine);  // shows the states of a state machine; 0: the graph
    void Set(const std::string& parameter, float value) {
        preview_.Set(parameter, value);
    }
    float Value(const std::string& parameter) const {
        return preview_.Value(parameter);
    }
    std::string StateOf(int machine) const {
        return preview_.StateOf(machine);
    }

   private:
    using Node       = se::anim::GraphNode;
    using Kind       = se::anim::GraphNode::Kind;
    using State      = se::anim::GraphState;
    using Transition = se::anim::GraphTransition;
    using Parameter  = se::anim::GraphParameter;

    // Something in the graph was changed. The step to undo is made once the change ends.
    void Touch() {
        touched_ = true;
    }
    void Commit();
    void GoTo(size_t step);
    void Closed(Editor& editor);   // forgets the graph
    void Changed(Editor& editor);  // the file by another program
    void Reload(Editor& editor);   // what plays it in the scene

    void Toolbar(Editor& editor);
    void Questions(Editor& editor);

    // ---- the canvas (Animation.cpp)
    void      Style();
    void      Canvas(Editor& editor);
    void      Nodes();
    void      Box(const Node& node);
    void      States(Node& machine);
    void      Arrows(const Node& machine);
    void      Links(Node* machine);  // made and taken off with the mouse
    void      Moved(Node* machine);
    void      Menus(Editor& editor, Node* machine);
    void      Drop(Node* machine);
    glm::vec2 PlaceUnder(ImVec2 screen) const;
    void      Center(Node* machine);
    int       Add(Kind kind, const glm::vec2& place);
    int       AddState(Node& machine, const std::string& clip, const glm::vec2& place);
    void      Connect(int from, int to);  // ids of pins
    void      Delete();
    void      Duplicate();
    void      Select(int node, int link);

    // ---- beside it (AnimationDetails.cpp)
    void      Side(Editor& editor);
    void      Parameters();
    void      Details(Editor& editor);
    void      Details(Editor& editor, Node& node);
    void      Details(Editor& editor, Node& machine, State& state);
    void      Details(Node& machine, Transition& transition);
    void      Space(Editor& editor, Node& node);
    void      Plot(Node& node);
    void      Clip(Editor& editor, std::string& clip);
    bool      ParameterField(const char* label, std::string& name, bool numbers, const char* none);
    glm::vec2 Range(const std::string& parameter) const;
    std::string NewParameter(Parameter::Type type);
    void        Renamed(const std::string& from, const std::string& to);

    Node*       Machine();  // the one whose states are shown
    std::string Condition(const Transition& transition) const;

    se::anim::GraphAsset            asset_;
    bool                            shown_ = false, focused_ = false, front_ = false;
    std::vector<std::string>        history_;  // history_[at_] is the graph, unless touched_
    size_t                          at_      = 0;
    bool                            touched_ = false;
    std::string                     saved_;   // the text in the file
    std::string                     played_;  // what the preview plays: the text without places
    std::filesystem::file_time_type time_{};  // of the file, when last read or written
    double                          looked_ = 0.0;

    ImNodesContext*       nodes_     = nullptr;
    ImNodesEditorContext* graphView_ = nullptr;
    ImNodesEditorContext* stateView_ = nullptr;
    int                   machine_   = 0;        // the node whose states are shown; 0 for the graph
    int                   node_ = 0, link_ = 0;  // selected: a node or a state, a link
    int                   select_ = 0;           // at the next frame; -1 for none
    int                   over_   = 0;           // the transition under the mouse
    bool                  place_ = false, center_ = false;
    ImVec2                corner_{0, 0}, size_{0, 0};  // of the canvas, on the screen
    glm::vec2             addAt_{0.0f};
    int                   addFrom_  = 0;  // the pin a link was let go from, over nothing
    int                   sample_   = -1;
    bool                  dragging_ = false;  // a sample of the plot

    GraphPreview          preview_;
    std::function<void()> afterQuestion_;
    bool                  ask_ = false;
};

}  // namespace mst
