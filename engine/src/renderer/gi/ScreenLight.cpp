#include "engine/renderer/gi/ScreenLight.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "engine/Log.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

constexpr GLbitfield kWrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;
constexpr glm::dvec2 kPlastic(0.7548776662, 0.5698402910);  // Roberts 2018, as in screen_light_common.glsl

std::string Source(const char* file) { return ShaderPreprocessor::ProcessFile(std::string("assets/shaders/gi/") + file); }

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[screen light] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("screen light: ") + name);
    return shader;
}

uint32_t Make2D(GLenum format, int w, int h, GLint filter = GL_NEAREST) {
    uint32_t tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
    for (GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, filter);
    for (GLenum p : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, p, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

void BindTexture(const ComputeShader& shader, const char* name, int unit, uint32_t tex, GLenum kind = GL_TEXTURE_2D) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(kind, tex);
    shader.SetInt(name, unit);
}

void BindImage(int slot, uint32_t tex, GLenum format) { glBindImageTexture(static_cast<GLuint>(slot), tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, format); }

void SetPair(const ComputeShader& shader, const char* name, glm::ivec2 v) { glUniform2i(glGetUniformLocation(shader.GetID(), name), v.x, v.y); }

// SE_SCREEN_LIGHT_<name>, for checks of one setting.
void Ask(const char* name, float& to) {
    if (const char* v = std::getenv((std::string("SE_SCREEN_LIGHT_") + name).c_str()); v && v[0]) to = static_cast<float>(std::atof(v));
}

void AskAll(ScreenLightConfig& own, SplitCascadesConfig& split) {
    float tile = static_cast<float>(own.Tile), every = static_cast<float>(split.Every), kept = static_cast<float>(split.Kept);
    Ask("TILE", tile);
    Ask("KEPT", own.Kept);
    Ask("PLANE", own.Plane);
    Ask("OCCLUSION", own.OcclusionPixels);
    Ask("ROOM", own.Room);
    Ask("YOUNG", own.Young);
    Ask("MAX_RAY", own.MaxRay);
    Ask("EVERY", every);
    Ask("CASCADES_KEPT", kept);
    Ask("FIRST", split.First);
    Ask("NEAR", own.NearPlanes);
    own.Tile = std::clamp(static_cast<int>(tile), 6, 16);
    split.Every = static_cast<int>(every);
    split.Kept = static_cast<int>(kept);
}

}  // namespace

ScreenLight::ScreenLight() = default;
ScreenLight::~ScreenLight() { Shutdown(); }

bool ScreenLight::Asked() {
    static const bool asked = [] { const char* v = std::getenv("SE_SCREEN_LIGHT"); return v && v[0] && v[0] != '0'; }();
    return asked;
}

bool ScreenLight::Init() {
    if (made_ || failed_) return made_;
    AskAll(config_, cascades_.Config());
    const std::string common = Source("screen_light_common.glsl"), surface = Source("screen_light_surface.glsl");
    const std::string occlusion = surface + Source("screen_light_occlusion.glsl");
    const std::string voxels = std::string(VoxelLighting::TraceGlsl()) + VoxelLighting::NearGlsl() + common + surface;
    const std::string tile = "#define TILE " + std::to_string(config_.Tile) + "\n";
    placeShader_ = Make(common + occlusion + Source("screen_light_place.comp"), "place");
    traceShader_ = Make(voxels + SplitCascades::RaysGlsl() + Source("screen_light_trace.comp"), "trace");
    exactShader_ = Make(common + Source("screen_light_exact.comp"), "exact");
    readShader_  = Make(tile + common + occlusion + VoxelLighting::ChangedGlsl() + Source("screen_light_read.comp"), "read");
    if (const char* v = std::getenv("SE_SCREEN_LIGHT_BRUTE"); v && v[0] == '1')
        bruteShader_ = Make(voxels + Source("screen_light_brute.comp"), "brute");
    made_        = placeShader_ && traceShader_ && exactShader_ && readShader_ && cascades_.Init(common);
    failed_      = !made_;
    return made_;
}

