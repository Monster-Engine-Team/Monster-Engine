#include "engine/renderer/PictureMeter.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <vector>

#include <imgui.h>

#include "engine/Log.h"
#include "engine/Shader.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"

namespace se {

// As in picture_meter.comp.
struct PictureMeter::Summary {
    uint32_t total, under, over;
    float    adapted;
    uint32_t peak;
    float    low, middle, high;
};

namespace {

constexpr int    kBins = 256, kChannels = 4, kGroup = 8;
constexpr int    kStride    = 2;     // one pixel in four is counted
constexpr double kReadEvery = 0.1;   // s: numbers that change faster cannot be read
constexpr GLuint kBinsSlot = 0, kSummarySlot = 1, kScopesSlot = 2;
constexpr float  kStopStep = 2.0f, kCodeStep = 51.0f;  // from one line of a scale to the next
constexpr float  kGreyCode = 118.0f;                   // 18 % in sRGB

// A band of the false colour: from where the one before ends to `end` (stops, or codes). No name: left grey.
struct Band {
    glm::vec3   colour;
    float       end;
    const char* name;
};
constexpr glm::vec3 kGrey{-1.0f};
constexpr float     kTop = 1e6f;

// Middle grey and a light skin (one stop over it) within a third of a stop; white paper is 2.3 stops over.
constexpr Band kLightBands[] = {
    {{0.45f, 0.10f, 0.65f}, -6.0f, "6 stops under middle grey or darker: nearly black"},
    {{0.10f, 0.30f, 0.90f}, -4.0f, "4 to 6 under: deep shadow"},
    {kGrey, -0.33f, nullptr},
    {{0.15f, 0.70f, 0.20f}, 0.33f, "middle grey (18 %%)"},
    {kGrey, 0.67f, nullptr},
    {{0.95f, 0.55f, 0.65f}, 1.33f, "1 over: light skin"},
    {kGrey, 2.5f, nullptr},
    {{0.95f, 0.85f, 0.10f}, 3.5f, "2.5 to 3.5 over: brighter than white paper"},
    {{0.90f, 0.10f, 0.08f}, kTop, "over 3.5: lamps, sky, glints"},
};
// The same places in the display's codes.
constexpr Band kPictureBands[] = {
    {{0.45f, 0.10f, 0.65f}, 2.0f, "code 0 to 2: black, nothing left"},
    {{0.10f, 0.30f, 0.90f}, 20.0f, "3 to 20: deep shadow"},
    {kGrey, 105.0f, nullptr},
    {{0.15f, 0.70f, 0.20f}, 131.0f, "106 to 131: middle grey"},
    {kGrey, 144.0f, nullptr},
    {{0.95f, 0.55f, 0.65f}, 178.0f, "145 to 178: light skin"},
    {kGrey, 235.0f, nullptr},
    {{0.95f, 0.85f, 0.10f}, 252.0f, "236 to 252: nearly white"},
    {{0.90f, 0.10f, 0.08f}, kTop, "253 to 255: white, nothing left"},
};
constexpr int kBandCount = 9;
static_assert(std::size(kLightBands) == kBandCount && std::size(kPictureBands) == kBandCount);

const Band* BandsOf(bool light) {
    return light ? kLightBands : kPictureBands;
}

glm::vec2 ScaleOf(bool light) {
    return light ? PictureMeter::kStops : glm::vec2(0.0f, 255.0f);
}

float Along(float value, const glm::vec2& scale) {
    return (value - scale.x) / (scale.y - scale.x);
}

void MakeTarget(GLuint& texture, GLuint& fbo, int width, int height) {
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
}

void DeleteTarget(GLuint& texture, GLuint& fbo) {
    if (fbo) glDeleteFramebuffers(1, &fbo);
    if (texture) glDeleteTextures(1, &texture);
    texture = fbo = 0;
}

// The meter draws in the middle of the chain: what it found is put back.
class DrawState {
   public:
    DrawState() {
        glGetIntegerv(GL_VIEWPORT, view_);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo_);
        depth_ = glIsEnabled(GL_DEPTH_TEST);
        blend_ = glIsEnabled(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
    }
    ~DrawState() {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fbo_));
        glViewport(view_[0], view_[1], view_[2], view_[3]);
        if (depth_) glEnable(GL_DEPTH_TEST);
        if (blend_) glEnable(GL_BLEND);
    }

