// The interface keeps its layout and its rectangles between frames (SceneUI). Here a screen with
// every kind of element goes through many changes, picked at random from a fixed seed, and after
// each one what is kept has to draw the same picture as a SceneUI that never saw the scene before.
//   scene_ui_check            exits with 1 when a picture differs
// Then screens whose picture is known: texts that set the size of their element, children cut by
// round and turned edges, shadows, gradients, arcs, blur, letters, and what the mouse does.
//   scene_ui_check --hashes   prints a number for each picture too, to compare two builds of the
//                             engine
//   scene_ui_check --time     how long a screen of 5000 elements takes, by what changes
//   scene_ui_check --show f   draws a screen with all of the looks in it into f, a .ppm file
#include <GLFW/glfw3.h>
#include <glad/glad.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Application.h"
#include "engine/ecs/Component.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SceneFile.h"
#include "engine/ecs/ScriptComponent.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/input/InputManager.h"
#include "engine/ui/scene/SceneUI.h"
#include "engine/ui/scene/UIComponents.h"

namespace {

using se::Entity;
using Picture = std::vector<uint8_t>;

constexpr int kWidth = 960, kHeight = 540, kChanges = 600;

// Draws something else each time it is told to, and nobody is told that it did.
class Dial : public se::Component {
   public:
    float angle = 0.0f;
    void  OnDrawUI(se::UIPainter& painter) override {
        const se::Vector2 middle = painter.Size() * 0.5f;
        painter.Circle(middle, std::min(middle.x, middle.y), {0.2f, 0.3f, 0.5f, 1.0f});
        painter.Line(middle, middle + se::Vector2(std::cos(angle), std::sin(angle)) * middle.y,
                      {1, 1, 1, 1}, 3.0f);
    }
};

// Something to draw on, and to read back.
class Target {
   public:
    explicit Target(int width = kWidth, int height = kHeight) : width_(width), height_(height) {
        glGenTextures(1, &picture_);
        glBindTexture(GL_TEXTURE_2D, picture_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width_, height_, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &frame_);
        glBindFramebuffer(GL_FRAMEBUFFER, frame_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, picture_, 0);
    }
    template <typename Draw>
    Picture Read(const Draw& draw) {
        glBindFramebuffer(GL_FRAMEBUFFER, frame_);
        glViewport(0, 0, width_, height_);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0.05f, 0.05f, 0.05f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        draw();
        Picture pixels(size_t(width_) * height_ * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, width_, height_, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return pixels;
    }

   private:
    int    width_, height_;
    GLuint picture_ = 0, frame_ = 0;
};

uint64_t Hash(const Picture& picture) {
    uint64_t hash = 14695981039346656037ull;
    for (const uint8_t byte : picture) hash = (hash ^ byte) * 1099511628211ull;
    return hash;
}

// A picture of colored squares with a border, for the images.
std::string MakeImageFile() {
    constexpr int        kSide = 32;
    std::vector<uint8_t> file  = {0, 0, 2, 0,     0, 0,     0, 0,  0,
                                  0, 0, 0, kSide, 0, kSide, 0, 32, 40};  // (a .tga)
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x) {
            const bool edge = x < 4 || y < 4 || x >= kSide - 4 || y >= kSide - 4;
            file.insert(file.end(), {uint8_t(x * 8), uint8_t(y * 8),
                                     uint8_t(edge ? 255 : (x / 4 + y / 4) % 2 * 120), 255});
        }
    const auto path = std::filesystem::absolute("scene_ui_check.tga");
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
    return path.generic_string();
}

class Screen {
   public:
    // `more`: also what came later. Without it the changes are the ones they always were, to
    // compare with older builds.
    Screen(std::string image, bool more) : more_(more), image_(std::move(image)) {
        canvas_ = scene.CreateEntity("Canvas");
        canvas_.AddComponent<se::UICanvasComponent>();
        AddLists();
        for (int i = 0; i < 60; ++i) Add();
    }

    // One change. Its name.
    const char* Change() {
        const int what = Pick(more_ ? 40 : 29);
        Entity    e    = Any();
        auto&     rect = Rect(e);
        switch (what) {
            case 0:
                rect.Position = Point(300.0f);
                return "position";
            case 1:
                rect.Size = Point(150.0f) + 160.0f;
                return "size";
            case 2:
                rect.Rotation = Roll(-40.0f, 40.0f);
                return "rotation";
            case 3:
                rect.Scale = {Roll(0.5f, 1.5f), Roll(0.5f, 1.5f)};
                return "scale";
            case 4:
                rect.Opacity = Pick(4) == 0 ? 0.0f : Roll(0.2f, 1.0f);
                return "opacity";
            case 5:
            case 6:
                rect.Visible = !rect.Visible;
                return "visible";
            case 7:
                rect.AnchorMin = {Roll(0.0f, 0.5f), Roll(0.0f, 0.5f)},
                rect.AnchorMax = {Roll(0.5f, 1.0f), Roll(0.5f, 1.0f)};
                return "anchors";
            case 8:
            case 9:
                Add();
                return "added";
            case 10:
                if (elements_.size() < 40) return "nothing";
                scene.DestroyEntity(e);
                std::erase_if(elements_, [&](Entity one) {
                    return !scene.GetRegistry().valid(one.GetHandle());
                });
                return "destroyed";
            case 11:
                return Move(e);
            case 12:
                e.SetSiblingIndex(size_t(Pick(4)));
                return "order";
            case 13:
                if (auto* text = Get<se::UITextComponent>()) text->Text = Words();
                return "text";
            case 14:
                if (auto* text = Get<se::UITextComponent>())
                    text->FontSize = float(Pick(30) + 10), text->Wrap = Pick(2);
                return "font size";
            case 15:
                if (auto* image = Get<se::UIImageComponent>()) image->Color = Color();
                return "color";
            case 16:
                if (auto* image = Get<se::UIImageComponent>()) Dress(*image);
                return "image";
            case 17:
                if (auto* layout = Get<se::UILayoutComponent>()) Arrange(*layout);
                return "layout";
            case 18:
                if (auto* scroll = Get<se::UIScrollComponent>())
                    scroll->Offset = glm::abs(Point(80.0f));
                return "scroll";
            case 19:
                if (auto* slider = Get<se::UISliderComponent>()) slider->Value = Roll(0.0f, 1.0f);
                return "slider";
            case 20:
                if (auto* toggle = Get<se::UIToggleComponent>()) toggle->On = !toggle->On;
                return "toggle";
            case 21:
                if (auto* field = Get<se::UIInputFieldComponent>())
                    field->Text = Words(), field->Password = Pick(2);
                return "field";
            case 22:
                if (auto* button = Get<se::UIButtonComponent>()) button->Tint = Color();
                return "button";
            case 23:
                return Swap(e);
            case 24:
                dial += 0.7f;
                for (const auto& one : dials_) one->angle = dial;
                return "drawn by the game";
            case 25:
                focused = Pick(3) ? e : Entity();
                return "focus";
            case 26:
                if (Pick(3) == 0)
                    screen = {Roll(600.0f, 960.0f), Roll(300.0f, 540.0f)};
                else
                    canvas_.GetComponent<se::UICanvasComponent>().Match = Roll(0.0f, 1.0f);
                return "screen";
            case 27:
                Rect(Listed()).Size = glm::abs(Point(30.0f)) + 10.0f;
                return "size in a list";
            case 28:
                Rect(Listed()).Visible ^= true;
                return "visible in a list";
            case 29:
                if (auto* text = Get<se::UITextComponent>()) text->FitContent = !text->FitContent;
                return "text that fits";
            case 30:
                if (auto* image = Get<se::UIImageComponent>())
                    image->CutsChildren = !image->CutsChildren;
                return "cut";
            case 31:
                if (auto* image = Get<se::UIImageComponent>()) image->Radius = float(Pick(60));
                return "radius";
            case 32:
                rect.StretchTurned = !rect.StretchTurned;
                return "stretch";
            case 33: {
                Entity one = Listed();
                if (!one.HasComponent<se::UITextComponent>())
                    one.AddComponent<se::UITextComponent>().FitContent = true;
                one.GetComponent<se::UITextComponent>().Text = Words();
                return "text in a list";
            }
            case 34:
            case 35:
                Adorn(e);
                return "looks";
            case 36:
                if (auto* one = Get<se::UIEffectsComponent>()) one->BackgroundBlur = Roll(0, 40);
                if (Pick(4) == 0) scene.GetRegistry().remove<se::UIEffectsComponent>(e.GetHandle());
                return "blur";
            case 37:
                if (auto* one = Get<se::UITextComponent>()) {
                    one->LetterSpacing = Roll(-0.05f, 0.3f), one->OutlineWidth = Roll(0, 3);
                    one->ShadowColor = Color(), one->ShadowBlur = Roll(0, 8);
                    one->Colors = Pick(2);
                    if (one->Colors) one->Text = "[#ff8800]" + Words() + "[/]" + Words();
                }
                return "letters";
            default:
                return "nothing";
        }
    }

