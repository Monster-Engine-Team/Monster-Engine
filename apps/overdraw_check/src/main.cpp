// The overdraw counts (engine/gfx/Overdraw.h) against scenes with a known answer: rectangles on whole pixels, drawn in a known
// order, so that what each pixel gets is worked out here, one rectangle at a time, as the depth test goes. Exits with 1 when one is off.
#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "engine/Application.h"
#include "engine/Shader.h"
#include "engine/gfx/Overdraw.h"

namespace {

using se::vkgl::OverdrawPass;

constexpr int kSize = 256, kMostRects = 24;

struct Rect {
    int   x0, y0, x1, y1;
    float z;
};

enum class Kind { Solid, Cut, OwnDepth };  // Cut: every other pixel thrown away; OwnDepth: the shader writes the depth

const char* const kVertex = R"(#version 460 core
uniform vec4 uRects[24];
uniform float uDepths[24];
flat out int vRect;
flat out float vDepth;
void main() {
    vRect  = gl_VertexID / 6;
    vDepth = uDepths[vRect];
    const vec2 corner = vec2[](vec2(0, 0), vec2(1, 0), vec2(1, 1), vec2(0, 0), vec2(1, 1), vec2(0, 1))[gl_VertexID % 6];
    gl_Position = vec4(mix(uRects[vRect].xy, uRects[vRect].zw, corner) / 128.0 - 1.0, vDepth * 2.0 - 1.0, 1.0);
}
)";
// (Built three times, as Kind has them.)
const char* const kFragment = R"(
uniform float uTint;
flat in int vRect;
flat in float vDepth;
layout(location = 0) out vec4 oColour;
void main() {
#ifdef CUT
    if (((int(gl_FragCoord.x) + int(gl_FragCoord.y) + vRect) & 1) == 0) discard;
#endif
#ifdef OWN_DEPTH
    gl_FragDepth = vDepth;
#endif
    oColour = vec4(uTint, float(vRect) / 24.0, vDepth, 1.0);
}
)";
// One triangle a pixel, about its centre.
const char* const kSmallVertex = R"(#version 460 core
void main() {
    const int  pixel  = gl_VertexID / 3;
    const vec2 centre = vec2(pixel % 256, pixel / 256) + 0.5;
    const vec2 corner = vec2[](vec2(-0.3, -0.3), vec2(0.4, -0.3), vec2(-0.1, 0.4))[gl_VertexID % 3];
    gl_Position = vec4((centre + corner) / 128.0 - 1.0, 0.0, 1.0);
}
)";
const char* const kSmallFragment = "#version 460 core\nlayout(location = 0) out vec4 oColour;\nvoid main() { oColour = vec4(1.0); }\n";

struct Expected {
    uint64_t covered = 0, layers = 0, shaded = 0, written = 0, lanes = 0;  // lanes 0: not worked out
    uint32_t mostShaded = 0;
};

// What the GPU has to come to, a pixel at a time.
class Model {
public:
    explicit Model(float clear) : depth_(kSize * kSize, clear), layers_(depth_.size()), shaded_(depth_.size()) {}
    void Clear(float z) { std::fill(depth_.begin(), depth_.end(), z); }
    void Draw(const std::vector<Rect>& rects, Kind kind, GLenum func, bool write) {
        for (size_t r = 0; r < rects.size(); ++r)
            for (int y = rects[r].y0; y < rects[r].y1; ++y)
                for (int x = rects[r].x0; x < rects[r].x1; ++x) Fragment(x, y, rects[r].z, kind != Kind::Cut || ((x + y + static_cast<int>(r)) & 1), kind, func, write);
    }
    Expected Sum() const {
        Expected e;
        for (size_t i = 0; i < depth_.size(); ++i)
            e.covered += layers_[i] > 0, e.layers += layers_[i], e.shaded += shaded_[i], e.mostShaded = std::max(e.mostShaded, shaded_[i]);
        e.written = written_;
        return e;
    }

private:
    void Fragment(int x, int y, float z, bool stays, Kind kind, GLenum func, bool write) {
        const size_t at     = static_cast<size_t>(y) * kSize + static_cast<size_t>(x);
        const bool   passes = func == GL_LESS ? z < depth_[at] : func == GL_EQUAL ? z == depth_[at] : func == GL_GREATER ? z > depth_[at] : true;
        ++layers_[at];
        if (passes || kind == Kind::OwnDepth) ++shaded_[at];
        if (!passes || !stays) return;
        ++written_;
        if (write) depth_[at] = z;
    }
    std::vector<float>    depth_;
    std::vector<uint32_t> layers_, shaded_;
    uint64_t              written_ = 0;
};

