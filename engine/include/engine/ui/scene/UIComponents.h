#pragma once
/**
 * UIComponents - a game's screens, made of entities.
 *
 * An entity with a UICanvasComponent is a screen. The entities under it that have a UIRectComponent
 * are its elements: what they show and do are the other components here, or a component of the
 * game's own (Component::OnDrawUI, Component::OnUIEvent). SceneUI.h lays them out and draws them.
 *
 * Lengths are in the canvas' units: pixels of a screen of ReferenceSize. x goes right, y goes down.
 */
#include <glm.hpp>
#include <string>

#include "Engine.h"
#include "engine/ecs/Entity.h"

namespace se {

// A screen. Everything under it is drawn over the scene.
struct UICanvasComponent {
    Vector2 ReferenceSize{1920.0f, 1080.0f};
    float   Match      = 0.5f;  // what keeps its size on another screen: 0 the width, 1 the height
    int     Order      = 0;     // a higher one is drawn over a lower one
    bool    Visible    = true;
    bool    Navigation = false;  // the arrows and Enter, or a gamepad, walk its controls
    // The control the mouse comes over is chosen as if walked to, and stays so when it leaves: a
    // menu then has one line lit, whatever the player holds.
    bool    HoverFocuses = false;
    Vector4 FocusColor{1.0f, 1.0f, 1.0f, 0.8f};  // the line round the chosen one; no opacity: none

    bool operator==(const UICanvasComponent&) const = default;
};

// Where an element is, in its parent. The anchors are two points of the parent, from (0, 0), its
// top left corner, to (1, 1): together they hold the element at a point, or stretch it.
struct UIRectComponent {
    Vector2 AnchorMin{0.5f, 0.5f}, AnchorMax{0.5f, 0.5f};
    Vector2 Pivot{0.5f, 0.5f};  // the point of the element that is placed, turned and scaled about
    Vector2 Position{0.0f, 0.0f};  // of the pivot, from the anchors
    Vector2 Size{200.0f, 60.0f};   // added to the distance between the anchors
    float   Rotation = 0.0f;       // degrees, clockwise
    Vector2 Scale{1.0f, 1.0f};
    float   Opacity = 1.0f;  // these two are its children's as well
    bool    Visible = true;
    // Apart anchors stretch the element before it is turned: a wider parent makes it wider, along
    // its own width, whichever way that points. With this they stretch it after: the side of it
    // that grows is the one that points to where the parent grew.
    bool StretchTurned = false;

    bool operator==(const UIRectComponent&) const = default;
};

// Turns an element out of the screen, in perspective, with all that is in it. About its pivot, and
// after its Rotation.
struct UITiltComponent {
    float X = 0.0f;  // degrees: its top goes away
    float Y = 0.0f;  // degrees: its right side goes away
    // From the eye to the screen: a smaller one bends it more. A part that comes closer than the
    // eye is not drawn: keep it above half the element's size.
    float Distance = 1200.0f;
    bool  TwoSided = true;  // without it, it is gone when its back is seen: the faces of a card

    bool operator==(const UITiltComponent&) const = default;
};

enum class UIImageFit { Stretch, Contain, Cover, Slice };
enum class UISide { Left, Right, Top, Bottom };

// A color, a picture, or both multiplied.
struct UIImageComponent {
    std::string File;
    Vector4     Color{1.0f, 1.0f, 1.0f, 1.0f};
    float       Radius      = 0.0f;  // of the corners
    float       BorderWidth = 0.0f;
    Vector4     BorderColor{1.0f, 1.0f, 1.0f, 1.0f};
    UIImageFit  Fit = UIImageFit::Stretch;
    Vector4     Slice{0.0f, 0.0f, 0.0f, 0.0f};  // Slice: the picture's left, top, right and bottom
                                                // edges, in its pixels, which are not stretched
    float  Fill         = 1.0f;                 // how much of it is drawn, for a bar
    UISide FillFrom     = UISide::Left;
    bool   BlocksMouse  = true;   // what is behind it, the game included, does not get the click
    bool   CutsChildren = false;  // nothing in it is seen past its edges, round corners included

    // The part of the picture that is used: its left, top, right and bottom, from 0 to 1. Left and
    // right, or top and bottom, the other way round mirror it.
    Vector4 Part{0.0f, 0.0f, 1.0f, 1.0f};
    float   SliceScale = 1.0f;  // Slice: how large a pixel of those edges is