void ScreenLight::Destroy() {
    for (uint32_t* t : {&place_, &normal_, &screen_, &rays_, &moving_, &source_, &light_, &harmonics_, &exact_,
                        &diffuse_[0], &diffuse_[1], &mirrored_[0], &mirrored_[1], &memory_[0], &memory_[1]})
        if (*t) glDeleteTextures(1, t), *t = 0;
    width_ = height_ = 0;
    historyValid_ = ready_ = false;
}

void ScreenLight::Shutdown() {
    Destroy();
    cascades_.Shutdown();
    placeShader_.reset();
    traceShader_.reset();
    exactShader_.reset();
    readShader_.reset();
    bruteShader_.reset();
    made_ = failed_ = false;
}

bool ScreenLight::Resize(int width, int height) {
    if (width == width_ && height == height_ && tile_ == config_.Tile) return true;
    Destroy();
    if (width <= 0 || height <= 0) return false;
    width_ = width;
    height_ = height;
    tile_ = config_.Tile;
    constexpr int kBlock = SplitCascades::kTile, kCells = 8, kHarmonics = 3;
    const auto    probes = [&](int pixels) { return ((pixels + tile_ - 1) / tile_ + kBlock - 1) / kBlock * kBlock; };
    across_ = probes(width);
    down_ = probes(height);
    place_ = Make2D(GL_RGBA32F, across_, down_);
    normal_ = Make2D(GL_RGBA16F, across_, down_);
    screen_ = Make2D(GL_RG32F, across_, down_);
    rays_ = Make2D(GL_RGBA16F, across_ * kCells, down_ * kCells);
    moving_ = Make2D(GL_R8, across_ * kCells, down_ * kCells);
    source_ = Make2D(GL_R8, across_ * kCells, down_ * kCells);
    light_ = Make2D(GL_RGBA16F, across_ * kCells, down_ * kCells, GL_LINEAR);
    harmonics_ = Make2D(GL_RGBA16F, across_ * kHarmonics, down_ * kHarmonics);
    exact_ = Make2D(GL_RGBA16F, across_ * 2, down_);
    for (int i = 0; i < 2; ++i) {
        diffuse_[i] = Make2D(GL_RGBA16F, width, height, GL_LINEAR);
        mirrored_[i] = Make2D(GL_RGBA16F, width, height, GL_LINEAR);
        memory_[i] = Make2D(GL_RGBA16F, width, height);
    }
    return true;
}

void ScreenLight::Mark(const char* name) const {
    if (Marks) Marks->Mark(name);
}

// What screen_light_common.glsl, screen_light_surface.glsl and screen_light_occlusion.glsl ask for.
void ScreenLight::Common(const ComputeShader& shader, const Inputs& in) const {
    const glm::mat4 toWorld = glm::inverse(in.View);
    shader.SetMat4("uInvViewProj", glm::inverse(in.Projection * in.View));
    SetPair(shader, "uScreen", {width_, height_});
    SetPair(shader, "uShift", shift_);
    shader.SetFloat("uPixelScale", pixelScale_);
    shader.SetFloat("uOcclusionPixels", std::max(config_.OcclusionPixels, 1.0f));
    shader.SetVec3("uEye", glm::vec3(toWorld[3]));
    shader.SetVec3("uEyeRight", glm::vec3(toWorld[0]));
    shader.SetVec3("uEyeUp", glm::vec3(toWorld[1]));
    glUniform1ui(glGetUniformLocation(shader.GetID(), "uFrame"), turn_);
    BindTexture(shader, "uDepth", 0, in.Depth);
    BindTexture(shader, "uNormal", 1, in.Normal);
}

SplitCascades::Frame ScreenLight::CascadeFrame(const Inputs& in, const VoxelLighting& voxels) const {
    SplitCascades::Frame f;
    f.ProbePos = place_;
    f.ProbeNormal = normal_;
    f.ProbeScreen = screen_;
    f.Rays = rays_;
    f.Moving = moving_;
    f.Source = source_;
    f.Across = across_;
    f.Down = down_;
    f.Rows = down_;
    f.Jitter = shift_;
    f.Tile = tile_;
    f.Spacing = pixelScale_ * static_cast<float>(tile_);
    f.Turn = turn_;
    f.Moved = in.Moved;
    f.Screen = {width_, height_};
    f.PrevViewProj = in.PrevViewProj;
    f.HistoryScale = in.HistoryScale;
    f.HistoryValid = historyValid_;
    f.Voxels = &voxels;
    return f;
}