class Checks {
public:
    Checks() {
        const std::string head = "#version 330 core\n#extension GL_ARB_shading_language_420pack : enable\n";  // (an old one, as many shaders have)
        for (const char* define : {"", "#define CUT\n", "#define OWN_DEPTH\n"}) shaders_.push_back(std::make_unique<se::Shader>(kVertex, head + define + kFragment));
        small_ = std::make_unique<se::Shader>(kSmallVertex, kSmallFragment);
        glGenVertexArrays(1, &vao_);
        glGenFramebuffers(1, &frame_);
        glGenTextures(1, &colour_);
        glBindTexture(GL_TEXTURE_2D, colour_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kSize, kSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenTextures(1, &depth_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, depth_);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, kSize, kSize, 3, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        glGenTextures(1, &depth24_);
        glBindTexture(GL_TEXTURE_2D, depth24_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, kSize, kSize, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    }

    int Run() {
        for (const bool d24 : {false, true}) Rects(d24);
        Lanes();
        Shadow();
        Layered();
        SamePicture();
        Off();
        std::printf("overdraw_check: %d checks, %d failed\n", checks_, failed_);
        return failed_ ? 1 : 0;
    }

private:
    struct Step {
        std::vector<Rect> rects;
        Kind              kind  = Kind::Solid;
        GLenum            func  = GL_LESS;
        bool              write = true, colour = true, apart = false;  // apart: a draw call a rectangle
        float             clearFirst = -1.0f;                          // the depth, before this step; under 0: not
    };

    void True(const std::string& what, bool good, const std::string& found = "") {
        ++checks_, failed_ += good ? 0 : 1;
        if (!good) std::printf("  FAILED %s %s\n", what.c_str(), found.c_str());
    }

    void Target(GLuint colour, GLuint depth, int layer) {
        glBindFramebuffer(GL_FRAMEBUFFER, frame_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colour, 0);
        if (depth == depth_ && layer < 0) glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, depth, 0);
        else if (depth == depth_) glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, depth, 0, layer);
        else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
        glDrawBuffer(colour ? GL_COLOR_ATTACHMENT0 : GL_NONE);
        glViewport(0, 0, kSize, kSize);
        glDisable(GL_SCISSOR_TEST), glDisable(GL_CULL_FACE), glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    void DrawRects(const Step& s) {
        const se::Shader& shader = *shaders_[static_cast<size_t>(s.kind)];
        shader.bind();
        glBindVertexArray(vao_);
        glDepthFunc(s.func);
        glDepthMask(s.write ? GL_TRUE : GL_FALSE);
        glColorMask(s.colour, s.colour, s.colour, s.colour);
        shader.setFloat("uTint", s.colour ? 0.5f : 0.0f);
        for (size_t r = 0; r < s.rects.size(); ++r) {
            const std::string at = "[" + std::to_string(r) + "]";
            shader.setVec4(("uRects" + at).c_str(), glm::vec4(s.rects[r].x0, s.rects[r].y0, s.rects[r].x1, s.rects[r].y1));
            shader.setFloat(("uDepths" + at).c_str(), s.rects[r].z);
        }
        if (!s.apart) glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(6 * s.rects.size()));
        else for (size_t r = 0; r < s.rects.size(); ++r) glDrawArrays(GL_TRIANGLES, static_cast<GLint>(6 * r), 6);
    }

    void DrawSteps(const std::vector<Step>& steps, float clear) {
        glDepthMask(GL_TRUE);
        glClearDepth(clear), glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        for (const Step& s : steps) {
            if (s.clearFirst >= 0.0f) {
                glDepthMask(GL_TRUE);
                glClearDepth(s.clearFirst);
                glClear(GL_DEPTH_BUFFER_BIT);
            }
            DrawRects(s);
        }
    }

    // `draw` in as many frames as it takes for its counts to come back.
    template <class Draw>
    OverdrawPass Count(const char* name, const Draw& draw, bool on = true) {
        se::vkgl::SetOverdraw({.on = on, .pass = name});
        for (int i = 0; i < 6; ++i) {
            se::vkgl::OverdrawMark("before");
            draw();
            se::vkgl::OverdrawMark(name);
            if (on && i == 5) inView_ = InView();
            se::Application::Get().GetWindow().SwapBuffers();
        }
        OverdrawPass sum;
        for (const OverdrawPass& p : se::vkgl::OverdrawPasses())
            if (p.pass == name) sum = p;
        return sum;
    }

