#include "InterfaceTools.h"

#include <algorithm>

#include "Editor.h"
#include "engine/ecs/SceneFile.h"
#include "engine/ecs/SimpleComponents.h"

namespace mst {
namespace {

constexpr se::Vector4 kDark{0.12f, 0.13f, 0.15f, 0.92f}, kControl{0.20f, 0.21f, 0.24f, 1.0f},
    kAccent{0.95f, 0.64f, 0.24f, 1.0f}, kInk{0.10f, 0.08f, 0.03f, 1.0f};

se::UIRectComponent& Element(se::Entity entity, const glm::vec2& size) {
    auto& rect = entity.AddComponent<se::UIRectComponent>();
    rect.Size  = se::Vector2(size);
    return rect;
}

se::Entity Child(se::Scene& scene, se::Entity parent, const std::string& name) {
    auto entity = scene.CreateEntity(name);
    entity.SetParent(parent);
    return entity;
}

// Over the whole parent, less `margin` at each side.
void Fill(se::UIRectComponent& rect, float margin = 0.0f) {
    rect.AnchorMin = {0, 0}, rect.AnchorMax = {1, 1};
    rect.Position = {0, 0}, rect.Size = {-2 * margin, -2 * margin};
}

void Box(se::Entity entity, const se::Vector4& color, float radius) {
    auto& image  = entity.AddComponent<se::UIImageComponent>();
    image.Color  = color;
    image.Radius = radius;
}

se::UITextComponent& Text(se::Entity entity, const std::string& text, float size) {
    auto& t = entity.AddComponent<se::UITextComponent>();
    t.Text = text, t.FontSize = size;
    return t;
}

const se::UINode* Find(const std::vector<se::UINode>& nodes, se::Entity entity) {
    const auto it = std::find_if(nodes.begin(), nodes.end(),
                                 [&](const se::UINode& node) { return node.entity == entity; });
    return it == nodes.end() ? nullptr : &*it;
}

}  // namespace

bool IsUI(se::Entity entity) {
    return entity.IsValid() && (entity.HasComponent<se::UIRectComponent>() ||
                                entity.HasComponent<se::UICanvasComponent>());
}

const std::vector<std::string>& KindsOfUI() {
    static const std::vector<std::string> kinds{"Canvas",       "Panel",  "Text",   "Image",
                                                "Button",       "Slider", "Toggle", "Input field",
                                                "Progress bar", "List",   "Grid",   "Scroll view"};
    return kinds;
}

se::Entity CreateUI(se::Scene& scene, const std::string& kind, se::Entity parent) {
    const auto& kinds = KindsOfUI();
    if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end()) return {};
    if (kind == "Canvas") {
        auto canvas = scene.CreateEntity(kind);
        canvas.AddComponent<se::UICanvasComponent>();
        return canvas;
    }
    if (!IsUI(parent)) {
        parent = {};
        for (se::Entity e : se::SceneFile::InOrder(scene))
            if (!parent.IsValid() && e.HasComponent<se::UICanvasComponent>()) parent = e;
        if (!parent.IsValid()) parent = CreateUI(scene, "Canvas");
    }
    auto entity = Child(scene, parent, kind);
    if (kind == "Panel") {
        Element(entity, {600, 400});
        Box(entity, kDark, 16);
    } else if (kind == "Text") {
        Element(entity, {400, 60});
        Text(entity, "Text", 36);
    } else if (kind == "Image") {
        Element(entity, {200, 200});
        entity.AddComponent<se::UIImageComponent>();
    } else if (kind == "Button") {
        Element(entity, {280, 70});
        Box(entity, kAccent, 12);
        entity.AddComponent<se::UIButtonComponent>();
        auto label = Child(scene, entity, "Label");
        Fill(Element(label, {0, 0}));
        Text(label, "Button", 30).Color = kInk;
    } else if (kind == "Slider") {
        Element(entity, {360, 40});
        entity.AddComponent<se::UISliderComponent>();
    } else if (kind == "Toggle") {
        Element(entity, {40, 40});
        entity.AddComponent<se::UIToggleComponent>();
    } else if (kind == "Input field") {
        Element(entity, {400, 60});
        Box(entity, kControl, 10);
        entity.AddComponent<se::UIInputFieldComponent>();
    } else if (kind == "Progress bar") {
        Element(entity, {400, 32});
        Box(entity, kControl, 16);
        auto fill = Child(scene, entity, "Fill");
        Fill(Element(fill, {0, 0}), 4);
        Box(fill, kAccent, 12);
        fill.GetComponent<se::UIImageComponent>().Fill = 0.6f;
    } else if (kind == "List" || kind == "Grid") {
        Element(entity, {400, 400});
        auto& layout = entity.AddComponent<se::UILayoutComponent>();
        if (kind == "Grid") layout.Direction = se::UIDirection::Grid;
    } else if (kind == "Scroll view") {
        Element(entity, {500, 400});
        Box(entity, kDark, 12);
        entity.AddComponent<se::UIScrollComponent>();
        auto  content  = Child(scene, entity, "Content");
        auto& rect     = Element(content, {0, 0});
        rect.AnchorMin = {0, 0}, rect.AnchorMax = {1, 0}, rect.Pivot = {0.5f, 0};
        auto& layout      = content.AddComponent<se::UILayoutComponent>();
        layout.Padding    = {16, 16, 16, 16};
        layout.FitContent = true;
        for (int i = 1; i <= 8; ++i) {
            auto item = Child(scene, content, "Item " + std::to_string(i));
            Element(item, {0, 64});
            Box(item, kControl, 8);
            auto label = Child(scene, item, "Label");
            Fill(Element(label, {0, 0}));
            Text(label, "Item " + std::to_string(i), 26);
        }
    }
    return entity;
}

