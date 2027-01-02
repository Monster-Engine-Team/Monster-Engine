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
#include "engine/ui/native/render/UITransform.h"
#include "engine/ui/scene/UIComponents.h"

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

// Something the mouse did to an element that takes it: a control, a scrolled area, or an image with
// BlocksMouse. Component::OnUIPointer gets it, of the element and of those it is in.
struct UIPointerEvent {
    enum class Type {
        Enter,  // the mouse came over it; while something is dragged too
        Leave,
        Press,
        Release,      // also when the mouse is no longer over it
        Click,        // pressed and released on it, and not dragged
        DoubleClick,  // after the second Click
        DragStart,    // it moved some pixels while pressed
        Drag,
        DragEnd,  // also when the drag was broken off; after Drop
        Drop      // `other` was let go over `entity`
    };
    enum class Button { None, Left, Right, Middle };

    Type    type   = Type::Enter;
    Button  button = Button::None;
    Entity  entity;            // the element
    Entity  other;             // Drop, and Enter and Leave during a drag: what is dragged
    Vector2 at{0.0f, 0.0f};    // where, in the element's units, from its top left corner
    Vector2 move{0.0f, 0.0f};  // Drag: since the last one, in the units of its Position
};

// A control is now over, chosen, pressed, or not. Component::OnUIState gets it, of the control and
// of the entities above it. To change colors only, see UIStyleComponent.
struct UIStateEvent {
    Entity         entity;
    UIControlState was = UIControlState::Normal, now = UIControlState::Normal;
};

// A scrolled area moved, or what is in it changed size. Component::OnUIScroll gets it, of the area
// and of the entities above it, and once when the area is first seen.
struct UIScrollEvent {
    Entity  entity;
    Vector2 offset{0.0f, 0.0f};
    Vector2 most{0.0f, 0.0f};  // what offset goes up to
};

// What Component::OnDrawUI draws with: lengths in the canvas' units, from the element's top left
// corner. It is turned, scaled, faded and cut as the element is.
class UIPainter {
   public:
    Vector2 Size() const;  // the element's

    void Box(const Vector2& at, const Vector2& size, const Vector4& color, float radius = 0.0f);
    void Outline(const Vector2& at, const Vector2& size, const Vector4& color, float width,
                 float radius = 0.0f);
    // A ring, or a part of one: in degrees, clockwise from the top. The radius is the outer one.
    void Arc(const Vector2& center, float radius, const Vector4& color, float width, float from,
             float sweep, bool roundEnds = false);
    // The soft shadow of a box, or a glow. `blur` as in CSS.
    void Shadow(const Vector2& at, const Vector2& size, const Vector4& color, float blur,
                float radius = 0.0f);
    // What is behind a box, blurred.
    void Blur(const Vector2& at, const Vector2& size, float blur, float radius = 0.0f);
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
    glm::mat3 toScreen{1.0f};  // from its own units, (0, 0) at its top left, to pixels (ToScreen)
    float     opacity = 1.0f;
    glm::vec4 tint{1.0f};                    // by UIStyleComponent
    glm::vec4 clip{0.0f};                    // pixels: left, top, right, bottom
    bool      inLayout = false;              // its parent's UILayoutComponent places it
    std::shared_ptr<const ui::UICuts> cuts;  // round and turned edges that cut it too, if any

    bool      Contains(const glm::vec2& pixel) const;
    glm::vec2 ToScreen(const glm::vec2& point) const {
        return ui::Through(toScreen, point);
    }
    glm::vec2 FromScreen(const glm::vec2& pixel) const {
        return ui::Through(glm::inverse(toScreen), pixel);
    }
    float Scale() const {
        return ui::ScaleAt(toScreen, size * 0.5f).x;
    }
};

class SceneUI {
   public:
    SceneUI();
    ~SceneUI();

    // Where the game's picture is in the window, in pixels: an editor shows it in a panel. The
    // whole window unless set. `resolution`: the picture's own size, if it is shown at another.
    void SetScreen(const Vector2& at, const Vector2& size,
                   const Vector2& resolution = Vector2(0.0f));

    std::vector<UINode> Layout(Scene& scene, const Vector2& screen) const;

    void Update(Scene& scene, float dt);             // the mouse, the keyboard, the events
    void Draw(Scene& scene);                         // on the framebuffer in use
    void Draw(Scene& scene, const Vector2& screen);  // for a screen of another size
    // An editor's view of that screen: its top left corner is at `at` in a picture of `size`.
    void Draw(Scene& scene, const Vector2& screen, const Vector2& at, float zoom,
              const Vector2& size);

    bool   PointerOver() const;  // the mouse is over something that takes it: the game should not
    Entity Hovered() const;
    Entity Dragged() const;  // the element the mouse drags (UIPointerEvent)
    Entity Focused() const;  // by the keyboard: the input field typed in, or the control chosen
    void   Focus(Entity entity);
    // Chooses a control in an element, as when the arrows come into it (UIFocusGroupComponent): for
    // a menu that opens. False if there is none.
    bool FocusIn(Scene& scene, Entity element);

    // Scrolls the areas an element is in, as little as needed, until it is seen with `margin`
    // around it. Done at the next Update or Draw, once all is laid out. Walking to a control does
    // it too.
    void Reveal(Entity entity, float margin = 0.0f);

    // What the last Update did with the keyboard and the gamepad. A game that reads them too leaves
    // alone what was used, or the Enter that ends a field also presses the button behind it.
    struct Used {
        bool confirm = false;  // Enter, or A
        bool move    = false;  // the arrows, the pad or the left stick chose or slid something
        bool typing  = false;  // a field had the keyboard, also if that Enter ended it
    };
    Used LastUsed() const;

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
