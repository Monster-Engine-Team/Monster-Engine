#include "engine/renderer/OverdrawView.h"

#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#include "engine/Log.h"
#include "engine/Renderer.h"
#include "engine/Shader.h"
#include "engine/console/ConsoleSystem.h"

namespace se {

namespace {

using vkgl::OverdrawPass;

const char* Switch(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

double Per(uint64_t a, uint64_t b) { return b ? static_cast<double>(a) / static_cast<double>(b) : 0.0; }

const char* const kHeader = "pass                                         target      draws  covered k  layers  shaded written   lanes  GPU's    most   >4x %  wrong  skipped";

// Everything but the counts: a covered pixel's mean.
std::string Line(const OverdrawPass& p) {
    const uint64_t many = uint64_t{p.shadedTimes[5]} + p.shadedTimes[6] + p.shadedTimes[7];
    char           target[32], line[320];
    std::snprintf(target, sizeof target, "%ux%u%s", p.width, p.height, p.layer ? (":" + std::to_string(p.layer)).c_str() : "");
    std::snprintf(line, sizeof line, "%-40.40s %12s %8u %10.1f %7.2f %7.2f %7.2f %7.2f %7.2f %7u %7.2f %6llu %8u", p.label.c_str(), target, p.draws,
                  static_cast<double>(p.covered) / 1e3, Per(p.layers, p.covered), Per(p.shaded, p.covered), Per(p.written, p.covered), Per(p.lanes, p.covered),
                  Per(p.hardware, p.covered), p.mostShaded, 100.0 * Per(many, p.covered), static_cast<unsigned long long>(p.wrong), p.skipped);
    return line;
}

void WriteJson(const std::string& file, const std::vector<OverdrawPass>& passes) {
    std::ofstream out(file);
    out << "{\"passes\": [\n";
    for (size_t i = 0; i < passes.size(); ++i) {
        const OverdrawPass& p = passes[i];
        out << "{\"label\": \"" << p.label << "\", \"pass\": \"" << p.pass << "\", \"width\": " << p.width << ", \"height\": " << p.height
            << ", \"layer\": " << p.layer << ", \"depth\": " << (p.depth ? "true" : "false") << ", \"colour\": " << (p.colour ? "true" : "false")
            << ", \"full_screen\": " << (p.fullScreen ? "true" : "false") << ", \"draws\": " << p.draws << ", \"skipped\": " << p.skipped
            << ", \"covered\": " << p.covered << ", \"layers\": " << p.layers << ", \"shaded\": " << p.shaded << ", \"written\": " << p.written
            << ", \"lanes\": " << p.lanes << ", \"hardware\": " << p.hardware << ", \"wrong\": " << p.wrong << ", \"most_layers\": " << p.mostLayers
            << ", \"most_shaded\": " << p.mostShaded << ", \"shaded_times\": [";
        for (size_t k = 0; k < p.shadedTimes.size(); ++k) out << (k ? ", " : "") << p.shadedTimes[k];
        out << "]}" << (i + 1 < passes.size() ? ",\n" : "\n");
    }
    out << "]}\n";
    if (!out) SE_LOG_ERROR("SE_OVERDRAW_FILE: cannot write {}", file);
}

}  // namespace

const char* OverdrawView::Name(Show show) {
    static const char* const names[kShows] = {"shaded", "layers", "written", "lanes"};
    return names[static_cast<int>(show)];
}

glm::vec3 OverdrawView::Colour(int step) {
    static const glm::vec3 colours[kSteps] = {{0.16f, 0.10f, 0.22f}, {0.05f, 0.16f, 0.55f}, {0.00f, 0.55f, 0.75f}, {0.10f, 0.65f, 0.20f},
                                              {0.95f, 0.88f, 0.15f}, {0.98f, 0.52f, 0.08f}, {0.85f, 0.08f, 0.08f}, {1.0f, 1.0f, 1.0f}};
    return colours[std::clamp(step, 0, kSteps - 1)];
}

const char* OverdrawView::StepName(int step) {
    static const char* const names[kSteps] = {"0", "1", "2", "3", "4", "5-8", "9-16", "17+"};
    return names[std::clamp(step, 0, kSteps - 1)];
}

OverdrawView::Summary OverdrawView::Sum() const {
    Summary  sum;
    uint64_t times = 0, pixels = uint64_t{options_.width} * options_.height;
    for (const OverdrawPass& p : vkgl::OverdrawPasses()) {
        const bool inside = options_.width == 0 || (p.width == options_.width && p.height == options_.height);
        if (options_.pass == "geometry" ? !p.depth || p.fullScreen || !inside : p.label != options_.pass) continue;
        const uint64_t counts[kShows] = {p.shaded, p.layers, p.written, p.lanes};
        times += counts[static_cast<int>(show_)];
        pixels   = std::max(pixels, uint64_t{p.width} * p.height);
        if (show_ == Show::Shaded) sum.most = std::max(sum.most, p.mostShaded);
        if (show_ == Show::Layers) sum.most = std::max(sum.most, p.mostLayers);
        ++sum.passes;
    }
    sum.perPixel = Per(times, pixels);
    return sum;
}

OverdrawView& OverdrawView::Get() {
    static OverdrawView view;
    return view;
}

void OverdrawView::Start(Renderer& renderer) {
    renderer_ = &renderer;
    RegisterCommands();
    file_ = Switch("SE_OVERDRAW_FILE");
    for (int i = 0; i < kShows; ++i)
        if (Switch("SE_OVERDRAW_SHOW") == std::string(Name(static_cast<Show>(i)))) show_ = static_cast<Show>(i);
    const std::string asked = Switch("SE_OVERDRAW");
    if (!asked.empty() && asked != "0") Set(true, asked == "1" ? "geometry" : asked);
}

void OverdrawView::Stop() {
    if (options_.on) {
        const std::vector<OverdrawPass> passes = vkgl::OverdrawPasses();
        std::printf("## overdraw, the last frame; from layers to GPU's: a covered pixel's mean\n## %s\n", kHeader);
        for (const OverdrawPass& p : passes) std::printf("## %s\n", Line(p).c_str());
        std::fflush(stdout);
        if (!file_.empty()) WriteJson(file_, passes);
    }
    shader_.reset();
    if (vao_) glDeleteVertexArrays(1, &vao_);
    vao_ = 0;
}

void OverdrawView::Set(bool on, const std::string& pass) {
    if (on && !vkgl::OverdrawSupported()) {
        SE_LOG_WARN("[overdraw] needs Vulkan and a GPU with VK_EXT_fragment_shader_interlock");
        return;
    }
    options_.on = on, options_.pass = pass;
    vkgl::SetOverdraw(options_);
    if (on && renderer_) renderer_->GetSceneRenderer().GiMarks().On = true;  // the passes' names come from the marks
}

void OverdrawView::Within(uint32_t width, uint32_t height) {
    if (options_.width == width && options_.height == height) return;
    options_.width = width, options_.height = height;
    vkgl::SetOverdraw(options_);
}

void OverdrawView::Draw(int width, int height) {
    if (!options_.on || options_.width != 0) return;
    GLint buffer = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &buffer);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    Paint(width, height, true);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(buffer));
}

