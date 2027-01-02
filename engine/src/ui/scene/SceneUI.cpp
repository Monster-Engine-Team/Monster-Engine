#include "engine/ui/scene/SceneUI.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <tuple>
#include <unordered_map>

#include "engine/Application.h"
#include "engine/core/Project.h"
#include "engine/ecs/Component.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/ScriptComponent.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/input/InputManager.h"
#include "engine/ui/native/font/UIFont.h"
#include "engine/ui/native/font/UIFontManager.h"
#include "engine/ui/native/render/UICanvas2D.h"
#include "engine/ui/native/render/UIRetainedMesh.h"
#include "engine/ui/scene/UIComponents.h"

namespace se {
namespace {

using glm::mat3;
using glm::vec2;
using glm::vec3;
using glm::vec4;

std::unique_ptr<ui::UICanvas2D> g_canvas;
uint32_t g_pictures = 0;  // another number once the image files are read again

// Of every scene drawn. One that only this list still holds is let go at the next draw, where there
// is a graphics context to do it in.
std::vector<std::shared_ptr<ui::UIRetainedMesh>> g_meshes;

ui::UICanvas2D& Canvas() {
    if (!g_canvas) g_canvas = std::make_unique<ui::UICanvas2D>();
    return *g_canvas;
}

mat3 Move(const vec2& by) {
    mat3 m(1.0f);
    m[2] = {by, 1.0f};
    return m;
}

template <typename T>
T* Find(Entity entity) {
    return entity.IsValid() ? entity.GetScene()->GetRegistry().try_get<T>(entity.GetHandle())
                            : nullptr;
}

bool Alive(Scene& scene, Entity entity) {
    return entity.IsValid() && entity.GetScene() == &scene &&
           scene.GetRegistry().valid(entity.GetHandle());
}

// The control an entity is, if any. Its values are the component's own.
UIControlBase* ControlOf(Entity entity) {
    if (auto* c = Find<UIButtonComponent>(entity)) return c;
    if (auto* c = Find<UISliderComponent>(entity)) return c;
    if (auto* c = Find<UIToggleComponent>(entity)) return c;
    if (auto* c = Find<UIInputFieldComponent>(entity)) return c;
    return nullptr;
}

float SliderPart(const UISliderComponent& s) {
    return s.Max > s.Min ? glm::clamp((s.Value - s.Min) / (s.Max - s.Min), 0.0f, 1.0f) : 0.0f;
}

// ---- text

uint32_t FontId(const std::string& file) {
    auto& fonts = ui::UIFontManager::Get();
    if (!fonts.IsInitialized()) fonts.Initialize();
    return file.empty() ? 0 : fonts.RegisterFont(file);
}

// Letters are made at the size they have on the screen.
struct Letters {
    std::shared_ptr<ui::UIFont> font;
    uint32_t                    id     = 0;
    float                       pixels = 0.0f, unit = 1.0f;  // of one pixel, in the canvas' units
    float                       spacing = 0.0f;              // between two letters, in those units

    Letters(const std::string& file, float size, float scale, float spaced = 0.0f)
        : id(FontId(file)), spacing(spaced * size) {
        pixels = std::clamp(std::round(size * scale), 1.0f, 256.0f);
        unit   = size / pixels;
        font   = ui::UIFontManager::Get().GetFont(id, pixels);
    }
    float Width(const std::string& text) const {
        if (!font) return 0.0f;
        const float width = font->MeasureWidth(text) * unit;
        return spacing == 0.0f ? width : width + spacing * std::max(Count(text) - 1.0f, 0.0f);
    }
    static float Count(const std::string& text) {
        return static_cast<float>(std::count_if(text.begin(), text.end(), [](char c) {
            return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
        }));
    }
    float Height() const {
        return font ? font->GetLineHeight() * unit : 0.0f;
    }
};

std::vector<std::string> Lines(const Letters& letters, const std::string& text, float width,
                               bool wrap) {
    std::vector<std::string> lines;
    for (size_t from = 0; from <= text.size();) {
        const size_t end = std::min(text.find('\n', from), text.size());
        std::string  line;
        for (size_t at = from; wrap && at < end;) {
            // A word, with the spaces before it.
            size_t stop            = text.find_first_not_of(' ', at);
            stop                   = std::min(text.find(' ', std::min(stop, end)), end);
            const std::string word = text.substr(at, stop - at);
            if (!line.empty() && letters.Width(line + word) > width + 0.5f) {
                lines.push_back(std::move(line));
                line = word.substr(std::min(word.find_first_not_of(' '), word.size()));
            } else {
                line += word;
            }
            at = stop;
        }
        lines.push_back(wrap ? line : text.substr(from, end - from));
        from = end + 1;
    }
    return lines;
}

// A text without the marks of its colors, and where each of them starts in it.
struct Colored {
    struct Run {
        size_t from = 0;
        vec4   color{1.0f};
    };
    std::string      text;
    std::vector<Run> runs;
};

// What is not a mark stays in the text as it is.
Colored ReadColors(const std::string& marked, const vec4& color) {
    Colored out;
    for (size_t at = 0; at < marked.size();) {
        if (marked.compare(at, 3, "[/]") == 0) {
            out.runs.push_back({out.text.size(), color});
            at += 3;
            continue;
        }
        const size_t digits = marked.compare(at, 2, "[#") == 0
                                  ? std::min(marked.find(']', at), marked.size()) - at - 2
                                  : 0;
        uint32_t     value  = 0;
        const char*  first  = marked.data() + at + 2;
        if ((digits == 6 || digits == 8) &&
            std::from_chars(first, first + digits, value, 16).ptr == first + digits) {
            if (digits == 6) value = value << 8 | 0xFF;
            out.runs.push_back({out.text.size(), vec4(value >> 24, value >> 16 & 255,
                                                      value >> 8 & 255, value & 255) /
                                                     255.0f * vec4(1.0f, 1.0f, 1.0f, color.a)});
            at += digits + 3;
            continue;
        }
        out.text += marked[at++];
    }
    return out;
}

struct Written {
    std::vector<std::string> lines;
    vec2                     size{0.0f};
    float                    step = 0.0f;  // from one line to the next
};

Written Write(const Letters& letters, const UITextComponent& text, float width) {
    Written w;
    w.lines = Lines(letters, text.Colors ? ReadColors(text.Text, text.Color).text : text.Text,
                    width, text.Wrap);
    w.step  = letters.Height() * text.LineSpacing;
    for (const auto& line : w.lines) w.size.x = std::max(w.size.x, letters.Width(line));
    w.size.y = w.step * static_cast<float>(w.lines.size() - 1) + letters.Height();
    return w;
}

// The size of a text. A layout asks for the same one many times, so what was measured is kept.
vec2 Measured(const UITextComponent& text, float width, float scale) {
    struct Asked {
        std::string text, font;
        float       size, pixels, width, spacing, letterSpacing;
        bool        colors;
        bool        operator==(const Asked&) const = default;
    };
    struct Hash {
        size_t operator()(const Asked& a) const {
            size_t hash = std::hash<std::string>{}(a.text);
            for (const float part : {a.size, a.pixels, a.width, a.letterSpacing})
                hash = hash * 31 + std::hash<float>{}(part);
            return hash;
        }
    };
    constexpr size_t                             kMost = 4096;
    static std::unordered_map<Asked, vec2, Hash> known;
    const Letters letters(text.Font, std::max(1.0f, text.FontSize), scale, text.LetterSpacing);
    if (!letters.font) return vec2(0.0f);
    Asked asked{text.Text,
                text.Font,
                text.FontSize,
                letters.pixels,
                text.Wrap ? width : -1.0f,
                text.LineSpacing,
                text.LetterSpacing,
                text.Colors};
    if (const auto it = known.find(asked); it != known.end()) return it->second;
    if (known.size() >= kMost) known.clear();
    return known[std::move(asked)] = Write(letters, text, width).size;
}

// ---- cuts

// What is in this element is not seen past its edges.
bool CutsChildren(Entity entity) {
    const auto* image = Find<UIImageComponent>(entity);
    return (image && image->CutsChildren) || Find<UIScrollComponent>(entity);
}

// What cuts the children of an element that cuts them: what cuts itself, and its own edges. Those
// of an upright one with square corners are left to its `clip`.
ui::UICutsPtr CutsIn(const UINode& node) {
    static const bool on = [] {
        const char* value = std::getenv("SE_UI_CUTS");
        return !value || value[0] != '0';
    }();
    const auto* image  = Find<UIImageComponent>(node.entity);
    const float radius = image ? std::max(image->Radius, 0.0f) : 0.0f;
    const vec2  right = node.toScreen[0], down = node.toScreen[1];
    const bool  upright = std::abs(right.y) < 1e-4f && std::abs(down.x) < 1e-4f;
    if (!on || (radius == 0.0f && upright) || std::abs(glm::determinant(node.toScreen)) < 1e-9f)
        return node.cuts;

    auto cuts = std::make_shared<ui::UICuts>();
    if (node.cuts) {
        *cuts = *node.cuts;
        if (cuts->count ==
            ui::UICuts::kMost) {  // the outermost one goes: its upright rectangle still cuts
            std::move(cuts->rows.begin() + 2, cuts->rows.end(), cuts->rows.begin());
            std::move(cuts->corners.begin() + 1, cuts->corners.end(), cuts->corners.begin());
            --cuts->count;
        }
    }
    const mat3 from  = glm::inverse(node.toScreen);
    const vec2 scale = {glm::length(right), glm::length(down)}, half = node.size * scale * 0.5f;
    const auto at = static_cast<size_t>(cuts->count++);
    for (int axis : {0, 1})
        cuts->rows[at * 2 + static_cast<size_t>(axis)] = {
            vec3(from[0][axis], from[1][axis], from[2][axis] - node.size[axis] * 0.5f) *
                scale[axis],
            half[axis]};
    cuts->corners[at].x = std::min(radius * std::min(scale.x, scale.y), std::min(half.x, half.y));
    return cuts;
}

// The same edges, in a view of the screen that is moved and zoomed.
ui::UICutsPtr Viewed(const ui::UICutsPtr& cuts, const vec2& at, float zoom) {
    if (!cuts || (at == vec2(0.0f) && zoom == 1.0f)) return cuts;
    auto seen = std::make_shared<ui::UICuts>(*cuts);
    for (vec4& row : seen->rows) row.z = row.z * zoom - glm::dot(vec2(row), at), row.w *= zoom;
    for (vec4& corner : seen->corners) corner *= zoom;
    return seen;
}

// ---- layout

class Builder {
   public:
    Builder(Scene& scene, const vec2& screen) : scene_(scene), screen_(screen) {}

