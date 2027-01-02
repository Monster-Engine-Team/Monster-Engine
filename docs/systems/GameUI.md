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

## The mouse, on anything

`OnUIEvent` is for controls. `OnUIPointer` tells what the mouse does to any element that takes it, an image with `blocksMouse` too: over it, pressed, clicked with any button, clicked twice, dragged and dropped. A component hears it for its own element and for all that is in it, so one on the inventory hears every slot:

```cpp
#include "engine/ecs/Component.h"
#include "engine/ui/scene/SceneUI.h"
#include "engine/ui/scene/UIComponents.h"

class Inventory : public se::Component {
   public:
    void OnUIPointer(const se::UIPointerEvent& event) override {
        using Type   = se::UIPointerEvent::Type;
        using Button = se::UIPointerEvent::Button;
        if (event.type == Type::Click && event.button == Button::Right) menuOf = event.entity;
        if (event.type == Type::Drag && event.button == Button::Left) {
            se::Entity dragged = event.entity;
            auto&      rect    = dragged.GetComponent<se::UIRectComponent>();
            rect.Position      = rect.Position + event.move;
        }
        if (event.type == Type::Drop) from = event.other, to = event.entity;
    }
    se::Entity menuOf, from, to;
};
```

A drag starts after six pixels. An element that follows the mouse is under it, and would be what gets the `Drop`: turn off its `blocksMouse` from `DragStart` to `DragEnd`. Losing the mouse, such as when the cursor is locked, ends a drag without a `Drop`.

## The arrows and the gamepad

With `navigation` on the canvas, the arrows, the pad and the left stick go to the nearest control that way, and Enter or A uses it. A scrolled area follows. The stick only walks while the cursor is free.

| To | Use |
|----|-----|
| Choose where an arrow goes | Navigation on the control: `up`, `down`, `left`, `right`. One that is hidden or disabled is passed over |
| Keep the arrows in a list while there is more of it | FocusGroup on the list. `wrap`: past the last is the first. `closed`: they never leave, for a window over the others |
| Come back to where the player was | FocusGroup remembers; without `remember`, its `first` one |
| One line lit for mouse and keys | `hoverFocuses` on the canvas. `focusColor` is the line round the chosen one |

```cpp
auto& ui = GetScene()->GetUI();
se::SceneUI::SetVisible(menu, true);
ui.FocusIn(*GetScene(), menu);  // chooses a control in it
ui.Reveal(lastEntry, 20.0f);    // scrolls until it is seen, with 20 around it
```