    se::Scene   scene{"Interface", se::SceneSettings{.EnablePhysics = false}};
    se::Vector2 screen{float(kWidth), float(kHeight)};
    Entity      focused;
    float       dial = 0.0f;

   private:
    int Pick(int count) {
        return int(random_() % uint32_t(count));
    }
    float Roll(float from, float to) {
        return from + (to - from) * float(random_() % 10000) / 10000.0f;
    }
    se::Vector2 Point(float reach) {
        const float x = Roll(-reach, reach);
        return {x, Roll(-reach, reach)};
    }
    se::Vector4 Color() {
        const float r = Roll(0, 1), g = Roll(0, 1), b = Roll(0, 1);
        return {r, g, b, Roll(0.4f, 1.0f)};
    }
    std::string Words() {
        static const char* const kWords[] = {"Iron",    "sword",  "x12", "of",    "the",
                                             "North\n", "Health", "99%", "potion"};
        std::string              text;
        for (int i = Pick(5); i >= 0; --i)
            text += std::string(text.empty() ? "" : " ") + kWords[Pick(9)];
        return text;
    }
    Entity Any() {
        return elements_[size_t(Pick(int(elements_.size())))];
    }
    se::UIRectComponent& Rect(Entity e) {
        return e.HasComponent<se::UIRectComponent>() ? e.GetComponent<se::UIRectComponent>()
                                                     : spare_;
    }

    template <typename T>
    T* Get() {
        std::vector<Entity> all;
        for (const Entity e : elements_)
            if (e.HasComponent<T>()) all.push_back(e);
        return all.empty() ? nullptr
                           : &all[size_t(Pick(int(all.size())))].template GetComponent<T>();
    }

    void Dress(se::UIImageComponent& image) {
        image.File        = Pick(2) ? image_ : "";
        image.Fit         = se::UIImageFit(Pick(4));
        image.Slice       = {4, 4, 4, 4};
        image.Radius      = float(Pick(20));
        image.BorderWidth = float(Pick(3));
        image.BorderColor = Color();
        image.Fill        = Pick(2) ? 1.0f : Roll(0.0f, 1.0f);
        image.FillFrom    = se::UISide(Pick(4));
    }
    void Adorn(Entity e) {
        if (!e.HasComponent<se::UIImageComponent>()) return;
        if (!e.HasComponent<se::UIEffectsComponent>()) e.AddComponent<se::UIEffectsComponent>();
        auto& image      = e.GetComponent<se::UIImageComponent>();
        auto& fx         = e.GetComponent<se::UIEffectsComponent>();
        image.Part       = {Roll(0, 0.4f), Roll(0, 0.4f), Roll(0.6f, 1), Roll(0.6f, 1)};
        image.SliceScale = Roll(0.5f, 3.0f);
        fx.Gradient      = se::UIGradient(Pick(3));
        fx.GradientColor = Color();
        fx.GradientFrom = {Roll(0, 1), Roll(0, 1)}, fx.GradientTo = {Roll(0, 1), Roll(0, 1)};
        fx.ArcFrom = Roll(-360, 360), fx.ArcSweep = Pick(2) ? 360.0f : Roll(0, 360);
        fx.RoundEnds    = Pick(2);
        fx.ShadowColor  = Color();
        fx.ShadowOffset = Point(20), fx.ShadowBlur = Roll(0, 40);
        fx.ShadowSpread = Roll(-10, 10);
    }
    void Arrange(se::UILayoutComponent& layout) {
        layout.Direction  = se::UIDirection(Pick(3));
        layout.Spacing    = float(Pick(20));
        layout.Padding    = {float(Pick(10)), float(Pick(10)), float(Pick(10)), float(Pick(10))};
        layout.Align      = se::UIAlign(Pick(3));
        layout.CrossAlign = se::UICrossAlign(Pick(4));
        layout.CellSize   = {Roll(40, 90), Roll(40, 90)};
        layout.FitContent = Pick(2);
    }