    // The screens that are shown, in the order they are drawn.
    std::vector<std::pair<Entity, UICanvasComponent>> Screens() const {
        std::vector<std::pair<Entity, UICanvasComponent>> canvases;
        for (const auto handle : scene_.GetRegistry().view<UICanvasComponent>()) {
            const Entity entity(handle, &scene_);
            bool         inner = false;  // (a canvas in a canvas is one of its elements)
            for (Entity e = entity.GetParent(); e.IsValid() && !inner; e = e.GetParent())
                inner = Find<UICanvasComponent>(e) != nullptr;
            const auto& canvas = *Find<UICanvasComponent>(entity);
            if (!inner && canvas.Visible) canvases.push_back({entity, canvas});
        }
        std::sort(canvases.begin(), canvases.end(), [](const auto& a, const auto& b) {
            return a.second.Order != b.second.Order ? a.second.Order < b.second.Order
                                                    : Scene::ComesBefore(a.first, b.first);
        });
        return canvases;
    }

    std::vector<UINode> Run(const std::vector<std::pair<Entity, UICanvasComponent>>& canvases) {
        for (const auto& [entity, canvas] : canvases) {
            const vec2  wanted = glm::max(vec2(canvas.ReferenceSize), vec2(1.0f));
            const vec2  ratio  = glm::log2(glm::max(screen_, vec2(1.0f)) / wanted);
            const float scale =
                std::exp2(glm::mix(ratio.x, ratio.y, glm::clamp(canvas.Match, 0.0f, 1.0f)));
            UINode node;
            node.entity      = entity;
            node.size        = screen_ / scale;
            node.toScreen    = mat3(scale);
            node.toScreen[2] = {0.0f, 0.0f, 1.0f};
            node.clip        = {0.0f, 0.0f, screen_.x, screen_.y};
            Add(node);
        }
        return std::move(nodes_);
    }

    // One element of a laid out list again, with all that is in it. In what it returns the places
    // count from that element, but for its own parent.
    std::vector<UINode> Again(const std::vector<UINode>& nodes, int index) {
        UINode node = nodes[static_cast<size_t>(index)];
        if (node.parent >= 0) {
            const UINode& parent = nodes[static_cast<size_t>(node.parent)];
            if (!Arranges(parent.entity))
                node = Child(parent, node.parent, Inside(parent), node.entity);
        }
        Add(node);
        return std::move(nodes_);
    }

    // Where its children are depends on more than each one's rectangle.
    static bool Arranges(Entity entity) {
        return Find<UILayoutComponent>(entity) || Find<UIScrollComponent>(entity);
    }

   private:
    struct Slot {
        vec2 at, size;
    };

    static bool Shown(Entity entity) {
        const auto* rect = Find<UIRectComponent>(entity);
        return !rect || rect->Visible;
    }

    std::vector<Entity> Members(Entity entity) const {
        std::vector<Entity> all;
        for (Entity child : entity.GetChildren())
            if (Shown(child) && Find<UIRectComponent>(child)) all.push_back(child);
        return all;
    }

    static int Columns(const UILayoutComponent& layout, float width) {
        const float room = width - layout.Padding.x - layout.Padding.z + layout.Spacing;
        return std::max(
            1, static_cast<int>(room / std::max(1.0f, layout.CellSize.x + layout.Spacing) + 1e-3f));
    }

    // The size an element asks of the layout it is in. `scale`: of that layout, on the screen.
    // `width`: what the layout gives it; below 0, the element has its own.
    vec2 Wanted(Entity entity, float width, float scale) const {
        const auto& rect = *Find<UIRectComponent>(entity);
        vec2        size = rect.Size;
        if (width >= 0.0f) size.x = width;
        Fit(entity, size, scale * std::abs(rect.Scale.x));
        return size;
    }

    // The width that a column gives to each of its elements, or -1.
    static float Given(const UILayoutComponent& layout, float width) {
        if (layout.Direction != UIDirection::Vertical || layout.CrossAlign != UICrossAlign::Stretch)
            return -1.0f;
        return std::max(0.0f, width - layout.Padding.x - layout.Padding.z);
    }

    // With FitContent a text is as tall as its lines, and a layout as long as what is in it.
    void Fit(Entity entity, vec2& size, float scale) const {
        if (const auto* text = Find<UITextComponent>(entity); text && text->FitContent) {
            const vec2 fit = Measured(*text, size.x, scale);
            size           = {text->Wrap ? size.x : fit.x, fit.y};
        }
        const auto* layout = Find<UILayoutComponent>(entity);
        if (!layout || !layout->FitContent) return;
        const int   axis    = layout->Direction == UIDirection::Horizontal ? 0 : 1;
        const vec4  pad     = layout->Padding;
        const float around  = axis == 0 ? pad.x + pad.z : pad.y + pad.w;
        const auto  members = Members(entity);
        size[axis]          = around + Length(*layout, members, size.x, scale);
    }

    float Length(const UILayoutComponent& layout, const std::vector<Entity>& members, float width,
                 float scale) const {
        if (members.empty()) return 0.0f;
        const auto count = static_cast<int>(members.size());
        if (layout.Direction == UIDirection::Grid) {
            const int columns = Columns(layout, width), rows = (count + columns - 1) / columns;
            return static_cast<float>(rows) * (layout.CellSize.y + layout.Spacing) - layout.Spacing;
        }
        const int axis = layout.Direction == UIDirection::Horizontal ? 0 : 1;
        float     sum  = layout.Spacing * static_cast<float>(count - 1);
        for (Entity member : members) sum += Wanted(member, Given(layout, width), scale)[axis];
        return sum;
    }

    std::vector<Slot> Slots(const UILayoutComponent& layout, const std::vector<Entity>& members,
                            const vec2& size, float scale) const {
        std::vector<Slot> slots;
        const vec4        pad  = layout.Padding;
        const vec2        from = {pad.x, pad.y},
                   room        = glm::max(size - from - vec2(pad.z, pad.w), vec2(0.0f));
        const float factor     = static_cast<float>(layout.Align) * 0.5f;
        if (layout.Direction == UIDirection::Grid) {
            const int   columns = Columns(layout, size.x);
            const vec2  cell    = layout.CellSize;
            const float wide =
                static_cast<float>(columns) * (cell.x + layout.Spacing) - layout.Spacing;
            const float start = std::max(0.0f, room.x - wide) * factor;
            for (size_t i = 0; i < members.size(); ++i) {
                const int k = static_cast<int>(i);
                slots.push_back({from + vec2(start, 0.0f) +
                                     vec2(k % columns, k / columns) * (cell + layout.Spacing),
                                 cell});
            }
            return slots;
        }
        const int axis = layout.Direction == UIDirection::Horizontal ? 0 : 1, other = 1 - axis;
        // What does not fit runs over the end, never the start.
        float at = from[axis] +
                   std::max(0.0f, room[axis] - Length(layout, members, size.x, scale)) * factor;
        for (Entity member : members) {
            Slot slot{from, Wanted(member, Given(layout, size.x), scale)};
            if (layout.CrossAlign == UICrossAlign::Stretch) {
                slot.size[other] = room[other];
            } else {
                slot.at[other] +=
                    (room[other] - slot.size[other]) * static_cast<float>(layout.CrossAlign) * 0.5f;
            }
            slot.at[axis] = at;
            at += slot.size[axis] + layout.Spacing;
            slots.push_back(slot);
        }
        return slots;
    }

    void Add(const UINode& node) {
        const int index = static_cast<int>(nodes_.size());
        nodes_.push_back(node);
        Children(index);
        nodes_[static_cast<size_t>(index)].end = static_cast<int>(nodes_.size());
    }

    // Where the children of an element are, and what cuts them.
    struct Room {
        mat3          place;
        vec4          clip;
        ui::UICutsPtr cuts;
    };

    static Room Inside(const UINode& parent) {
        Room room{parent.toScreen, parent.clip, parent.cuts};
        if (const auto* scroll = Find<UIScrollComponent>(parent.entity))
            room.place = room.place * Move(-vec2(scroll->Offset));
        if (CutsChildren(parent.entity)) {
            vec2 low(1e9f), high(-1e9f);
            for (int i = 0; i < 4; ++i) {
                const vec2 corner = parent.ToScreen(parent.size * vec2(i & 1, i >> 1));
                low = glm::min(low, corner), high = glm::max(high, corner);
            }
            room.clip = {glm::max(vec2(room.clip), low),
                         glm::min(vec2(room.clip.z, room.clip.w), high)};
            room.cuts = CutsIn(parent);
        }
        return room;
    }

    // `slot`: where a layout puts it. `content` grows to hold it.
    UINode Child(const UINode& parent, int index, const Room& room, Entity child,
                 const Slot* slot = nullptr, vec2* content = nullptr) const {
        UINode node;
        node.entity      = child;
        node.parent      = index;
        node.clip        = room.clip;
        node.cuts        = room.cuts;
        node.opacity     = parent.opacity;
        const auto* rect = Find<UIRectComponent>(child);
        if (!rect) {  // (an entity that only holds others)
            node.size = parent.size, node.toScreen = room.place;
            return node;
        }
        const float angle = glm::radians(rect->Rotation), c = std::cos(angle), s = std::sin(angle);
        const vec2  pivot = rect->Pivot;
        vec2        at;  // of the pivot
        if (slot) {
            node.size = slot->size, at = slot->at + slot->size * pivot;
            node.inLayout = true;
        } else {
            const vec2 low = rect->AnchorMin, high = rect->AnchorMax;
            vec2       stretch = (high - low) * parent.size;
            if (rect->StretchTurned)
                stretch = {std::abs(c) * stretch.x + std::abs(s) * stretch.y,
                           std::abs(s) * stretch.x + std::abs(c) * stretch.y};
            node.size = glm::max(stretch + vec2(rect->Size), vec2(0.0f));
            Fit(child, node.size, parent.Scale() * std::abs(rect->Scale.x));
            at = glm::mix(low, high, pivot) * parent.size + vec2(rect->Position);
        }
        if (content) *content = glm::max(*content, at + node.size * (1.0f - pivot));
        mat3 turn(1.0f);
        turn[0]       = {c * rect->Scale.x, s * rect->Scale.x, 0.0f};
        turn[1]       = {-s * rect->Scale.y, c * rect->Scale.y, 0.0f};
        node.toScreen = room.place * Move(at) * turn * Move(-node.size * pivot);
        node.opacity *= glm::clamp(rect->Opacity, 0.0f, 1.0f);
        return node;
    }

