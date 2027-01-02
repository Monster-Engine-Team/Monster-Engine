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
#include "engine/ui/native/render/UITransform.h"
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
    float Above() const {  // from the top of a line to what the letters stand on
        return font ? font->GetAscender() * unit : 0.0f;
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

// ---- text with marks (UITextComponent::Rich)

struct RichLook {
    vec4        color{1.0f};
    float       size = 0.0f;
    std::string font;
    bool        struck = false, underlined = false;

    bool operator==(const RichLook&) const = default;
};

// Letters that look the same, spaces, a picture, or the end of a line.
struct RichPiece {
    enum class Kind { Letters, Space, Picture, End } kind = Kind::Letters;
    std::string text;  // a picture's file
    RichLook    look;
    bool        tinted = false;  // a picture in the color of the text
    float       larger = 1.0f;   // a picture, than the letters

    float x = 0.0f, width = 0.0f;      // in its line
    float above = 0.0f, below = 0.0f;  // of what the letters stand on
};

struct RichLine {
    std::vector<RichPiece> pieces;
    float                  width = 0.0f, above = 0.0f, below = 0.0f;
};

bool ReadNumber(std::string_view text, float& out) {
    const auto end = text.data() + text.size();
    return !text.empty() && std::from_chars(text.data(), end, out).ptr == end;
}

// What is not a mark stays in the text as it is.
std::vector<RichPiece> ReadRich(const UITextComponent& text) {
    using Kind = RichPiece::Kind;
    std::vector<RichPiece> pieces;
    std::vector<RichLook>  open{
        {.color = text.Color, .size = std::max(1.0f, text.FontSize), .font = text.Font}};
    const auto mark = [&](std::string_view tag) {
        RichLook look = open.back();
        if (tag == "/") {
            if (open.size() > 1) open.pop_back();
            return true;
        }
        if (tag == "s") {
            look.struck = true;
        } else if (tag == "u") {
            look.underlined = true;
        } else if (tag.starts_with("#")) {
            uint32_t   value = 0;
            const auto end   = tag.data() + tag.size();
            if ((tag.size() != 7 && tag.size() != 9) ||
                std::from_chars(tag.data() + 1, end, value, 16).ptr != end)
                return false;
            if (tag.size() == 7) value = value << 8 | 0xFF;
            look.color = vec4(value >> 24, value >> 16 & 255, value >> 8 & 255, value & 255) /
                         255.0f * vec4(1.0f, 1.0f, 1.0f, text.Color.a);
        } else if (tag.starts_with("size=")) {
            float by = 1.0f;
            if (!ReadNumber(tag.substr(5), by) || !(by > 0.0f) || by > 100.0f) return false;
            look.size = std::max(1.0f, look.size * by);
        } else if (tag.starts_with("font=")) {
            look.font = tag.substr(5);
        } else if (tag.starts_with("img=") || tag.starts_with("icon=")) {
            RichPiece        piece{.kind = Kind::Picture, .look = look, .tinted = tag[1] == 'c'};
            std::string_view file = tag.substr(tag.find('=') + 1);
            if (const size_t space = file.rfind(' ');
                space != file.npos && ReadNumber(file.substr(space + 1), piece.larger))
                file = file.substr(0, space);
            if (file.empty()) return false;
            piece.larger = std::clamp(piece.larger, 0.01f, 100.0f);
            piece.text   = file;
            pieces.push_back(std::move(piece));
            return true;
        } else {
            return false;
        }
        open.push_back(std::move(look));
        return true;
    };
    const std::string_view all = text.Text;
    for (size_t at = 0; at < all.size();) {
        if (all[at] == '[') {
            const size_t end = all.find(']', at);
            if (end != all.npos && mark(all.substr(at + 1, end - at - 1))) {
                at = end + 1;
                continue;
            }
        }
        const Kind kind = all[at] == '\n'  ? Kind::End
                          : all[at] == ' ' ? Kind::Space
                                           : Kind::Letters;
        if (pieces.empty() || kind == Kind::End || pieces.back().kind != kind ||
            pieces.back().look != open.back())
            pieces.push_back({.kind = kind, .look = open.back()});
        pieces.back().text += all[at++];
    }
    pieces.push_back({.kind = Kind::End, .look = open.back()});
    return pieces;
}

// The lines of a text with marks. A word may have several looks in it, and a picture beside letters
// belongs to their word. All of a line stands on the same height, and it is as tall as it needs.
std::vector<RichLine> RichLines(const UITextComponent& text, float width, float scale) {
    using Kind          = RichPiece::Kind;
    const float spaced  = text.LetterSpacing;
    const auto  letters = [&](const RichLook& look) {
        return Letters(look.font, look.size, scale, spaced);
    };
    // (With the room after its last letter: a line takes that of its last one off.)
    const auto measure = [&](RichPiece& piece) {
        const float size = piece.look.size;
        if (piece.kind == Kind::Picture) {
            const Picture picture = LoadPicture(piece.text);
            const float   tall    = size * piece.larger;
            piece.width           = picture.id ? tall * static_cast<float>(picture.size.x) /
                                                     static_cast<float>(std::max(picture.size.y, 1))
                                               : 0.0f;
            piece.width += spaced * size;
            piece.above = size * 0.35f + tall * 0.5f, piece.below = tall * 0.5f - size * 0.35f;
            return;
        }
        const Letters one = letters(piece.look);
        piece.above = one.Above(), piece.below = one.Height() - one.Above();
        piece.width = piece.kind == Kind::End ? 0.0f : one.Width(piece.text) + one.spacing;
    };
    std::vector<RichLine>  lines;
    RichLine               line;
    std::vector<RichPiece> gap, word;
    float                  gapWide = 0.0f, wordWide = 0.0f;

    const auto add = [&](std::vector<RichPiece>& from) {
        for (auto& piece : from) {
            auto* last = line.pieces.empty() ? nullptr : &line.pieces.back();
            line.width += piece.width;
            if (last && last->kind == Kind::Letters && piece.kind != Kind::Picture &&
                last->look == piece.look)
                last->text += piece.text, last->width += piece.width;
            else
                line.pieces.push_back(std::move(piece));
            // (A space is drawn with the letters beside it: one line strikes them all out.)
            if (line.pieces.back().kind == Kind::Space) line.pieces.back().kind = Kind::Letters;
        }
        from.clear();
    };
    const auto endLine = [&](const RichPiece& end) {
        float x = 0.0f;
        for (auto& piece : line.pieces) {
            piece.x    = x, x += piece.width;
            line.above = std::max(line.above, piece.above);
            line.below = std::max(line.below, piece.below);
        }
        if (line.pieces.empty())
            line.above = end.above, line.below = end.below;
        else
            line.width -= spaced * line.pieces.back().look.size,
                line.pieces.back().width -= spaced * line.pieces.back().look.size;
        lines.push_back(std::exchange(line, {}));
    };
    const auto endWord = [&] {
        if (word.empty()) return;
        const float after = spaced * word.back().look.size;
        if (text.Wrap && !line.pieces.empty() &&
            line.width + gapWide + wordWide - after > width + 0.5f) {
            endLine(word.back());
            gap.clear();
        }
        add(gap), add(word);
        gapWide = wordWide = 0.0f;
    };
    for (auto& piece : ReadRich(text)) {
        measure(piece);
        if (piece.kind == Kind::Space) {
            endWord();
            gapWide += piece.width;
            gap.push_back(std::move(piece));
        } else if (piece.kind == Kind::End) {
            endWord();
            add(gap);
            gapWide = 0.0f;
            endLine(piece);
        } else {
            wordWide += piece.width;
            word.push_back(std::move(piece));
        }
    }
    return lines;
}

vec2 RichSize(const std::vector<RichLine>& lines, float spacing) {
    vec2 size(0.0f);
    for (const auto& line : lines) {
        const float tall = line.above + line.below;
        size.x           = std::max(size.x, line.width);
        size.y += &line == &lines.back() ? tall : tall * spacing;
    }
    return size;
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
        bool        colors, rich;
        uint32_t    pictures;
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
                text.Colors,
                text.Rich,
                text.Rich ? g_pictures : 0u};
    if (const auto it = known.find(asked); it != known.end()) return it->second;
    if (known.size() >= kMost) known.clear();
    const vec2 size = text.Rich ? RichSize(RichLines(text, width, scale), text.LineSpacing)
                                : Write(letters, text, width).size;
    return known[std::move(asked)] = size;
}

