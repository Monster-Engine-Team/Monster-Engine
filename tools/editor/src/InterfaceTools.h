#pragma once
/**
 * InterfaceTools.h - what the panels do with the elements of a game's interface
 * (engine/ui/scene/UIComponents.h).
 */
#include <string>
#include <vector>

#include "engine/ecs/Entity.h"
#include "engine/ui/scene/SceneUI.h"
#include "engine/ui/scene/UIComponents.h"

namespace mst {

struct Editor;

bool IsUI(se::Entity entity);  // a canvas, or an element

// The names CreateUI takes: "Canvas", "Text", "Button"...
const std::vector<std::string>& KindsOfUI();

// Adds an element, ready to use, in `parent`. Without one: in the first canvas, which is made if
// there is none. Not valid if `kind` is not one of KindsOfUI.
se::Entity CreateUI(se::Scene& scene, const std::string& kind, se::Entity parent = {});

// Where an element is, in the units of its parent.
struct PlaceOfUI {
    glm::vec2 parent{0.0f};  // the parent's size
    glm::vec2 low{0.0f};     // of the element, before it is turned and scaled
    glm::vec2 size{0.0f};
    bool      inLayout = false;
};
bool Place(se::Scene& scene, const se::Vector2& screen, se::Entity entity, PlaceOfUI& out);

// Other anchors, or another pivot: the element stays where it is.
void SetAnchors(se::UIRectComponent& rect, const PlaceOfUI& place, const glm::vec2& min,
                const glm::vec2& max, const glm::vec2& pivot);

// Changes the parent, or the place among its children, and keeps an element where it is on screen.
// `index` below 0: after the others.
void Reparent(se::Scene& scene, const se::Vector2& screen, se::Entity entity, se::Entity parent,
              int index = -1);

}  // namespace mst