    void Children(int index) {
        const UINode parent = nodes_[static_cast<size_t>(index)];  // (the list grows)
        const Room   room   = Inside(parent);
        auto*        scroll = Find<UIScrollComponent>(parent.entity);

        std::vector<Slot> slots;
        const auto*       layout = Find<UILayoutComponent>(parent.entity);
        if (layout) slots = Slots(*layout, Members(parent.entity), parent.size, parent.Scale());

        vec2   content(0.0f);
        size_t next = 0;
        for (Entity child : parent.entity.GetChildren()) {
            if (!Shown(child)) continue;
            const Slot* slot = layout && Find<UIRectComponent>(child) ? &slots[next++] : nullptr;
            Add(Child(parent, index, room, child, slot, &content));
        }
        if (scroll) {
            if (layout) content += vec2(layout->Padding.z, layout->Padding.w);
            scroll->Content = content;
        }
    }

    Scene&              scene_;
    vec2                screen_;
    std::vector<UINode> nodes_;
};

// ---- what is kept between frames

// The values an element was last laid out and drawn with. The game writes to the components without
// telling anyone: a change is found by comparing them.
struct Seen {
    template <typename T>
    using Maybe = std::optional<T>;

    Maybe<UIRectComponent>  rect;
    Maybe<UIImageComponent> image;
    Maybe<UITextComponent>  text;
    struct Rest {  // what few elements have
        Maybe<UIEffectsComponent>    effects;
        Maybe<UIButtonComponent>     button;
        Maybe<UISliderComponent>     slider;
        Maybe<UIToggleComponent>     toggle;
        Maybe<UIInputFieldComponent> field;
        Maybe<UILayoutComponent>     layout;
        Maybe<UIScrollComponent>     scroll;
    };
    std::unique_ptr<Rest> rest;

    bool                     redraw = true;
    ui::UIRetainedMesh::Part part, bar;  // the element's, and its scroll bars'

    bool Control() const {
        return rest && (rest->button || rest->slider || rest->toggle || rest->field);
    }
    bool Scrolls() const {
        return rest && rest->scroll;
    }
    bool TakesMouse() const {
        return Control() || Scrolls() || (image && image->BlocksMouse);
    }
};

// True if it changed, and then `seen` has the new value.
template <typename T>
bool Changed(const T* now, std::optional<T>& seen) {
    if (!now) {
        if (!seen) return false;
        seen.reset();
        return true;
    }
    if (seen && *seen == *now) return false;
    seen = *now;
    return true;
}

// A scene's components by type, looked up once and not for every element.
class Components {
   public:
    explicit Components(Scene& scene) {
        std::apply([&](auto*&... all) { ((all = &Of(scene, all)), ...); }, all_);
    }
    template <typename T>
    const T* Find(entt::entity entity) const {
        const auto& of = *std::get<entt::storage_for_t<T>*>(all_);
        return of.contains(entity) ? &of.get(entity) : nullptr;
    }

   private:
    template <typename Storage>
    static Storage& Of(Scene& scene, Storage*) {
        return scene.GetRegistry().storage<typename Storage::value_type>();
    }
    template <typename... T>
    using Pointers = std::tuple<entt::storage_for_t<T>*...>;

    Pointers<UIRectComponent, UIImageComponent, UITextComponent, UIEffectsComponent,
             UIButtonComponent, UISliderComponent, UIToggleComponent, UIInputFieldComponent,
             UILayoutComponent, UIScrollComponent, ScriptComponent, RelationshipComponent>
        all_;
};

// The elements of a scene, laid out. Sync brings them up to date: only what a change reaches is
// laid out again, and marked to be drawn again.
//
//   what changed                                  laid out again
//   a color, a text, a picture                    nothing
//   a text with FitContent                        as if its rectangle changed
//   the corners of an element that cuts           it and what is in it
//   the rectangle of an element                   it and what is in it; in a layout or a scrolled
//                                                 area, all that is in that
//   a child that came, went, was shown or hidden  the parent and what is in it
//   any of these in a layout with FitContent      as if that one's rectangle changed too
//   the size of the screen, a canvas              everything
class KeptTree {
   public:
    const std::vector<UINode>& Nodes() const {
        return nodes_;
    }
    std::vector<Seen>& Elements() {
        return seen_;
    }
    // Elements came, went or changed places since the last call.
    bool TakeReordered() {
        return std::exchange(reordered_, false);
    }

    void Sync(Scene& scene, const vec2& screen) {
        static const bool kept = [] {
            const char* value = std::getenv("SE_UI_RETAINED");
            return !value || value[0] != '0';
        }();
        Builder          builder(scene, screen);
        const Components components(scene);
        auto             canvases = builder.Screens();
        if (!kept || &scene != scene_ || screen != screen_ || canvases != canvases_) {
            if (!kept || &scene != scene_) nodes_.clear(), seen_.clear();
            scene_ = &scene, screen_ = screen, canvases_ = std::move(canvases);
            Replace(components, 0, Count(), builder.Run(canvases_));
            for (int i = 0; i < Count(); ++i) Look(components, i);
            return;
        }
        std::vector<int> again;
        for (int i = 0; i < Count(); ++i)
            if (const int from = Look(components, i); from >= 0) again.push_back(from);
        std::sort(again.begin(), again.end());
        // One inside another is laid out with it.
        size_t count = 0;
        for (const int i : again)
            if (count == 0 || i >= Node(again[count - 1]).end) again[count++] = i;
        again.resize(count);
        // From the last one: the places of those before it stay as they are.
        for (auto i = again.rbegin(); i != again.rend(); ++i)
            Replace(components, *i, Node(*i).end, Builder(scene, screen).Again(nodes_, *i));
    }

   private:
    int Count() const {
        return static_cast<int>(nodes_.size());
    }
    const UINode& Node(int i) const {
        return nodes_[static_cast<size_t>(i)];
    }

    // Compares an element with what was seen of it. Returns the element to lay out again, or -1.
    int Look(const Components& all, int i) {
        const entt::entity e    = Node(i).entity.GetHandle();
        Seen&              seen = seen_[static_cast<size_t>(i)];
        const auto*        rect = all.Find<UIRectComponent>(e);

        const auto* image = all.Find<UIImageComponent>(e);
        const auto* text  = all.Find<UITextComponent>(e);

        bool moved  = Changed(rect, seen.rect);
        bool drawn  = moved;
        bool inside = false;  // where its children are
        bool fits   = false;  // and with that, its own size
        // (Where its children are cut. With a scroll there, its corners do it too.)
        const auto edges = [](const auto& of) {
            return of ? vec2(of->CutsChildren, of->Radius) : vec2(0.0f);
        };
        const vec2 edgesWere = edges(seen.image);
        if (Changed(image, seen.image)) {
            drawn          = true;
            const vec2 now = edges(image);
            inside |= now != edgesWere &&
                      (now.x > 0.0f || edgesWere.x > 0.0f || all.Find<UIScrollComponent>(e));
        }
        const bool fitted = seen.text && seen.text->FitContent;
        if (Changed(text, seen.text)) drawn = true, moved |= fitted || (text && text->FitContent);

        const auto* effects = all.Find<UIEffectsComponent>(e);
        const auto* button  = all.Find<UIButtonComponent>(e);
        const auto* slider  = all.Find<UISliderComponent>(e);
        const auto* toggle  = all.Find<UIToggleComponent>(e);
        const auto* field   = all.Find<UIInputFieldComponent>(e);
        const auto* layout  = all.Find<UILayoutComponent>(e);
        const auto* scroll  = all.Find<UIScrollComponent>(e);
        if (!seen.rest && (effects || button || slider || toggle || field || layout || scroll))
            seen.rest = std::make_unique<Seen::Rest>();
        if (seen.rest) {
            auto& rest = *seen.rest;
            drawn |= Changed(effects, rest.effects);
            drawn |= Changed(button, rest.button);
            drawn |= Changed(slider, rest.slider);
            drawn |= Changed(toggle, rest.toggle);
            drawn |= Changed(field, rest.field);
            fits = (rest.layout && rest.layout->FitContent) || (layout && layout->FitContent);
            inside |= Changed(layout, rest.layout);
            if (Changed(scroll, rest.scroll)) inside = drawn = true;
        }
        // Nobody knows what a component of the game's own draws.
        const auto* script = all.Find<ScriptComponent>(e);
        drawn |= rect && script && !script->components.empty();

        inside |= !SameChildren(all, i, e);
        seen.redraw |= drawn;
        if (moved || (inside && fits)) return Reached(i);
        return inside ? i : -1;
    }

    // The children that are shown are the ones in the list, in the same order.
    bool SameChildren(const Components& all, int i, entt::entity e) const {
        int next = i + 1;
        if (const auto* relation = all.Find<RelationshipComponent>(e)) {
            for (const entt::entity child : relation->Children) {
                const auto* rect = all.Find<UIRectComponent>(child);
                if (rect && !rect->Visible) continue;
                if (next >= Node(i).end || Node(next).entity.GetHandle() != child) return false;
                next = Node(next).end;
            }
        }
        return next == Node(i).end;
    }

    // What has to be laid out again when the size or the place of an element changes.
    int Reached(int i) const {
        while (Node(i).parent >= 0) {
            const int    up     = Node(i).parent;
            const Entity parent = Node(up).entity;
            if (!Builder::Arranges(parent)) return i;
            const auto* layout = Find<UILayoutComponent>(parent);
            if (!layout || !layout->FitContent) return up;
            i = up;
        }
        return i;
    }