void ScreenLight::Place(const Inputs& in) {
    placeShader_->Bind();
    Common(*placeShader_, in);
    placeShader_->SetInt("uTile", tile_);
    BindImage(0, place_, GL_RGBA32F);
    BindImage(1, normal_, GL_RGBA16F);
    BindImage(2, screen_, GL_RG32F);
    placeShader_->Dispatch(static_cast<uint32_t>(across_ + 7) / 8, static_cast<uint32_t>(down_ + 7) / 8, 1);
    glMemoryBarrier(kWrote);
    Mark("light: place");
}

void ScreenLight::Trace(const Inputs& in, const VoxelLighting& voxels) {
    traceShader_->Bind();
    Common(*traceShader_, in);
    cascades_.Bind(*traceShader_, CascadeFrame(in, voxels));
    voxels.Bind(*traceShader_, 6);
    voxels.BindNear(*traceShader_, 8);
    BindTexture(*traceShader_, "uProbePos", 2, place_);
    BindTexture(*traceShader_, "uProbeNormal", 3, normal_);
    BindTexture(*traceShader_, "uSky", 4, in.Sky, GL_TEXTURE_CUBE_MAP);
    traceShader_->SetInt("uHasSky", in.Sky ? 1 : 0);
    traceShader_->SetFloat("uSkyLod", in.SkyLod);
    traceShader_->SetFloat("uSkyScale", in.SkyScale);
    traceShader_->SetFloat("uMaxDistance", config_.MaxDistance);
    traceShader_->SetFloat("uMaxRay", config_.MaxRay);
    traceShader_->SetFloat("uNearPlanes", config_.NearPlanes);
    traceShader_->SetInt("uLampCount", in.LampCount);
    for (int i = 0; i < in.LampCount; ++i) {
        const std::string at = "[" + std::to_string(i) + "]";
        traceShader_->SetVec4("uLampAt" + at, in.Lamps[i].At);
        traceShader_->SetVec4("uLampWay" + at, in.Lamps[i].Way);
        traceShader_->SetVec4("uLampChange" + at, in.Lamps[i].Change);
    }
    BindImage(0, rays_, GL_RGBA16F);
    BindImage(1, moving_, GL_R8);
    BindImage(2, source_, GL_R8);
    BindImage(3, cascades_.ReadTexture(), GL_RG32UI);
    cascades_.DispatchRays();
    if (in.Beside) in.Beside();
    glMemoryBarrier(kWrote);
    Mark("light: rays");
}

void ScreenLight::Exact() {
    exactShader_->Bind();
    BindTexture(*exactShader_, "uProbeNormal", 3, normal_);
    BindTexture(*exactShader_, "uHarmonics", 4, harmonics_);
    BindTexture(*exactShader_, "uLight", 5, light_);
    exactShader_->SetInt("uAcross", across_);
    BindImage(0, exact_, GL_RGBA16F);
    exactShader_->Dispatch(static_cast<uint32_t>(across_), static_cast<uint32_t>(down_), 1);
    glMemoryBarrier(kWrote);
    Mark("light: exact");
}