    void Add() {
        Entity e = scene.CreateEntity("Element");
        e.SetParent(elements_.empty() || Pick(5) == 0 ? canvas_ : Any());
        elements_.push_back(e);
        const int kind = Pick(14);
        if (kind == 0) return;  // one that only holds others
        auto& rect    = e.AddComponent<se::UIRectComponent>();
        rect.Position = Point(250.0f), rect.Size = glm::abs(Point(200.0f)) + 40.0f;
        if (kind < 6)
            Dress(e.AddComponent<se::UIImageComponent>()),
                e.GetComponent<se::UIImageComponent>().Color = Color();
        if (kind == 1) e.AddComponent<se::UIButtonComponent>();
        if (kind == 2 || kind == 3) Arrange(e.AddComponent<se::UILayoutComponent>());
        if (kind == 3 || kind == 4) e.AddComponent<se::UIScrollComponent>().Horizontal = Pick(2);
        if (kind >= 6 && kind <= 8) e.AddComponent<se::UITextComponent>().Text = Words();
        if (kind == 9) e.AddComponent<se::UISliderComponent>();
        if (kind == 10) e.AddComponent<se::UIToggleComponent>().Look = se::UIToggleLook(Pick(2));
        if (kind == 11) e.AddComponent<se::UIInputFieldComponent>().Text = Words();
        if (kind == 12) {
            auto one = std::make_shared<Dial>();
            e.AddComponent<se::ScriptComponent>().components.push_back(one);
            dials_.push_back(one);
        }
        if (kind == 13)
            Arrange(e.AddComponent<se::UILayoutComponent>()),
                e.GetComponent<se::UILayoutComponent>().FitContent = true;
    }

    // A column of lists as long as what is in them: one that grows moves those after it. They are
    // not among the elements that the other changes pick.
    void AddLists() {
        Entity column = List(canvas_);
        for (int i = 0; i < 3; ++i) {
            Entity inner = List(column);
            for (int k = 0; k < 3; ++k) {
                Entity e = scene.CreateEntity("Listed");
                e.SetParent(inner);
                e.AddComponent<se::UIRectComponent>().Size   = {40.0f, 30.0f};
                e.AddComponent<se::UIImageComponent>().Color = Color();
                listed_.push_back(e);
            }
        }
    }
    Entity List(Entity parent) {
        Entity list = scene.CreateEntity("List");
        list.SetParent(parent);
        list.AddComponent<se::UIRectComponent>();
        list.AddComponent<se::UILayoutComponent>().FitContent = true;
        return list;
    }
    Entity Listed() {
        return listed_[size_t(Pick(int(listed_.size())))];
    }

    const char* Move(Entity e) {
        const Entity to = Any();
        for (Entity up = to; up.IsValid(); up = up.GetParent())
            if (up == e) return "nothing";
        e.SetParent(to);
        return "parent";
    }

    // Takes a component away, or gives one.
    const char* Swap(Entity e) {
        auto& registry = scene.GetRegistry();
        if (Pick(4) == 0) {
            if (!registry.remove<se::UIRectComponent>(e.GetHandle()))
                registry.emplace<se::UIRectComponent>(e.GetHandle());
        } else if (Pick(2)) {
            if (!registry.remove<se::UILayoutComponent>(e.GetHandle()))
                Arrange(registry.emplace<se::UILayoutComponent>(e.GetHandle()));
        } else if (!registry.remove<se::UITextComponent>(e.GetHandle())) {
            registry.emplace<se::UITextComponent>(e.GetHandle()).Text = Words();
        }
        return "components";
    }