    // Puts `fresh` in the place of the elements from `from` to `to`.
    void Replace(const Components& all, int from, int to, std::vector<UINode> fresh) {
        const int count = static_cast<int>(fresh.size()), more = count - (to - from);
        for (int k = 0; k < count; ++k) {
            auto& node = fresh[static_cast<size_t>(k)];
            if (k > 0 && node.parent >= 0) node.parent += from;
            node.end += from;
        }
        const auto first = nodes_.begin() + from, last = nodes_.begin() + to;
        const auto place = seen_.begin() + from;
        if (std::equal(first, last, fresh.begin(), fresh.end(),
                       [](const UINode& a, const UINode& b) { return a.entity == b.entity; })) {
            for (int k = 0; k < count; ++k) {
                const UINode &was = first[k], &now = fresh[static_cast<size_t>(k)];
                place[k].redraw |=
                    was.size != now.size || was.toScreen != now.toScreen ||
                    was.opacity != now.opacity || was.clip != now.clip ||
                    (was.cuts != now.cuts && (!was.cuts || !now.cuts || *was.cuts != *now.cuts));
            }
            std::move(fresh.begin(), fresh.end(), first);
        } else {
            for (int i = 0; i < from; ++i) {  // (those it is in)
                auto& node = nodes_[static_cast<size_t>(i)];
                if (node.end > from) node.end += more;
            }
            for (int i = to; i < Count(); ++i) {
                auto& node = nodes_[static_cast<size_t>(i)];
                node.end += more;
                if (node.parent >= to) node.parent += more;
            }
            nodes_.insert(nodes_.erase(first, last), fresh.begin(), fresh.end());
            std::vector<Seen> blank(static_cast<size_t>(count));
            seen_.insert(seen_.erase(place, seen_.begin() + to),
                         std::make_move_iterator(blank.begin()),
                         std::make_move_iterator(blank.end()));
            for (int i = from; i < from + count; ++i) Look(all, i);
            reordered_ = true;
        }
        // (The layout itself writes UIScrollComponent::Content.)
        for (int i = from; i < from + count; ++i) {
            Seen& seen = seen_[static_cast<size_t>(i)];
            if (seen.rest &&
                Changed(all.Find<UIScrollComponent>(Node(i).entity.GetHandle()), seen.rest->scroll))
                seen.redraw = true;
        }
    }

