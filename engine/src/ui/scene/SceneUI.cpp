#include "engine/ui/scene/SceneUI.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>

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
#include "engine/ui/scene/UIComponents.h"

namespace se {
namespace {

using glm::mat3;
using glm::vec2;
using glm::vec4;

std::unique_ptr<ui::UICanvas2D> g_canvas;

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

// ---- layout

class Builder {
   public:
    Builder(Scene& scene, const vec2& screen) : scene_(scene), screen_(screen) {}

    std::vector<UINode> Run() {
        std::vector<std::pair<int, Entity>> canvases;
        for (const auto handle : scene_.GetRegistry().view<UICanvasComponent>()) {
            const Entity entity(handle, &scene_);
            bool         inner = false;  // (a canvas in a canvas is one of its elements)
            for (Entity e = entity.GetParent(); e.IsValid() && !inner; e = e.GetParent())
                inner = Find<UICanvasComponent>(e) != nullptr;
            const auto& canvas = *Find<UICanvasComponent>(entity);
            if (!inner && canvas.Visible) canvases.push_back({canvas.Order, entity});
        }
        std::sort(canvases.begin(), canvases.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first < b.first : Scene::ComesBefore(a.second, b.second);
        });
        for (const auto& [order, entity] : canvases) {
            const auto& canvas = *Find<UICanvasComponent>(entity);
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

    // The size an element asks of the layout it is in.
    vec2 Wanted(Entity entity) const {
        vec2 size = Find<UIRectComponent>(entity)->Size;
        Fit(entity, size);
        return size;
    }

    // A layout with FitContent is as long as what is in it.
    void Fit(Entity entity, vec2& size) const {
        const auto* layout = Find<UILayoutComponent>(entity);
        if (!layout || !layout->FitContent) return;
        const int   axis    = layout->Direction == UIDirection::Horizontal ? 0 : 1;
        const vec4  pad     = layout->Padding;
        const float around  = axis == 0 ? pad.x + pad.z : pad.y + pad.w;
        const auto  members = Members(entity);
        size[axis]          = around + Length(*layout, members, size.x);
    }

    float Length(const UILayoutComponent& layout, const std::vector<Entity>& members,
                 float width) const {
        if (members.empty()) return 0.0f;
        const auto count = static_cast<int>(members.size());
        if (layout.Direction == UIDirection::Grid) {
            const int columns = Columns(layout, width), rows = (count + columns - 1) / columns;
            return static_cast<float>(rows) * (layout.CellSize.y + layout.Spacing) - layout.Spacing;
        }
        const int axis = layout.Direction == UIDirection::Horizontal ? 0 : 1;
        float     sum  = layout.Spacing * static_cast<float>(count - 1);
        for (Entity member : members) sum += Wanted(member)[axis];
        return sum;
    }

    std::vector<Slot> Slots(const UILayoutComponent& layout, const std::vector<Entity>& members,
                            const vec2& size) const {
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
        float at =
            from[axis] + std::max(0.0f, room[axis] - Length(layout, members, size.x)) * factor;
        for (Entity member : members) {
            Slot slot{from, Wanted(member)};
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

    void Children(int index) {
        const UINode parent = nodes_[static_cast<size_t>(index)];  // (the list grows)
        mat3         place  = parent.toScreen;
        vec4         clip   = parent.clip;
        auto*        scroll = Find<UIScrollComponent>(parent.entity);
        if (scroll) {
            place = place * Move(-vec2(scroll->Offset));
            vec2 low(1e9f), high(-1e9f);
            for (int i = 0; i < 4; ++i) {
                const vec2 corner = parent.ToScreen(parent.size * vec2(i & 1, i >> 1));
                low = glm::min(low, corner), high = glm::max(high, corner);
            }
            clip = {glm::max(vec2(clip), low), glm::min(vec2(clip.z, clip.w), high)};
        }

        std::vector<Slot> slots;
        const auto*       layout = Find<UILayoutComponent>(parent.entity);
        if (layout) slots = Slots(*layout, Members(parent.entity), parent.size);

        vec2   content(0.0f);
        size_t next = 0;
        for (Entity child : parent.entity.GetChildren()) {
            if (!Shown(child)) continue;
            UINode node;
            node.entity      = child;
            node.parent      = index;
            node.clip        = clip;
            node.opacity     = parent.opacity;
            const auto* rect = Find<UIRectComponent>(child);
            if (!rect) {  // (an entity that only holds others)
                node.size = parent.size, node.toScreen = place;
                Add(node);
                continue;
            }
            const vec2 pivot = rect->Pivot;
            vec2       at;  // of the pivot
            if (layout) {
                const Slot& slot = slots[next++];
                node.size = slot.size, at = slot.at + slot.size * pivot;
                node.inLayout = true;
            } else {
                const vec2 low = rect->AnchorMin, high = rect->AnchorMax;
                node.size = glm::max((high - low) * parent.size + vec2(rect->Size), vec2(0.0f));
                Fit(child, node.size);
                at = glm::mix(low, high, pivot) * parent.size + vec2(rect->Position);
            }
            content           = glm::max(content, at + node.size * (1.0f - pivot));
            const float angle = glm::radians(rect->Rotation), c = std::cos(angle),
                        s = std::sin(angle);
            mat3 turn(1.0f);
            turn[0]       = {c * rect->Scale.x, s * rect->Scale.x, 0.0f};
            turn[1]       = {-s * rect->Scale.y, c * rect->Scale.y, 0.0f};
            node.toScreen = place * Move(at) * turn * Move(-node.size * pivot);
            node.opacity *= glm::clamp(rect->Opacity, 0.0f, 1.0f);
            Add(node);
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

    Letters(const std::string& file, float size, float scale) : id(FontId(file)) {
        pixels = std::clamp(std::round(size * scale), 1.0f, 256.0f);
        unit   = size / pixels;
        font   = ui::UIFontManager::Get().GetFont(id, pixels);
    }
    float Width(const std::string& text) const {
        return font ? font->MeasureWidth(text) * unit : 0.0f;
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

void DrawImage(const UINode& node, const UIImageComponent& image, const vec4& tint) {
    auto&         canvas = Canvas();
    ui::DrawBox   box;
    const Picture picture = LoadPicture(image.File);
    if (!image.File.empty() && !picture.id) return;
    box.rect         = {0.0f, 0.0f, node.size};
    box.color        = Faded(vec4(image.Color) * tint, node.opacity);
    box.radius       = image.Radius;
    box.textureId    = picture.id;
    const float fill = glm::clamp(image.Fill, 0.0f, 1.0f);
    vec4        part{0.0f, 0.0f, 1.0f, 1.0f};
    if (image.FillFrom == UISide::Left) part.z = fill;
    if (image.FillFrom == UISide::Right) part.x = 1.0f - fill;
    if (image.FillFrom == UISide::Top) part.w = fill;
    if (image.FillFrom == UISide::Bottom) part.y = 1.0f - fill;
    box.part = part;

    const vec2 of = picture.size;
    if (picture.id && image.Fit == UIImageFit::Slice) {
        const vec4 s = glm::max(vec4(image.Slice), vec4(0.0f));
        const vec2 squeeze =
            glm::min(vec2(1.0f), node.size / glm::max(vec2(s.x + s.z, s.y + s.w), vec2(1e-3f)));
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
                const vec2  uv0{u[i], v[j]}, uv1{u[i + 1], v[j + 1]};
                piece.rect   = {vec2(x[i], y[j]) + a * size, (b - a) * size};
                piece.uvRect = {glm::mix(uv0, uv1, a), glm::mix(uv0, uv1, b)};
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
                box.uvRect      = {(1.0f - seen) * 0.5f, (1.0f + seen) * 0.5f};
            }
        }
        if (box.color.a > 0.0f) canvas.DrawBox(box);
    }
    if (image.BorderWidth > 0.0f && image.BorderColor.a > 0.0f) {
        box.rect      = {0.0f, 0.0f, node.size};
        box.color     = Faded(vec4(image.BorderColor) * tint, node.opacity);
        box.line      = image.BorderWidth;
        box.textureId = 0;
        canvas.DrawBox(box);
    }
}

void DrawText(const UINode& node, const UITextComponent& text) {
    const Letters letters(text.Font, std::max(1.0f, text.FontSize), node.Scale());
    if (!letters.font || text.Text.empty()) return;
    const auto  lines  = Lines(letters, text.Text, node.size.x, text.Wrap);
    const float step   = letters.Height() * text.LineSpacing;
    const float height = step * static_cast<float>(lines.size() - 1) + letters.Height();
    float       y      = (node.size.y - height) * static_cast<float>(text.VerticalAlign) * 0.5f;
    for (const auto& line : lines) {
        const float x = (node.size.x - letters.Width(line)) * static_cast<float>(text.Align) * 0.5f;
        if (text.ShadowColor.a > 0.0f)
            Canvas().DrawTextIn(line, vec2(x, y) + vec2(text.ShadowOffset),
                                Faded(text.ShadowColor, node.opacity), letters.id, letters.pixels,
                                letters.unit);
        Canvas().DrawTextIn(line, {x, y}, Faded(text.Color, node.opacity), letters.id,
                            letters.pixels, letters.unit);
        y += step;
    }
}

float SliderInset(const UINode& node, const UISliderComponent& s) {
    return std::min(std::max(s.HandleSize, s.Thickness), node.size.x) * 0.5f;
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

    vec2 Screen() const {
        if (size.x > 0.0f) return size;
        const auto& window = Application::Get().GetWindow();
        return {static_cast<float>(window.GetWidth()), static_cast<float>(window.GetHeight())};
    }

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
};

SceneUI::SceneUI() : state_(std::make_unique<State>()) {}
SceneUI::~SceneUI() = default;

void SceneUI::SetScreen(const Vector2& at, const Vector2& size, const Vector2& resolution) {
    const vec2 own(resolution);
    state_->at = at, state_->size = own.x > 0.0f && own.y > 0.0f ? own : vec2(size);
    state_->shown = size;
}

std::vector<UINode> SceneUI::Layout(Scene& scene, const Vector2& screen) const {
    return Builder(scene, screen).Run();
}

bool SceneUI::PointerOver() const {
    return state_->over;
}
Entity SceneUI::Hovered() const {
    return state_->hovered;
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
    if (g_canvas) g_canvas->Shutdown();
    g_canvas.reset();
    ui::UIFontManager::Get().Shutdown();
}

void SceneUI::ReloadImages() {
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

void SceneUI::Update(Scene& scene, float dt) {
    State& s = *state_;
    for (Entity* entity : {&s.pressed, &s.focused})
        if (!Alive(scene, *entity)) *entity = {};
    s.hovered = {}, s.over = false;
    if (scene.GetRegistry().view<UICanvasComponent>().empty()) return;

    auto&      input = InputManager::Get();
    const auto nodes = Layout(scene, Vector2(s.Screen()));
    const auto find  = [&](Entity entity) -> const UINode* {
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
        const auto& node  = nodes[static_cast<size_t>(i)];
        const auto* image = Find<UIImageComponent>(node.entity);
        if ((ControlOf(node.entity) || Find<UIScrollComponent>(node.entity) ||
             (image && image->BlocksMouse)) &&
            node.Contains(mouse))
            hit = i;
    }
    s.over = hit >= 0;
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
    for (const auto& node : nodes) {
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
        if (!s.focused.IsValid()) return;  // (Enter was for the field)
    }
    s.Walk(scene, nodes);
}

// ---- drawing

void SceneUI::Draw(Scene& scene) {
    Draw(scene, Vector2(state_->Screen()));
}

void SceneUI::Draw(Scene& scene, const Vector2& screen) {
    Draw(scene, screen, {0.0f, 0.0f}, 1.0f, screen);
}

void SceneUI::Draw(Scene& scene, const Vector2& screen, const Vector2& at, float zoom,
                   const Vector2& size) {
    if (scene.GetRegistry().view<UICanvasComponent>().empty()) return;
    auto nodes = Layout(scene, screen);
    if (nodes.empty()) return;
    mat3 view(zoom);
    view[2] = {vec2(at), 1.0f};
    for (auto& node : nodes) {
        node.toScreen = view * node.toScreen;
        node.clip     = node.clip * zoom + vec4(vec2(at), vec2(at));
        node.clip     = {glm::max(vec2(node.clip), vec2(0.0f)),
                         glm::min(vec2(node.clip.z, node.clip.w), vec2(size))};
    }
    auto& canvas = Canvas();
    canvas.SetViewport(size.x, size.y);
    canvas.BeginFrame();

    vec4       clip(-1.0f);
    const auto cut = [&](const vec4& to) {
        if (to == clip) return;
        if (clip.x >= 0.0f) canvas.PopScissor();
        clip           = to;
        const vec2 low = glm::floor(vec2(to)), high = glm::ceil(vec2(to.z, to.w));
        canvas.PushScissor({low, glm::max(high - low, vec2(0.0f))});
    };
    const auto bar = [&](const UINode& node) {
        const auto& scroll = *Find<UIScrollComponent>(node.entity);
        cut(node.clip);
        canvas.PushTransform(node.toScreen);
        for (const int axis : {0, 1}) {
            const float content = axis ? scroll.Content.y : scroll.Content.x,
                        room    = node.size[axis];
            if (!(axis ? scroll.Vertical : scroll.Horizontal) || content <= room + 0.5f ||
                room <= 0)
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
    };

    std::vector<int> scrolls;  // open ones: their bars go over what is in them
    for (int i = 0; i <= static_cast<int>(nodes.size()); ++i) {
        while (!scrolls.empty() && nodes[static_cast<size_t>(scrolls.back())].end <= i)
            bar(nodes[static_cast<size_t>(scrolls.back())]), scrolls.pop_back();
        if (i == static_cast<int>(nodes.size())) break;
        const UINode& node = nodes[static_cast<size_t>(i)];
        const Entity  e    = node.entity;
        if (Find<UIScrollComponent>(e)) scrolls.push_back(i);
        if (node.clip.z <= node.clip.x || node.clip.w <= node.clip.y || node.opacity <= 0.0f)
            continue;
        cut(node.clip);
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
                        x     = glm::mix(inset, node.size.x - inset, SliderPart(*s)),
                        thick = s->Thickness;
            const float dim   = s->Interactable ? 1.0f : 0.5f;
            const auto  tone  = [&](const Vector4& c) { return Vector4(Faded(c, dim)); };
            painter.Box({inset - thick * 0.5f, middle - thick * 0.5f},
                        {node.size.x - inset * 2.0f + thick, thick}, tone(s->Background),
                        thick * 0.5f);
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
            const bool    typing = e == state_->focused;
            const Letters letters(f->Font, std::max(1.0f, f->FontSize), node.Scale());
            const float   caret =
                            letters.Width(Hidden(*f, static_cast<size_t>(std::max(0, f->Caret)))),
                        room  = std::max(1.0f, node.size.x - f->Padding * 2.0f),
                        shift = typing ? std::max(0.0f, caret - room) : 0.0f;
            const float y     = (node.size.y - letters.Height()) * 0.5f;
            const vec2  low   = node.ToScreen({f->Padding - 2.0f, 0.0f}),
                       high   = node.ToScreen({node.size.x - f->Padding + 2.0f, node.size.y});
            if (std::abs(node.toScreen[0].y) < 1e-4f)
                cut({glm::max(vec2(node.clip), low),
                     glm::min(vec2(node.clip.z, node.clip.w), high)});
            if (f->Text.empty() && !typing) {
                painter.Text(f->Placeholder, {f->Padding, y}, f->FontSize, f->PlaceholderColor,
                             f->Font);
            } else {
                painter.Text(Hidden(*f, f->Text.size()), {f->Padding - shift, y}, f->FontSize,
                             f->Color, f->Font);
            }
            if (typing && f->Blink < 0.5f)
                painter.Box({f->Padding - shift + caret, y}, {2.0f, letters.Height()}, f->Color);
            cut(node.clip);
        }
        if (const auto* script = Find<ScriptComponent>(e); script && Find<UIRectComponent>(e)) {
            const auto components = script->components;
            for (const auto& c : components)
                if (c) c->OnDrawUI(painter);
        }
        if (e == state_->focused && !Find<UIInputFieldComponent>(e))
            painter.Outline({-4.0f, -4.0f}, Vector2(node.size + 8.0f), {1, 1, 1, 0.8f}, 2.0f, 8.0f);
        canvas.PopTransform();
    }
    if (clip.x >= 0.0f) canvas.PopScissor();
    canvas.EndFrame();
    canvas.Render();
}

}  // namespace se