   private:
    GLint     view_[4]{}, fbo_ = 0;
    GLboolean depth_ = GL_FALSE, blend_ = GL_FALSE;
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

bool PictureMeter::BuildShaders() {
    const char* const kScreen = "assets/shaders/postprocess/fullscreen_quad.vert";
    count_                    = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/postprocess/picture_meter.comp"));
    scope_                    = Shader::CreateFromFiles(kScreen, "assets/shaders/postprocess/meter_scope.frag");
    copy_                     = Shader::CreateFromFiles(kScreen, "assets/shaders/postprocess/picture_copy.frag");
    falseColour_              = Shader::CreateFromFiles(kScreen, "assets/shaders/postprocess/meter_false_colour.frag");
    const auto built          = [](const std::shared_ptr<Shader>& shader) { return shader && shader->getID() != 0; };
    return count_->IsValid() && built(scope_) && built(copy_) && built(falseColour_);
}

// (Made when first switched on: off, there is nothing of it on the GPU.)
bool PictureMeter::Ready() {
    if (quad_) return true;
    if (failed_) return false;
    failed_ = !BuildShaders();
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
    scopes_  = MakeBuffer(static_cast<size_t>(kBins) * kBins * kChannels * sizeof(uint32_t));
    const DrawState state;
    for (size_t i = 0; i < std::size(drawings_); ++i) MakeTarget(drawings_[i].texture, drawings_[i].fbo, kSizes[i].x, kSizes[i].y);
    return true;
}

void PictureMeter::Shutdown() {
    if (quad_) glDeleteVertexArrays(1, &quad_);
    for (GLuint* buffer : {&corners_, &bins_, &summary_, &scopes_}) {
        if (*buffer) glDeleteBuffers(1, buffer);
        *buffer = 0;
    }
    for (Target& drawing : drawings_) DeleteTarget(drawing.texture, drawing.fbo);
    DeleteTarget(map_.texture, map_.fbo);
    patches_.Release();
    late_.Forget();
    mapSize_ = glm::uvec2(0);
    quad_    = 0;
    count_.reset();
    scope_.reset();
    copy_.reset();
    falseColour_.reset();
}

void PictureMeter::SetExposure(const TonemappingPass::Applied& tone, float grading) {
    tone_    = tone;
    grading_ = grading;
}

void PictureMeter::MeasureLight(GLuint light) {
    if (!Ready()) return;
    patches_.Measure(light, {width_, height_}, PatchReader::Point::Light);
    if (source_ != Source::Light) return;
    const DrawState state;
    Count(light, true);
    if (!shown_.falseColour) return;
    if (mapSize_ != glm::uvec2(width_, height_)) {
        DeleteTarget(map_.texture, map_.fbo);
        MakeTarget(map_.texture, map_.fbo, static_cast<int>(width_), static_cast<int>(height_));
        mapSize_ = glm::uvec2(width_, height_);
    }
    glViewport(0, 0, static_cast<GLsizei>(width_), static_cast<GLsizei>(height_));
    DrawFalseColour(light, map_.fbo, true);
}

void PictureMeter::Count(GLuint texture, bool light) {
    count_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBinsSlot, bins_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kSummarySlot, summary_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kScopesSlot, scopes_);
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
    count_->SetInt("uWaveform", shown_.waveform ? 1 : 0);
    count_->SetInt("uVectorscope", shown_.vectorscope ? 1 : 0);
    count_->SetFloat("uZoom", zoom_);
    const auto step = [this](int which, uint32_t across, uint32_t down) {
        count_->SetInt("uStep", which);
        count_->Dispatch(across, down, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    };
    const auto groups = [](uint32_t pixels) { return (pixels / kStride + kGroup) / kGroup; };
    step(0, kBins * kChannels / (kGroup * kGroup), 1);
    if (shown_.waveform || shown_.vectorscope) step(1, 2 * kBins / kGroup, 2 * kBins / kGroup);
    step(2, groups(width_), groups(height_));
    step(3, 1, 1);
}

void PictureMeter::DrawQuad() const {
    glBindVertexArray(quad_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void PictureMeter::DrawScope(Scope scope) {
    const size_t i     = static_cast<size_t>(scope);
    const bool   light = source_ == Source::Light;
    const auto   scale = ScaleOf(light);
    glBindFramebuffer(GL_FRAMEBUFFER, drawings_[i].fbo);
    glViewport(0, 0, kSizes[i].x, kSizes[i].y);
    scope_->bind();
    scope_->setInt("uScope", static_cast<int>(i));
    scope_->setVec2("uSize", glm::vec2(kSizes[i]));
    scope_->setVec2("uGrid", {Along(light ? 0.0f : kGreyCode, scale), (light ? kStopStep : kCodeStep) / (scale.y - scale.x)});
    scope_->setFloat("uZoom", zoom_);
    DrawQuad();
}

void PictureMeter::DrawScopes() {
    const DrawState state;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBinsSlot, bins_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kSummarySlot, summary_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kScopesSlot, scopes_);
    if (shown_.histogram) DrawScope(Scope::Histogram);
    if (shown_.waveform) DrawScope(Scope::Waveform);
    if (shown_.vectorscope) DrawScope(Scope::Vectorscope);
}

void PictureMeter::DrawFalseColour(GLuint picture, GLuint target, bool light) {
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    falseColour_->bind();
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, tone_.adapted ? tone_.adapted : picture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, picture);
    falseColour_->setInt("uPicture", 0);
    falseColour_->setInt("uAdapted", 1);
    falseColour_->setInt("uIsLight", light ? 1 : 0);
    falseColour_->setFloat("uExposure", tone_.scale * grading_);
    falseColour_->setVec4("uAuto", {tone_.key, tone_.minExposure, tone_.maxExposure, tone_.adapted ? 1.0f : 0.0f});
    falseColour_->setVec2("uStops", kStops);
    std::array<Vector4, kBandCount> bands;
    for (int i = 0; i < kBandCount; ++i) bands[i] = {BandsOf(light)[i].colour, Along(BandsOf(light)[i].end, ScaleOf(light))};
    falseColour_->setVec4Array("uBands", bands.data(), kBandCount);
    falseColour_->setInt("uBandCount", kBandCount);
    DrawQuad();
}

void PictureMeter::Execute(GLuint picture, GLuint outputFBO) {
    if (!Ready()) return;
    const bool light = source_ == Source::Light;
    patches_.Measure(picture, {width_, height_}, PatchReader::Point::Picture);
    if (!light) Count(picture, false);
    DrawScopes();
    ReadLate();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    if (shown_.falseColour && !light) {
        DrawFalseColour(picture, outputFBO, false);
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
        copy_->bind();
        copy_->setInt("uPicture", 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, shown_.falseColour && map_.texture ? map_.texture : picture);
        DrawQuad();
    }
    glEnable(GL_DEPTH_TEST);
}

void PictureMeter::ReadNow() {
    if (!summary_) return;
    patches_.Read();
    Summary s{};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, summary_);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(s), &s);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    Keep(s);
}