    Scene*                                            scene_ = nullptr;
    vec2                                              screen_{0.0f};
    std::vector<std::pair<Entity, UICanvasComponent>> canvases_;
    std::vector<UINode>                               nodes_;
    std::vector<Seen>                                 seen_;  // of the same elements
    bool                                              reordered_ = false;
};

vec4 Faded(vec4 color, float opacity) {
    color.a *= opacity;
    return color;
}

// ---- pictures

struct Picture {
    uint32_t   id = 0;
    glm::ivec2 size{0};
};

Picture LoadPicture(const std::string& file) {
    Picture p;
    if (file.empty()) return p;
    const std::u8string path =
        ResolveAsset(std::filesystem::path(std::u8string(file.begin(), file.end())))
            .generic_u8string();
    p.id = Canvas().LoadTexture({path.begin(), path.end()}, &p.size);
    return p;
}

// What is behind a box, blurred: as a box of its own, with its edges.
void DrawBehind(const UINode& node, ui::DrawBox box, float blur) {
    static const bool on = [] {
        const char* value = std::getenv("SE_UI_BLUR");
        return !value || value[0] != '0';
    }();
    box.color  = vec4(1.0f, 1.0f, 1.0f, node.opacity);
    box.behind = blur * node.Scale();
    if (on && box.behind > 0.0f && box.color.a > 0.0f) Canvas().DrawBox(box);
}

void DrawImage(const UINode& node, const UIImageComponent& image, const vec4& tint) {
    static const UIEffectsComponent kNone;
    const auto*                     own     = Find<UIEffectsComponent>(node.entity);
    const auto&                     effects = own ? *own : kNone;
    auto&                           canvas  = Canvas();
    ui::DrawBox                     box;
    const Picture                   picture = LoadPicture(image.File);
    if (!image.File.empty() && !picture.id) return;
    box.rect         = {0.0f, 0.0f, node.size};
    box.color        = Faded(vec4(image.Color) * tint, node.opacity);
    box.radius       = image.Radius;
    const float fill = glm::clamp(image.Fill, 0.0f, 1.0f);
    vec4        part{0.0f, 0.0f, 1.0f, 1.0f};
    if (image.FillFrom == UISide::Left) part.z = fill;
    if (image.FillFrom == UISide::Right) part.x = 1.0f - fill;
    if (image.FillFrom == UISide::Top) part.w = fill;
    if (image.FillFrom == UISide::Bottom) part.y = 1.0f - fill;
    box.part     = part;
    box.arcFrom  = effects.ArcFrom;
    box.arcSweep = effects.ArcSweep;

    if (effects.ShadowColor.a > 0.0f) {
        ui::DrawShadow shadow;
        shadow.rect = box.rect, shadow.radius = image.Radius;
        shadow.color  = Faded(effects.ShadowColor, node.opacity);
        shadow.offset = effects.ShadowOffset;
        shadow.blur = std::max(effects.ShadowBlur, 0.0f), shadow.spread = effects.ShadowSpread;
        // (Under what hides it anyway, there is no seam between the two.)
        shadow.under = box.color.a >= 1.0f && !picture.id && fill >= 1.0f &&
                       effects.ArcSweep >= 360.0f &&
                       (effects.Gradient == UIGradient::None || effects.GradientColor.a >= 1.0f);
        canvas.DrawShadow(shadow);
    }
    if (effects.BackgroundBlur > 0.0f) DrawBehind(node, box, effects.BackgroundBlur);

    box.textureId = picture.id;
    if (effects.Gradient != UIGradient::None) {
        const vec2 from = effects.GradientFrom, to = effects.GradientTo, span = to - from;
        box.endColor = Faded(vec4(effects.GradientColor) * tint, node.opacity);
        if (effects.Gradient == UIGradient::Linear) {
            // Straight across its direction as it is seen, not as it is in the square from 0 to 1.
            const vec2  along = span * node.size * node.size;
            const float whole = glm::dot(span, along);
            if (whole > 1e-9f) {
                box.blend   = ui::DrawBox::Blend::Along;
                box.blendX  = {along.x / whole, 0.0f};
                box.blendY  = {along.y / whole, 0.0f};
                box.blendAt = {-glm::dot(from, along) / whole, 0.0f};
            }
        } else {
            vec2 reach = glm::abs(span) * node.size;
            if (reach.x < 1e-4f) reach.x = reach.y;
            if (reach.y < 1e-4f) reach.y = reach.x;
            if (reach.x > 0.0f) {
                box.blend   = ui::DrawBox::Blend::Around;
                box.blendX  = {node.size.x / reach.x, 0.0f};
                box.blendY  = {0.0f, node.size.y / reach.y};
                box.blendAt = -from * node.size / reach;
            }
        }
    }

    const vec4 used = image.Part;
    box.uvRect      = used;
    const vec2 of =
        glm::max(vec2(picture.size) * glm::abs(vec2(used.z, used.w) - vec2(used)), vec2(1e-3f));
    if (picture.id && image.Fit == UIImageFit::Slice) {
        const vec4  s     = glm::max(vec4(image.Slice), vec4(0.0f));
        const float large = std::max(image.SliceScale, 0.0f);
        const vec2  squeeze =
            glm::min(vec2(large), node.size / glm::max(vec2(s.x + s.z, s.y + s.w), vec2(1e-3f)));
        const float x[4] = {0, s.x * squeeze.x, node.size.x - s.z * squeeze.x, node.size.x},
                    y[4] = {0, s.y * squeeze.y, node.size.y - s.w * squeeze.y, node.size.y};
        const float u[4] = {0, s.x / of.x, 1 - s.z / of.x, 1},
                    v[4] = {0, s.y / of.y, 1 - s.w / of.y, 1};
        const vec4 shown = part * vec4(node.size, node.size);
        for (int j = 0; j < 3; ++j) {
            for (int i = 0; i < 3; ++i) {
                const vec2 size{x[i + 1] - x[i], y[j + 1] - y[j]};
                if (size.x <= 0.0f || size.y <= 0.0f) continue;
                // (Flat pieces, on whole parts: no soft edges between them.)
                const vec2 a = glm::clamp((vec2(shown) - vec2(x[i], y[j])) / size, 0.0f, 1.0f),
                           b = glm::clamp((vec2(shown.z, shown.w) - vec2(x[i], y[j])) / size, 0.0f,
                                          1.0f);
                if (b.x <= a.x || b.y <= a.y) continue;
                ui::DrawBox piece = box;
                const vec2  usedAt{used}, usedTo{used.z, used.w};
                const vec2  uv0 = glm::mix(usedAt, usedTo, vec2(u[i], v[j])),
                           uv1  = glm::mix(usedAt, usedTo, vec2(u[i + 1], v[j + 1]));
                const vec2 a1 = glm::mix(vec2(x[i], y[j]), vec2(x[i + 1], y[j + 1]), a) / node.size,
                           b1 = glm::mix(vec2(x[i], y[j]), vec2(x[i + 1], y[j + 1]), b) / node.size;
                piece.blendAt = box.blendAt + a1.x * box.blendX + a1.y * box.blendY;
                piece.blendX  = box.blendX * (b1.x - a1.x);
                piece.blendY  = box.blendY * (b1.y - a1.y);
                piece.arcSweep = 360.0f;
                piece.rect     = {vec2(x[i], y[j]) + a * size, (b - a) * size};
                piece.uvRect   = {glm::mix(uv0, uv1, a), glm::mix(uv0, uv1, b)};
                piece.radius = 0.0f, piece.part = {0, 0, 1, 1}, piece.hard = true;
                canvas.DrawBox(piece);
            }
        }
    } else {
        if (picture.id && image.Fit != UIImageFit::Stretch && node.size.x > 0 && node.size.y > 0) {
            const float wide = (of.x / of.y) / (node.size.x / node.size.y);
            if (image.Fit == UIImageFit::Contain) {
                const vec2 size =
                    node.size * (wide > 1.0f ? vec2(1.0f, 1.0f / wide) : vec2(wide, 1.0f));
                box.rect = {(node.size - size) * 0.5f, size};
            } else {
                const vec2 seen = wide > 1.0f ? vec2(1.0f / wide, 1.0f) : vec2(1.0f, wide);
                box.uvRect      = {glm::mix(vec2(used), vec2(used.z, used.w), (1.0f - seen) * 0.5f),
                                   glm::mix(vec2(used), vec2(used.z, used.w), (1.0f + seen) * 0.5f)};
            }
        }
        if (box.color.a > 0.0f || (box.blend != ui::DrawBox::Blend::None && box.endColor.a > 0.0f))
            canvas.DrawBox(box);
    }
    if (image.BorderWidth > 0.0f && image.BorderColor.a > 0.0f) {
        box.rect      = {0.0f, 0.0f, node.size};
        box.color     = Faded(vec4(image.BorderColor) * tint, node.opacity);
        box.line      = image.BorderWidth;
        box.textureId = 0;
        box.blend     = ui::DrawBox::Blend::None;
        box.roundEnds = effects.RoundEnds;
        canvas.DrawBox(box);
    }
}

void DrawText(const UINode& node, const UITextComponent& text) {
    const Letters letters(text.Font, std::max(1.0f, text.FontSize), node.Scale(),
                          text.LetterSpacing);
    if (!letters.font || text.Text.empty()) return;
    const Written written = Write(letters, text, node.size.x);
    const float   top =
        (node.size.y - written.size.y) * static_cast<float>(text.VerticalAlign) * 0.5f;
    const auto lines = [&](const auto& draw) {
        float y = top;
        for (const auto& line : written.lines) {
            draw(line,
                 vec2((node.size.x - letters.Width(line)) * static_cast<float>(text.Align) * 0.5f,
                      y));
            y += written.step;
        }
    };
    const auto put = [&](const std::string& piece, const vec2& at, const vec4& color, float outline,
                         float blur) {
        Canvas().DrawTextIn(piece, at, Faded(color, node.opacity), letters.id, letters.pixels,
                            letters.unit,
                            {.spacing = letters.spacing / letters.unit,
                             .outline = outline / letters.unit,
                             .blur    = blur / letters.unit});
    };
    const float outline = text.OutlineColor.a > 0.0f ? std::max(text.OutlineWidth, 0.0f) : 0.0f;
    if (text.ShadowColor.a > 0.0f)
        lines([&](const std::string& line, const vec2& at) {
            put(line, at + vec2(text.ShadowOffset), text.ShadowColor, outline,
                std::max(text.ShadowBlur, 0.0f));
        });
    if (outline > 0.0f)
        lines([&](const std::string& line, const vec2& at) {
            put(line, at, text.OutlineColor, outline, 0.0f);
        });
    if (!text.Colors) {
        lines([&](const std::string& line, const vec2& at) {
            put(line, at, text.Color, 0.0f, 0.0f);
        });
        return;
    }
    // The lines are pieces of the text, in order: what is between two of them is spaces or an end.
    const Colored colored = ReadColors(text.Text, text.Color);
    size_t        from = 0, run = 0;
    vec4          color = text.Color;
    lines([&](const std::string& line, const vec2& at) {
        from     = std::min(colored.text.find(line, from), colored.text.size());
        size_t k = 0;
        while (k < line.size()) {
            while (run < colored.runs.size() && colored.runs[run].from <= from + k)
                color = colored.runs[run++].color;
            const size_t end    = run < colored.runs.size()
                                      ? std::min(colored.runs[run].from - from, line.size())
                                      : line.size();
            const float  before = k ? letters.Width(line.substr(0, k)) + letters.spacing : 0.0f;
            put(line.substr(k, end - k), at + vec2(before, 0.0f), color, 0.0f, 0.0f);
            k = end;
        }
        from += line.size();
    });
}

float SliderInset(const UINode& node, const UISliderComponent& s) {
    return std::min(std::max(s.HandleSize, s.Thickness), node.size.x) * 0.5f;
}

// Until PopScissor, only whole pixels that `to` touches are drawn on.
void Cut(const vec4& to) {
    const vec2 low = glm::floor(vec2(to)), high = glm::ceil(vec2(to.z, to.w));
    Canvas().PushScissor({low, glm::max(high - low, vec2(0.0f))});
}

void DrawBars(const UINode& node) {
    auto&       canvas = Canvas();
    const auto& scroll = *Find<UIScrollComponent>(node.entity);
    Cut(node.clip);
    canvas.PushTransform(node.toScreen);
    for (const int axis : {0, 1}) {
        const float content = axis ? scroll.Content.y : scroll.Content.x, room = node.size[axis];
        if (!(axis ? scroll.Vertical : scroll.Horizontal) || content <= room + 0.5f || room <= 0)
            continue;
        const float size = std::max(24.0f, room * room / content);
        const float at =
            (axis ? scroll.Offset.y : scroll.Offset.x) / (content - room) * (room - size);
        ui::DrawBox box;
        box.rect   = axis ? vec4(node.size.x - 10.0f, at, 6.0f, size)
                          : vec4(at, node.size.y - 10.0f, size, 6.0f);
        box.radius = 3.0f, box.color = Faded(scroll.Bar, node.opacity);
        canvas.DrawBox(box);
    }
    canvas.PopTransform();
    canvas.PopScissor();
}

std::string Hidden(const UIInputFieldComponent& field, size_t bytes) {
    if (!field.Password) return field.Text.substr(0, bytes);
    std::string stars;
    for (size_t at = 0; at < std::min(bytes, field.Text.size());)
        ui::NextCodepoint(field.Text, at), stars += '*';
    return stars;
}

}  // namespace

// ---- painter

Vector2 UIPainter::Size() const {
    return Vector2(node_->size);
}

void UIPainter::Box(const Vector2& at, const Vector2& size, const Vector4& color, float radius) {
    ui::DrawBox box;
    box.rect = {vec2(at), vec2(size)}, box.color = Faded(color, node_->opacity),
    box.radius = radius;
    Canvas().DrawBox(box);
}

void UIPainter::Outline(const Vector2& at, const Vector2& size, const Vector4& color, float width,
                        float radius) {
    ui::DrawBox box;
    box.rect = {vec2(at), vec2(size)}, box.color = Faded(color, node_->opacity),
    box.radius = radius, box.line = width;
    if (width > 0.0f) Canvas().DrawBox(box);
}

void UIPainter::Arc(const Vector2& center, float radius, const Vector4& color, float width,
                    float from, float sweep, bool roundEnds) {
    ui::DrawBox box;
    box.rect = {vec2(center) - radius, vec2(radius * 2.0f)}, box.radius = radius;
    box.color = Faded(color, node_->opacity), box.line = width;
    box.arcFrom = from, box.arcSweep = sweep, box.roundEnds = roundEnds;
    if (width > 0.0f) Canvas().DrawBox(box);
}

void UIPainter::Shadow(const Vector2& at, const Vector2& size, const Vector4& color, float blur,
                       float radius) {
    ui::DrawShadow shadow;
    shadow.rect = {vec2(at), vec2(size)}, shadow.color = Faded(color, node_->opacity);
    shadow.blur = blur, shadow.radius = radius;
    Canvas().DrawShadow(shadow);
}

void UIPainter::Blur(const Vector2& at, const Vector2& size, float blur, float radius) {
    ui::DrawBox box;
    box.rect = {vec2(at), vec2(size)}, box.radius = radius;
    DrawBehind(*node_, box, blur);
}

void UIPainter::Circle(const Vector2& center, float radius, const Vector4& color) {
    Box(Vector2(vec2(center) - radius), Vector2(vec2(radius * 2.0f)), color, radius);
}

void UIPainter::Line(const Vector2& from, const Vector2& to, const Vector4& color, float width) {
    const vec2  along  = vec2(to) - vec2(from);
    const float length = glm::length(along);
    if (length < 1e-5f) return;
    mat3 turn(1.0f);
    turn[0] = {along / length, 0.0f};
    turn[1] = {-along.y / length, along.x / length, 0.0f};
    turn[2] = {vec2(from), 1.0f};
    Canvas().PushTransform(turn);
    Box({0.0f, -width * 0.5f}, {length, width}, color);
    Canvas().PopTransform();
}

void UIPainter::Image(const std::string& file, const Vector2& at, const Vector2& size,
                      const Vector4& tint) {
    ui::DrawBox box;
    box.rect = {vec2(at), vec2(size)}, box.color = Faded(tint, node_->opacity);
    box.textureId = LoadPicture(file).id;
    if (box.textureId) Canvas().DrawBox(box);
}

void UIPainter::Text(const std::string& text, const Vector2& at, float size, const Vector4& color,
                     const std::string& font) {
    const Letters letters(font, std::max(1.0f, size), node_->Scale());
    Canvas().DrawTextIn(text, at, Faded(color, node_->opacity), letters.id, letters.pixels,
                        letters.unit);
}

Vector2 UIPainter::Measure(const std::string& text, float size, const std::string& font) const {
    const Letters letters(font, std::max(1.0f, size), node_->Scale());
    return {letters.Width(text), letters.Height()};
}

// ---- nodes

bool UINode::Contains(const glm::vec2& pixel) const {
    if (pixel.x < clip.x || pixel.y < clip.y || pixel.x >= clip.z || pixel.y >= clip.w)
        return false;
    if (cuts && !cuts->Contains(pixel)) return false;
    if (std::abs(glm::determinant(toScreen)) < 1e-9f) return false;
    const vec2 p = FromScreen(pixel);
    return p.x >= 0.0f && p.y >= 0.0f && p.x < size.x && p.y < size.y;
}

// ---- state

struct SceneUI::State {
    vec2   at{0.0f}, size{0.0f};  // no size: the whole window
    vec2   shown{0.0f};           // the size it has in the window
    bool   over = false;
    Entity hovered, pressed, focused;