// ---- cuts

// What is in this element is not seen past its edges.
bool CutsChildren(Entity entity) {
    const auto* image = Find<UIImageComponent>(entity);
    return (image && image->CutsChildren) || Find<UIScrollComponent>(entity);
}

// How far from each edge of a scrolled area what is in it fades: only where there is more of it.
vec4 Fades(const UINode& node) {
    const auto* scroll = Find<UIScrollComponent>(node.entity);
    if (!scroll || scroll->Fade <= 0.0f) return vec4(0.0f);
    const vec2 before = glm::max(vec2(scroll->Offset), vec2(0.0f)),
               after  = glm::max(vec2(scroll->Content) - node.size - before, vec2(0.0f));
    const vec2 ways{scroll->Horizontal, scroll->Vertical};
    return glm::min(vec4(before * ways, after * ways), vec4(scroll->Fade));
}

enum class CutBy { Edges, EdgesAndFade, MaskOnly };

// What cuts the children of an element that cuts them: what cuts itself, and its own edges. Those
// of an upright one with square corners are left to its `clip`. MaskOnly: what cuts the element.
ui::UICutsPtr CutsIn(const UINode& node, CutBy by = CutBy::EdgesAndFade) {
    static const bool on = [] {
        const char* value = std::getenv("SE_UI_CUTS");
        return !value || value[0] != '0';
    }();
    const auto* image   = Find<UIImageComponent>(node.entity);
    const auto* effects = Find<UIEffectsComponent>(node.entity);
    const bool  masked  = image && effects && !effects->Mask.empty();
    const float radius  = image ? std::max(image->Radius, 0.0f) : 0.0f;
    const vec4  fades   = by == CutBy::EdgesAndFade ? Fades(node) : vec4(0.0f);
    const vec2  right = node.toScreen[0], down = node.toScreen[1];
    const bool  tilted  = ui::Tilted(node.toScreen);
    const bool  upright = !tilted && std::abs(right.y) < 1e-4f && std::abs(down.x) < 1e-4f;
    const bool  edges   = by != CutBy::MaskOnly && (radius > 0.0f || !upright);
    if (!on || (!edges && !masked && fades == vec4(0.0f)) ||
        std::abs(glm::determinant(node.toScreen)) < 1e-9f)
        return node.cuts;

    auto cuts = std::make_shared<ui::UICuts>();
    if (node.cuts) {
        *cuts = *node.cuts;
        if (cuts->count ==
            ui::UICuts::kMost) {  // the outermost one goes: its upright rectangle still cuts
            std::move(cuts->rows.begin() + 2, cuts->rows.end(), cuts->rows.begin());
            std::move(cuts->corners.begin() + 1, cuts->corners.end(), cuts->corners.begin());
            std::move(cuts->depths.begin() + 1, cuts->depths.end(), cuts->depths.begin());
            std::move(cuts->fades.begin() + 1, cuts->fades.end(), cuts->fades.begin());
            --cuts->count;
            if (--cuts->maskAt < 0) cuts->maskAt = -1, cuts->maskFile.clear();
        }
    }
    const mat3 from  = glm::inverse(node.toScreen);
    const vec2 scale = ui::ScaleAt(node.toScreen, node.size * 0.5f),
               half  = node.size * scale * 0.5f;
    const auto at = static_cast<size_t>(cuts->count++);
    for (int axis : {0, 1})
        cuts->rows[at * 2 + static_cast<size_t>(axis)] = {
            vec3(from[0][axis] - from[0].z * node.size[axis] * 0.5f,
                 from[1][axis] - from[1].z * node.size[axis] * 0.5f,
                 from[2][axis] - from[2].z * node.size[axis] * 0.5f) *
                scale[axis],
            half[axis]};
    cuts->corners[at] = {std::min(radius * std::min(scale.x, scale.y), std::min(half.x, half.y)),
                         by == CutBy::MaskOnly ? 1.0f : 0.0f, 0.0f, 0.0f};
    cuts->depths[at]  = {from[0].z, from[1].z, from[2].z, tilted ? 1.0f : 0.0f};
    cuts->fades[at]   = fades * vec4(scale, scale);
    if (masked) cuts->maskAt = static_cast<int>(at), cuts->maskFile = effects->Mask;
    return cuts;
}

