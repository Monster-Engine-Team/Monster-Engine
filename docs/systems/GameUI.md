# Game interface

Menus and HUDs made of entities, saved in the scene. Build them with the mouse in the editor's **UI** panel, or in code.

## In the editor

![A menu with a title and two buttons in the UI panel](../images/ui-panel.png)

1. Open the **UI** tab, beside the Viewport. *Add > Button*: a canvas is made with it.
2. Drag it. The handles resize, the knob turns. The size of the player's screen is in the corner.
3. *Anchors*, in the Inspector, hold it to a side or a corner of its parent, or stretch it.
4. Give the button an `action`, such as `play`. Play, and click it.

| Panel key | Does |
|-----------|------|
| Click again | Selects what is behind |
| Shift | One direction only; the same proportions when resizing |
| Ctrl | Without snapping |
| Arrows | One unit; with Shift, ten |
| Wheel, right button | Zoom, move the view |

Drop a picture from the Content Browser to add it. In the Hierarchy, drop near the edge of a line to change the order: the last one is drawn on top.

## Answer a button

A component on the button, or on anything above it, hears what the player does:

```cpp
#include "engine/ecs/Component.h"
#include "engine/ui/scene/SceneUI.h"

class MainMenu : public se::Component {
   public:
    void OnUIEvent(const se::UIEvent& event) override {
        if (event.action == "play") started = true;
        if (event.action == "volume") volume = event.value;  // a slider
        if (event.action == "name") name = event.text;       // an input field
    }
    bool        started = false;
    float       volume  = 1.0f;
    std::string name;
};
```

Something elsewhere in the scene hears it when it is the control's `target`. `show` and `hide` of a button open and close panels with no code.

## Change it from the game

```cpp
#include "engine/ui/scene/UIComponents.h"

health.GetComponent<se::UIImageComponent>().Fill = 0.75f;  // a bar
score.GetComponent<se::UITextComponent>().Text   = "120";
se::SceneUI::SetVisible(pauseMenu, true);
```

`GetScene()->GetUI().PointerOver()` tells that the mouse is over the interface: the game should not use that click.

Write to the components as above: nothing has to be told. The layout and the rectangles are kept between frames, and only what a change reaches is done again:

| Change | Done again |
|--------|------------|
| Color, text, picture, button under the mouse | That element's drawing |
| A text with `fitContent` | As its size |
| The corners of an element that cuts its children | The element and what is in it |
| Position, size, rotation, scale, opacity, scroll | The element and what is in it. In a layout or a scrolled area, all that is in that |
| Shown, hidden, added, removed, reordered | The parent and what is in it |
| Any of the last two, in a layout with `FitContent` | Also the list that one is in, and so on up |
| Size of the screen, a canvas | Everything |

An element with a component of the game's own is drawn again at every frame, as nobody knows what its `OnDrawUI` draws.

## Components

| Name | Type | Does |
|------|------|------|
| Canvas | `UICanvasComponent` | A screen. Lengths are pixels of its `referenceSize`; `navigation` lets arrows and gamepad walk it. |
| RectTransform | `UIRectComponent` | Place, size, turn, opacity |
| Image | `UIImageComponent` | Color, picture, round corners, border, 9-slice, `fill` for bars. `cutsChildren`: nothing in it is seen past its edges, round corners included |
| Text | `UITextComponent` | Any `.ttf`, UTF-8, wrapped. `fitContent`: the element is as tall as its text, in a list too; and as wide, when it does not wrap |
| Button, Slider, Toggle, InputField | `UIButtonComponent`... | Controls |
| Layout | `UILayoutComponent` | Children in a column, a row or a grid |
| ScrollView | `UIScrollComponent` | Shows a part of its children |

A turned element with its anchors apart is stretched along its own width and height. With `stretchTurned` on its RectTransform it is stretched towards where its parent grew: turned by 90 degrees, a wider parent makes it taller.

Edges that are round or turned cut up to four deep, one in another; past that, the outermost cut along upright rectangles.

## An element of your own

Any component on an element can draw. The editor shows it too.

```cpp
class Gauge : public se::Component {
   public:
    float value = 0.5f;

    void OnDrawUI(se::UIPainter& painter) override {
        const se::Vector2 size = painter.Size();
        painter.Box({0, 0}, size, {0.1f, 0.1f, 0.1f, 1.0f}, 8.0f);
        painter.Box({4, 4}, {(size.x - 8) * value, size.y - 8}, {0.9f, 0.6f, 0.2f, 1.0f}, 5.0f);
        painter.Text("Heat", {12, 6}, 22, {1, 1, 1, 1});
    }
};
```

It is called before `Awake` in the editor: use only its fields.

## In code

```cpp
se::Entity canvas = scene->CreateEntity("HUD");
canvas.AddComponent<se::UICanvasComponent>();

se::Entity score = scene->CreateEntity("Score");
score.SetParent(canvas);
auto& rect     = score.AddComponent<se::UIRectComponent>();
rect.AnchorMin = rect.AnchorMax = rect.Pivot = {1, 0};  // the top right corner
rect.Position  = {-40, 40};
score.AddComponent<se::UITextComponent>().Text = "0";
```

`scene->OnRender()` draws it. After `scene->OnRender(camera, aspect)`, call `scene->GetUI().Draw(*scene)`.

Headers: `engine/ui/scene/UIComponents.h`, `engine/ui/scene/SceneUI.h`.