    // The mouse, for OnUIPointer.
    struct Held {
        Entity entity;  // what the button went down on
        vec2   at{0.0f};
        bool   drags = false;
    } held[3];  // left, right, middle
    Entity under, dragged;
    vec2   mouseWas{0.0f};
    struct Clicked {
        Entity entity;
        vec2   at{0.0f};
        int    button = -1;
        float  ago    = 0.0f;
    } clicked;

    KeptTree                            tree;
    std::shared_ptr<ui::UIRetainedMesh> mesh;
    struct Drawn {  // what all of the mesh was drawn with
        vec2     at{0.0f}, size{0.0f};
        float    zoom     = 0.0f;
        uint32_t pictures = 0, fonts = 0;

        bool operator==(const Drawn&) const = default;
    } drawn;
    Entity drawnFocus;

    vec2 Screen() const {
        if (size.x > 0.0f) return size;
        const auto& window = Application::Get().GetWindow();
        return {static_cast<float>(window.GetWidth()), static_cast<float>(window.GetHeight())};
    }

    void Send(Scene& scene, const UIPointerEvent& event) const {
        if (!Alive(scene, event.entity)) return;
        std::vector<std::shared_ptr<Component>> hearing;
        for (Entity e = event.entity; e.IsValid(); e = e.GetParent())
            if (const auto* script = Find<ScriptComponent>(e))
                hearing.insert(hearing.end(), script->components.begin(), script->components.end());
        for (const auto& c : hearing)
            if (c && c->IsEnabled() && c->HasStarted()) c->OnUIPointer(event);
    }
    void Point(Scene& scene, const std::vector<UINode>& nodes, Entity now, const vec2& mouse,
               bool free, float dt);

    void Send(Scene& scene, Entity entity, UIEvent event) const {
        const UIControlBase* control = ControlOf(entity);
        if (!control) return;
        event.entity = entity, event.action = control->Action;
        // (Taken first: what hears it may change the scene.)
        std::vector<std::shared_ptr<Component>> hearing;
        const auto                              add = [&](Entity e) {
            const auto* script = Find<ScriptComponent>(e);
            if (!script) return;
            for (const auto& c : script->components)
                if (c && std::find(hearing.begin(), hearing.end(), c) == hearing.end())
                    hearing.push_back(c);
        };
        const Entity target = control->Target;
        for (Entity e = entity; e.IsValid(); e = e.GetParent()) add(e);
        if (Alive(scene, target)) add(target);
        for (const auto& c : hearing)
            if (c->IsEnabled() && c->HasStarted()) c->OnUIEvent(event);
    }

    bool Click(Scene& scene, Entity entity) {
        const UIControlBase* control = ControlOf(entity);
        if (!control || !control->Interactable) return false;
        if (auto* toggle = Find<UIToggleComponent>(entity)) {
            toggle->On = !toggle->On;
            Send(scene, entity, {.type = UIEvent::Type::Change, .value = toggle->On ? 1.0f : 0.0f});
            return true;
        }
        if (Find<UIInputFieldComponent>(entity)) {
            Focus(entity);
            return true;
        }
        const auto* button = Find<UIButtonComponent>(entity);
        if (!button) return false;
        const Entity show = button->Show, hide = button->Hide;
        if (Alive(scene, hide)) SetVisible(hide, false);
        if (Alive(scene, show)) SetVisible(show, true);
        Send(scene, entity, {.type = UIEvent::Type::Click});
        return true;
    }

    void Focus(Entity entity) {
        focused = entity;
        if (auto* field = Find<UIInputFieldComponent>(entity)) {
            field->Caret = static_cast<int>(field->Text.size()), field->Blink = 0.0f;
            // What was typed before is not for it.
            InputManager::Get().ConsumeTextInput();
        }
    }

    void SlideTo(Scene& scene, Entity entity, float value) const {
        auto& slider = *Find<UISliderComponent>(entity);
        if (slider.Whole) value = std::round(value);
        value = glm::clamp(value, std::min(slider.Min, slider.Max), slider.Max);
        if (value == slider.Value) return;
        slider.Value = value;
        Send(scene, entity, {.type = UIEvent::Type::Change, .value = value});
    }

    void Type(Scene& scene, UIInputFieldComponent& field, float dt);
    void Walk(Scene& scene, const std::vector<UINode>& nodes);