// The same edges, in a view of the screen that is moved and zoomed, with the picture loaded.
ui::UICutsPtr Viewed(const ui::UICutsPtr& cuts, const vec2& at, float zoom) {
    if (!cuts || (at == vec2(0.0f) && zoom == 1.0f && cuts->maskFile.empty())) return cuts;
    auto seen = std::make_shared<ui::UICuts>(*cuts);
    for (vec4& row : seen->rows) row.z = row.z * zoom - glm::dot(vec2(row), at), row.w *= zoom;
    for (vec4& corner : seen->corners) corner.x *= zoom;
    for (vec4& fade : seen->fades) fade *= zoom;
    for (vec4& depth : seen->depths)
        depth.z -= glm::dot(vec2(depth), at) / zoom, depth.x /= zoom, depth.y /= zoom;
    seen->mask = LoadPicture(seen->maskFile).id;
    return seen;
}

// ---- layout

vec4 ToneOf(Entity entity) {
    const auto* style = Find<UIStyleComponent>(entity);
    if (!style) return vec4(1.0f);
    return style->Tint.x < 0.0f ? vec4(style->Normal) : vec4(style->Tint);
}

// Out of the screen and into perspective, about the origin.
mat3 Tilt(const UITiltComponent& tilt) {
    const auto  clean = [](float v) { return std::abs(v) < 1e-6f ? 0.0f : v; };
    const float x = glm::radians(tilt.X), y = glm::radians(tilt.Y),
                away = std::max(tilt.Distance, 1.0f);
    const float sx = clean(std::sin(x)), cx = clean(std::cos(x)), sy = clean(std::sin(y)),
                cy = clean(std::cos(y));
    return {vec3(cy, 0.0f, sy / away), vec3(sx * sy, cx, -sx * cy / away), vec3(0.0f, 0.0f, 1.0f)};
}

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
            node.tint        = ToneOf(entity);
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
                const vec2 at = parent.size * vec2(i & 1, i >> 1);
                if (ui::DepthAt(parent.toScreen, at) < ui::kNearest) {  // (behind the eye)
                    low = vec2(-1e9f), high = vec2(1e9f);
                    break;
                }
                const vec2 corner = parent.ToScreen(at);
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
        node.tint        = parent.tint * ToneOf(child);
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
        const auto* tilt = Find<UITiltComponent>(child);
        if (tilt) turn = Tilt(*tilt) * turn;
        node.toScreen = room.place * Move(at) * turn * Move(-node.size * pivot);
        if (tilt && !tilt->TwoSided &&
            glm::determinant(ui::Along(node.toScreen, node.size * 0.5f)) <= 0.0f)
            node.clip = vec4(0.0f);  // its back is seen: nothing of it, nor of what is in it
        node.opacity *= glm::clamp(rect->Opacity, 0.0f, 1.0f);
        return node;
    }

    void Children(int index) {
        const UINode parent = nodes_[static_cast<size_t>(index)];  // (the list grows)
        auto*        scroll = Find<UIScrollComponent>(parent.entity);

        std::vector<Slot> slots;
        const auto*       layout = Find<UILayoutComponent>(parent.entity);
        if (layout) slots = Slots(*layout, Members(parent.entity), parent.size, parent.Scale());

        // Where it fades depends on how long what is in it is.
        if (scroll && scroll->Fade > 0.0f) scroll->Content = Vector2(Extent(parent, layout, slots));
        const Room room = Inside(parent);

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

    // The size of what is in a scrolled area.
    vec2 Extent(const UINode& parent, const UILayoutComponent* layout,
                const std::vector<Slot>& slots) const {
        const Room room{parent.toScreen, parent.clip, nullptr};
        vec2       content(0.0f);
        size_t     next = 0;
        for (Entity child : parent.entity.GetChildren()) {
            if (!Shown(child)) continue;
            const Slot* slot = layout && Find<UIRectComponent>(child) ? &slots[next++] : nullptr;
            Child(parent, 0, room, child, slot, &content);
        }
        if (layout) content += vec2(layout->Padding.z, layout->Padding.w);
        return content;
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
        Maybe<UITiltComponent>       tilt;
        Maybe<UIStyleComponent>      style;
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
             UILayoutComponent, UIScrollComponent, UITiltComponent, UIStyleComponent,
             ScriptComponent, RelationshipComponent>
        all_;
};

// The elements of a scene, laid out. Sync brings them up to date: only what a change reaches is
// laid out again, and marked to be drawn again.
//
//   what changed                                  laid out again
//   a color, a text, a picture                    nothing
//   the tint of a style                           nothing: what is in it is tinted again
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
        toned_.clear();
        for (int i = 0; i < Count(); ++i)
            if (const int from = Look(components, i); from >= 0) again.push_back(from);
        for (const int i : toned_) Tone(i);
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

    void Tone(int from) {
        for (int i = from; i < Node(from).end; ++i) {
            auto&      node = nodes_[static_cast<size_t>(i)];
            const vec4 tint =
                (node.parent < 0 ? vec4(1.0f) : Node(node.parent).tint) * ToneOf(node.entity);
            if (tint == node.tint) continue;
            node.tint = tint, seen_[static_cast<size_t>(i)].redraw = true;
        }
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
        const auto* tilt    = all.Find<UITiltComponent>(e);
        const auto* style   = all.Find<UIStyleComponent>(e);
        if (!seen.rest &&
            (effects || button || slider || toggle || field || layout || scroll || tilt || style))
            seen.rest = std::make_unique<Seen::Rest>();
        if (seen.rest) {
            auto& rest = *seen.rest;
            if (effects || rest.effects) {
                const std::string maskWas = rest.effects ? rest.effects->Mask : "";
                drawn |= Changed(effects, rest.effects);
                inside |= maskWas != (effects ? effects->Mask : "") && CutsChildren(Node(i).entity);
            }
            if (Changed(tilt, rest.tilt)) moved = drawn = true;
            if (Changed(style, rest.style)) toned_.push_back(i);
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
                    was.opacity != now.opacity || was.tint != now.tint || was.clip != now.clip ||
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
    std::vector<int>                                  toned_;  // their style changed, in this Sync
    bool                                              reordered_ = false;
};

vec4 Faded(vec4 color, float opacity) {
    color.a *= opacity;
    return color;
}

vec4 Toned(const vec4& color, const UINode& node) {
    return Faded(color * node.tint, node.opacity);
}

// ---- images

// What is behind a box, blurred: as a box of its own, with its edges.
// `end`: how much of it is left at the end of the gradient of the box.
void DrawBehind(const UINode& node, ui::DrawBox box, float blur, float end = 1.0f) {
    static const bool on = [] {
        const char* value = std::getenv("SE_UI_BLUR");
        return !value || value[0] != '0';
    }();
    box.color  = vec4(1.0f, 1.0f, 1.0f, node.opacity * node.tint.a);
    box.behind = blur * node.Scale();
    if (end == 1.0f) box.blend = ui::DrawBox::Blend::None;
    box.endColor = Faded(box.color, glm::clamp(end, 0.0f, 1.0f));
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
    box.color        = Toned(vec4(image.Color) * tint, node);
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
        shadow.color  = Toned(effects.ShadowColor, node);
        shadow.offset = effects.ShadowOffset;
        shadow.blur = std::max(effects.ShadowBlur, 0.0f), shadow.spread = effects.ShadowSpread;
        // (Under what hides it anyway, there is no seam between the two.)
        shadow.under = box.color.a >= 1.0f && !picture.id && fill >= 1.0f &&
                       effects.ArcSweep >= 360.0f &&
                       (effects.Gradient == UIGradient::None || effects.GradientColor.a >= 1.0f);
        canvas.DrawShadow(shadow);
    }
    if (effects.Gradient != UIGradient::None) {
        const vec2 from = effects.GradientFrom, to = effects.GradientTo, span = to - from;
        box.endColor = Toned(vec4(effects.GradientColor) * tint, node);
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

    if (effects.BackgroundBlur > 0.0f)
        DrawBehind(node, box, effects.BackgroundBlur, effects.BackgroundBlurEnd);
    box.textureId = picture.id;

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
        box.color     = Toned(vec4(image.BorderColor) * tint, node);
        box.line      = image.BorderWidth;
        box.textureId = 0;
        box.blend     = ui::DrawBox::Blend::None;
        box.roundEnds = effects.RoundEnds;
        box.sides     = effects.BorderSides;
        canvas.DrawBox(box);
    }
}

void DrawRich(const UINode& node, const UITextComponent& text) {
    const auto  lines  = RichLines(text, node.size.x, node.Scale());
    const float top    = (node.size.y - RichSize(lines, text.LineSpacing).y) *
                         static_cast<float>(text.VerticalAlign) * 0.5f;
    const auto  pieces = [&](const auto& draw) {
        float y = top;
        for (const auto& line : lines) {
            const float x = (node.size.x - line.width) * static_cast<float>(text.Align) * 0.5f;
            for (const auto& piece : line.pieces) draw(piece, vec2(x + piece.x, y + line.above));
            y += (line.above + line.below) * text.LineSpacing;
        }
    };
    // `at`: where the letters start, on the line they stand on.
    const auto put = [&](const RichPiece& piece, const vec2& at, const vec4& color, float outline,
                         float blur) {
        if (piece.kind == RichPiece::Kind::Picture) return;
        const Letters letters(piece.look.font, piece.look.size, node.Scale(), text.LetterSpacing);
        if (!letters.font) return;
        Canvas().DrawTextIn(piece.text, at - vec2(0.0f, piece.above), Toned(color, node),
                            letters.id, letters.pixels, letters.unit,
                            {.spacing = letters.spacing / letters.unit,
                             .outline = outline / letters.unit,
                             .blur    = blur / letters.unit});
    };
    const float outline = text.OutlineColor.a > 0.0f ? std::max(text.OutlineWidth, 0.0f) : 0.0f;
    if (text.ShadowColor.a > 0.0f)
        pieces([&](const RichPiece& piece, const vec2& at) {
            put(piece, at + vec2(text.ShadowOffset), text.ShadowColor, outline,
                std::max(text.ShadowBlur, 0.0f));
        });
    if (outline > 0.0f)
        pieces([&](const RichPiece& piece, const vec2& at) {
            put(piece, at, text.OutlineColor, outline, 0.0f);
        });
    pieces([&](const RichPiece& piece, const vec2& at) {
        const RichLook& look = piece.look;
        if (piece.kind == RichPiece::Kind::Picture) {
            ui::DrawBox   box;
            const Picture picture = LoadPicture(piece.text);
            const vec2    size(picture.size);
            const float   tall = piece.above + piece.below;
            box.textureId      = picture.id;
            box.rect = {at - vec2(0.0f, piece.above), tall * size.x / std::max(size.y, 1.0f), tall};
            box.color =
                Toned(piece.tinted ? look.color : vec4(1.0f, 1.0f, 1.0f, look.color.a), node);
            if (box.textureId) Canvas().DrawBox(box);
        }
        put(piece, at, look.color, 0.0f, 0.0f);
        const float thick = std::max(look.size * 0.07f, 1.0f / std::max(node.Scale(), 1e-3f));
        const auto  rule  = [&](float y) {
            ui::DrawBox box;
            box.rect  = {at.x, at.y + y - thick * 0.5f, piece.width, thick};
            box.color = Toned(look.color, node);
            Canvas().DrawBox(box);
        };
        if (look.struck) rule(look.size * -0.27f);
        if (look.underlined) rule(look.size * 0.13f);
    });
}

void DrawText(const UINode& node, const UITextComponent& text) {
    if (text.Rich) {
        DrawRich(node, text);
        return;
    }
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
        Canvas().DrawTextIn(piece, at, Toned(color, node), letters.id, letters.pixels, letters.unit,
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
        const float ends = std::max(scroll.BarEnds, 0.0f), track = room - 2.0f * ends;
        if (track <= 0.0f) continue;
        const float most = scroll.BarMost > 0.0f ? std::min(scroll.BarMost, track) : track;
        const float size =
            std::clamp(track * room / content, std::min(scroll.BarLeast, most), most);
        const float at =
            ends +
            glm::clamp((axis ? scroll.Offset.y : scroll.Offset.x) / (content - room), 0.0f, 1.0f) *
                (track - size);
        const float wide = scroll.BarWidth, side = node.size[1 - axis] - scroll.BarMargin - wide;
        ui::DrawBox box;
        box.radius = scroll.BarRadius;
        if (scroll.Track.a > 0.0f) {
            const float thick = scroll.TrackWidth > 0.0f ? scroll.TrackWidth : wide,
                        from  = side + (wide - thick) * 0.5f;
            box.rect  = axis ? vec4(from, ends, thick, track) : vec4(ends, from, track, thick);
            box.color = Toned(scroll.Track, node);
            canvas.DrawBox(box);
        }
        box.rect  = axis ? vec4(side, at, wide, size) : vec4(at, side, size, wide);
        box.color = Toned(scroll.Bar, node);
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

// ---- walking from one control to another

// The controls of a layout that can be chosen. Elements are given by their place in it, or -1.
class Walker {
   public:
    // `asked`: only those of a canvas with Navigation.
    Walker(const std::vector<UINode>& nodes, bool asked = true) : nodes_(nodes) {
        bool on = true;
        for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
            const auto& node = Node(i);
            if (node.parent < 0) on = !asked || Find<UICanvasComponent>(node.entity)->Navigation;
            const auto* control = on ? ControlOf(node.entity) : nullptr;
            // (No clip: the back of something that is turned away.)
            if (control && control->Interactable && node.clip != vec4(0.0f)) all_.push_back(i);
        }
    }

    bool Empty() const {
        return all_.empty();
    }
    int Of(Entity entity) const {
        for (int i = 0; entity.IsValid() && i < static_cast<int>(nodes_.size()); ++i)
            if (Node(i).entity == entity) return i;
        return -1;
    }
    bool Usable(int i) const {
        return std::binary_search(all_.begin(), all_.end(), i);
    }

    // The window over all others, if there is one: the arrows do not leave it.
    int Window() const {
        int window = -1;
        for (const int i : all_)
            for (int up = Node(i).parent; up >= 0; up = Node(up).parent)
                if (const auto* group = Group(up); group && group->Closed)
                    window = std::max(window, up);
        return window;
    }

    // The one to choose when nothing is.
    int Start() const {
        const int window = Window();
        return window >= 0 ? Into(window, -1) : Empty() ? -1 : Arrive(all_.front(), -1);
    }

    // The one to choose in an element, coming from `from`.
    int Into(int element, int from) const {
        if (Usable(element)) return element;
        if (const int known = Known(element); known >= 0) return known;
        for (const int i : all_)
            if (Holds(element, i)) return Arrive(i, from);
        return -1;
    }

    // `to`: one step right, left, down or up.
    int Next(int now, const vec2& to) const {
        if (const int linked = Linked(now, to); linked >= 0) return linked;
        for (int up = Node(now).parent;; up = Node(up).parent) {
            while (up >= 0 && !Group(up)) up = Node(up).parent;
            if (const int close = Nearest(now, to, up, false); close >= 0)
                return Arrive(close, now);
            if (up < 0) return -1;
            if (Group(up)->Wrap)
                if (const int wrapped = Nearest(now, to, up, true); wrapped >= 0)
                    return Arrive(wrapped, now);
            if (Group(up)->Closed) return -1;
        }
    }

   private:
    const UINode& Node(int i) const {
        return nodes_[static_cast<size_t>(i)];
    }
    const UIFocusGroupComponent* Group(int i) const {
        return Find<UIFocusGroupComponent>(Node(i).entity);
    }
    bool Holds(int element, int i) const {
        return i >= element && i < Node(element).end;
    }

    // What a group says to choose in it.
    int Known(int element) const {
        const auto* group = Group(element);
        if (!group) return -1;
        for (const Entity& entity : {group->Remember ? group->Last : Entity(), group->First})
            if (const int i = Of(entity); i >= 0 && Usable(i) && Holds(element, i)) return i;
        return -1;
    }

    // Each group that is entered on the way to `i` may have another one in it to choose.
    int Arrive(int i, int from) const {
        std::vector<int> entered;
        for (bool again = true; again;) {
            again = false;
            std::vector<int> groups;
            for (int up = Node(i).parent; up >= 0; up = Node(up).parent)
                if (Group(up) && (from < 0 || !Holds(up, from))) groups.push_back(up);
            for (auto at = groups.rbegin(); at != groups.rend() && !again; ++at) {
                if (std::find(entered.begin(), entered.end(), *at) != entered.end()) continue;
                entered.push_back(*at);
                if (const int known = Known(*at); known >= 0 && known != i) i = known, again = true;
            }
        }
        return i;
    }

    int Linked(int now, const vec2& to) const {
        std::vector<int> passed;
        for (int i = now; i >= 0;) {
            const auto* links = Find<UINavigationComponent>(Node(i).entity);
            if (!links) return -1;
            i = Of(to.x < 0.0f   ? links->Left
                   : to.x > 0.0f ? links->Right
                   : to.y < 0.0f ? links->Up
                                 : links->Down);
            if (i < 0 || i == now || std::find(passed.begin(), passed.end(), i) != passed.end())
                return -1;
            if (const int in = Into(i, now); in >= 0) return in;
            passed.push_back(i);
        }
        return -1;
    }

    // The nearest one that way, in `group` if it is not -1; one beside the way counts as further.
    // `behind`: the furthest one the other way.
    int Nearest(int now, const vec2& to, int group, bool behind) const {
        const int  axis = to.x != 0.0f ? 0 : 1, other = 1 - axis;
        const auto extent = [&](int i) {
            const auto& node = Node(i);
            const vec2  a = node.ToScreen({0.0f, 0.0f}), b = node.ToScreen(node.size);
            return vec4(glm::min(a, b), glm::max(a, b));
        };
        const vec4 from = extent(now);
        int        best = -1;
        float      cost = 0.0f;
        for (const int i : all_) {
            if (i == now || (group >= 0 && !Holds(group, i))) continue;
            const vec4  at = extent(i);
            const float along =
                (at[axis] + at[axis + 2] - from[axis] - from[axis + 2]) * 0.5f * to[axis];
            if (behind ? along >= -1.0f : along <= 1.0f) continue;
            // (One above another is not beside it because it is a little shorter.)
            const float shared =
                std::min(at[axis + 2], from[axis + 2]) - std::max(at[axis], from[axis]);
            if (shared > 0.5f * std::min(at[axis + 2] - at[axis], from[axis + 2] - from[axis]))
                continue;
            const float gap =
                std::max({0.0f, at[other] - from[other + 2], from[other] - at[other + 2]});
            const float one = along + 3.0f * gap;
            if (best < 0 || one < cost) best = i, cost = one;
        }
        return best;
    }

    const std::vector<UINode>& nodes_;
    std::vector<int>           all_;  // in order
};

const UICanvasComponent* CanvasOf(const std::vector<UINode>& nodes, Entity entity) {
    for (const auto& node : nodes) {
        if (node.entity != entity) continue;
        const UINode* root = &node;
        while (root->parent >= 0) root = &nodes[static_cast<size_t>(root->parent)];
        return Find<UICanvasComponent>(root->entity);
    }
    return nullptr;
}

}  // namespace

// ---- painter

Vector2 UIPainter::Size() const {
    return Vector2(node_->size);
}

void UIPainter::Box(const Vector2& at, const Vector2& size, const Vector4& color, float radius) {
    ui::DrawBox box;
    box.rect = {vec2(at), vec2(size)}, box.color = Toned(color, *node_), box.radius = radius;
    Canvas().DrawBox(box);
}

void UIPainter::Outline(const Vector2& at, const Vector2& size, const Vector4& color, float width,
                        float radius) {
    ui::DrawBox box;
    box.rect = {vec2(at), vec2(size)}, box.color = Toned(color, *node_), box.radius = radius,
    box.line = width;
    if (width > 0.0f) Canvas().DrawBox(box);
}

void UIPainter::Arc(const Vector2& center, float radius, const Vector4& color, float width,
                    float from, float sweep, bool roundEnds) {
    ui::DrawBox box;
    box.rect = {vec2(center) - radius, vec2(radius * 2.0f)}, box.radius = radius;
    box.color = Toned(color, *node_), box.line = width;
    box.arcFrom = from, box.arcSweep = sweep, box.roundEnds = roundEnds;
    if (width > 0.0f) Canvas().DrawBox(box);
}

void UIPainter::Shadow(const Vector2& at, const Vector2& size, const Vector4& color, float blur,
                       float radius) {
    ui::DrawShadow shadow;
    shadow.rect = {vec2(at), vec2(size)}, shadow.color = Toned(color, *node_);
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
    box.rect = {vec2(at), vec2(size)}, box.color = Toned(tint, *node_);
    box.textureId = LoadPicture(file).id;
    if (box.textureId) Canvas().DrawBox(box);
}

void UIPainter::Text(const std::string& text, const Vector2& at, float size, const Vector4& color,
                     const std::string& font) {
    const Letters letters(font, std::max(1.0f, size), node_->Scale());
    Canvas().DrawTextIn(text, at, Toned(color, *node_), letters.id, letters.pixels, letters.unit);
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
    bool   mouseKnown = false;  // it was seen once: what it does next is a move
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
    vec4   drawnFocusColor{0.0f};

    Used  used;
    vec2  padWay{0.0f};     // where the pad or the stick is held
    float padAgain = 0.0f;  // seconds until that counts again
    struct Wanted {
        Entity entity;
        float  margin = 0.0f;
    };
    std::vector<Wanted>        reveal;
    std::vector<UIScrollEvent> scrolled;  // the last one sent, of each area

    vec2 Screen() const {
        if (size.x > 0.0f) return size;
        const auto& window = Application::Get().GetWindow();
        return {static_cast<float>(window.GetWidth()), static_cast<float>(window.GetHeight())};
    }

    // To the components of an element and of those it is in.
    template <typename Event>
    static void SendUp(Scene& scene, const Event& event, void (Component::*hear)(const Event&)) {
        if (!Alive(scene, event.entity)) return;
        std::vector<std::shared_ptr<Component>> hearing;
        for (Entity e = event.entity; e.IsValid(); e = e.GetParent())
            if (const auto* script = Find<ScriptComponent>(e))
                hearing.insert(hearing.end(), script->components.begin(), script->components.end());
        for (const auto& c : hearing)
            if (c && c->IsEnabled() && c->HasStarted()) (c.get()->*hear)(event);
    }
    void Send(Scene& scene, const UIPointerEvent& event) const {
        SendUp(scene, event, &Component::OnUIPointer);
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
    vec2 Way(float dt);
    void Walk(Scene& scene, const std::vector<UINode>& nodes, float dt);
    void Bring(Scene& scene, const vec2& screen);
    // The groups that the chosen one is in know it, for when the arrows come back.
    void Remember(Scene& scene) const {
        if (!Alive(scene, focused)) return;
        for (Entity up = focused.GetParent(); up.IsValid(); up = up.GetParent())
            if (auto* group = Find<UIFocusGroupComponent>(up)) group->Last = focused;
    }
    void Tell(Scene& scene, float dt);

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

bool SceneUI::FocusIn(Scene& scene, Entity element) {
    if (!Alive(scene, element)) return false;
    // (A layout of its own: this is called from what hears of an event, in the middle of an
    // Update.)
    const auto   nodes = Layout(scene, Vector2(state_->Screen()));
    const Walker walker(nodes, false);
    const int    at = walker.Of(element), to = at < 0 ? -1 : walker.Into(at, -1);
    if (to < 0) return false;
    const Entity chosen = nodes[static_cast<size_t>(to)].entity;
    state_->Focus(chosen);
    Reveal(chosen);
    return true;
}
void SceneUI::Reveal(Entity entity, float margin) {
    if (entity.IsValid()) state_->reveal.push_back({entity, margin});
}
SceneUI::Used SceneUI::LastUsed() const {
    return state_->used;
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
        focused = {}, used.confirm = true;
        Send(scene, entity, {.type = UIEvent::Type::Submit, .text = now});
    }
}

// Where the arrows, the pad or the left stick go in this frame. The last two count again while
// they are held, as a key does.
vec2 SceneUI::State::Way(float dt) {
    constexpr float kFirst = 0.4f, kThen = 0.1f;  // seconds
    auto&           input = InputManager::Get();
    vec2            to(0.0f), held(0.0f);
    const auto      pad = [&](GamepadButton button) { return input.IsGamepadButtonDown(button); };
    // (In a game without a cursor the stick walks the player.)
    if (input.GetCursorMode() == CursorMode::Normal) {
        const vec2 stick{input.GetGamepadAxis(Gamepad::LeftX),
                         input.GetGamepadAxis(Gamepad::LeftY)};
        // (Harder to start than to keep, or a thumb at the limit would step many times.)
        const int axis = std::abs(stick.x) > std::abs(stick.y) ? 0 : 1;
        if (std::abs(stick[axis]) > (padWay == vec2(0.0f) ? 0.6f : 0.4f))
            held[axis] = stick[axis] > 0.0f ? 1.0f : -1.0f;
    }
    if (pad(Gamepad::DPadLeft)) held = {-1, 0};
    if (pad(Gamepad::DPadRight)) held = {1, 0};
    if (pad(Gamepad::DPadUp)) held = {0, -1};
    if (pad(Gamepad::DPadDown)) held = {0, 1};
    padAgain -= dt;
    if (held != padWay)
        padWay = to = held, padAgain = kFirst;
    else if (held != vec2(0.0f) && padAgain <= 0.0f)
        to = held, padAgain = kThen;
    if (input.IsKeyPressedOrRepeated(Key::Left)) to = {-1, 0};
    if (input.IsKeyPressedOrRepeated(Key::Right)) to = {1, 0};
    if (input.IsKeyPressedOrRepeated(Key::Up)) to = {0, -1};
    if (input.IsKeyPressedOrRepeated(Key::Down)) to = {0, 1};
    return to;
}

// Moves the focus to the next control in the direction pressed, and uses it.
void SceneUI::State::Walk(Scene& scene, const std::vector<UINode>& nodes, float dt) {
    auto& input = InputManager::Get();
    vec2  to    = Way(dt);
    bool  use   = input.IsKeyJustPressed(Key::Enter) || input.IsGamepadButtonPressed(Gamepad::A);
    if (Find<UIInputFieldComponent>(focused)) use = false, to.x = 0.0f;  // (it has those keys)
    if (to == vec2(0.0f) && !use) return;

    const Walker walker(nodes);
    if (walker.Empty()) return;
    Remember(scene);
    used.confirm |= use;
    const auto choose = [&](int i) {
        if (i < 0) return;
        const Entity entity = nodes[static_cast<size_t>(i)].entity;
        Focus(entity);
        reveal.push_back({entity, 0.0f});
        used.move = to != vec2(0.0f);
    };
    const int now = walker.Of(focused), window = walker.Window();
    if (now < 0 || !walker.Usable(now) ||
        (window >= 0 && (now < window || now >= nodes[static_cast<size_t>(window)].end))) {
        choose(walker.Start());
        return;
    }
    if (use) {
        Click(scene, focused);
        return;
    }
    if (const auto* slider = Find<UISliderComponent>(focused); slider && to.x != 0.0f) {
        const float step = slider->Whole ? 1.0f : (slider->Max - slider->Min) * 0.05f;
        used.move        = true;
        SlideTo(scene, focused, slider->Value + step * to.x);
        return;
    }
    choose(walker.Next(now, to));
}

// Scrolls to what Reveal was asked for. An area in another moves with it: one at a time, from the
// innermost, each with all laid out again.
void SceneUI::State::Bring(Scene& scene, const vec2& screen) {
    for (const auto& [entity, margin] : std::exchange(reveal, {})) {
        if (!Alive(scene, entity)) continue;
        for (Entity up = entity.GetParent(); up.IsValid(); up = up.GetParent()) {
            auto* scroll = Find<UIScrollComponent>(up);
            if (!scroll) continue;
            const UINode *area = nullptr, *node = nullptr;
            for (const auto& one : tree.Nodes()) {
                if (one.entity == up) area = &one;
                if (one.entity == entity) node = &one;
            }
            if (!area || !node || std::abs(glm::determinant(area->toScreen)) < 1e-9f) break;
            vec2 low(1e9f), high(-1e9f);
            for (int i = 0; i < 4; ++i) {
                const vec2 at = area->FromScreen(node->ToScreen(node->size * vec2(i & 1, i >> 1)));
                low = glm::min(low, at), high = glm::max(high, at);
            }
            const float around = std::max(margin, scroll->Fade);
            const vec2  most   = glm::max(vec2(scroll->Content) - area->size, vec2(0.0f));
            vec2        offset(scroll->Offset);
            for (const int axis : {0, 1}) {
                if (!(axis ? scroll->Vertical : scroll->Horizontal)) continue;
                // (Its start, if it is too long to be seen whole.)
                const float after  = high[axis] + around - area->size[axis],
                            before = low[axis] - around;
                offset[axis] += std::min(std::max(after, 0.0f), std::max(before, 0.0f));
                if (before < 0.0f) offset[axis] += before;
            }
            offset = glm::clamp(offset, vec2(0.0f), most);
            if (offset == vec2(scroll->Offset)) continue;
            scroll->Offset = Vector2(offset);
            tree.Sync(scene, screen);
        }
    }
}

// What became of the controls and the scrolled areas in this update, for the game and for the
// styles. (The game may have changed the scene since the layout: what is gone is left out.)
void SceneUI::State::Tell(Scene& scene, float dt) {
    const auto& nodes    = tree.Nodes();
    const auto& elements = tree.Elements();
    Remember(scene);

    std::vector<UIStateEvent>  changes;
    std::vector<UIScrollEvent> moves;
    std::erase_if(scrolled, [&](const auto& one) { return !Alive(scene, one.entity); });
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (!elements[i].rest) continue;
        const Entity e = nodes[i].entity;
        if (!Alive(scene, e)) continue;
        if (auto* control = ControlOf(e)) {
            const bool over = e == hovered, chosen = e == focused;
            const auto now = !control->Interactable             ? UIControlState::Disabled
                             : e == pressed && (over || chosen) ? UIControlState::Pressed
                             : chosen                           ? UIControlState::Focused
                             : over                             ? UIControlState::Hovered
                             : control->Selected                ? UIControlState::Selected
                                                                : UIControlState::Normal;
            if (now != control->Now) changes.push_back({e, std::exchange(control->Now, now), now});
        }
        if (const auto* scroll = Find<UIScrollComponent>(e)) {
            const vec2 ways{scroll->Horizontal, scroll->Vertical},
                most = glm::max(vec2(scroll->Content) - nodes[i].size, vec2(0.0f)) * ways;
            const UIScrollEvent now{e, scroll->Offset, Vector2(most)};
            const auto was = std::find_if(scrolled.begin(), scrolled.end(),
                                          [&](const auto& one) { return one.entity == e; });
            if (was == scrolled.end())
                scrolled.push_back(now);
            else if (was->offset == now.offset && was->most == now.most)
                continue;
            else
                *was = now;
            moves.push_back(now);
        }
    }
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (!elements[i].rest || !elements[i].rest->style || !Alive(scene, nodes[i].entity))
            continue;
        auto* style = Find<UIStyleComponent>(nodes[i].entity);
        if (!style) continue;
        auto state = UIControlState::Normal;
        for (Entity up = nodes[i].entity; up.IsValid(); up = up.GetParent())
            if (const auto* control = ControlOf(up)) {
                state = control->Now;
                break;
            }
        const vec4 wanted(state == UIControlState::Disabled   ? style->Disabled
                          : state == UIControlState::Pressed  ? style->Pressed
                          : state == UIControlState::Focused  ? style->Focused
                          : state == UIControlState::Hovered  ? style->Hovered
                          : state == UIControlState::Selected ? style->Selected
                                                              : style->Normal);
        vec4       tint = style->Tint.x < 0.0f || style->FadeTime <= 0.0f
                              ? wanted
                              : glm::mix(vec4(style->Tint), wanted,
                                         1.0f - std::exp(-3.0f * dt / style->FadeTime));
        // (It arrives: one that only comes closer would be drawn again in every frame.)
        if (glm::all(glm::lessThan(glm::abs(tint - wanted), vec4(0.002f)))) tint = wanted;
        style->Tint = Vector4(tint);
    }
    for (const auto& change : changes) SendUp(scene, change, &Component::OnUIState);
    for (const auto& move : moves) SendUp(scene, move, &Component::OnUIScroll);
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
            event.at         = Vector2(ui::Through(one.fromScreen, mouse));
            const mat3& back = one.parentFromScreen;
            event.move = Vector2(ui::Tilted(back)
                                     ? ui::Through(back, mouse) - ui::Through(back, mouse - move)
                                     : vec2(back * vec3(move, 0.0f)));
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
    s.hovered = {}, s.over = false, s.used = {};
    if (scene.GetRegistry().view<UICanvasComponent>().empty()) return;

    auto& input = InputManager::Get();
    s.tree.Sync(scene, s.Screen());
    s.Bring(scene, s.Screen());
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
    const auto hovers = [&](Entity entity) {
        const auto* canvas = CanvasOf(nodes, entity);
        return canvas && canvas->HoverFocuses && !Find<UIInputFieldComponent>(entity);
    };
    const bool moved = std::exchange(s.mouseKnown, free) && mouse != s.mouseWas;
    if (const auto* control = ControlOf(s.hovered);
        moved && control && control->Interactable && s.hovered != s.focused &&
        !Find<UIInputFieldComponent>(s.focused) && hovers(s.hovered))
        s.Focus(s.hovered);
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
        const auto* control = ControlOf(s.hovered);
        s.pressed           = control && control->Interactable ? s.hovered : Entity();
        if (s.pressed.IsValid() && hovers(s.pressed))
            s.focused = s.pressed;
        else if (!s.focused.IsValid() || !hovers(s.focused))
            s.focused = {};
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
        s.used.typing = true;
        s.Type(scene, *field, dt);
        if (!s.used.confirm) s.Walk(scene, nodes, dt);  // (else Enter was for the field)
    } else {
        s.Walk(scene, nodes, dt);
    }
    s.Point(scene, nodes, under, mouse, free, dt);
    s.Tell(scene, dt);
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
        if (std::abs(node.toScreen[0].y) < 1e-4f && !ui::Tilted(node.toScreen))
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
    if (e == focused && drawnFocusColor.a > 0.0f && !Find<UIInputFieldComponent>(e))
        painter.Outline({-4.0f, -4.0f}, Vector2(node.size + 8.0f), Vector4(drawnFocusColor), 2.0f,
                        8.0f);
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
    s.Bring(scene, screen);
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
    const auto* chosenOn   = s.focused.IsValid() ? CanvasOf(nodes, s.focused) : nullptr;
    const vec4  focusColor = chosenOn ? vec4(chosenOn->FocusColor) : vec4(0.0f);
    if (s.focused != s.drawnFocus || focusColor != s.drawnFocusColor) {
        for (size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].entity == s.focused || nodes[i].entity == s.drawnFocus)
                elements[i].redraw = true;
        s.drawnFocus = s.focused, s.drawnFocusColor = focusColor;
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
        node.cuts      = Viewed(CutsIn(nodes[i], CutBy::MaskOnly), vec2(at), zoom);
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
        // (A bar beside the area is not cut by it.)
        const auto* scroll = Find<UIScrollComponent>(node.entity);
        const auto  by     = scroll && scroll->BarMargin < 0.0f ? CutBy::MaskOnly : CutBy::Edges;
        canvas.Take(geometry, scroll ? Viewed(CutsIn(nodes[i], by), vec2(at), zoom) : nullptr);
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
