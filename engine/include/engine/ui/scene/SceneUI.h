#pragma once
/**
 * SceneUI - lays out, draws and runs the screens of a scene (UIComponents.h).
 *
 * A running scene updates its own, and Scene::OnRender() draws it. A game that calls
 * Scene::OnRender(camera, aspect) draws it after: scene.GetUI().Draw(scene).
 */
#include <glm.hpp>
#include <memory>
#include <string>
#include <vector>

#include "Engine.h"
#include "engine/ecs/Entity.h"

namespace se {

class Scene;
namespace ui {
struct UICuts;
}

// Something the player did to a control. Component::OnUIEvent gets it.
struct UIEvent {
    enum class Type { Click, Change, Submit };  // Submit: Enter in an input field

    Type        type = Type::Click;
    Entity      entity;        // the control
    std::string action;        // its Action
    float       value = 0.0f;  // a slider's, and 0 or 1 for a toggle
    std::string text;          // an input field's
};

// What Component::OnDrawUI draws with: lengths in the canvas' units, from the element's top left
// corner. It is turned, scaled, faded and cut as the element is.
class UIPainter {
   public:
    Vector2 Size() const;  // the element's

    void Box(const Vector2& at, const Vector2& size, const Vector4& color, float radius = 0.0f);
    void Outline(const Vector2& at, const Vector2& size, const Vector4& color, float width,
                 float radius = 0.0f);
    void Circle(const Vector2& center, float radius, const Vector4& color);
    void Line(const Vector2& from, const Vector2& to, const Vector4& color, float width = 2.0f);
    void Image(const std::string& file, const Vector2& at, const Vector2& size,
               const Vector4& tint = {1, 1, 1, 1});
    // `at` is the top left corner of the text.
    void    Text(const std::string& text, const Vector2& at, float size, const Vector4& color,
                 const std::string& font = "");
    Vector2 Measure(const std::string& text, float size, const std::string& font = "") const;

   private:
    friend class SceneUI;
    UIPainter()                = default;
    const struct UINode* node_ = nullptr;
};

// One element, as laid out. In the order they are drawn, parents before their children.
struct UINode {
    Entity    entity;
    int       parent = -1;  // its place in the list; -1 for a canvas
    int       end    = 0;   // after its last descendant
    glm::vec2 size{0.0f};
    glm::mat3 toScreen{1.0f};  // from its own units, (0, 0) at its top left, to pixels
    float     opacity = 1.0f;
    glm::vec4 clip{0.0f};        // pixels: left, top, right, bottom
    bool      inLayout = false;  // its parent's UILayoutComponent places it
    std::shared_ptr<const ui::UICuts> cuts;  // round and turned edges that cut it too, if any

    bool      Contains(const glm::vec2& pixel) const;
    glm::vec2 ToScreen(const glm::vec2& point) const {
        return glm::vec2(toScreen * glm::vec3(point, 1.0f));
    }
    glm::vec2 FromScreen(const glm::vec2& pixel) const {
        return glm::vec2(glm::inverse(toScreen) * glm::vec3(pixel, 1.0f));
    }
    float Scale() const {
        return glm::length(glm::vec2(toScreen[0]));
    }
};

class SceneUI {
   public:
    SceneUI();
    ~SceneUI();

    // Where the game's picture is in the window, in pixels: an editor shows it in a panel. The
    // whole window unless set. `resolution`: the picture's own size, if it is shown at another.
    void SetScreen(const Vector2& at, const Vector2& size, const Vector2& resolution = Vector2(0.0f));

    std::vector<UINode> Layout(Scene& scene, const Vector2& screen) const;

    void Update(Scene& scene, float dt);             // the mouse, the keyboard, the events
    void Draw(Scene& scene);                         // on the framebuffer in use
    void Draw(Scene& scene, const Vector2& screen);  // for a screen of another size
    // An editor's view of that screen: its top left corner is at `at` in a picture of `size`.
    void Draw(Scene& scene, const Vector2& screen, const Vector2& at, float zoom,
              const Vector2& size);

    bool   PointerOver() const;  // the mouse is over something that takes it: the game should not
    Entity Hovered() const;
    Entity Focused() const;  // by the keyboard: the input field typed in, or the control chosen
    void   Focus(Entity entity);

    // As if the player had clicked the control. False if it cannot be clicked.
    bool Click(Scene& scene, Entity entity);

    // An element or a canvas, with all that is in it.
    static void SetVisible(Entity entity, bool visible);

    static void Shutdown();      // before the graphics context goes
    static void ReloadImages();  // the files may have changed

   private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace se