    void Compare(const std::string& name, const OverdrawPass& p, const Expected& e) {
        char found[256];
        std::snprintf(found, sizeof found, "covered %llu/%llu layers %llu/%llu shaded %llu/%llu written %llu/%llu lanes %llu/%llu most %u/%u wrong %llu skipped %u",
                      p.covered, e.covered, p.layers, e.layers, p.shaded, e.shaded, p.written, e.written, p.lanes, e.lanes, p.mostShaded, e.mostShaded, p.wrong, p.skipped);
        const bool good = p.covered == e.covered && p.layers == e.layers && p.shaded == e.shaded && p.written == e.written && p.mostShaded == e.mostShaded &&
                          (e.lanes ? p.lanes == e.lanes : p.lanes >= p.shaded) && p.wrong == 0 && p.skipped == 0;
        True(name, good, found);
        std::printf("%-34s layers %7llu  shaded %7llu  written %7llu  lanes %7llu  the GPU's count %7llu  %s\n", name.c_str(), p.layers, p.shaded, p.written, p.lanes,
                    p.hardware, good ? "ok" : "FAILED");
        uint64_t times = 0;
        for (uint32_t t : p.shadedTimes) times += t;
        True(name + ": the steps add up to the pixels covered", times == p.covered);
        True(name + ": the view holds the pass", inView_ == p.shaded, std::to_string(inView_));
    }

    // The shaded counts of the buffer the view is drawn from, added up.
    uint64_t InView() const {
        std::vector<uint32_t> words(4 + 2 * kSize * kSize);
        glBindBuffer(GL_COPY_READ_BUFFER, se::vkgl::OverdrawCounts());
        glGetBufferSubData(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(words.size() * 4), words.data());
        uint64_t sum = 0;
        for (size_t i = 4; i < words.size(); i += 2) sum += words[i] >> 16;
        return sum;
    }

    void Case(const char* name, const std::vector<Step>& steps, bool d24, float clear = 1.0f) {
        Model model(clear);
        for (const Step& s : steps) {
            if (s.clearFirst >= 0.0f) model.Clear(s.clearFirst);
            model.Draw(s.rects, s.kind, s.func, s.write);
        }
        const OverdrawPass p = Count(name, [&] {
            Target(colour_, d24 ? depth24_ : depth_, 0);
            DrawSteps(steps, clear);
        });
        Compare(std::string(name) + (d24 ? ", 24 bits" : ""), p, model.Sum());
    }

    static std::vector<Rect> Stack(bool nearestFirst) {
        std::vector<Rect> r;
        for (int i = 0; i < 5; ++i) r.push_back({20 + i, 30, 220, 200 + i, nearestFirst ? 0.125f + 0.125f * static_cast<float>(i) : 0.75f - 0.125f * static_cast<float>(i)});
        return r;
    }

    static std::vector<Rect> Mixed(unsigned seed) {
        std::mt19937      random(seed);
        std::vector<Rect> r;
        const auto        upTo = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
        for (int i = 0; i < kMostRects; ++i) {
            const int x = upTo(200), y = upTo(200);
            r.push_back({x, y, x + 1 + upTo(kSize - x), y + 1 + upTo(kSize - y), static_cast<float>(1 + upTo(30)) / 32.0f});
        }
        return r;
    }

    void Rects(bool d24) {
        Case("farthest first, a draw each", {{.rects = Stack(false), .apart = true}}, d24);
        Case("nearest first, a draw each", {{.rects = Stack(true), .apart = true}}, d24);
        Case("farthest first, one draw", {{.rects = Stack(false)}}, d24);
        Case("nearest first, one draw", {{.rects = Stack(true)}}, d24);
        Case("cut out, nearest first", {{.rects = Stack(true), .kind = Kind::Cut}}, d24);
        Case("cut out, depth first, then equal",
             {{.rects = Stack(false), .kind = Kind::Cut, .colour = false}, {.rects = Stack(false), .kind = Kind::Cut, .func = GL_EQUAL, .write = false}}, d24);
        Case("the shader writes the depth", {{.rects = Stack(true), .kind = Kind::OwnDepth}}, d24);
        Case("farther is nearer", {{.rects = Stack(true), .func = GL_GREATER}}, d24, 0.0f);
        Case("depth cleared in between", {{.rects = Stack(true)}, {.rects = Stack(true), .clearFirst = 1.0f}}, d24);
        Case("no depth written", {{.rects = Stack(true), .write = false}}, d24);
        for (unsigned seed = 1; seed <= 4; ++seed)
            Case("mixed", {{.rects = Mixed(seed)}, {.rects = Mixed(seed + 10), .kind = Kind::Cut}, {.rects = Mixed(seed + 20), .apart = true}}, d24);
    }