    std::mt19937                       random_{20270102};
    bool                               more_ = false;
    std::string                        image_;
    Entity                             canvas_;
    std::vector<Entity>                elements_, listed_;
    std::vector<std::shared_ptr<Dial>> dials_;
    se::UIRectComponent                spare_;  // changes to an element without one go here
};

int Check(bool hashes, bool more) {
    Target target;
    Screen screen(MakeImageFile(), more);
    auto&  kept  = screen.scene.GetUI();
    int    wrong = 0, drawn = 0;
    for (int i = 0; i < kChanges; ++i) {
        const char* change = screen.Change();
        kept.Focus(screen.focused);
        if (i % 100 == 99) se::SceneUI::ReloadImages();
        const Picture now = target.Read([&] { kept.Draw(screen.scene, screen.screen); });
        se::SceneUI   fresh;
        fresh.Focus(screen.focused);
        const Picture wanted = target.Read([&] { fresh.Draw(screen.scene, screen.screen); });
        int           off    = 0;
        for (size_t at = 0; at < now.size(); at += 4)
            off += !std::equal(&now[at], &now[at] + 4, &wanted[at]);
        drawn += std::any_of(now.begin(), now.end(),
                             [](uint8_t byte) { return byte > 20 && byte < 255; });
        if (off > 0 && ++wrong <= 10)
            std::printf("change %d (%s): %d pixels differ\n", i, change, off);
        if (hashes)
            std::printf("hash %d %s %016llx\n", i, change,
                        static_cast<unsigned long long>(Hash(now)));
        se::Application::Get().GetWindow().SwapBuffers();
    }
    std::printf("scene_ui_check: %d changes, %d pictures with something on them, %d wrong\n",
                kChanges, drawn, wrong);
    return wrong > 0 || drawn < kChanges / 2;
}

int g_wrong = 0;

void Expect(const char* what, bool right) {
    if (!right) std::printf("known: %s is wrong\n", what), ++g_wrong;
}

// Screens small enough to know what they look like.
int Known() {
    Target            target;
    se::Scene         scene("Interface", se::SceneSettings{.EnablePhysics = false});
    const se::Vector2 screen{float(kWidth), float(kHeight)};
    Entity            canvas                                   = scene.CreateEntity("Canvas");
    canvas.AddComponent<se::UICanvasComponent>().ReferenceSize = screen;
    const auto add = [&](Entity parent, const se::Vector2& size) {
        Entity e = scene.CreateEntity("Element");
        e.SetParent(parent);
        e.AddComponent<se::UIRectComponent>().Size = size;
        return e;
    };
    const auto node = [&](Entity e) {
        for (const auto& one : scene.GetUI().Layout(scene, screen))
            if (one.entity == e) return one;
        return se::UINode{};
    };
    const auto close = [](float a, float b) { return std::abs(a - b) < 0.6f; };

    // A list in a list: a text pushes down what is after it, in both.
    Entity outer                                           = add(canvas, {300.0f, 0.0f});
    outer.AddComponent<se::UILayoutComponent>().FitContent = true;
    Entity inner                                           = add(outer, {10.0f, 10.0f});
    inner.AddComponent<se::UILayoutComponent>().FitContent = true;
    inner.GetComponent<se::UILayoutComponent>().Padding    = {20, 5, 30, 5};
    Entity words = add(inner, {10.0f, 10.0f}), after = add(outer, {10.0f, 40.0f});
    auto&  text   = words.AddComponent<se::UITextComponent>();
    text.FontSize = 20.0f, text.FitContent = true, text.Text = "a";
    const float line = node(words).size.y;
    Expect("the height of one line", line > 18.0f && line < 30.0f);
    Expect("the width that the lists leave", close(node(words).size.x, 250.0f));
    text.Text = "a\nb\nc";
    Expect("the height of three lines", close(node(words).size.y, 3.0f * line));
    text.LineSpacing = 1.5f;
    Expect("lines further apart", close(node(words).size.y, 4.0f * line));
    text.LineSpacing = 1.0f;
    text.Text        = "";
    Expect("no text: one line", close(node(words).size.y, line));
    for (int i = 0; i < 30; ++i) text.Text += "word ";
    const float tall = node(words).size.y;
    Expect("a text that wraps", tall > 2.5f * line && close(std::round(tall / line) * line, tall));
    Expect("the list it is in", close(node(inner).size.y, tall + 10.0f));
    Expect("the one after it",
           close(node(after).ToScreen({0, 0}).y - node(words).ToScreen({0, 0}).y,
                 tall + 5.0f + 10.0f));
    text.Wrap                                              = false,
    outer.GetComponent<se::UILayoutComponent>().CrossAlign = se::UICrossAlign::Start;
    inner.GetComponent<se::UILayoutComponent>().CrossAlign = se::UICrossAlign::Start;
    text.Text                                              = "a";
    const float narrow                                     = node(words).size.x;
    text.Text                                              = "aaaa";
    Expect("the width of a text that does not wrap", close(node(words).size.x, 4.0f * narrow));
    text.Font = "no such file.ttf";
    Expect("a font that is not there", std::isfinite(node(words).size.y));
    outer.GetComponent<se::UIRectComponent>().Visible = false;

    // White fills a box and more; where it is cut, what is behind it shows.
    Entity box   = add(canvas, {400.0f, 200.0f});
    auto&  image = box.AddComponent<se::UIImageComponent>();
    image.Color = {0, 0, 0, 0}, image.Radius = 60.0f, image.CutsChildren = true;
    Entity white = add(box, {900.0f, 900.0f});
    white.AddComponent<se::UIImageComponent>();
    auto&        rect = box.GetComponent<se::UIRectComponent>();
    se::SceneUI& kept = scene.GetUI();
    // In units of the box, from its centre. The one kept and the clicks have to agree.
    const auto seen = [&](float x, float y) {
        const Picture   now = target.Read([&] { kept.Draw(scene, screen); });
        const glm::vec2 at  = node(box).ToScreen(node(box).size * 0.5f + glm::vec2(x, y));
        const auto      row = size_t(kHeight - 1 - int(at.y)), column = size_t(at.x);
        const bool      lit = now[(row * kWidth + column) * 4] > 128;
        Expect("a click and the picture", node(white).Contains(at) == lit);
        return lit;
    };
    Expect("the middle", seen(0, 0));
    Expect("inside the edges", seen(195, 0) && seen(0, 95) && seen(-195, 30));
    Expect("outside the edges", !seen(205, 0) && !seen(0, 105));
    Expect("round corners", !seen(192, 92) && !seen(-192, 92) && !seen(192, -92) &&
                                !seen(-192, -92) && seen(178, 78));
    image.Radius = 0.0f;
    Expect("corners made square", seen(192, 92));
    rect.Rotation = 35.0f;
    Expect("turned, in", seen(192, 92) && seen(-192, 92) && seen(192, -92));
    Expect("turned, out", !seen(150, 110) && !seen(-150, -110) && !seen(206, 60));
    image.Radius = 60.0f, rect.Scale = {0.5f, 1.2f};
    Expect("turned, round and scaled",
           seen(0, 90) && !seen(198, 98) && !seen(0, 108) && seen(190, 0));
    image.Radius = 1000.0f;
    Expect("a radius larger than the box", seen(0, 0) && !seen(150, 90));
    image.CutsChildren = false;
    Expect("not cut", seen(0, 110));
    image.CutsChildren = true, image.Radius = 60.0f, rect.Scale = {1, 1}, rect.Rotation = 0.0f;
    // Six in one another: the round edges are four at most, the upright ones have no end.
    Entity in = box;
    for (int i = 0; i < 5; ++i) {
        in         = add(in, {380.0f - 20.0f * i, 190.0f - 10.0f * i});
        auto& next = in.AddComponent<se::UIImageComponent>();
        next.Color = {0, 0, 0, 0}, next.Radius = 30.0f, next.CutsChildren = true;
    }
    white.SetParent(in);
    Expect("six deep",
           seen(0, 0) && seen(140, 0) && !seen(155, 0) && !seen(148, 73) && !seen(0, 80));
    white.SetParent(box);
    Expect("and out of them", seen(190, 0) && !seen(192, 92));
    // By its scroll, and the view of an editor: half the size, moved.
    image.CutsChildren                            = false;
    box.AddComponent<se::UIScrollComponent>().Bar = {0, 0, 0, 0};
    Expect("cut by a scroll", seen(0, 0) && !seen(192, 92));
    const Picture half = target.Read([&] { kept.Draw(scene, screen, {100, 50}, 0.5f, screen); });
    const auto    lit  = [&](float x, float y) {
        return half[(size_t(kHeight - 1 - int(50 + (270 + y) * 0.5f)) * kWidth +
                     size_t(100 + (480 + x) * 0.5f)) *
                    4] > 128;
    };
    Expect("in an editor's view", lit(0, 0) && lit(190, 0) && !lit(192, 92) && !lit(206, 0));

    // A parent that grows, with a turned one in it.
    Entity parent = add(canvas, {300.0f, 100.0f}), child = add(parent, {-20.0f, -20.0f});
    auto&  turned    = child.GetComponent<se::UIRectComponent>();
    turned.AnchorMin = {0, 0}, turned.AnchorMax = {1, 1}, turned.Rotation = 90.0f;
    Expect("stretched, then turned",
           close(node(child).size.x, 280.0f) && close(node(child).size.y, 80.0f));
    turned.StretchTurned = true;
    Expect("turned, then stretched",
           close(node(child).size.x, 80.0f) && close(node(child).size.y, 280.0f));
    const float before = node(child).size.x;
    parent.GetComponent<se::UIRectComponent>().Size.x += 100.0f;
    Expect("the side that points there grows",
           close(node(child).size.y, 380.0f) && close(node(child).size.x, before));
    turned.Rotation = 0.0f;
    Expect("not turned: as without it",
           close(node(child).size.x, 380.0f) && close(node(child).size.y, 80.0f));

    std::printf("scene_ui_check: %d known answers wrong\n", g_wrong);
    return g_wrong > 0;
}

// What the mouse told a panel, as "Click slot".
class Heard : public se::Component {
   public:
    std::vector<std::string> all;
    se::Vector2              dragged{0.0f, 0.0f};
    Entity                   dropped;
    void                     OnUIPointer(const se::UIPointerEvent& event) override {
        using Type = se::UIPointerEvent::Type;
        static const char* const kName[] = {"Enter",       "Leave",     "Press", "Release", "Click",
                                                                "DoubleClick", "DragStart", "Drag",  "DragEnd", "Drop"};
        const char* button = event.button == se::UIPointerEvent::Button::Right ? " right" : "";
        if (event.type == Type::Drag) dragged = dragged + event.move;
        if (event.type == Type::Drop) dropped = event.other;
        if (event.type != Type::Drag || all.empty() || all.back().find("Drag ") != 0)
            all.push_back(std::string(kName[int(event.type)]) + " " +
                                              event.entity.GetComponent<se::NameComponent>().Name + button);
        if (erase.IsValid() && event.type == Type::Drop)
            erase.GetScene()->DestroyEntity(std::exchange(erase, Entity()));
    }
    Entity erase;  // at the next drop
};

// Looks and letters, and the mouse.
int Looks(const std::string& file) {
    Target            target;
    se::Scene         scene("Interface", se::SceneSettings{.EnablePhysics = false});
    const se::Vector2 screen{float(kWidth), float(kHeight)};
    Entity            canvas                                   = scene.CreateEntity("Canvas");
    canvas.AddComponent<se::UICanvasComponent>().ReferenceSize = screen;
    const auto add = [&](const char* name, Entity parent, const se::Vector2& at,
                         const se::Vector2& size) {
        Entity e = scene.CreateEntity(name);
        e.SetParent(parent);
        auto& rect     = e.AddComponent<se::UIRectComponent>();
        rect.AnchorMin = rect.AnchorMax = {0, 0};
        rect.Position = at, rect.Size = size;
        return e;
    };
    // Every one of them in the middle of a screen that is dark, 400 by 200.
    Entity stripes = add("Stripes", canvas, {480, 270}, {400, 200});
    Entity box     = add("Box", canvas, {480, 270}, {400, 200});
    for (int i = 0; i < 20; ++i)
        add("Stripe", stripes, {float(i) * 20 + 5, 100}, {10, 200})
            .AddComponent<se::UIImageComponent>();
    se::SceneUI::SetVisible(stripes, false);
    auto& image = box.AddComponent<se::UIImageComponent>();
    auto& fx    = box.AddComponent<se::UIEffectsComponent>();
    // The red, green and blue at a point, in units from the middle of the box.
    Picture    now;
    const auto take = [&] { now = target.Read([&] { scene.GetUI().Draw(scene, screen); }); };
    const auto at   = [&](float x, float y, int of = 0) {
        return int(
            now[((kHeight - 1 - size_t(270 + y)) * kWidth + size_t(480 + x)) * 4 + size_t(of)]);
    };
    const auto like = [](int a, int b, int by = 4) { return std::abs(a - b) <= by; };

    image.Color = {1, 0, 0, 1}, fx.Gradient = se::UIGradient::Linear;
    fx.GradientColor = {0, 0, 1, 1}, fx.GradientFrom = {0, 0}, fx.GradientTo = {1, 0};
    take();
    Expect("a gradient across", like(at(-199, 0), 254) && like(at(0, 0), 127) &&
                                    like(at(100, 50, 2), 191) && like(at(198, 0), 1));
    fx.GradientFrom = {0.25f, 0}, fx.GradientTo = {0.75f, 0};
    take();
    Expect("one that starts later", like(at(-150, 0), 255) && like(at(-101, 0), 255) &&
                                        like(at(0, 0), 127) && like(at(150, 0), 0));
    fx.GradientFrom = {0, 0}, fx.GradientTo = {1, 1};
    take();
    // (Straight across: 100 along one axis and 200 against the other is the same color.)
    Expect("one aslant", like(at(-50, 50), at(-25, 0)) && like(at(0, 0), 127));
    fx.Gradient     = se::UIGradient::Radial;
    fx.GradientFrom = {0.5f, 0.5f}, fx.GradientTo = {0.5f, 1.0f};
    take();
    Expect("a round one", like(at(0, 0), 254) && like(at(50, 0), 127) && like(at(0, 50), 127) &&
                              like(at(150, 0), 0) && like(at(0, 98), 5));
    fx.GradientTo = {1, 1};
    take();
    Expect("one as wide as the box", like(at(100, 0), 127) && like(at(0, 50), 127));
    fx.Gradient = se::UIGradient::None;

    image.Color = {1, 1, 1, 1}, fx.ArcSweep = 90.0f;
    take();
    Expect("a quarter",
           at(60, -60) > 250 && at(-60, -60) < 20 && at(60, 60) < 20 && at(-5, 5) < 20);
    fx.ArcFrom = 90.0f, fx.ArcSweep = 200.0f;
    take();
    Expect("more than a half", at(60, 60) > 250 && at(-60, 60) > 250 && at(-80, -10) > 250 &&
                                   at(-60, -60) < 20 && at(60, -60) < 20);
    fx.ArcSweep = 0.0f;
    take();
    Expect("nothing of a turn", at(60, 60) < 20 && at(0, 0) < 20);
    image.Color = {0, 0, 0, 0}, image.BorderWidth = 20.0f, image.Radius = 100.0f;
    fx.ArcFrom = -45.0f, fx.ArcSweep = 90.0f;
    auto& rect = box.GetComponent<se::UIRectComponent>();
    rect.Size  = {200, 200};
    take();
    // Its end is at 45 degrees, 90 from the middle: (64, -64).
    Expect("a part of a ring", at(0, -90) > 250 && at(0, -70) < 20 && at(0, 90) < 20 &&
                                   at(60, -66) > 250 && at(70, -57) < 20);
    fx.RoundEnds = true;
    take();
    Expect("with round ends", at(69, -58) > 250 && at(74, -52) < 20 && at(0, -90) > 250);
    image = {}, fx = {}, rect.Size = {400, 200};

    fx.ShadowColor = {1, 1, 1, 1}, image.Color = {0, 0, 0, 1};
    fx.ShadowOffset = {0, 0}, fx.ShadowBlur = 20.0f;
    take();
    Expect("a shadow: half of it at the edge",
           like(at(203, 0), 105, 12) && at(212, 0) < 60 && at(235, 0) < 16 && at(0, 0) == 0);
    fx.ShadowOffset = {0, 30}, fx.ShadowBlur = 0.0f;
    take();
    Expect("one that is moved", at(0, 115) > 250 && at(0, 135) < 20 && at(0, -105) < 20);
    image.Color = {0, 0, 0, 0};
    take();
    Expect("not seen through the box", at(0, 80) < 20 && at(0, 115) > 250);
    fx.ShadowOffset = {0, 0}, fx.ShadowSpread = 10.0f, image.Radius = 20.0f;
    take();
    Expect("a larger one", at(205, 0) > 250 && at(0, 107) > 250 && at(213, 0) < 20 &&
                               at(195, 0) < 20 && at(208, 108) < 20);
    image = {}, fx = {};

    // Stripes of white and nothing, 10 wide: blurred they are an even grey.
    se::SceneUI::SetVisible(stripes, true);
    image.Color = {1, 1, 1, 0};
    take();
    Expect("no blur", at(5, 0) > 250 && at(15, 0) < 20);
    for (const float blur : {20.0f, 60.0f, 150.0f}) {
        fx.BackgroundBlur = blur;
        take();
        // The stripes are 400 by 200, half of them white: what the blur's width leaves of that.
        const float s    = blur * std::sqrt(2.0f);
        const int   want = int(13 + 121 * std::erf(200 / s) * std::erf(100 / s));
        Expect("what is behind, blurred", like(at(5, 0), at(15, 0), 6) && like(at(5, 0), want, 6));
    }
    fx.BackgroundBlur = 2.0f;
    take();
    Expect("a little", at(5, 0) > 240 && at(15, 0) < 30 && like(at(10, 0), 134, 60));
    fx.BackgroundBlur = 40.0f, rect.Size = {200, 100}, image.Radius = 50.0f;
    take();
    Expect("only in the box",
           at(5, 60) > 250 && at(15, 60) < 20 && at(85, 45) > 250 && like(at(5, 0), 134, 10));
    rect.Opacity = 0.5f;
    take();
    Expect("faded", like(at(5, 0), (255 + 134) / 2, 10));
    rect.Opacity = 1.0f, image.Color = {0, 0, 0, 0.5f};
    take();
    Expect("under a color", like(at(5, 0), 67, 8));
    // One over another: the second blurs the first too.
    Entity second  = add("Second", canvas, {480, 270}, {40, 40});
    auto&  glass   = second.AddComponent<se::UIImageComponent>();
    auto&  glassFx = second.AddComponent<se::UIEffectsComponent>();
    glass.Color = {1, 1, 1, 0}, glassFx.BackgroundBlur = 10.0f;
    take();
    Expect("blur over blur", like(at(5, 0), 67, 8) && like(at(15, 0), 67, 8));
    second.GetComponent<se::UIRectComponent>().Position = {480, 350};
    take();
    Expect("two apart", like(at(5, 0), 67, 8) && like(at(5, 80), at(15, 80), 25));
    second.GetComponent<se::UIRectComponent>().Visible = false;
    se::SceneUI::SetVisible(stripes, false);
    image = {}, fx = {}, rect.Size = {400, 200};

    // The picture is blue by its column and green by its row, 8 more each pixel, with a red frame.
    image.File = MakeImageFile();
    take();
    const int left = at(-150, 0, 2), up = at(0, -75, 1);
    image.Part = {1, 0, 0, 1};
    take();
    Expect("mirrored", like(at(149, 0, 2), left, 6) && like(at(0, -75, 1), up, 6));
    image.Part = {0.5f, 0.5f, 1, 1};
    take();
    Expect("a part of a picture", like(at(-199, 0, 2), 128, 8) && like(at(0, -99, 1), 128, 8));
    image.Part = {0, 0, 1, 1}, image.Fit = se::UIImageFit::Slice, image.Slice = {4, 4, 4, 4};
    take();
    Expect("edges as large as they are", at(-198, 0, 0) > 240 && at(-188, 2, 0) < 160);
    image.SliceScale = 5.0f;
    take();
    Expect("and larger", at(-185, 2, 0) > 240 && at(-170, 2, 0) < 160);
    image = {}, fx = {}, image.Color = {0, 0, 0, 0};

    auto& text = box.AddComponent<se::UITextComponent>();
    text.Text = "III", text.FontSize = 60.0f, text.Wrap = false, text.FitContent = true;
    const auto wide = [&] {
        for (const auto& one : scene.GetUI().Layout(scene, screen))
            if (one.entity == box) return one.size.x;
        return 0.0f;
    };
    const float plain  = wide();
    text.LetterSpacing = 0.5f;
    Expect("room between letters", std::abs(wide() - plain - 60.0f) < 1.0f);
    text.LetterSpacing = 0.0f, text.Colors = true, text.Text = "[#00ff00]I[/]I[#0000ff80]I";
    Expect("marks take no room", std::abs(wide() - plain) < 0.5f);
    const auto most = [&](int of) {
        int best = 0;
        for (float y = -30; y < 30; ++y)
            for (float x = -60; x < 60; ++x) best = std::max(best, at(x, y, of));
        return best;
    };
    text.Color = {1, 0, 0, 1};
    take();
    Expect("three colors", most(0) > 240 && most(1) > 240 && like(most(2), 134, 20));
    text.Text = "[#12]I[", text.Color = {1, 1, 1, 1};
    Expect("what is no mark is text", wide() > plain * 1.5f);
    text.Colors = false, text.Text = "I", text.Color = {1, 0, 0, 1};
    text.OutlineWidth = 5.0f, text.OutlineColor = {0, 1, 0, 1};
    take();
    Expect("an outline", most(0) > 240 && most(1) > 240 && at(0, 0, 0) > 240 && at(0, 0, 1) < 20);
    text.OutlineWidth = 0.0f, text.ShadowColor = {0, 0, 1, 1}, text.ShadowOffset = {40, 0};
    take();
    Expect("a shadow of letters", at(40, 0, 2) > 240 && most(1) < 20);
    text.ShadowBlur = 20.0f;
    take();
    Expect("a soft one", at(40, 0, 2) > 25 && at(40, 0, 2) < 200 && at(50, 0, 2) > 16);
    se::SceneUI::SetVisible(box, false);

    // The mouse, on a panel with two slots that are no controls.
    Entity panel = add("panel", canvas, {480, 270}, {400, 200});
    panel.AddComponent<se::UIImageComponent>();
    Heard* heard = &panel.AddComponent<Heard>();
    Entity one   = add("one", panel, {100, 100}, {100, 100}),
           two   = add("two", panel, {300, 100}, {100, 100});
    one.AddComponent<se::UIImageComponent>(), two.AddComponent<se::UIImageComponent>();
    scene.OnUpdate(0.01f);  // (the component wakes up)
    auto&      input = se::InputManager::Get();
    const auto step  = [&](float x, float y, int down = -1, int up = -1, float dt = 0.01f) {
        input.OnMouseMoved(x, y);
        if (down >= 0) input.OnMouseButtonPressed(se::MouseButton(down));
        if (up >= 0) input.OnMouseButtonReleased(se::MouseButton(up));
        scene.GetUI().Update(scene, dt);
        input.Update();
    };
    const auto told = [&](const std::vector<std::string>& wanted) {
        const bool right = heard->all == wanted;
        if (!right)
            for (const auto& each : heard->all) std::printf("  heard %s\n", each.c_str());
        heard->all.clear();
        return right;
    };
    step(10, 10);
    told({});
    step(380, 270);
    Expect("over a slot", told({"Enter one"}));
    step(480, 270);
    Expect("over the panel", told({"Leave one", "Enter panel"}));
    step(380, 270), step(380, 270, 1), step(380, 270, -1, 1);
    Expect("a right click", told({"Leave panel", "Enter one", "Press one right",
                                  "Release one right", "Click one right"}));
    step(380, 270, 0), step(380, 270, -1, 0), step(381, 270, 0), step(381, 270, -1, 0);
    Expect("a double click", told({"Press one", "Release one", "Click one", "Press one",
                                   "Release one", "Click one", "DoubleClick one"}));
    step(380, 270, -1, -1, 1.0f), step(380, 270, 0), step(380, 270, -1, 0);
    step(380, 270, -1, -1, 1.0f), step(380, 270, 0), step(380, 270, -1, 0);
    Expect("two slow clicks", told({"Press one", "Release one", "Click one", "Press one",
                                    "Release one", "Click one"}));
    heard->dragged = {0, 0};
    step(380, 270, 0), step(400, 275), step(580, 280), step(580, 280, -1, 0);
    Expect("one dropped on the other",
           told({"Press one", "DragStart one", "Drag one", "Leave one", "Enter two", "Drag one",
                 "Release one", "Drop two", "DragEnd one"}) &&
               heard->dropped == one && std::abs(heard->dragged.x - 200.0f) < 0.1f &&
               std::abs(heard->dragged.y - 10.0f) < 0.1f);
    heard->erase = one;
    step(380, 270), step(380, 270, 0), step(580, 270), step(580, 270, -1, 0);
    step(480, 270);
    Expect("what is dragged is destroyed by the drop",
           !scene.GetUI().Dragged().IsValid() && heard->all.back() == "Enter panel");
    heard->all.clear();

    {
        se::SceneUI::SetVisible(panel, false);
        se::SceneUI::SetVisible(stripes, true);
        stripes.GetComponent<se::UIRectComponent>().Position = {250, 400};
        const auto card = [&](float x, float y, const se::Vector2& size) {
            Entity e = add("Card", canvas, {x, y}, size);
            e.AddComponent<se::UIImageComponent>(), e.AddComponent<se::UIEffectsComponent>();
            return e;
        };
        add("Back", stripes, {200, 100}, {400, 200}).AddComponent<se::UIImageComponent>().Color = {
            0.8f, 0.3f, 0.1f, 0.6f};
        Entity paneCard = card(250, 400, {300, 140});
        auto&  pane     = paneCard.GetComponent<se::UIImageComponent>();
        auto&  paneFx   = paneCard.GetComponent<se::UIEffectsComponent>();
        pane.Color = {0.1f, 0.15f, 0.2f, 0.35f}, paneFx.BackgroundBlur = 24.0f, pane.Radius = 20.0f;
        pane.BorderWidth = 1.0f, pane.BorderColor = {1, 1, 1, 0.3f};
        Entity lightCard = card(150, 130, {180, 120});
        auto&  light     = lightCard.GetComponent<se::UIImageComponent>();
        auto&  lightFx   = lightCard.GetComponent<se::UIEffectsComponent>();
        light.Radius = 14.0f, lightFx.ShadowColor = {1, 0.5f, 0.1f, 0.9f};
        lightFx.ShadowOffset = {0, 0}, lightFx.ShadowBlur = 40.0f;
        light.Color = {0.16f, 0.17f, 0.2f, 1}, lightFx.Gradient = se::UIGradient::Linear;
        lightFx.GradientColor = {0.05f, 0.05f, 0.06f, 1};
        Entity ringCard       = card(380, 130, {140, 140});
        auto&  ring           = ringCard.GetComponent<se::UIImageComponent>();
        auto&  ringFx         = ringCard.GetComponent<se::UIEffectsComponent>();
        ring.Color = {0, 0, 0, 0}, ring.Radius = 70.0f, ring.BorderWidth = 14.0f;
        ringFx.ArcFrom = -120.0f, ringFx.ArcSweep = 240.0f, ringFx.RoundEnds = true;
        ring.BorderColor = {0.2f, 0.8f, 0.6f, 1};
        Entity coolCard  = card(560, 130, {120, 120});
        auto&  cool      = coolCard.GetComponent<se::UIImageComponent>();
        auto&  coolFx    = coolCard.GetComponent<se::UIEffectsComponent>();
        cool.Radius = 16.0f, cool.Color = {0.9f, 0.9f, 0.9f, 0.8f}, coolFx.ArcSweep = 250.0f;
        Entity glowCard = card(760, 130, {220, 180});
        auto&  glow     = glowCard.GetComponent<se::UIImageComponent>();
        auto&  glowFx   = glowCard.GetComponent<se::UIEffectsComponent>();
        glow.Color = {1, 0.45f, 0.2f, 0.8f}, glowFx.Gradient = se::UIGradient::Radial;
        glowFx.GradientColor = {1, 0.45f, 0.2f, 0}, glowFx.GradientFrom = {0.5f, 0.5f};
        glowFx.GradientTo = {1, 1};
        const auto words  = [&](float y, const char* what) -> se::UITextComponent& {
            auto& t = add("Words", canvas, {710, y}, {460, 60}).AddComponent<se::UITextComponent>();
            t.Text = what, t.FontSize = 40.0f;
            return t;
        };
        auto& outlined        = words(310, "Outlined");
        outlined.OutlineWidth = 3.0f, outlined.OutlineColor = {0.1f, 0.3f, 0.9f, 1};
        auto& soft       = words(370, "Soft shadow");
        soft.ShadowColor = {1, 0.4f, 0.1f, 1}, soft.ShadowBlur = 12.0f, soft.ShadowOffset = {0, 0};
        words(430, "S P A C E D").LetterSpacing                    = 0.15f;
        words(490, "[#ff8844]Fire[/] sword [#66ccff]+5[/]").Colors = true;
        take();
        // Saved, and read into another scene, it looks the same.
        se::Scene   read("Read", se::SceneSettings{.EnablePhysics = false});
        std::string error;
        Expect("reading what was saved",
               se::SceneFile::Read(read, se::SceneFile::Write(scene), &error));
        Expect("the same picture when read",
               target.Read([&] { read.GetUI().Draw(read, screen); }) == now);
        // On a smaller screen and back, as when a window is resized.
        const Picture before = now;
        target.Read([&] { scene.GetUI().Draw(scene, {640.0f, 360.0f}); });
        take();
        Expect("resized and back", now == before);
        if (!file.empty()) {
            std::ofstream out(file, std::ios::binary);
            out << "P6\n" << kWidth << " " << kHeight << "\n255\n";
            for (int y = kHeight - 1; y >= 0; --y)
                for (int x = 0; x < kWidth; ++x)
                    out.write(
                        reinterpret_cast<const char*>(&now[(size_t(y) * kWidth + size_t(x)) * 4]),
                        3);
        }
    }
    std::printf("scene_ui_check: looks and the mouse, %d wrong so far\n", g_wrong);
    return g_wrong > 0;
}

// Rows of slots with five elements each.
int Time() {
    using Clock = std::chrono::steady_clock;
    Target              target;
    se::Scene           scene("Interface", se::SceneSettings{.EnablePhysics = false});
    Entity              canvas = scene.CreateEntity("Canvas");
    std::vector<Entity> texts;
    canvas.AddComponent<se::UICanvasComponent>();
    const auto add = [&](Entity parent, const se::Vector2& size) {
        Entity e = scene.CreateEntity("Element");
        e.SetParent(parent);
        e.AddComponent<se::UIRectComponent>().Size = size;
        return e;
    };
    Entity list                                        = add(canvas, {1900.0f, 1060.0f});
    list.AddComponent<se::UILayoutComponent>().Spacing = 2.0f;
    for (int row = 0; row < 25; ++row) {
        Entity line                                          = add(list, {1900.0f, 40.0f});
        line.AddComponent<se::UILayoutComponent>().Spacing   = 2.0f;
        line.GetComponent<se::UILayoutComponent>().Direction = se::UIDirection::Horizontal;
        for (int i = 0; i < 40; ++i) {
            Entity slot                                     = add(line, {45.0f, 40.0f});
            slot.AddComponent<se::UIImageComponent>().Color = {0.2f, 0.2f, 0.3f, 1.0f};
            for (int k = 0; k < 2; ++k)
                add(slot, {20.0f, 20.0f}).AddComponent<se::UIImageComponent>();
            for (int k = 0; k < 2; ++k) {
                texts.push_back(add(slot, {45.0f, 12.0f}));
                texts.back().AddComponent<se::UITextComponent>().Text     = "x" + std::to_string(i);
                texts.back().GetComponent<se::UITextComponent>().FontSize = 9.0f;
            }
        }
    }
    const char* const kCases[] = {"nothing", "one text", "one shown or hidden", "every text"};
    std::printf("%-20s %10s %10s\n", "changes", "update ms", "draw ms");
    for (int what = 0; what < 4; ++what) {
        std::vector<float> update, draw;
        for (int frame = 0; frame < 120; ++frame) {
            const std::string number = "x" + std::to_string(frame % 100);
            auto&             middle = texts[texts.size() / 2];
            if (what == 1) middle.GetComponent<se::UITextComponent>().Text = number;
            if (what == 2) middle.GetComponent<se::UIRectComponent>().Visible ^= true;
            if (what == 3)
                for (auto& text : texts) text.GetComponent<se::UITextComponent>().Text = number;
            const auto ms = [](Clock::time_point from) {
                return std::chrono::duration<float, std::milli>(Clock::now() - from).count();
            };
            auto at = Clock::now();
            scene.GetUI().Update(scene, 0.01f);
            update.push_back(ms(at));
            target.Read([&] {
                at = Clock::now();
                scene.GetUI().Draw(scene, {float(kWidth), float(kHeight)});
                draw.push_back(ms(at));
            });
            se::Application::Get().GetWindow().SwapBuffers();
        }
        for (auto* all : {&update, &draw})
            std::nth_element(all->begin(), all->begin() + 60, all->end());
        std::printf("%-20s %10.3f %10.3f\n", kCases[what], update[60], draw[60]);
    }
    // What the blur takes of the graphics card, on a screen of 1920 by 1080.
    Target wide(1920, 1080);
    struct Panels {
        const char* name;
        int         count;
        float       side, blur;
    };
    std::printf("%-28s %10s\n", "blurred, 1920 x 1080", "GPU ms");
    for (const Panels& one :
         {Panels{"nothing", 0, 0, 0}, Panels{"a panel of 600, by 20", 1, 600, 20},
          Panels{"40 slots of 90, by 20", 40, 90, 20},
          Panels{"the whole screen, by 20", 1, 4000, 20},
          Panels{"the whole screen, by 80", 1, 4000, 80}}) {
        se::Scene glass("Glass", se::SceneSettings{.EnablePhysics = false});
        Entity    root = glass.CreateEntity("Canvas");
        root.AddComponent<se::UICanvasComponent>();
        for (int i = 0; i < one.count; ++i) {
            Entity e = glass.CreateEntity("Glass");
            e.SetParent(root);
            auto& rect = e.AddComponent<se::UIRectComponent>();
            rect.Size  = {one.side, one.side};
            if (one.count > 1) rect.Position = {float(i % 8) * 100 - 350, float(i / 8) * 100 - 200};
            e.AddComponent<se::UIImageComponent>().Color            = {0, 0, 0, 0.3f};
            e.AddComponent<se::UIEffectsComponent>().BackgroundBlur = one.blur;
        }
        std::vector<float> took;
        GLuint             marks[2];
        glGenQueries(2, marks);
        for (int frame = 0; frame < 60; ++frame) {
            wide.Read([&] {
                glQueryCounter(marks[0], GL_TIMESTAMP);
                glass.GetUI().Draw(glass, {1920.0f, 1080.0f});
                glQueryCounter(marks[1], GL_TIMESTAMP);
            });
            GLuint64 from = 0, to = 0;
            glGetQueryObjectui64v(marks[0], GL_QUERY_RESULT, &from);
            glGetQueryObjectui64v(marks[1], GL_QUERY_RESULT, &to);
            took.push_back(float(to - from) * 1e-6f);
            se::Application::Get().GetWindow().SwapBuffers();
        }
        glDeleteQueries(2, marks);
        std::nth_element(took.begin(), took.begin() + 30, took.end());
        std::printf("%-28s %10.3f\n", one.name, took[30]);
    }
    return 0;
}

}  // namespace

int main(int count, char** arguments) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string_view option = count > 1 ? arguments[1] : "";
    glfwInit();
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    se::Application app({.Name            = "Interface check",
                         .WindowWidth     = kWidth,
                         .WindowHeight    = kHeight,
                         .WindowDecorated = true,
                         .VSync           = false,
                         .StartMaximized  = false});
    app.GetWindow().SetTargetFPS(0);
    if (option == "--time") return Time();
    if (option == "--hashes") return Check(true, false);
    if (option == "--show") return Looks(count > 2 ? arguments[2] : "scene_ui_check.ppm");
    const int old = Check(false, false), all = Check(false, true), known = Known(),
              looks = Looks("");
    return old || all || known || looks;
}