bool Place(se::Scene& scene, const se::Vector2& screen, se::Entity entity, PlaceOfUI& out) {
    const auto  nodes = scene.GetUI().Layout(scene, screen);
    const auto* node  = Find(nodes, entity);
    if (!node || node->parent < 0 || !entity.HasComponent<se::UIRectComponent>()) return false;
    const auto& parent = nodes[static_cast<size_t>(node->parent)];
    const auto& rect   = entity.GetComponent<se::UIRectComponent>();
    const auto  min = glm::vec2(rect.AnchorMin), max = glm::vec2(rect.AnchorMax),
               pivot = glm::vec2(rect.Pivot);
    out.parent       = parent.size;
    out.size         = node->size;
    out.inLayout     = node->inLayout;
    out.low =
        glm::mix(min, max, pivot) * parent.size + glm::vec2(rect.Position) - node->size * pivot;
    return true;
}

void SetAnchors(se::UIRectComponent& rect, const PlaceOfUI& place, const glm::vec2& min,
                const glm::vec2& max, const glm::vec2& pivot) {
    rect.AnchorMin = se::Vector2(min), rect.AnchorMax = se::Vector2(max);
    rect.Pivot = se::Vector2(pivot);
    rect.Size  = se::Vector2(place.size - (max - min) * place.parent);
    rect.Position =
        se::Vector2(place.low + place.size * pivot - glm::mix(min, max, pivot) * place.parent);
}

void Reparent(se::Scene& scene, const se::Vector2& screen, se::Entity entity, se::Entity parent,
              int index) {
    PlaceOfUI  was;
    glm::vec2  before(0.0f);
    bool       known = false;
    const auto pivot = [&](const std::vector<se::UINode>& nodes, glm::vec2& out) {
        const auto* node = Find(nodes, entity);
        if (!node || !entity.HasComponent<se::UIRectComponent>()) return -1;
        out = node->ToScreen(node->size *
                             glm::vec2(entity.GetComponent<se::UIRectComponent>().Pivot));
        return node->inLayout ? -1 : node->parent;
    };
    const glm::mat4 world = entity.ComputeWorldMatrix();
    if (entity.GetParent().GetHandle() != parent.GetHandle()) {
        known = Place(scene, screen, entity, was) &&
                pivot(scene.GetUI().Layout(scene, screen), before) >= 0;
        entity.SetParent(parent);
    } else if (index < 0) {
        index = 1 << 20;
    }
    if (index >= 0) entity.SetSiblingIndex(static_cast<size_t>(index));
    if (!IsUI(entity)) {
        PlaceInWorld(entity, world, true, true, true);
        return;
    }
    if (!known) return;
    // As large as it was, then moved to where it was.
    PlaceOfUI place;
    auto&     rect = entity.GetComponent<se::UIRectComponent>();
    if (Place(scene, screen, entity, place) && !place.inLayout)
        rect.Size =
            se::Vector2(was.size - glm::vec2(rect.AnchorMax - rect.AnchorMin) * place.parent);
    glm::vec2  after(0.0f);
    const auto nodes = scene.GetUI().Layout(scene, screen);
    const int  at    = pivot(nodes, after);
    if (at < 0) return;
    const auto&     around = nodes[static_cast<size_t>(at)];
    const glm::mat2 turn   = se::ui::Along(around.toScreen, around.size * 0.5f);
    if (std::abs(glm::determinant(turn)) > 1e-9f)
        rect.Position = se::Vector2(
            glm::round((glm::vec2(rect.Position) + glm::inverse(turn) * (before - after)) *
                       100.0f) *
            0.01f);
}

}  // namespace mst
