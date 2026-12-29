#include "engine/renderer/PictureMeter.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include <imgui.h>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"

namespace se {

namespace {

constexpr int    kBins = 256, kChannels = 4, kGroup = 8;
constexpr int    kStride    = 2;     // one pixel in four is counted
constexpr double kReadEvery = 0.25;  // s: each read waits for the GPU
constexpr GLuint kBinsSlot = 0, kSummarySlot = 1;

// As in picture_meter.comp.
struct Summary {
    uint32_t total, under, over;
    float    adapted;
    uint32_t peak;
    float    low, middle, high;
};

double Now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

GLuint MakeBuffer(size_t bytes) {
    const std::vector<uint8_t> none(bytes, 0);
    GLuint                     buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), none.data(), GL_DYNAMIC_COPY);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    return buffer;
}

}  // namespace

void PictureMeter::Init(uint32_t width, uint32_t height) {
    width_  = width;
    height_ = height;
}

void PictureMeter::Resize(uint32_t width, uint32_t height) {
    Init(width, height);
}

// (Made when first switched on: off, there is nothing of it on the GPU.)
bool PictureMeter::Ready() {
    if (quad_) return true;
    if (failed_) return false;
    const char* const kScreen = "assets/shaders/postprocess/fullscreen_quad.vert";
    count_                    = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/postprocess/picture_meter.comp"));
    histogram_                = Shader::CreateFromFiles(kScreen, "assets/shaders/postprocess/meter_scope.frag");
    copy_                     = Shader::CreateFromFiles(kScreen, "assets/shaders/postprocess/picture_copy.frag");
    failed_                   = !count_->IsValid() || !histogram_ || !histogram_->getID() || !copy_ || !copy_->getID();
    if (failed_) {
        SE_LOG_ERROR("[PictureMeter] its shaders do not build");
        return false;
    }
    const float corners[] = {-1, 1, 0, 1, -1, -1, 0, 0, 1, -1, 1, 0, -1, 1, 0, 1, 1, -1, 1, 0, 1, 1, 1, 1};
    glGenVertexArrays(1, &quad_);
    glGenBuffers(1, &corners_);
    glBindVertexArray(quad_);
    glBindBuffer(GL_ARRAY_BUFFER, corners_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
    glBindVertexArray(0);

    bins_    = MakeBuffer(kBins * kChannels * sizeof(uint32_t));
    summary_ = MakeBuffer(sizeof(Summary));
    glGenTextures(1, &drawing_);
    glBindTexture(GL_TEXTURE_2D, drawing_);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kHistogramSize.x, kHistogramSize.y);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &drawingFbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, drawingFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, drawing_, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return true;
}

void PictureMeter::Shutdown() {
    if (quad_) glDeleteVertexArrays(1, &quad_);
    for (GLuint* buffer : {&corners_, &bins_, &summary_}) {
        if (*buffer) glDeleteBuffers(1, buffer);
        *buffer = 0;
    }
    if (drawingFbo_) glDeleteFramebuffers(1, &drawingFbo_);
    if (drawing_) glDeleteTextures(1, &drawing_);
    quad_ = drawing_ = drawingFbo_ = 0;
    count_.reset();
    histogram_.reset();
    copy_.reset();
}

void PictureMeter::SetExposure(const TonemappingPass::Applied& tone, float grading) {
    tone_    = tone;
    grading_ = grading;
}

void PictureMeter::MeasureLight(GLuint light) {
    if (source_ == Source::Light && Ready()) Count(light, true);
}