    void DrawElement(const UINode& node) const;
};

SceneUI::SceneUI() : state_(std::make_unique<State>()) {}
SceneUI::~SceneUI() = default;

void SceneUI::SetScreen(const Vector2& at, const Vector2& size, const Vector2& resolution) {
    const vec2 own(resolution);
    state_->at = at, state_->size = own.x > 0.0f && own.y > 0.0f ? own : vec2(size);
    state_->shown = size;
}

std::vector<UINode> SceneUI::Layout(Scene& scene, const Vector2& screen) const {
    Builder builder(scene, screen);
    return builder.Run(builder.Screens());
}

bool SceneUI::PointerOver() const {
    return state_->over;
}
Entity SceneUI::Hovered() const {
    return state_->hovered;
}
Entity SceneUI::Dragged() const {
    return state_->dragged;
}
Entity SceneUI::Focused() const {
    return state_->focused;
}
void SceneUI::Focus(Entity entity) {
    state_->Focus(entity);
}
bool SceneUI::Click(Scene& scene, Entity entity) {
    return Alive(scene, entity) && state_->Click(scene, entity);
}

void SceneUI::SetVisible(Entity entity, bool visible) {
    if (auto* rect = Find<UIRectComponent>(entity)) rect->Visible = visible;
    if (auto* canvas = Find<UICanvasComponent>(entity)) canvas->Visible = visible;
}

void SceneUI::Shutdown() {
    for (const auto& mesh : g_meshes) mesh->Release();
    g_meshes.clear();
    if (g_canvas) g_canvas->Shutdown();
    g_canvas.reset();
    ui::UIFontManager::Get().Shutdown();
}

void SceneUI::ReloadImages() {
    ++g_pictures;
    if (g_canvas) g_canvas->ForgetTextures();
}

// ---- input

void SceneUI::State::Type(Scene& scene, UIInputFieldComponent& field, float dt) {
    auto&        input  = InputManager::Get();
    const Entity entity = focused;
    auto&        text   = field.Text;
    size_t       caret  = std::min(static_cast<size_t>(std::max(field.Caret, 0)), text.size());
    const auto   before = [&](size_t at) {
        while (at > 0 && (static_cast<unsigned char>(text[--at]) & 0xC0) == 0x80) {}
        return at;
    };
    const auto after = [&](size_t at) {
        if (at < text.size()) ui::NextCodepoint(text, at);
        return at;
    };
    const auto insert = [&](const std::string& piece) {
        for (size_t at = 0; at < piece.size();) {
            const size_t   from = at;
            const uint32_t code = ui::NextCodepoint(piece, at);
            if (code < 32) continue;
            const auto count = std::count_if(text.begin(), text.end(), [](char c) {
                return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
            });
            if (field.Limit > 0 && count >= field.Limit) return;
            text.insert(caret, piece, from, at - from);
            caret += at - from;
        }
    };
    const std::string was = text;
    for (const uint32_t c : input.ConsumeTextInput()) {
        std::string one;
        if (c < 0x80) {
            one += static_cast<char>(c);
        } else if (c < 0x800) {
            one += static_cast<char>(0xC0 | c >> 6);
        } else if (c < 0x10000) {
            one += static_cast<char>(0xE0 | c >> 12),
                one += static_cast<char>(0x80 | (c >> 6 & 63));
        } else {
            one += static_cast<char>(0xF0 | c >> 18),
                one += static_cast<char>(0x80 | (c >> 12 & 63)),
                one += static_cast<char>(0x80 | (c >> 6 & 63));
        }
        if (c >= 0x80) one += static_cast<char>(0x80 | (c & 63));
        insert(one);
    }
    const size_t caretWas = caret;
    if (input.IsKeyPressedOrRepeated(Key::Backspace) && caret > 0) {
        const size_t from = before(caret);
        text.erase(from, caret - from), caret = from;
    }
    if (input.IsKeyPressedOrRepeated(Key::Delete)) text.erase(caret, after(caret) - caret);
    if (input.IsKeyPressedOrRepeated(Key::Left)) caret = before(caret);
    if (input.IsKeyPressedOrRepeated(Key::Right)) caret = after(caret);
    if (input.IsKeyJustPressed(Key::Home)) caret = 0;
    if (input.IsKeyJustPressed(Key::End)) caret = text.size();
    if (input.IsKeyDown(Key::LeftControl) && input.IsKeyPressedOrRepeated(Key::V)) {
        if (const char* clip =
                glfwGetClipboardString(Application::Get().GetWindow().GetNativeWindow()))
            insert(clip);
    }
    field.Caret = static_cast<int>(caret);
    field.Blink = text != was || caret != caretWas ? 0.0f : std::fmod(field.Blink + dt, 1.0f);
    // (The component may move or go in what hears of it: not touched after.)
    const std::string now = text;
    if (now != was) Send(scene, entity, {.type = UIEvent::Type::Change, .text = now});
    if (input.IsKeyJustPressed(Key::Enter) || input.IsKeyJustPressed(Key::KPEnter)) {
        focused = {};
        Send(scene, entity, {.type = UIEvent::Type::Submit, .text = now});
    }
}

// Moves the focus to the nearest control in the direction pressed, and uses it.
void SceneUI::State::Walk(Scene& scene, const std::vector<UINode>& nodes) {
    auto&      input = InputManager::Get();
    const auto way   = [&](KeyCode key, GamepadButton button) {
        return input.IsKeyPressedOrRepeated(key) || input.IsGamepadButtonPressed(button);
    };
    vec2 to(0.0f);
    if (way(Key::Left, Gamepad::DPadLeft)) to = {-1, 0};
    if (way(Key::Right, Gamepad::DPadRight)) to = {1, 0};
    if (way(Key::Up, Gamepad::DPadUp)) to = {0, -1};
    if (way(Key::Down, Gamepad::DPadDown)) to = {0, 1};
    bool use = input.IsKeyJustPressed(Key::Enter) || input.IsGamepadButtonPressed(Gamepad::A);
    if (Find<UIInputFieldComponent>(focused)) use = false, to.x = 0.0f;  // (it has those keys)
    if (to == vec2(0.0f) && !use) return;

    std::vector<const UINode*> all;
    const UINode*              now = nullptr;
    for (const auto& node : nodes) {
        int root = node.parent;
        while (root >= 0 && nodes[static_cast<size_t>(root)].parent >= 0)
            root = nodes[static_cast<size_t>(root)].parent;
        if (root < 0 ||
            !Find<UICanvasComponent>(nodes[static_cast<size_t>(root)].entity)->Navigation)
            continue;
        const auto* control = ControlOf(node.entity);
        if (!control || !control->Interactable) continue;
        all.push_back(&node);
        if (node.entity == focused) now = &node;
    }
    if (all.empty()) return;
    if (!now) {
        focused = all.front()->entity;
        return;
    }
    if (use) {
        Click(scene, focused);
        return;
    }
    if (const auto* slider = Find<UISliderComponent>(focused); slider && to.x != 0.0f) {
        const float step = slider->Whole ? 1.0f : (slider->Max - slider->Min) * 0.05f;
        SlideTo(scene, focused, slider->Value + step * to.x);
        return;
    }
    // The nearest one that way; one beside the way counts as further.
    const int  axis = to.x != 0.0f ? 0 : 1, other = 1 - axis;
    const auto extent = [](const UINode& node) {
        const vec2 a = node.ToScreen({0.0f, 0.0f}), b = node.ToScreen(node.size);
        return vec4(glm::min(a, b), glm::max(a, b));
    };
    const vec4    from = extent(*now);
    const UINode* best = nullptr;
    float         cost = 0.0f;
    for (const auto* node : all) {
        const vec4  at = extent(*node);
        const float along =
            (at[axis] + at[axis + 2] - from[axis] - from[axis + 2]) * 0.5f * to[axis];
        if (node == now || along <= 1.0f) continue;
        const float gap =
            std::max({0.0f, at[other] - from[other + 2], from[other] - at[other + 2]});
        const float one = along + 3.0f * gap;
        if (!best || one < cost) best = node, cost = one;
    }
    if (best) Focus(best->entity);
}

// Tells the elements what the mouse does. `now`: the one under it.
void SceneUI::State::Point(Scene& scene, const std::vector<UINode>& nodes, Entity now,
                           const vec2& mouse, bool free, float dt) {
    using Event                      = UIPointerEvent;
    constexpr float       kFar       = 6.0f;   // in pixels: less is a click
    constexpr float       kTwice     = 0.35f;  // seconds between the clicks of a double one
    constexpr MouseButton kButtons[] = {Mouse::ButtonLeft, Mouse::ButtonRight, Mouse::ButtonMiddle};

    // All that is asked of the layout comes before the first event: who hears it may change it.
    struct Place {
        Entity entity;
        mat3   fromScreen{1.0f}, parentFromScreen{1.0f};
    };
    std::vector<Place> places;
    const auto         place = [&](Entity entity) {
        if (!entity.IsValid()) return;
        for (const auto& one : places)
            if (one.entity == entity) return;
        for (const auto& node : nodes) {
            if (node.entity != entity) continue;
            const auto back = [](const mat3& m) {
                return std::abs(glm::determinant(m)) < 1e-9f ? mat3(0.0f) : glm::inverse(m);
            };
            places.push_back({entity, back(node.toScreen),
                              node.parent < 0
                                          ? mat3(1.0f)
                                          : back(nodes[static_cast<size_t>(node.parent)].toScreen)});
            return;
        }
    };
    place(now), place(under);
    for (const Held& one : held) place(one.entity);

    const auto send = [&](Event::Type type, Entity entity, int button = -1, Entity other = {},
                          const vec2& move = vec2(0.0f)) {
        Event event{.type   = type,
                    .button = static_cast<Event::Button>(button + 1),
                    .entity = entity,
                    .other  = other};
        for (const auto& one : places) {
            if (one.entity != entity) continue;
            event.at   = Vector2(vec2(one.fromScreen * vec3(mouse, 1.0f)));
            event.move = Vector2(vec2(one.parentFromScreen * vec3(move, 0.0f)));
        }
        Send(scene, event);
    };

    auto&      input = InputManager::Get();
    const vec2 moved = mouse - std::exchange(mouseWas, mouse);
    clicked.ago += dt;
    if (now != under) {
        const Entity was = std::exchange(under, now);
        send(Event::Type::Leave, was, -1, dragged);
        send(Event::Type::Enter, now, -1, dragged);
    }
    for (int i = 0; i < 3; ++i) {
        Held& one = held[i];
        if (free && input.IsMouseButtonJustPressed(kButtons[i])) {
            one = {now, mouse, false};
            send(Event::Type::Press, now, i);
        }
        if (!one.entity.IsValid()) continue;
        const bool down = free && input.IsMouseButtonDown(kButtons[i]);
        if (!one.drags && free && !dragged.IsValid() && glm::length(mouse - one.at) >= kFar) {
            one.drags = true, dragged = one.entity;
            send(Event::Type::DragStart, one.entity, i);
            send(Event::Type::Drag, one.entity, i, {}, mouse - one.at);
        } else if (one.drags && free && moved != vec2(0.0f)) {
            send(Event::Type::Drag, one.entity, i, {}, moved);
        }
        if (down) continue;
        const Held was = std::exchange(one, Held{});
        send(Event::Type::Release, was.entity, i);
        if (was.drags) {
            dragged = {};
            if (free && now.IsValid() && now != was.entity)
                send(Event::Type::Drop, now, i, was.entity);
            send(Event::Type::DragEnd, was.entity, i);
        } else if (free && now == was.entity) {
            const bool twice = clicked.entity == now && clicked.button == i &&
                               clicked.ago <= kTwice && glm::length(mouse - clicked.at) < kFar;
            clicked = twice ? Clicked{} : Clicked{now, mouse, i, 0.0f};
            send(Event::Type::Click, now, i);
            if (twice) send(Event::Type::DoubleClick, now, i);
        }
    }
}

void SceneUI::Update(Scene& scene, float dt) {
    State& s = *state_;
    for (Entity* entity : {&s.pressed, &s.focused, &s.under, &s.dragged, &s.clicked.entity,
                           &s.held[0].entity, &s.held[1].entity, &s.held[2].entity})
        if (!Alive(scene, *entity)) *entity = {};
    s.hovered = {}, s.over = false;
    if (scene.GetRegistry().view<UICanvasComponent>().empty()) return;

    auto& input = InputManager::Get();
    s.tree.Sync(scene, s.Screen());
    const auto& nodes    = s.tree.Nodes();
    const auto& elements = s.tree.Elements();
    const auto  find     = [&](Entity entity) -> const UINode* {
        for (const auto& node : nodes)
            if (node.entity == entity) return &node;
        return nullptr;
    };
    if (s.pressed.IsValid() && !find(s.pressed)) s.pressed = {};
    if (s.focused.IsValid() && !find(s.focused)) s.focused = {};

    const bool free  = !input.IsInputSuppressed() && input.GetCursorMode() == CursorMode::Normal;
    const vec2 zoom  = s.size.x > 0.0f ? s.size / glm::max(s.shown, vec2(1.0f)) : vec2(1.0f);
    const vec2 mouse = (vec2(input.GetMousePosition()) - s.at) * zoom;
    int        hit   = -1;
    for (int i = static_cast<int>(nodes.size()) - 1; free && hit < 0 && i >= 0; --i) {
        const auto at = static_cast<size_t>(i);
        if (elements[at].TakesMouse() && nodes[at].Contains(mouse)) hit = i;
    }
    s.over             = hit >= 0;
    const Entity under = hit >= 0 ? nodes[static_cast<size_t>(hit)].entity : Entity();
    for (int i = hit; i >= 0; i = nodes[static_cast<size_t>(i)].parent) {
        const auto& node = nodes[static_cast<size_t>(i)];
        if (ControlOf(node.entity)) {
            s.hovered = node.entity;
            break;
        }
    }
    if (const float wheel = input.GetScrollDelta(); wheel != 0.0f) {
        for (int i = hit; i >= 0; i = nodes[static_cast<size_t>(i)].parent) {
            auto* scroll = Find<UIScrollComponent>(nodes[static_cast<size_t>(i)].entity);
            if (!scroll) continue;
            (scroll->Vertical ? scroll->Offset.y : scroll->Offset.x) -= wheel * scroll->Speed;
            break;
        }
    }
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (!elements[i].rest) continue;
        const auto& node = nodes[i];
        if (auto* scroll = Find<UIScrollComponent>(node.entity)) {
            const vec2 most = glm::max(vec2(scroll->Content) - node.size, vec2(0.0f));
            scroll->Offset  = Vector2(glm::clamp(vec2(scroll->Offset), vec2(0.0f), most));
        }
        if (auto* button = Find<UIButtonComponent>(node.entity)) {
            const bool chosen = node.entity == s.hovered || node.entity == s.focused;
            const vec4 wanted = !button->Interactable                ? button->Disabled
                                : node.entity == s.pressed && chosen ? button->Pressed
                                : chosen                             ? button->Hovered
                                                                     : button->Normal;
            if (button->Tint.x < 0.0f) button->Tint = Vector4(wanted);
            const float part =
                button->FadeTime > 0.0f ? 1.0f - std::exp(-3.0f * dt / button->FadeTime) : 1.0f;
            button->Tint = Vector4(glm::mix(vec4(button->Tint), wanted, part));
        }
    }