// One reading at a time is under way: the next is asked for once it is there.
void PictureMeter::ReadLate() {
    if (late_.Waiting()) {
        Summary s{};
        if (!late_.Take(&s, sizeof(s))) return;
        patches_.TakeLate();
        if (asked_ == source_) Keep(s);
    }
    const double now = Now();
    if (now < nextRead_) return;
    nextRead_ = now + kReadEvery;
    asked_    = source_;
    patches_.AskLate();
    late_.Ask(summary_, sizeof(Summary));
}

void PictureMeter::Keep(const Summary& s) {
    if (s.total == 0) return;
    const float     all   = static_cast<float>(s.total);
    const glm::vec2 scale = ScaleOf(source_ == Source::Light);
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

namespace {

struct ScaleText {
    char  text[8];
    float along;
};

std::vector<ScaleText> ScaleTexts(bool light) {
    const glm::vec2        scale = ScaleOf(light);
    std::vector<ScaleText> out;
    for (float at = scale.x; at <= scale.y; at += light ? kStopStep : kCodeStep) {
        ScaleText& last = out.emplace_back(ScaleText{{}, Along(at, scale)});
        std::snprintf(last.text, sizeof(last.text), light && at > 0.0f ? "+%.0f" : "%.0f", at);
    }
    return out;
}

void DrawingInWindow(GLuint texture, const glm::ivec2& size) {
    ImGui::Image((ImTextureID)(intptr_t)texture, ImVec2(static_cast<float>(size.x), static_cast<float>(size.y)), ImVec2(0, 1), ImVec2(1, 0));
}

// The scale's numbers under the drawing just put in the window.
void ScaleUnder(bool light, float width) {
    const ImVec2 from = ImGui::GetCursorScreenPos();
    for (const ScaleText& at : ScaleTexts(light)) {
        const float size = ImGui::CalcTextSize(at.text).x;
        ImGui::GetWindowDrawList()->AddText({from.x + std::clamp(at.along * width - 0.5f * size, 0.0f, width - size), from.y}, ImGui::GetColorU32(ImGuiCol_Text), at.text);
    }
    ImGui::Dummy(ImVec2(width, ImGui::GetTextLineHeight()));
}

// ... and up its left side, on it.
void ScaleBeside(bool light) {
    const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    const float  line = ImGui::GetTextLineHeight();
    for (const ScaleText& at : ScaleTexts(light)) {
        const float y = std::clamp(high.y - at.along * (high.y - low.y) - 0.5f * line, low.y, high.y - line);
        ImGui::GetWindowDrawList()->AddText({low.x + 3.0f, y}, ImGui::GetColorU32(ImGuiCol_Text), at.text);
    }
}

void Legend(bool light) {
    for (int i = 0; i < kBandCount; ++i) {
        const Band& band = BandsOf(light)[i];
        if (!band.name) continue;
        const ImVec2 at   = ImGui::GetCursorScreenPos();
        const float  side = ImGui::GetTextLineHeight();
        const ImVec4 colour(band.colour.r, band.colour.g, band.colour.b, 1.0f);
        ImGui::GetWindowDrawList()->AddRectFilled(at, {at.x + side, at.y + side}, ImGui::ColorConvertFloat4ToU32(colour));
        ImGui::Dummy({side, side});
        ImGui::SameLine();
        ImGui::Text(band.name);
    }
}

float Stops(float factor) {
    return std::log2(std::max(factor, 1e-6f));
}

}  // namespace

void PictureMeter::DrawReadings() const {
    const bool light = source_ == Source::Light;
    ImGui::TextDisabled(light ? "Stops from middle grey (0 = 18 %% as it is exposed now)" : "Display code (18 %% grey is 118)");
    ImGui::Text(light ? "Half of the picture is darker than %+.1f stops" : "Half of the picture is darker than code %.0f", reading_.middle);
    ImGui::Text(light ? "1 %% is under %+.1f, 1 %% over %+.1f" : "1 %% is under %.0f, 1 %% over %.0f", reading_.low, reading_.high);
    ImGui::Text("Off the scale: %.2f %% dark, %.2f %% bright", 100.0f * reading_.under, 100.0f * reading_.over);
}

void PictureMeter::DrawExposure() const {
    ImGui::Text("Exposure %+.2f EV: grading %+.2f, tone mapping %+.2f, auto %+.2f", Stops(reading_.exposure), Stops(grading_), Stops(tone_.scale), Stops(reading_.gain));
    if (reading_.adapted <= 0.0f) return ImGui::TextUnformatted("Auto exposure off");
    ImGui::Text("Auto exposure sees %.4f and brings it to %.3f", reading_.adapted, tone_.key);
    if (reading_.atLeast || reading_.atMost) ImGui::Text("  held at its %s limit, %+.2f EV", reading_.atMost ? "upper" : "lower", Stops(reading_.gain));
}

void PictureMeter::RenderUI() {
    int source = source_ == Source::Light ? 0 : 1;
    ImGui::RadioButton("Scene light: before the grading and the tone curve##meter", &source, 0);
    ImGui::RadioButton("Final picture: what the screen shows##meter", &source, 1);
    if (source != static_cast<int>(source_)) reading_.valid = false, nextRead_ = 0.0;
    source_          = static_cast<Source>(source);
    const bool light = source_ == Source::Light;
    ImGui::Checkbox("Histogram##meter", &shown_.histogram);
    ImGui::SameLine();
    ImGui::Checkbox("Waveform##meter", &shown_.waveform);
    ImGui::SameLine();
    ImGui::Checkbox("Vectorscope##meter", &shown_.vectorscope);
    ImGui::SameLine();
    ImGui::Checkbox("False colour##meter", &shown_.falseColour);
    if (!reading_.valid) return;
    if (shown_.histogram) {
        DrawingInWindow(Drawing(Scope::Histogram), kSizes[0]);
        ScaleUnder(light, static_cast<float>(kSizes[0].x));
    }
    DrawReadings();
    if (shown_.waveform) {
        DrawingInWindow(Drawing(Scope::Waveform), kSizes[1]);
        ScaleBeside(light);
    }
    if (shown_.vectorscope) {
        DrawingInWindow(Drawing(Scope::Vectorscope), kSizes[2]);
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::TextUnformatted("Middle: no colour. Further out:\nmore saturated. Boxes: the six\ncolours of a 75 % bar chart.\nBrown line: skin.");
        bool larger = zoom_ > 1.0f;
        if (ImGui::Checkbox("Four times as large##meter", &larger)) zoom_ = larger ? 4.0f : 1.0f;
        ImGui::EndGroup();
    }
    if (shown_.falseColour) Legend(light);
    ImGui::Separator();
    DrawExposure();
}

}  // namespace se