void PictureMeter::Count(GLuint texture, bool light) {
    count_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBinsSlot, bins_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kSummarySlot, summary_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, tone_.adapted ? tone_.adapted : texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    count_->SetInt("uPicture", 0);
    count_->SetInt("uAdapted", 1);
    count_->SetVec2("uSize", glm::vec2(width_, height_));
    count_->SetInt("uStride", kStride);
    count_->SetInt("uIsLight", light ? 1 : 0);
    count_->SetFloat("uExposure", tone_.scale * grading_);
    count_->SetVec4("uAuto", glm::vec4(tone_.key, tone_.minExposure, tone_.maxExposure, tone_.adapted ? 1.0f : 0.0f));
    count_->SetVec2("uStops", kStops);
    const auto step = [this](int which, uint32_t across, uint32_t down) {
        count_->SetInt("uStep", which);
        count_->Dispatch(across, down, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    };
    const auto groups = [](uint32_t pixels) { return (pixels / kStride + kGroup) / kGroup; };
    step(0, kBins * kChannels / (kGroup * kGroup), 1);
    step(1, groups(width_), groups(height_));
    step(2, 1, 1);
}

void PictureMeter::DrawQuad() const {
    glBindVertexArray(quad_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void PictureMeter::Draw() {
    GLint view[4];
    glGetIntegerv(GL_VIEWPORT, view);
    glBindFramebuffer(GL_FRAMEBUFFER, drawingFbo_);
    glViewport(0, 0, kHistogramSize.x, kHistogramSize.y);
    histogram_->bind();
    histogram_->setVec2("uSize", glm::vec2(kHistogramSize));
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBinsSlot, bins_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kSummarySlot, summary_);
    DrawQuad();
    glViewport(view[0], view[1], view[2], view[3]);
}

void PictureMeter::Execute(GLuint picture, GLuint outputFBO) {
    if (!Ready()) return;
    if (source_ == Source::Picture) Count(picture, false);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    Draw();
    if (const double now = Now(); now >= nextRead_) nextRead_ = now + kReadEvery, ReadNow();
    glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
    copy_->bind();
    copy_->setInt("uPicture", 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, picture);
    DrawQuad();
    glEnable(GL_DEPTH_TEST);
}

void PictureMeter::ReadNow() {
    if (!summary_) return;
    Summary s{};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, summary_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(s), &s);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (s.total == 0) return;
    const float     all   = static_cast<float>(s.total);
    const glm::vec2 scale = source_ == Source::Light ? kStops : glm::vec2(0.0f, 255.0f);
    const auto      value = [&scale](float along) { return scale.x + along * (scale.y - scale.x); };
    reading_              = {.valid = true, .under = static_cast<float>(s.under) / all, .over = static_cast<float>(s.over) / all};
    reading_.low          = value(s.low);
    reading_.middle       = value(s.middle);
    reading_.high         = value(s.high);
    reading_.adapted      = s.adapted;
    if (s.adapted > 0.0f) {
        const float wanted = tone_.key / std::max(s.adapted, 1e-3f);
        reading_.gain      = std::clamp(wanted, tone_.minExposure, tone_.maxExposure);
        reading_.atLeast   = wanted <= tone_.minExposure;
        reading_.atMost    = wanted >= tone_.maxExposure;
    }
    reading_.exposure = tone_.scale * grading_ * reading_.gain;
}

// The scale's numbers under a drawing of this width that has just been put in the window.
static void ScaleUnder(bool light, float width) {
    const glm::vec2 scale = light ? PictureMeter::kStops : glm::vec2(0.0f, 255.0f);
    const float     step = light ? 2.0f : 51.0f, x0 = ImGui::GetCursorPosX();
    for (float at = scale.x; at <= scale.y; at += step) {
        char text[16];
        std::snprintf(text, sizeof(text), light && at > 0.0f ? "+%.0f" : "%.0f", at);
        const float size = ImGui::CalcTextSize(text).x, x = (at - scale.x) / (scale.y - scale.x) * width;
        ImGui::SetCursorPosX(x0 + std::clamp(x - 0.5f * size, 0.0f, width - size));
        ImGui::TextUnformatted(text);
        if (at + step <= scale.y) ImGui::SameLine();
    }
}

void PictureMeter::RenderUI() {
    int source = source_ == Source::Light ? 0 : 1;
    ImGui::RadioButton("Scene light: before the grading and the tone curve##meter", &source, 0);
    ImGui::RadioButton("Final picture: what the screen shows##meter", &source, 1);
    if (source != static_cast<int>(source_)) reading_.valid = false, nextRead_ = 0.0;
    source_          = static_cast<Source>(source);
    const bool light = source_ == Source::Light;
    if (!drawing_) return;
    const ImVec2 size(static_cast<float>(kHistogramSize.x), static_cast<float>(kHistogramSize.y));
    ImGui::Image((ImTextureID)(intptr_t)drawing_, size, ImVec2(0, 1), ImVec2(1, 0));
    ScaleUnder(light, size.x);
    ImGui::TextDisabled(light ? "Stops from middle grey (0 = 18 %% as it is exposed now)" : "Display code (18 %% grey is 118)");
    if (!reading_.valid) return;
    ImGui::Text(light ? "Half of the picture is darker than %+.1f stops" : "Half of the picture is darker than code %.0f", reading_.middle);
    ImGui::Text(light ? "1 %% is under %+.1f, 1 %% over %+.1f" : "1 %% is under %.0f, 1 %% over %.0f", reading_.low, reading_.high);
    ImGui::Text("Off the scale: %.2f %% dark, %.2f %% bright", 100.0f * reading_.under, 100.0f * reading_.over);
    ImGui::Separator();
    ImGui::Text("Exposure %+.2f EV", std::log2(std::max(reading_.exposure, 1e-6f)));
    ImGui::Text("  grading %+.2f, tone mapping %+.2f, auto %+.2f", std::log2(std::max(grading_, 1e-6f)), std::log2(std::max(tone_.scale, 1e-6f)), std::log2(reading_.gain));
    if (reading_.adapted <= 0.0f) return ImGui::TextUnformatted("Auto exposure off");
    ImGui::Text("Auto exposure sees %.4f and brings it to %.3f", reading_.adapted, tone_.key);
    if (reading_.atLeast || reading_.atMost) ImGui::Text("  held at its %s limit, %+.2f EV", reading_.atMost ? "upper" : "lower", std::log2(reading_.gain));
}

}  // namespace se
