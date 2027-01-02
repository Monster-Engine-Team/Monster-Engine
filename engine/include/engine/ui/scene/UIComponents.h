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
    float BackgroundBlur = 0.0f;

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
    bool FitContent    = false;  // the element is as tall as its text, whatever its Size; and as
                                 // wide, when the text does not wrap

    bool operator==(const UITextComponent&) const = default;
};

// What the controls below share. Using one calls OnUIEvent on the components of its entity, of the
// entities above it, and of Target.
struct UIControlBase {
    bool        Interactable = true;
    std::string Action;  // a name of yours: UIEvent::action
    Entity      Target;

    bool operator==(const UIControlBase&) const = default;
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
    float   Speed = 60.0f;                 // a notch of the wheel
    Vector4 Bar{1.0f, 1.0f, 1.0f, 0.35f};  // no opacity: none is drawn

    Vector2 Offset{0.0f, 0.0f};
    Vector2 Content{0.0f, 0.0f};  // the size of what is in it, as of the last layout

    bool operator==(const UIScrollComponent&) const = default;
};

}  // namespace se
