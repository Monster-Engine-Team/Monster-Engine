#pragma once
/**
 * GraphPreview.h - an animation graph playing on its model: the picture, and the values the game
 * would set, to try it with.
 */
#include <imgui.h>

#include <memory>
#include <string>
#include <vector>

#include "engine/animation/graph/GraphAsset.h"

namespace mst {

class GraphPreview {
   public:
    GraphPreview();
    ~GraphPreview();

    // Plays this graph from its start. The values stay as they are, unless `fresh`.
    void Show(const se::anim::GraphAsset& asset, bool fresh);
    void Close();

    void Draw(float height);

    float Value(const std::string& parameter) const;
    void  Set(const std::string& parameter, float value);  // of a trigger: pulls it
    void  Rename(const std::string& from, const std::string& to);

    // The name of the state that a state machine is in; empty when it does not play.
    std::string                     StateOf(int machine) const;
    const std::vector<std::string>& Bones() const;

   private:
    struct State;
    void Build();
    void Step();

    std::unique_ptr<State> state_;
};

}  // namespace mst