    // What follows calls the game, which may change anything: components are looked up again.
    if (free && input.IsMouseButtonJustPressed(Mouse::ButtonLeft)) {
        s.focused           = {};
        const auto* control = ControlOf(s.hovered);
        s.pressed           = control && control->Interactable ? s.hovered : Entity();
        if (auto* field = Find<UIInputFieldComponent>(s.pressed)) {
            s.Focus(s.pressed);
            // The caret goes where the click is.
            const UINode& node = *find(s.pressed);
            const Letters letters(field->Font, std::max(1.0f, field->FontSize), node.Scale());
            const float   x  = node.FromScreen(mouse).x - field->Padding;
            size_t        at = 0;
            while (at < field->Text.size()) {
                size_t next = at;
                ui::NextCodepoint(field->Text, next);
                if ((letters.Width(Hidden(*field, at)) + letters.Width(Hidden(*field, next))) *
                        0.5f >
                    x)
                    break;
                at = next;
            }
            field->Caret = static_cast<int>(at);
        }
    }
    if (const auto* slider = Find<UISliderComponent>(s.pressed);
        slider && free && input.IsMouseButtonDown(Mouse::ButtonLeft)) {
        const UINode& node  = *find(s.pressed);
        const float   inset = SliderInset(node, *slider), wide = node.size.x - inset * 2.0f;
        const float   part =
            wide > 0.0f ? glm::clamp((node.FromScreen(mouse).x - inset) / wide, 0.0f, 1.0f) : 0.0f;
        s.SlideTo(scene, s.pressed, glm::mix(slider->Min, slider->Max, part));
    }
    if (!input.IsMouseButtonDown(Mouse::ButtonLeft)) {
        const Entity pressed = std::exchange(s.pressed, Entity());
        if (free && pressed.IsValid() && pressed == s.hovered && Alive(scene, pressed) &&
            !Find<UIInputFieldComponent>(pressed))
            s.Click(scene, pressed);
    }
    if (auto* field = Alive(scene, s.focused) ? Find<UIInputFieldComponent>(s.focused) : nullptr) {
        s.Type(scene, *field, dt);
        if (s.focused.IsValid()) s.Walk(scene, nodes);  // (else Enter was for the field)
    } else {
        s.Walk(scene, nodes);
    }
    s.Point(scene, nodes, under, mouse, free, dt);
}

// ---- drawing

void SceneUI::State::DrawElement(const UINode& node) const {
    auto&        canvas = Canvas();
    const Entity e      = node.entity;
    Cut(node.clip);
    canvas.PushTransform(node.toScreen);
    UIPainter painter;
    painter.node_ = &node;

    const auto* button = Find<UIButtonComponent>(e);
    if (const auto* image = Find<UIImageComponent>(e)) {
        const Vector4 tint = !button                  ? Vector4(1.0f, 1.0f, 1.0f, 1.0f)
                             : button->Tint.x >= 0.0f ? button->Tint
                             : button->Interactable   ? button->Normal
                                                      : button->Disabled;
        DrawImage(node, *image, tint);
    }
    if (const auto* s = Find<UISliderComponent>(e)) {
        const float inset = SliderInset(node, *s), middle = node.size.y * 0.5f,
                    x = glm::mix(inset, node.size.x - inset, SliderPart(*s)), thick = s->Thickness;
        const float dim  = s->Interactable ? 1.0f : 0.5f;
        const auto  tone = [&](const Vector4& c) { return Vector4(Faded(c, dim)); };
        painter.Box({inset - thick * 0.5f, middle - thick * 0.5f},
                    {node.size.x - inset * 2.0f + thick, thick}, tone(s->Background), thick * 0.5f);
        painter.Box({inset - thick * 0.5f, middle - thick * 0.5f}, {x - inset + thick, thick},
                    tone(s->Fill), thick * 0.5f);
        if (s->HandleSize > 0.0f)
            painter.Circle({x, middle}, s->HandleSize * 0.5f, tone(s->Handle));
    }
    if (const auto* t = Find<UIToggleComponent>(e)) {
        const float dim  = t->Interactable ? 1.0f : 0.5f;
        const auto  tone = [&](const Vector4& c) { return Vector4(Faded(c, dim)); };
        const float side = std::min(node.size.y, node.size.x);
        if (t->Look == UIToggleLook::Box) {
            painter.Box({0.0f, (node.size.y - side) * 0.5f}, {side, side}, tone(t->Background),
                        side * 0.2f);
            if (t->On) {
                const auto at = [&](float x, float y) {
                    return Vector2(x * side, y * side + (node.size.y - side) * 0.5f);
                };
                painter.Line(at(0.22f, 0.52f), at(0.43f, 0.72f), tone(t->Mark), side * 0.13f);
                painter.Line(at(0.39f, 0.72f), at(0.79f, 0.29f), tone(t->Mark), side * 0.13f);
            }
        } else {
            const float wide = std::min(node.size.x, side * 1.8f), r = side * 0.5f,
                        y = (node.size.y - side) * 0.5f;
            painter.Box({0.0f, y}, {wide, side}, tone(t->On ? t->Mark : t->Background), r);
            painter.Circle({t->On ? wide - r : r, y + r}, r * 0.76f, tone({1, 1, 1, 1}));
        }
    }
    if (const auto* text = Find<UITextComponent>(e)) DrawText(node, *text);
    if (const auto* f = Find<UIInputFieldComponent>(e)) {
        const bool    typing = e == focused;
        const Letters letters(f->Font, std::max(1.0f, f->FontSize), node.Scale());
        const float   caret = letters.Width(Hidden(*f, static_cast<size_t>(std::max(0, f->Caret)))),
                    room    = std::max(1.0f, node.size.x - f->Padding * 2.0f),
                    shift   = typing ? std::max(0.0f, caret - room) : 0.0f;
        const float y       = (node.size.y - letters.Height()) * 0.5f;
        const vec2  low     = node.ToScreen({f->Padding - 2.0f, 0.0f}),
                   high     = node.ToScreen({node.size.x - f->Padding + 2.0f, node.size.y});
        if (std::abs(node.toScreen[0].y) < 1e-4f)
            canvas.PopScissor(), Cut({glm::max(vec2(node.clip), low),
                                      glm::min(vec2(node.clip.z, node.clip.w), high)});
        if (f->Text.empty() && !typing) {
            painter.Text(f->Placeholder, {f->Padding, y}, f->FontSize, f->PlaceholderColor,
                         f->Font);
        } else {
            painter.Text(Hidden(*f, f->Text.size()), {f->Padding - shift, y}, f->FontSize, f->Color,
                         f->Font);
        }
        if (typing && f->Blink < 0.5f)
            painter.Box({f->Padding - shift + caret, y}, {2.0f, letters.Height()}, f->Color);
        canvas.PopScissor(), Cut(node.clip);
    }
    if (const auto* script = Find<ScriptComponent>(e); script && Find<UIRectComponent>(e)) {
        const auto components = script->components;
        for (const auto& c : components)
            if (c) c->OnDrawUI(painter);
    }
    if (e == focused && !Find<UIInputFieldComponent>(e))
        painter.Outline({-4.0f, -4.0f}, Vector2(node.size + 8.0f), {1, 1, 1, 0.8f}, 2.0f, 8.0f);
    canvas.PopTransform();
    canvas.PopScissor();
}

void SceneUI::Draw(Scene& scene) {
    Draw(scene, Vector2(state_->Screen()));
}

void SceneUI::Draw(Scene& scene, const Vector2& screen) {
    Draw(scene, screen, {0.0f, 0.0f}, 1.0f, screen);
}

void SceneUI::Draw(Scene& scene, const Vector2& screen, const Vector2& at, float zoom,
                   const Vector2& size) {
    if (scene.GetRegistry().view<UICanvasComponent>().empty()) return;
    State& s = *state_;
    s.tree.Sync(scene, screen);
    const auto& nodes    = s.tree.Nodes();
    auto&       elements = s.tree.Elements();
    if (nodes.empty()) return;
    auto& canvas = Canvas();
    canvas.SetViewport(size.x, size.y);
    canvas.BeginFrame();

    std::erase_if(g_meshes, [](const auto& mesh) {
        if (mesh.use_count() > 1) return false;
        mesh->Release();
        return true;
    });
    if (std::find(g_meshes.begin(), g_meshes.end(), s.mesh) == g_meshes.end()) {
        if (!s.mesh) s.mesh = std::make_shared<ui::UIRetainedMesh>();
        g_meshes.push_back(s.mesh);
    }

    const State::Drawn drawn{at, size, zoom, g_pictures, ui::UIFontManager::Get().Generation()};
    const bool         all = drawn != s.drawn;
    s.drawn                = drawn;
    if (s.focused != s.drawnFocus) {
        for (size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].entity == s.focused || nodes[i].entity == s.drawnFocus)
                elements[i].redraw = true;
        s.drawnFocus = s.focused;
    }

    mat3 view(zoom);
    view[2] = {vec2(at), 1.0f};
    ui::UIGeometry geometry;
    for (size_t i = 0; i < nodes.size(); ++i) {
        Seen& element = elements[i];
        if (!all && !element.redraw) continue;
        element.redraw = false;
        UINode node    = nodes[i];
        node.toScreen  = view * node.toScreen;
        node.cuts      = Viewed(node.cuts, vec2(at), zoom);
        node.clip      = node.clip * zoom + vec4(vec2(at), vec2(at));
        node.clip      = {glm::max(vec2(node.clip), vec2(0.0f)),
                          glm::min(vec2(node.clip.z, node.clip.w), vec2(size))};
        if (node.clip.z > node.clip.x && node.clip.w > node.clip.y && node.opacity > 0.0f)
            s.DrawElement(node);
        canvas.Take(geometry, node.cuts);
        s.mesh->Store(element.part, geometry);
        if (element.Scrolls())
            DrawBars(node);
        else if (element.bar.count == 0)
            continue;
        canvas.Take(geometry, element.Scrolls() ? CutsIn(node) : nullptr);
        s.mesh->Store(element.bar, geometry);
    }

    if (s.tree.TakeReordered() || s.mesh->OutOfOrder()) {
        s.mesh->BeginOrder();
        std::vector<size_t> scrolls;  // open ones: their bars go over what is in them
        for (size_t i = 0; i <= nodes.size(); ++i) {
            while (!scrolls.empty() && nodes[scrolls.back()].end <= static_cast<int>(i))
                s.mesh->Place(elements[scrolls.back()].bar), scrolls.pop_back();
            if (i == nodes.size()) break;
            s.mesh->Place(elements[i].part);
            if (elements[i].Scrolls()) scrolls.push_back(i);
        }
        s.mesh->EndOrder();
    }
    canvas.Draw(*s.mesh);
}

}  // namespace se