    bool operator==(const UIImageComponent&) const = default;
};

enum class UIGradient { None, Linear, Radial };

// What few images need: an element with a UIImageComponent may have this too.
struct UIEffectsComponent {
    // The color of the image turns into GradientColor from one point of the element to another: (0,
    // 0) is its top left corner, (1, 1) the bottom right one. Radial: around From, out to To across
    // and down; a To that is beside From, or under it, makes a circle.
    UIGradient Gradient = UIGradient::None;
    Vector4    GradientColor{0.0f, 0.0f, 0.0f, 1.0f};
    Vector2    GradientFrom{0.5f, 0.0f}, GradientTo{0.5f, 1.0f};

    // Only a part of a turn around its middle, in degrees, clockwise from the top: a cooldown, or,
    // for an image with a border and no color, a round bar. Not for Slice.
    float ArcFrom = 0.0f, ArcSweep = 360.0f;
    bool  RoundEnds = false;  // of a round bar

    // What is behind it, the game included, is blurred: how far, as in CSS. The image
    // goes over that: give its color little opacity.
    float BackgroundBlur    = 0.0f;
    float BackgroundBlurEnd = 1.0f;  // how much of that is left where the gradient ends

    // Of the image's border: how much of BorderWidth the left, top, right and bottom line have.
    Vector4 BorderSides{1.0f, 1.0f, 1.0f, 1.0f};

    // A picture stretched over the element. Where it has no opacity nothing of the element is seen,
    // its blur and its shadow included, nor what is in it if it cuts its children. Of several in
    // one another, only the innermost counts.
    std::string Mask;

    // Of its rectangle, and never seen through it. Without an offset, a glow.
    Vector4 ShadowColor{0.0f, 0.0f, 0.0f, 0.0f};
    Vector2 ShadowOffset{0.0f, 8.0f};
    float   ShadowBlur   = 24.0f;
    float   ShadowSpread = 0.0f;  // larger than the element by this much on each side

    bool operator==(const UIEffectsComponent&) const = default;
};

enum class UIAlign { Start, Center, End };

struct UITextComponent {
    std::string Text = "Text";
    std::string Font;  // a .ttf or .otf file; empty for the engine's
    float       FontSize = 32.0f;
    Vector4     Color{1.0f, 1.0f, 1.0f, 1.0f};
    UIAlign     Align = UIAlign::Center, VerticalAlign = UIAlign::Center;
    bool        Wrap          = true;
    float       LineSpacing   = 1.0f;
    float       LetterSpacing = 0.0f;  // more room between letters, as a part of FontSize
    Vector4     ShadowColor{0.0f, 0.0f, 0.0f, 0.0f};
    Vector2     ShadowOffset{2.0f, 2.0f};
    float       ShadowBlur   = 0.0f;
    float       OutlineWidth = 0.0f;  // around the letters, not over them
    Vector4     OutlineColor{0.0f, 0.0f, 0.0f, 1.0f};
    bool        Colors = false;  // "[#ff8844]Fire[/] sword": a part of the text in another color
    // Colors, and more marks. [/] ends the last one that is open.
    //   [s]struck out[/]  [u]underlined[/]  [size=1.5]larger[/]  [font=file.ttf]another[/]
    //   [img=key.png]     a picture as tall as the letters; [img=key.png 1.4] is larger
    //   [icon=key.png]    the same, in the color of the text
    bool Rich       = false;
    bool FitContent = false;  // the element is as tall as its text, whatever its Size; and as
                              // wide, when the text does not wrap

    bool operator==(const UITextComponent&) const = default;
};

// The first of these that is true, from the last one up; Hovered goes before Selected.
enum class UIControlState { Normal, Selected, Hovered, Focused, Pressed, Disabled };

// What the controls below share. Using one calls OnUIEvent on the components of its entity, of the
// entities above it, and of Target.
struct UIControlBase {
    bool        Interactable = true;
    std::string Action;  // a name of yours: UIEvent::action
    Entity      Target;
    bool        Selected = false;  // yours to set: the open tab, the weapon in hand

    UIControlState Now = UIControlState::Normal;  // as of the last update