void ScreenLight::Read(const Inputs& in, const VoxelLighting& voxels) {
    const int was = cur_;
    cur_          = 1 - cur_;
    const ComputeShader& shader = *readShader_;
    shader.Bind();
    Common(shader, in);
    voxels.BindChanged(*readShader_, true);
    BindTexture(shader, "uProbePos", 2, place_);
    BindTexture(shader, "uProbeNormal", 3, normal_);
    BindTexture(shader, "uHarmonics", 4, harmonics_);
    BindTexture(shader, "uLight", 5, light_);
    BindTexture(shader, "uExact", 11, exact_);
    BindTexture(shader, "uMoved", 6, in.Moved);
    BindTexture(shader, "uHadDiffuse", 7, diffuse_[was]);
    BindTexture(shader, "uHadMirrored", 8, mirrored_[was]);
    BindTexture(shader, "uHadMemory", 9, memory_[was]);
    const uint32_t turned = cascades_.TurnTexture();
    BindTexture(shader, "uTurn", 10, turned);
    shader.SetInt("uTurnOn", turned ? 1 : 0);
    shader.SetInt("uHasHistory", historyValid_ ? 1 : 0);
    shader.SetInt("uOcclusionOn", config_.OcclusionPixels > 0.0f ? 1 : 0);
    shader.SetMat4("uPrevViewProj", in.PrevViewProj);
    SetPair(shader, "uGrid", {across_, down_});
    SetPair(shader, "uLastShift", lastShift_);
    shader.SetFloat("uHistoryScale", in.HistoryScale);
    shader.SetFloat("uKept", std::max(config_.Kept, 0.0f));
    shader.SetFloat("uPlane", config_.Plane);
    shader.SetFloat("uRoom", config_.Room);
    shader.SetFloat("uYoung", config_.Young);
    BindImage(0, diffuse_[cur_], GL_RGBA16F);
    BindImage(1, mirrored_[cur_], GL_RGBA16F);
    BindImage(2, memory_[cur_], GL_RGBA16F);
    const auto groups = [&](int pixels) { return static_cast<uint32_t>((pixels + tile_ - 1) / tile_ + 1); };  // (one more: the tiles are moved)
    shader.Dispatch(groups(width_), groups(height_), 1);
    glMemoryBarrier(kWrote);
    glActiveTexture(GL_TEXTURE0);
    Mark("light: read");
}

// For checks: this frame's light by rays of each pixel's own, over what Read left.
void ScreenLight::Brute(const Inputs& in, const VoxelLighting& voxels) {
    ComputeShader& shader = *bruteShader_;
    shader.Bind();
    Common(shader, in);
    voxels.Bind(shader, 6);
    voxels.BindNear(shader, 8);
    BindTexture(shader, "uMoved", 2, in.Moved);
    BindTexture(shader, "uSky", 4, in.Sky, GL_TEXTURE_CUBE_MAP);
    shader.SetInt("uHasSky", in.Sky ? 1 : 0);
    shader.SetFloat("uSkyLod", in.SkyLod);
    shader.SetFloat("uSkyScale", in.SkyScale);
    shader.SetFloat("uMaxDistance", config_.MaxDistance);
    BindImage(0, diffuse_[cur_], GL_RGBA16F);
    BindImage(1, mirrored_[cur_], GL_RGBA16F);
    shader.Dispatch(static_cast<uint32_t>(width_ + 7) / 8, static_cast<uint32_t>(height_ + 7) / 8, 1);
    glMemoryBarrier(kWrote);
    glActiveTexture(GL_TEXTURE0);
}

bool ScreenLight::Execute(int width, int height, const Inputs& in, const VoxelLighting* voxels) {
    ready_ = false;
    if (!voxels || !voxels->Ready() || !in.Depth || !in.Normal || !in.Moved || !Init() || !Resize(width, height)) return false;
    ++turn_;
    lastShift_ = shift_;
    for (int i = 0; i < 2; ++i) shift_[i] = std::min(static_cast<int>(std::fmod(0.5 + turn_ * kPlastic[i], 1.0) * tile_), tile_ - 1);
    pixelScale_     = 2.0f / (in.Projection[1][1] * static_cast<float>(height));
    cascades_.Marks = Marks;
    Place(in);
    const SplitCascades::Frame frame = CascadeFrame(in, *voxels);
    if (!cascades_.Choose(frame)) return false;
    Trace(in, *voxels);
    if (!cascades_.Execute(frame, light_, harmonics_)) return false;
    Exact();
    Read(in, *voxels);
    if (bruteShader_) Brute(in, *voxels);
    historyValid_ = ready_ = true;
    return true;
}

}  // namespace se::gi