    // What the GPU runs in blocks of 2x2: one triangle a pixel runs four, and one with an odd edge the rest of its blocks.
    void Lanes() {
        const uint64_t     all   = uint64_t{kSize} * kSize;
        const OverdrawPass small = Count("a triangle a pixel", [&] {
            Target(colour_, depth_, 0);
            glClear(GL_DEPTH_BUFFER_BIT);
            small_->bind();
            glBindVertexArray(vao_);
            glDepthFunc(GL_LESS);
            glDrawArrays(GL_TRIANGLES, 0, 3 * kSize * kSize);
        });
        Compare("a triangle a pixel", small, {all, all, all, all, 4 * all, 1});
        const OverdrawPass odd = Count("odd edges", [&] {
            Target(colour_, depth_, 0);
            glClear(GL_DEPTH_BUFFER_BIT);
            glEnable(GL_SCISSOR_TEST);
            glScissor(11, 11, 100, 100);  // pixels 11 to 110: blocks 5 to 55
            shaders_[0]->bind();
            shaders_[0]->setVec4("uRects[0]", glm::vec4(-20000, -1000, 1000, 20000));  // (one triangle over all of it)
            shaders_[0]->setFloat("uDepths[0]", 0.5f);
            glBindVertexArray(vao_);
            glDepthFunc(GL_LESS);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glDisable(GL_SCISSOR_TEST);
        });
        Compare("odd edges", odd, {10000, 10000, 10000, 10000, 4 * 51 * 51, 1});
    }

    // Depth alone, into a layer of an array, with an offset.
    void Shadow() {
        const std::vector<Rect> stack = Stack(true);
        Model                   model(1.0f);
        model.Draw(stack, Kind::Cut, GL_LESS, true);
        const OverdrawPass p = Count("a shadow map's layer", [&] {
            Target(0, depth_, 2);
            glEnable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(2.0f, 4.0f);
            DrawSteps({{.rects = stack, .kind = Kind::Cut}}, 1.0f);
            glDisable(GL_POLYGON_OFFSET_FILL);
        });
        Compare("a shadow map's layer", p, model.Sum());
        True("a shadow map's layer: which", p.layer == 2 && p.depth && !p.colour);
    }

    void Layered() {
        const OverdrawPass p = Count("every layer at once", [&] {
            Target(0, depth_, -1);
            DrawSteps({{.rects = Stack(true)}}, 1.0f);
        });
        True("drawn into every layer at once: said to be left out", p.skipped == 1 && p.draws == 0);
    }

    std::vector<uint32_t> Picture(bool counted) {
        Count("picture", [&] {
            Target(colour_, depth_, 0);
            DrawSteps({{.rects = Mixed(5)}, {.rects = Mixed(6), .kind = Kind::Cut}}, 1.0f);
        }, counted);
        std::vector<uint32_t> pixels(kSize * kSize);
        glBindFramebuffer(GL_FRAMEBUFFER, frame_);
        glReadPixels(0, 0, kSize, kSize, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return pixels;
    }

    void SamePicture() { True("the picture is the same with the counting on", Picture(true) == Picture(false)); }

    void Off() {
        Count("off", [&] { Target(colour_, depth_, 0), DrawSteps({{.rects = Stack(true)}}, 1.0f); }, false);
        True("off: nothing counted", se::vkgl::OverdrawPasses().empty());
        Case("on again", {{.rects = Stack(true)}}, false);
    }

    std::vector<std::unique_ptr<se::Shader>> shaders_;
    std::unique_ptr<se::Shader>              small_;
    GLuint                                   vao_ = 0, frame_ = 0, colour_ = 0, depth_ = 0, depth24_ = 0;
    uint64_t                                 inView_ = 0;
    int                                      checks_ = 0, failed_ = 0;
};

}  // namespace

int main() {
    glfwInit();
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    se::Application app({.Name = "Overdraw check", .WindowWidth = kSize, .WindowHeight = kSize, .WindowDecorated = true, .VSync = false, .StartMaximized = false});
    if (!se::vkgl::OverdrawSupported()) return std::printf("overdraw_check: needs Vulkan and fragment shader interlock\n"), 1;
    return Checks().Run();
}