void OverdrawView::DrawHere(int width, int height) { Paint(width, height, false); }

void OverdrawView::Paint(int width, int height, bool key) {
    if (!options_.on || width <= 0 || height <= 0) return;
    if (!shader_) {
        shader_ = Shader::CreateFromFiles("assets/shaders/debug/overdraw.vert", "assets/shaders/debug/overdraw.frag");
        glGenVertexArrays(1, &vao_);
    }
    vkgl::PauseOverdraw(true);
    const GLboolean depth = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND), cull = glIsEnabled(GL_CULL_FACE);
    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST), glDisable(GL_BLEND), glDisable(GL_CULL_FACE);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, vkgl::OverdrawCounts());
    shader_->bind();
    shader_->setInt("uShow", static_cast<int>(show_));
    shader_->setInt("uKey", key ? 1 : 0);
    shader_->setVec2("uSize", glm::vec2(width, height));
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
    if (depth) glEnable(GL_DEPTH_TEST);
    if (blend) glEnable(GL_BLEND);
    if (cull) glEnable(GL_CULL_FACE);
    vkgl::PauseOverdraw(false);
}

void OverdrawView::Panel() {
    ImGui::PushID("overdraw");
    bool on = options_.on;
    if (ImGui::Checkbox("Count overdraw (slow: frame times mean nothing)", &on)) Set(on, options_.pass);
    int show = static_cast<int>(show_);
    if (ImGui::Combo("Coloured by", &show, "shaded\0layers\0written\0lanes\0")) show_ = static_cast<Show>(show);
    const std::vector<OverdrawPass> passes = vkgl::OverdrawPasses();
    if (options_.on && ImGui::Selectable("geometry: every pass with depth, as large as the window", options_.pass == "geometry")) Set(true);
    if (!passes.empty()) ImGui::TextUnformatted(kHeader);
    for (size_t i = 0; i < passes.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::Selectable(Line(passes[i]).c_str(), passes[i].label == options_.pass)) Set(true, passes[i].label);
        ImGui::PopID();
    }
    ImGui::PopID();
}

void OverdrawView::RegisterCommands() {
    ConsoleSystem& console = ConsoleSystem::Get();
    console.RegisterCommand("overdraw", "Colour the picture by how often each pixel is drawn", "overdraw [off | on | list | <pass>]",
                            [this](const std::vector<std::string>& args) {
                                std::string what;
                                for (const std::string& a : args) what += (what.empty() ? "" : " ") + a;
                                if (what == "list") {
                                    ConsoleSystem::Get().AddOutput(kHeader);
                                    for (const OverdrawPass& p : vkgl::OverdrawPasses()) ConsoleSystem::Get().AddOutput(Line(p));
                                    return;
                                }
                                if (what.empty()) Set(!options_.on);
                                else Set(what != "off", what == "on" || what == "off" ? "geometry" : what);
                            });
    console.RegisterCommand("overdraw.show", "What the overdraw view colours", "overdraw.show shaded | layers | written | lanes",
                            [this](const std::vector<std::string>& args) {
                                for (int i = 0; i < kShows && !args.empty(); ++i)
                                    if (args[0] == Name(static_cast<Show>(i))) show_ = static_cast<Show>(i);
                            });
}

}  // namespace se
