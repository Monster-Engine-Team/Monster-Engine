// The interface keeps its layout and its rectangles between frames (SceneUI). Here a screen with
// every kind of element goes through many changes, picked at random from a fixed seed, and after
// each one what is kept has to draw the same picture as a SceneUI that never saw the scene before.
//   scene_ui_check            exits with 1 when a picture differs
// Then screens whose picture is known: texts that set the size of their element, and children cut
// by round and turned edges.
//   scene_ui_check --hashes   prints a number for each picture too, to compare two builds of the
//   engine scene_ui_check --time     how long a screen of 5000 elements takes, by what changes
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
#include "engine/ecs/ScriptComponent.h"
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
    Target() {
        glGenTextures(1, &picture_);
        glBindTexture(GL_TEXTURE_2D, picture_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kWidth, kHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &frame_);
        glBindFramebuffer(GL_FRAMEBUFFER, frame_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, picture_, 0);
    }
    template <typename Draw>
    Picture Read(const Draw& draw) {
        glBindFramebuffer(GL_FRAMEBUFFER, frame_);
        glViewport(0, 0, kWidth, kHeight);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0.05f, 0.05f, 0.05f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        draw();
        Picture pixels(size_t(kWidth) * kHeight * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, kWidth, kHeight, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return pixels;
    }

   private:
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
        const int what = Pick(more_ ? 34 : 29);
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
    return 0;
}

}  // namespace

int main(int count, char** arguments) {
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
    const int old = Check(false, false), all = Check(false, true), known = Known();
    return old || all || known;
}