The game sees the same keys. `ui.LastUsed()` tells what the last update did with them: `confirm`, `move` (only if something was chosen or slid, so an arrow with nowhere to go is the game's), `typing`. The Enter that ends a field has `confirm`, so it does not also open what is behind it.

## Looks by state

A control is, from the strongest to the weakest: Disabled, Pressed, Focused, Hovered, Selected (`selected`, set by you) or Normal. A Style component multiplies the color of its element and of all in it by one color for each. It follows the control it is on, or the closest one above it, so the icon and the label of a button have styles of their own:

```cpp
auto& style    = label.AddComponent<se::UIStyleComponent>();
style.Normal   = {1, 1, 1, 0.6f};
style.Focused  = {1, 0.8f, 0.4f, 1};
style.FadeTime = 0.15f;
```

For more than a color, `OnUIState(const se::UIStateEvent&)` tells a component that a control on its element, or under it, changed. `control.Now` has the state.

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
| Style | The drawing of the element and of what is in it |
| A text with `fitContent` | As its size |
| The corners of an element that cuts its children | The element and what is in it |
| Position, size, rotation, scale, opacity, tilt, scroll | The element and what is in it. In a layout or a scrolled area, all that is in that |
| Shown, hidden, added, removed, reordered | The parent and what is in it |
| Any of the last two, in a layout with `FitContent` | Also the list that one is in, and so on up |
| Size of the screen, a canvas | Everything |

An element with a component of the game's own is drawn again at every frame, as nobody knows what its `OnDrawUI` draws.

## Components

| Name | Type | Does |
|------|------|------|
| Canvas | `UICanvasComponent` | A screen. Lengths are pixels of its `referenceSize`; `navigation` lets arrows and gamepad walk it. |
| RectTransform | `UIRectComponent` | Place, size, turn, opacity |
| Tilt | `UITiltComponent` | Turns an element and all in it out of the screen, in perspective. `twoSided` off: gone when its back is seen |
| Image | `UIImageComponent` | Color, picture, round corners, border, 9-slice, `fill` for bars, a `part` of the picture, which may be mirrored. `cutsChildren`: nothing in it is seen past its edges, round corners included |
| Effects | `UIEffectsComponent` | For an image: blur of what is behind, shadow, glow, gradient, arc. See below |
| Text | `UITextComponent` | Any `.ttf`, UTF-8, wrapped; outline, soft shadow, `letterSpacing`. `colors`: `[#ff8844]Fire[/] sword` has two. `fitContent`: the element is as tall as its text, in a list too; and as wide, when it does not wrap. `rich`: marks for more than colors, see below |
| Button, Slider, Toggle, InputField | `UIButtonComponent`... | Controls |
| Layout | `UILayoutComponent` | Children in a column, a row or a grid |
| ScrollView | `UIScrollComponent` | Shows a part of its children. `fade`: they fade before an edge that hides more. `track`, `trackWidth`, `barWidth`, `barMargin`...: its bar. `OnUIScroll` tells that it moved |
| Style, Navigation, FocusGroup | `UIStyleComponent`... | See above |

A turned element with its anchors apart is stretched along its own width and height. With `stretchTurned` on its RectTransform it is stretched towards where its parent grew: turned by 90 degrees, a wider parent makes it taller.

Edges that are round or turned cut up to four deep, one in another; past that, the outermost cut along upright rectangles.

With `rich`, a text has these marks. `[/]` ends the last one that is open, and what is no mark stays as text:

| Mark | Does |
|------|------|
| `[#ff8844]Fire[/]` | Color; eight digits have opacity |
| `[s]done[/]`, `[u]here[/]` | Struck out, underlined |
| `[size=1.5]12[/]`, `[font=fonts/Bold.ttf]12[/]` | Larger, another font, on the same line of letters |
| `[img=ui/key_e.png]`, `[icon=ui/sword.png 1.4]` | A picture as tall as the letters, or 1.4 times that. `icon` takes the color of the text |

A card that turns has two faces in one element. Only the one that is seen takes clicks:

```cpp
front.AddComponent<se::UITiltComponent>() = {.Y = angle, .TwoSided = false};
back.AddComponent<se::UITiltComponent>()  = {.Y = angle + 180.0f, .TwoSided = false};
```

## Effects

An element with an Image may have an Effects component too:

| Look | Fields |
|------|--------|
| Frosted glass | `backgroundBlur`: what is behind, the game included, is blurred. Give the image's `color` little opacity: it goes over that |
| Shadow, glow | `shadowColor`, `shadowOffset`, `shadowBlur`, `shadowSpread`. Without an offset it is a glow. It has the shape of the element's rectangle, not of its picture, and is not seen through it |
| Gradient | `gradient` Linear or Radial, from the image's `color` at `gradientFrom` to `gradientColor` at `gradientTo`. Multiplies the picture |
| Round bar | On the image: `radius` of half its size, `borderWidth`, a `color` with no opacity. Here: `arcFrom`, `arcSweep`, `roundEnds` |
| Cooldown over an icon | `arcSweep` |
| Line on some sides | On the image: `borderWidth`. Here: `borderSides`, how much of it the left, top, right and bottom have |
| Any shape | `mask`: a picture whose opacity cuts the element, its blur and its shadow, and its children if it cuts them |
| Glass that ends | `gradient`, and `backgroundBlurEnd` 0: the blur goes away along it |

```cpp
auto& glass  = panel.GetComponent<se::UIImageComponent>();
glass.Color  = {0.05f, 0.06f, 0.08f, 0.5f};
glass.Radius = 12.0f;
panel.AddComponent<se::UIEffectsComponent>().BackgroundBlur = 16.0f;

auto& ring       = stamina.GetComponent<se::UIImageComponent>();  // 128 by 128
ring.Color       = {0, 0, 0, 0};
ring.Radius      = 64.0f;
ring.BorderWidth = 8.0f;
auto& arc        = stamina.AddComponent<se::UIEffectsComponent>();
arc.ArcSweep     = 360.0f * 0.75f;
arc.RoundEnds    = true;
```

A blur costs by the area it covers, at every frame, as the game behind it moves. Those side by side share one, so they do not show in each other. `SE_UI_BLUR=0` leaves it out.

A letter with an outline or a soft shadow is kept for each width of them: to animate one, animate its opacity. `opacity` fades every element on its own: where two of them overlap, the one behind shows through.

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
