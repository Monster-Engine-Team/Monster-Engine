#pragma once
/**
 * GraphText.h - the words the Animation panel has for a graph.
 */
#include <functional>
#include <string>
#include <utility>

#include "engine/animation/graph/GraphAsset.h"

namespace mst {

inline constexpr const char* kClipFiles = ".fbx .gltf .glb";

const char* NameOf(se::anim::GraphNode::Kind kind);
// The kinds of node, in an open menu: Output while none is chosen.
se::anim::GraphNode::Kind KindMenu();

std::string ShortClip(const std::string& clip);   // "Walk.fbx", or the clip's own name
std::string NameOfClip(const std::string& clip);  // "Walk"

// What a node does, in a line, and whether something is missing for it to do so.
std::pair<std::string, bool> SummaryOf(const se::anim::GraphNode& node);

// "Name", "Name 2"...: the first one that is not taken.
std::string FreeName(const std::string& name, const std::function<bool(const std::string&)>& taken);

}  // namespace mst