    bool operator==(const UIControlBase&) const = default;
};

// Multiplies the color of an element and of all that is in it, by the state of the control that it
// is, or else the closest one it is in. On the button for the whole line, and on an icon or a label
// in it for what only that one does.
struct UIStyleComponent {
    Vector4 Normal{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4 Selected{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4 Hovered{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4 Focused{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4 Pressed{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4 Disabled{1.0f, 1.0f, 1.0f, 0.4f};
    float   FadeTime = 0.08f;  // seconds from one to another

    Vector4 Tint{-1.0f, 0.0f, 0.0f, 0.0f};  // now; -1 before the first frame

    bool operator==(const UIStyleComponent&) const = default;
};

// On a control: where the arrows go from it. Without one, to the nearest control that way. One that
// is hidden or cannot be used is passed over, to its own neighbor.
struct UINavigationComponent {
    Entity Up, Down, Left, Right;
};

// On an element that holds controls: the arrows stay among them while there is one that way.
struct UIFocusGroupComponent {
    Entity First;             // the one chosen when the arrows come in; empty: the nearest
    bool   Remember = true;   // the one that was chosen when they left, once there is one
    bool   Wrap     = false;  // past the last one is the first
    bool   Closed   = false;  // the arrows never leave: a window over the others

    Entity Last;  // chosen in it
};

// Tints the entity's image. Show and Hide make simple menus without code.
struct UIButtonComponent : UIControlBase {
    Vector4 Normal{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4 Hovered{0.85f, 0.85f, 0.85f, 1.0f};
    Vector4 Pressed{0.65f, 0.65f, 0.65f, 1.0f};
    Vector4 Disabled{0.5f, 0.5f, 0.5f, 0.6f};
    float   FadeTime = 0.08f;  // seconds from one to another
    Entity  Show, Hide;        // made visible and hidden by a click

    Vector4 Tint{-1.0f, 0.0f, 0.0f, 0.0f};  // now; -1 before the first frame

    bool operator==(const UIButtonComponent&) const = default;
};

struct UISliderComponent : UIControlBase {
    float   Value = 0.5f, Min = 0.0f, Max = 1.0f;
    bool    Whole     = false;  // whole numbers only
    float   Thickness = 10.0f, HandleSize = 28.0f;
    Vector4 Background{0.16f, 0.17f, 0.20f, 1.0f};
    Vector4 Fill{0.96f, 0.65f, 0.14f, 1.0f};
    Vector4 Handle{1.0f, 1.0f, 1.0f, 1.0f};

    bool operator==(const UISliderComponent&) const = default;
};

enum class UIToggleLook { Box, Switch };

struct UIToggleComponent : UIControlBase {
    bool         On   = false;
    UIToggleLook Look = UIToggleLook::Box;
    Vector4      Background{0.16f, 0.17f, 0.20f, 1.0f};
    Vector4      Mark{0.96f, 0.65f, 0.14f, 1.0f};

    bool operator==(const UIToggleComponent&) const = default;
};

struct UIInputFieldComponent : UIControlBase {
    std::string Text, Placeholder = "Type here";
    int         Limit    = 0;  // in characters; 0 for none
    bool        Password = false;
    std::string Font;
    float       FontSize = 28.0f;
    Vector4     Color{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4     PlaceholderColor{1.0f, 1.0f, 1.0f, 0.4f};
    float       Padding = 14.0f;

    int   Caret = 0;  // in bytes of Text
    float Blink = 0.0f;

    bool operator==(const UIInputFieldComponent&) const = default;
};

enum class UIDirection { Vertical, Horizontal, Grid };
enum class UICrossAlign { Start, Center, End, Stretch };

// Places the element's children one after another. Their anchors and positions are not used.
struct UILayoutComponent {
    UIDirection  Direction = UIDirection::Vertical;
    Vector4      Padding{0.0f, 0.0f, 0.0f, 0.0f};  // left, top, right, bottom
    float        Spacing    = 10.0f;
    UIAlign      Align      = UIAlign::Start;         // along the direction
    UICrossAlign CrossAlign = UICrossAlign::Stretch;  // across it
    Vector2      CellSize{120.0f, 120.0f};            // Grid: every child's size
    bool         FitContent = false;  // the element is as long as its children, whatever its Size

    bool operator==(const UILayoutComponent&) const = default;
};

// Shows a part of its children, which may be larger than it, and scrolls. They are cut at its
// edges, and at the round corners of its UIImageComponent.
struct UIScrollComponent {
    bool    Vertical = true, Horizontal = false;
    float   Speed = 60.0f;                  // a notch of the wheel
    Vector4 Bar{1.0f, 1.0f, 1.0f, 0.35f};   // no opacity: none is drawn
    Vector4 Track{0.0f, 0.0f, 0.0f, 0.0f};  // what the bar moves along
    float   TrackWidth = 0.0f;              // 0: as wide as the bar
    float   BarWidth = 6.0f, BarRadius = 3.0f;
    float   BarMargin = 4.0f;   // from the side it is at; below 0, outside
    float   BarEnds   = 0.0f;   // room before and after the track
    float   BarLeast  = 24.0f;  // the bar is never shorter
    float   BarMost   = 0.0f;   // nor longer; 0: no limit
    // What is in it fades over this length before an edge that hides more of it.
    float Fade = 0.0f;

    Vector2 Offset{0.0f, 0.0f};
    Vector2 Content{0.0f, 0.0f};  // the size of what is in it, as of the last layout

    bool operator==(const UIScrollComponent&) const = default;
};

}  // namespace se
