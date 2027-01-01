#include "engine/renderer/ScreenProbeGather.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <unordered_map>

#include "engine/Log.h"
#include "engine/gfx/VkGl.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/StageDump.h"
#include "engine/renderer/gi/RadianceCache.h"
#include "engine/renderer/gi/SplitCascades.h"
#include "engine/renderer/gi/VoxelLighting.h"
#include "engine/renderer/gi/WorldCascades.h"

namespace se {

namespace {

// A shader's text from assets/shaders/gi, read once.
const std::string& Glsl(const std::string& name) {
    static std::unordered_map<std::string, std::string> read;
    std::string& text = read[name];
    if (text.empty()) text = ShaderPreprocessor::ProcessFile("assets/shaders/gi/" + name);
    return text;
}

std::string CommonGlsl() { return std::string(Glsl("probe_common.glsl")) + ShaderPreprocessor::ProcessFile("assets/shaders/include/blue_noise.glsl") + Glsl("probe_common_tail.glsl"); }

std::shared_ptr<ComputeShader> Make(const std::string& body, const char* name) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + body)) {
        SE_LOG_ERROR("[screen probes] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("screen probes: ") + name);
    return shader;
}

uint32_t Make2D(GLenum format, int w, int h) {
    uint32_t tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

void Bind2D(int unit, uint32_t tex) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tex);
}

}  // namespace

ScreenProbeGather::ScreenProbeGather() = default;
ScreenProbeGather::~ScreenProbeGather() { Shutdown(); }

bool ScreenProbeGather::Init() {
    const std::string common = CommonGlsl();
    place_     = Make(common + Glsl("probe_place.comp"), "place");
    mark_      = Make(common + Glsl("probe_mark.comp"), "adaptive mark");
    spawn_     = Make(common + Glsl("probe_spawn.comp"), "adaptive spawn");
    generate_  = Make(common + Glsl("probe_generate.comp"), "rays");
    trace_     = Make("#define SE_VOXELS\n" + std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl() + gi::RadianceCache::SampleGlsl() + common + Glsl("probe_trace.comp"), "trace");
    traceScreen_ = Make(common + Glsl("probe_trace.comp"), "screen trace");
    composite_ = Make(common + Glsl("probe_composite.comp"), "composite");
    filter_    = Make(common + Glsl("probe_filter.comp"), "filter");
    movingShare_ = Make(common + Glsl("probe_moving.comp"), "moving share");
    project_   = Make(common + Glsl("probe_project.comp"), "harmonics");
    const std::string integrate = common + Glsl("probe_integrate.comp");
    integrate_ = Make(integrate, "integrate");
    const std::string volume = "#define SE_VOXELS\n" + std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl();
    integrateVoxels_ = Make(volume + integrate, "integrate with reflections");
    const std::string mirrors = "#define SE_MIRRORS\n" + volume + gi::VoxelLighting::ShapesGlsl() + Glsl("voxel_reflection.glsl");
    integrateShapes_ = Make(mirrors + integrate, "integrate with mirror shapes");
    traceMirrors_ = Make("#define SE_GATHER_RAY\n" + mirrors + gi::RadianceCache::SampleGlsl() + common + Glsl("probe_trace.comp"), "mirror trace");
    temporal_  = Make(common + gi::VoxelLighting::ChangedGlsl() + Glsl("probe_temporal.comp"), "temporal");
    shortAo_   = Make(common + Glsl("probe_short_ao.comp"), "short range AO");
    {
        const std::string rays = common + gi::SplitCascades::RaysGlsl() + Glsl("probe_trace.comp"), voxels = std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl();
        traceSplit_       = Make("#define SE_VOXELS\n#define SE_SPLIT\n" + voxels + rays, "split trace");
        traceSplitMirrors_ = Make("#define SE_GATHER_RAY\n#define SE_SPLIT\n" + mirrors + rays, "split mirror trace");
        traceSplitScreen_ = Make("#define SE_SPLIT\n" + rays, "split screen trace");
        reference_        = Make(voxels + common + Glsl("probe_reference.comp"), "reference");
        if (!Cascades().Init(common) || !traceSplit_ || !traceSplitScreen_) return false;
    }
    surface_   = Make(std::string(gi::VoxelLighting::TraceGlsl()) + Glsl("probe_surface.comp"), "voxel view");
    cacheView_ = Make(std::string(gi::RadianceCache::SampleGlsl()) + Glsl("probe_cache_view.comp"), "cache view");
    gatherView_ = Make(common + Glsl("probe_gather_view.comp"), "gather view");
    ready_     = place_ && generate_ && trace_ && traceScreen_ && composite_ && filter_ && project_ && integrate_ && temporal_ && shortAo_ && movingShare_ && mark_ && spawn_;
    return ready_;
}

void ScreenProbeGather::Destroy() {
    if (statsBuffer_) glDeleteBuffers(1, &statsBuffer_), statsBuffer_ = 0;
    if (adaptiveBuffer_) glDeleteBuffers(1, &adaptiveBuffer_), adaptiveBuffer_ = 0;
    for (uint32_t* t : {&probePos_[0], &probePos_[1], &probeNormal_, &rayInfo_, &rays_[0], &rays_[1], &rays_[2], &rays_[3], &sh_, &now_, &history_[0], &history_[1], &geo_[0], &geo_[1], &near_[0], &near_[1], &aoNow_, &frames_[0], &frames_[1], &moving_, &probeMoving_, &specNow_, &spec_[0], &spec_[1], &probeScreen_, &tileHeader_, &tileList_, &placeMask_, &source_, &debug_, &view_, &viewOut_, &traced_, &truth_, &skyTruth_})
        if (*t) glDeleteTextures(1, t), *t = 0;
    width_ = height_ = 0;
    historyValid_ = probeHistory_ = false;
}

void ScreenProbeGather::Shutdown() {
    Destroy();
    traceMirrors_.reset();
    traceSplitMirrors_.reset();
    traceSplit_.reset(), traceSplitScreen_.reset(), reference_.reset(), mark_.reset(), spawn_.reset(), movingShare_.reset(), place_.reset(), generate_.reset(), trace_.reset(), traceScreen_.reset(), composite_.reset(), filter_.reset(), project_.reset(), integrate_.reset(), integrateVoxels_.reset(), integrateShapes_.reset(), temporal_.reset(), shortAo_.reset(), surface_.reset(), cacheView_.reset(), gatherView_.reset();
    cache_.reset(), cascades_.reset(), world_.reset(), worldRays_.reset(), worldPixels_.reset(), worldNear_.reset(), worldOn_.reset(), worldKnown_ = false;
    ready_ = false;
}

void ScreenProbeGather::Resize(int width, int height) {
    const int tile = Tile();
    if (width == width_ && height == height_ && config_.Split == split_ && tile == tile_ && probePos_[0]) return;
    Destroy();
    width_ = width, height_ = height, split_ = config_.Split, tile_ = tile;
    probesX_ = (width + tile - 1) / tile, probesY_ = (height + tile - 1) / tile;
    if (split_) {  // (whole blocks of the last cascade; past the screen no probe stands)
        constexpr int whole = gi::SplitCascades::kTile;
        probesX_ = (probesX_ + whole - 1) / whole * whole, probesY_ = (probesY_ + whole - 1) / whole * whole;
    }
    // (Under the grid, rows for the adaptive probes: half as many as the grid has, Lumen's
    // AdaptiveProbeAllocationFraction.)
    totalY_ = probesY_ + (probesY_ + 1) / 2;
    for (uint32_t& p : probePos_) p = Make2D(GL_RGBA32F, probesX_, totalY_);
    probeNormal_ = Make2D(GL_RGBA16F, probesX_, totalY_);
    probeScreen_ = Make2D(GL_RG32F, probesX_, totalY_);
    tileHeader_  = Make2D(GL_R32UI, probesX_, probesY_);
    tileList_    = Make2D(GL_R32UI, probesX_ * 4, probesY_ * 2);
    placeMask_   = Make2D(GL_R32UI, probesX_, probesY_);
    for (int i = 0; i < 2; ++i) rays_[i] = Make2D(GL_RGBA16F, probesX_ * 8, totalY_ * 8);
    sh_  = Make2D(GL_RGBA16F, probesX_ * 3, totalY_ * 3);
    now_ = Make2D(GL_RGBA16F, width, height);
    for (int i = 0; i < 2; ++i) history_[i] = Make2D(GL_RGBA16F, width, height), geo_[i] = Make2D(GL_RGBA16F, width, height), frames_[i] = Make2D(GL_R16F, width, height);
    aoNow_ = Make2D(GL_R16F, width, height);
    moving_ = Make2D(GL_R8, probesX_ * 8, totalY_ * 8);
    source_ = Make2D(GL_R8, probesX_ * 8, totalY_ * 8);
    specNow_ = Make2D(GL_RGBA16F, width, height);
    for (uint32_t& s : spec_) s = Make2D(GL_RGBA16F, width, height);
    historyValid_ = false;
    if (!split_) MakeUnsplitTargets();
    // (The other textures only once something asks for them; SE_GI_GATHER_LEAN=0: all now.)
    static const bool lean = [] { const char* v = std::getenv("SE_GI_GATHER_LEAN"); return !v || v[0] != '0'; }();
    if (lean) return;
    if (split_) MakeUnsplitTargets();
    MakeWorldTargets(), MakeViewTargets(), debug_ = Make2D(GL_RGBA16F, width, height);
}

// What only the probes without the split cascades use.
void ScreenProbeGather::MakeUnsplitTargets() {
    rayInfo_ = Make2D(GL_R32UI, probesX_ * 8, totalY_ * 8);
    for (int i = 2; i < 4; ++i) rays_[i] = Make2D(GL_RGBA16F, probesX_ * 8, totalY_ * 8);
    probeMoving_ = Make2D(GL_R16F, probesX_, totalY_);
}

void ScreenProbeGather::MakeWorldTargets() {
    if (!near_[0])
        for (uint32_t& t : near_) t = Make2D(GL_RGBA16F, width_, height_);
}

void ScreenProbeGather::MakeViewTargets() {
    if (!view_) view_ = Make2D(GL_RGBA16F, width_, height_), viewOut_ = Make2D(GL_RGBA16F, width_, height_);
}

static uint32_t hitFrame = 0;
void ScreenProbeGather::BindHits(ComputeShader& s, const gi::VoxelLighting& voxels) {
    static const int exact = [] { const char* v = std::getenv("XH"); return v ? std::atoi(v) : 1; }();
    static const float fall = std::getenv("XE") ? static_cast<float>(std::atof(std::getenv("XE"))) : 1.0f;
    const auto dims = [&](int ago) { return std::pow(fall, static_cast<float>(std::max(static_cast<int>(hitFrame) - ago - 360, 0))); };
    static const float gives = std::getenv("XW") ? static_cast<float>(std::atof(std::getenv("XW"))) * 0.02f : 0.0f;
    s.SetFloat("uGives", gives);
    s.SetInt("uHitExact", exact), s.SetFloat("uHitPre", voxels.GlowScale() * dims(0)), s.SetFloat("uHitPreWas", voxels.GlowScale() * dims(1)), s.SetVec3("uHitSunDir", voxels.SunDir()), s.SetVec3("uHitSunLight", voxels.SunLight());
}

// The light from probes that stand in the world: rays from the surfaces in sight, through the screen as far as it
// shows and then the voxels, into the probes; and out of them each pixel's light.
bool ScreenProbeGather::GatherWorld(const Inputs& in, const gi::VoxelLighting& voxels) {
    if (!worldRays_) {
        const std::string common = CommonGlsl();
        const std::string march = std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl() + gi::VoxelLighting::ShapesGlsl();
        World().Blocked(march + Glsl("probe_world_blocked.glsl"), [this](ComputeShader& shader) { worldVoxels_->Bind(shader, 6), worldVoxels_->BindNear(shader, 14), worldVoxels_->BindShapes(shader); });
        worldRays_ = Make(march + common + gi::WorldCascades::Glsl() + Glsl("probe_world_meets.glsl") + Glsl("probe_world_then.glsl") + Glsl("probe_world_shown.glsl") + Glsl("probe_world_rays.comp"), "world rays");
        worldMirror_ = Make(march + common + gi::WorldCascades::Glsl() + Glsl("probe_world_meets.glsl") + Glsl("probe_world_shown.glsl") + Glsl("probe_world_mirror.comp"), "world mirrors");
        worldStarts_ = Make(common + gi::WorldCascades::Glsl() + Glsl("probe_world_starts.comp"), "world starts");
        worldOn_ = Make(march + common + gi::WorldCascades::Glsl() + Glsl("probe_world_meets.glsl") + Glsl("probe_world_then.glsl") + Glsl("probe_world_on.comp"), "world rays on from there");
        worldPixels_ = Make(common + gi::WorldCascades::Glsl() + Glsl("probe_world_pixels.comp"), "world light");
        worldNear_ = Make(common + gi::WorldCascades::Glsl() + Glsl("probe_world_near.comp"), "world: near a pixel");
    }
    if (!worldRays_ || !worldStarts_ || !worldPixels_ || !worldOn_ || !worldMirror_ || !worldNear_) return false;
    MakeWorldTargets();
    worldVoxels_ = &voxels, worldScale_ = in.HistoryScale;
    const glm::mat4 viewProj = in.Projection * in.View, inv = glm::inverse(viewProj);
    const glm::vec2 proj(in.Projection[2][2], in.Projection[3][2]);
    const glm::vec3 eye = glm::vec3(glm::inverse(in.View)[3]);
    const float     pixelScale = 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height_));  // m a pixel, 1 m ahead
    const GLbitfield wrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;
    if (!historyValid_) world_->Reset();
    world_->Marks = Marks, world_->Count = config_.Stats;
    if (!world_->Begin({.Eye = eye, .PixelScale = pixelScale, .Width = width_, .Height = height_, .HistoryScale = in.HistoryScale, .Turning = voxels.Turning()})) return false;

    hitFrame = frame_;
    if (std::getenv("XE") && (in.Depth != 0) && frame_ % 4 == 0) std::printf("## dims %u\n", frame_), std::fflush(stdout);
    auto hits = [&](ComputeShader& s) { BindHits(s, voxels); };
    ComputeShader& starts = *worldStarts_;
    world_->Bind(starts, 5);
    glBindImageTexture(0, world_->Origins(0), 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F), glBindImageTexture(1, world_->Facing(0), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(2, world_->Then(0), 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 2)) starts.SetInt("uWorldRepeats", 0);
    starts.SetInt("uDepth", 0), starts.SetInt("uNormal", 1), starts.SetMat4("uInvViewProj", inv), starts.SetMat4("uViewProj", viewProj), starts.SetVec2("uProj", proj);
    glUniform2i(glGetUniformLocation(starts.GetID(), "uScreen"), width_, height_);
    starts.Dispatch(static_cast<uint32_t>(world_->RayWidth(0) + 7) / 8, static_cast<uint32_t>(world_->RayHeight(0) + 7) / 8, 1);
    glMemoryBarrier(wrote);
    std::vector<gi::WorldCascades::Glow> glows;
    for (const auto& g : voxels.Glows(glm::vec3(glm::inverse(in.View)[3]), gi::WorldCascades::kMaxGlows)) glows.push_back({g.Box, g.Light});
    world_->SetGlows(glows);
    world_->Aim(0);
    ComputeShader& rays = *worldRays_;
    world_->Bind(rays, 5, true, 17), hits(rays);
    glBindImageTexture(8, world_->Then(0), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    voxels.Bind(rays, 6), voxels.BindNear(rays, 14), voxels.BindShapes(rays);
    glBindImageTexture(0, world_->Origins(0), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F), glBindImageTexture(1, world_->Facing(0), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
    glBindImageTexture(2, world_->Light(0), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(3, world_->Origins(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(4, world_->Way(0), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RG32UI);
    glBindImageTexture(5, world_->Facing(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(6, world_->Landed(), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F), glBindImageTexture(7, world_->LandedFacing(), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
    rays.SetInt("uOnward", config_.WorldBounce ? 1 : 0);
    if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 8)) rays.SetInt("uWorldRepeats", 0);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, in.Moved), Bind2D(3, in.History ? in.History : in.Normal), Bind2D(13, geo_[cur_]);  // (geo_: the last frame's still)
    rays.SetInt("uDepth", 0), rays.SetInt("uNormal", 1), rays.SetInt("uMoved", 2), rays.SetInt("uHistory", 3), rays.SetInt("uHistoryGeo", 13);
    glActiveTexture(GL_TEXTURE4), glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky), glActiveTexture(GL_TEXTURE0);
    rays.SetInt("uSky", 4), rays.SetInt("uHasSky", in.Sky ? 1 : 0), rays.SetFloat("uSkyLod", in.SkyLod), rays.SetFloat("uSkyScale", in.SkyScale);
    rays.SetFloat("uHistoryScale", in.HistoryScale), rays.SetFloat("uHistoryDepth", config_.HistoryDepth);
    rays.SetFloat("uFraction", config_.ScreenFraction), rays.SetFloat("uThickness", config_.Thickness), rays.SetFloat("uMaxDistance", config_.MaxDistance);
    rays.SetFloat("uPixelScale", pixelScale), rays.SetFloat("uFirst", world_->Config().First);
    rays.SetVec3("uEyeAt", eye), rays.SetFloat("uBack", 0.15f);
    rays.SetInt("uSteps", in.History && historyValid_ && config_.ScreenFraction > 0.0f ? std::max(1, config_.ScreenSteps) : 0);
    rays.SetInt("uStatsOn", config_.Stats ? 1 : 0);
    rays.SetMat4("uInvViewProj", inv), rays.SetMat4("uViewProj", viewProj), rays.SetMat4("uPrevViewProj", in.PrevViewProj), rays.SetVec2("uProj", proj);
    glUniform2i(glGetUniformLocation(rays.GetID(), "uScreen"), width_, height_);
    glUniform1ui(glGetUniformLocation(rays.GetID(), "uFrame"), frame_);
    rays.Dispatch(static_cast<uint32_t>(world_->RayWidth(0) + 7) / 8, static_cast<uint32_t>(world_->RayHeight(0) + 7) / 8, 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("world: rays");
    if (config_.WorldBounce) {
        world_->Aim(1);
        ComputeShader& on = *worldOn_;
        world_->Bind(on, 5, true, 17), hits(on);
        glBindImageTexture(8, world_->Then(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        voxels.Bind(on, 6), voxels.BindNear(on, 14), voxels.BindShapes(on);
        glBindImageTexture(0, world_->Origins(1), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F), glBindImageTexture(1, world_->Facing(1), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
        glBindImageTexture(2, world_->Light(1), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(4, world_->Way(1), 0, GL_FALSE, 0, GL_READ_ONLY, GL_RG32UI);
        glBindImageTexture(6, world_->Landed(), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F), glBindImageTexture(7, world_->LandedFacing(), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glActiveTexture(GL_TEXTURE4), glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky), glActiveTexture(GL_TEXTURE0);
        if (std::getenv("XR") && (std::atoi(std::getenv("XR")) & 16)) on.SetInt("uWorldRepeats", 0);
        on.SetInt("uSky", 4), on.SetInt("uHasSky", in.Sky ? 1 : 0), on.SetFloat("uSkyLod", in.SkyLod), on.SetFloat("uSkyScale", in.SkyScale);
        on.SetFloat("uMaxDistance", config_.MaxDistance), on.SetFloat("uFirst", world_->Config().First);
        glUniform1ui(glGetUniformLocation(on.GetID(), "uFrame"), frame_);
        on.Dispatch(static_cast<uint32_t>(world_->RayWidth(1) + 7) / 8, static_cast<uint32_t>(world_->RayHeight(1) + 7) / 8, 1);
        glMemoryBarrier(wrote);
        if (Marks) Marks->Mark("world: rays on from there");
    }
    world_->Finish(), worldKnown_ = true;

    const int wide = std::getenv("XN") ? std::atoi(std::getenv("XN")) : 3;
    ComputeShader& beside = *worldNear_;
    world_->Bind(beside, 5);
    const int was = nearCur_;
    nearCur_ ^= 1;
    glBindImageTexture(0, near_[nearCur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, in.Moved), Bind2D(3, world_->Near()), Bind2D(4, near_[was]), Bind2D(6, geo_[cur_]);
    beside.SetInt("uDepth", 0), beside.SetInt("uNormal", 1), beside.SetInt("uMoved", 2), beside.SetInt("uSaid", 3), beside.SetInt("uHad", 4), beside.SetInt("uHadGeo", 6);
    beside.SetMat4("uInvViewProj", inv), beside.SetMat4("uPrevViewProj", in.PrevViewProj);
    beside.SetInt("uHas", historyValid_ ? 1 : 0), beside.SetFloat("uFrames", std::getenv("XM") ? static_cast<float>(std::atof(std::getenv("XM"))) : 32.0f);
    glUniform2i(glGetUniformLocation(beside.GetID(), "uScreen"), width_, height_);
    beside.Dispatch(static_cast<uint32_t>(width_ + 7) / 8, static_cast<uint32_t>(height_ + 7) / 8, 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("world: near the pixels");
    const ComputeShader& pixels = *worldPixels_;
    world_->Bind(pixels, 5);
    Bind2D(2, near_[nearCur_]);
    pixels.SetInt("uNear", 2), pixels.SetInt("uNearWide", wide), pixels.SetVec2("uProj", proj);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, statsBuffer_);
    glBindImageTexture(0, now_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F), glBindImageTexture(1, specNow_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    pixels.SetInt("uDepth", 0), pixels.SetInt("uNormal", 1), pixels.SetMat4("uInvViewProj", inv), pixels.SetVec3("uEye", eye);
    glUniform2i(glGetUniformLocation(pixels.GetID(), "uScreen"), width_, height_);
    pixels.Dispatch(static_cast<uint32_t>(width_ + 7) / 8, static_cast<uint32_t>(height_ + 7) / 8, 1);
    glMemoryBarrier(wrote);
    if (Marks) Marks->Mark("world: light on the pixels");
    if (config_.WorldMirror) {
        ComputeShader& mirror = *worldMirror_;
        world_->Bind(mirror, 5), hits(mirror);
        voxels.Bind(mirror, 6), voxels.BindNear(mirror, 14), voxels.BindShapes(mirror);
        glBindImageTexture(1, specNow_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F);
        Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, in.Moved), Bind2D(3, in.History ? in.History : in.Normal), Bind2D(13, geo_[cur_]);
        mirror.SetInt("uDepth", 0), mirror.SetInt("uNormal", 1), mirror.SetInt("uMoved", 2), mirror.SetInt("uHistory", 3), mirror.SetInt("uHistoryGeo", 13);
        glActiveTexture(GL_TEXTURE4), glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky), glActiveTexture(GL_TEXTURE0);
        mirror.SetInt("uSky", 4), mirror.SetInt("uHasSky", in.Sky ? 1 : 0), mirror.SetFloat("uSkyMips", in.SkyMips), mirror.SetFloat("uSkyScale", in.SkyScale);
        mirror.SetFloat("uHistoryScale", in.HistoryScale), mirror.SetFloat("uHistoryDepth", in.History && historyValid_ ? config_.HistoryDepth : 0.0f);
        mirror.SetFloat("uMaxDistance", config_.MaxDistance), mirror.SetFloat("uPixelScale", pixelScale), mirror.SetFloat("uFirst", world_->Config().First);
        mirror.SetVec3("uEyeAt", eye), mirror.SetVec2("uProj", proj);
        mirror.SetMat4("uInvViewProj", inv), mirror.SetMat4("uViewProj", viewProj), mirror.SetMat4("uPrevViewProj", in.PrevViewProj);
        glUniform2i(glGetUniformLocation(mirror.GetID(), "uScreen"), width_, height_);
        glUniform1ui(glGetUniformLocation(mirror.GetID(), "uFrame"), frame_);
        mirror.Dispatch(static_cast<uint32_t>(width_ + 7) / 8, static_cast<uint32_t>(height_ + 7) / 8, 1);
        glMemoryBarrier(wrote);
        if (Marks) Marks->Mark("world: mirrors");
    }
    probeHistory_ = false;
    return true;
}

// The light from probes on the screen.
void ScreenProbeGather::GatherProbes(const Inputs& in, const gi::VoxelLighting* voxels, uint32_t jitterFrame) {
    const int        width = width_, height = height_, tile = Tile();
    const bool       split = config_.Split;
    const glm::mat4  viewProj = in.Projection * in.View, inv = glm::inverse(viewProj);
    const glm::vec2  proj(in.Projection[2][2], in.Projection[3][2]);
    const glm::ivec2 screen(width, height);
    const GLbitfield wrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;

    pos_ = 1 - pos_;
    const uint32_t probePos = probePos_[pos_];
    if (!historyValid_) probeHistory_ = false;
    place_->Bind();
    glBindImageTexture(0, probePos, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(1, probeNormal_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(2, probeScreen_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32F);
    glBindImageTexture(3, tileHeader_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
    glUniform2i(glGetUniformLocation(place_->GetID(), "uTotal"), probesX_, totalY_);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, in.Moved);
    place_->SetInt("uDepth", 0), place_->SetInt("uNormal", 1), place_->SetInt("uMoved", 2);
    place_->SetMat4("uInvViewProj", inv);
    place_->SetVec2("uProj", proj);
    place_->SetInt("uTile", tile);
    glUniform2i(glGetUniformLocation(place_->GetID(), "uScreen"), width, height);
    glUniform2i(glGetUniformLocation(place_->GetID(), "uProbes"), probesX_, probesY_);
    glUniform1ui(glGetUniformLocation(place_->GetID(), "uFrame"), jitterFrame);
    place_->Dispatch((probesX_ + 7) / 8, (totalY_ + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: place");
    glMemoryBarrier(wrote);

    // The adaptive probes: where one is wanted, then those put (Lumen's two placement passes).
    if (!adaptiveBuffer_) {
        glGenBuffers(1, &adaptiveBuffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, adaptiveBuffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t), nullptr, GL_DYNAMIC_READ);
    }
    {
        const uint32_t none = 0;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, adaptiveBuffer_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof none, &none);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    if (config_.AdaptiveProbes) {
        for (ComputeShader* s : {mark_.get(), spawn_.get()}) {
            s->Bind();
            s->SetMat4("uInvViewProj", inv);
            s->SetVec2("uProj", proj);
            s->SetInt("uTile", tile);
            glUniform2i(glGetUniformLocation(s->GetID(), "uScreen"), width, height);
            glUniform2i(glGetUniformLocation(s->GetID(), "uProbes"), probesX_, probesY_);
            glUniform1ui(glGetUniformLocation(s->GetID(), "uFrame"), jitterFrame);
            if (s == mark_.get()) {
                glBindImageTexture(0, placeMask_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
                Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, probePos);
                s->SetInt("uDepth", 0), s->SetInt("uNormal", 1), s->SetInt("uProbePos", 2);
            } else {
                glBindImageTexture(0, probePos, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
                glBindImageTexture(1, probeNormal_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
                glBindImageTexture(2, probeScreen_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32F);
                glBindImageTexture(3, tileHeader_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
                glBindImageTexture(4, tileList_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, adaptiveBuffer_);
                Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, placeMask_), Bind2D(3, in.Moved);
                s->SetInt("uDepth", 0), s->SetInt("uNormal", 1), s->SetInt("uMask", 2), s->SetInt("uMoved", 3);
                s->SetInt("uCapacity", probesX_ * (totalY_ - probesY_));
            }
            s->Dispatch(probesX_, probesY_, 1);
            if (Marks) Marks->Mark("probes: adaptive");
            glMemoryBarrier(wrote | GL_SHADER_STORAGE_BARRIER_BIT);
        }
    }

    if (!split) {
        generate_->Bind();
        glBindImageTexture(0, rayInfo_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
        Bind2D(0, probePos), Bind2D(1, probeNormal_), Bind2D(2, in.Depth), Bind2D(3, in.Normal);
        Bind2D(4, probePos_[1 - pos_]), Bind2D(5, rays_[finalRays_]), Bind2D(6, probeScreen_);
        generate_->SetInt("uProbeScreen", 6);
        Bind2D(7, in.Moved);
        generate_->SetInt("uMoved", 7);
        generate_->SetInt("uProbePos", 0), generate_->SetInt("uProbeNormal", 1), generate_->SetInt("uDepth", 2);
        generate_->SetInt("uNormal", 3), generate_->SetInt("uHistPos", 4), generate_->SetInt("uHistRays", 5);
        generate_->SetMat4("uInvViewProj", inv);
        generate_->SetMat4("uPrevViewProj", in.PrevViewProj);
        generate_->SetInt("uTile", tile);
        generate_->SetInt("uHasHistory", probeHistory_ ? 1 : 0);
        generate_->SetInt("uImportance", config_.Importance ? 1 : 0);
        generate_->SetFloat("uHistoryScale", in.HistoryScale);
        generate_->SetFloat("uMinPdf", config_.MinPdf);
        glUniform2i(glGetUniformLocation(generate_->GetID(), "uScreen"), width, height);
        glUniform2i(glGetUniformLocation(generate_->GetID(), "uProbes"), probesX_, probesY_);
        glUniform1ui(glGetUniformLocation(generate_->GetID(), "uFrame"), jitterFrame);
        glUniform1ui(glGetUniformLocation(generate_->GetID(), "uPrevFrame"), lastJitter_);
        generate_->Dispatch(probesX_, totalY_, 1);
        if (Marks) Marks->Mark("probes: rays chosen");
        glMemoryBarrier(wrote);
    }

    const bool     through = config_.Voxels && voxels && voxels->Ready();
    ComputeShader& normalTrace = split ? (through ? *traceSplit_ : *traceSplitScreen_) : (through ? *trace_ : *traceScreen_);
    auto& mirrorTrace = split ? traceSplitMirrors_ : traceMirrors_;
    const bool reflect = through && in.Sky && voxels->HasMirrors() && mirrorTrace;
    ComputeShader& trace = reflect ? *mirrorTrace : normalTrace;
    const bool     cacheOn = through && !split && config_.RadianceCache;
    if (cacheOn) {
        if (!cache_) cache_ = std::make_unique<gi::RadianceCache>();
        if (!historyValid_) cache_->Reset();
        cache_->Marks = Marks;
        const glm::vec3 eye = glm::vec3(glm::inverse(in.View)[3]);
        // (A lamp moved: the world probes are traced again eight times as fast, for as many frames as
        // takes them all: in turn at 100 a frame the last of them held the old light for 0.7 s.)
        if (config_.FastUpdate && in.MovedCount > 0) cacheHurry_ = 8;
        const int budget = cache_->Config().TraceBudget;
        if (cacheHurry_ > 0) cache_->Config().TraceBudget = budget * 8, --cacheHurry_;
        cache_->Update(probePos, probeNormal_, probesX_, totalY_, eye, *voxels, in.Sky, in.SkyLod, in.SkyScale);
        cache_->Config().TraceBudget = budget;
        if (Marks) Marks->Mark("probes: radiance cache");
    }
    const float pixelScale = 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height));  // m a pixel, 1 m ahead
    gi::SplitCascades::Frame cascades;
    if (split) {
        const auto turned = [](uint32_t i) {  // (tileJitter's, in the shaders)
            uint32_t r = 0;
            for (int b = 0; b < 16; ++b) r |= ((i >> b) & 1u) << (15 - b);
            return static_cast<float>(r) / 65536.0f;
        };
        const uint32_t i     = jitterFrame % 8u;
        cascades.ProbePos    = probePos, cascades.ProbeNormal = probeNormal_, cascades.ProbeScreen = probeScreen_;
        cascades.Rays        = rays_[0], cascades.Moving = moving_;
        cascades.Across      = probesX_, cascades.Down = probesY_, cascades.Rows = config_.AdaptiveProbes ? totalY_ : probesY_;
        cascades.Tile        = tile, cascades.Spacing = static_cast<float>(tile) * pixelScale, cascades.Turn = jitterFrame;
        cascades.Jitter      = glm::ivec2(static_cast<int>(static_cast<float>(i) / 8.0f * static_cast<float>(tile)), static_cast<int>(turned(i) * static_cast<float>(tile)));
        cascades.Source      = source_, cascades.Moved = in.Moved, cascades.Screen = screen, cascades.PrevViewProj = in.PrevViewProj;
        cascades.HistoryScale = in.HistoryScale, cascades.HistoryValid = historyValid_;
        cascades.FastFraction = config_.FastFraction, cascades.MaxFast = config_.FastUpdate ? config_.MaxFast : 0.0f, cascades.CutSwitched = config_.FastUpdate && config_.CutSwitched;
        cascades.Voxels  = through ? voxels : nullptr;
        cascades_->Marks = Marks;
        cascades_->Choose(cascades);
    }
    vkgl::BeginOverlap();
    if (in.Beside) in.Beside();
    trace.Bind();
    if (through) {
        voxels->Bind(trace, 6);
        voxels->BindNear(trace, 14);
        if (reflect) {
            voxels->BindShapes(trace);
            trace.SetVec3("uMirrorSunDir", voxels->SunDir());
            trace.SetVec3("uMirrorSunLight", voxels->SunLight());
        }
        trace.SetInt("uNear", config_.NearPlanes ? 1 : 0);
        static const float clumpAsked = [] { const char* v = std::getenv("SE_GI_CLUMP"); return v && v[0] ? static_cast<float>(std::atof(v)) : -1.0f; }();
        trace.SetFloat("uVoxClump", clumpAsked >= 0.0f ? clumpAsked : config_.ClumpFrom);
        if (!split) trace.SetInt("uRcOn", cacheOn ? 1 : 0);
        if (cache_ && !split) cache_->Bind(trace, 8);
    }
    if (split) cascades_->Bind(trace, cascades);
    glBindImageTexture(0, rays_[0], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, moving_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
    glBindImageTexture(2, source_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R8);
    if (split && through) glBindImageTexture(3, cascades_->ReadTexture(), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RG32UI);
    trace.SetInt("uFollow", split && through && cascades_->Config().Follow ? 1 : 0);
    trace.SetInt("uStatsOn", config_.Stats ? 1 : 0);
    Bind2D(12, in.Moved), Bind2D(13, geo_[cur_]);  // (geo_: the last frame's still)
    trace.SetInt("uMoved", 12), trace.SetInt("uHistoryGeo", 13);
    trace.SetFloat("uHistoryDepth", config_.HistoryDepth);
    trace.SetFloat("uMovingSpeed", config_.MovingSpeed);
    trace.SetFloat("uMeshReach", config_.MeshReach);
    const int moved = config_.FastUpdate ? std::clamp(in.MovedCount, 0, 8) : 0;
    trace.SetInt("uMovedCount", moved);
    for (int i = 0; i < moved; ++i) {
        const std::string at = "[" + std::to_string(i) + "]";
        trace.SetVec4("uMovedPos" + at, in.MovedLamps[i].PosRange);
        trace.SetVec4("uMovedDir" + at, in.MovedLamps[i].DirCone);
        trace.SetVec4("uMovedBy" + at, in.MovedLamps[i].By);
    }
    Bind2D(0, probePos), Bind2D(1, probeNormal_), Bind2D(2, in.Depth), Bind2D(3, in.History ? in.History : in.Normal);
    if (!split) Bind2D(5, rayInfo_), trace.SetInt("uRayInfo", 5);
    trace.SetInt("uProbePos", 0), trace.SetInt("uProbeNormal", 1), trace.SetInt("uDepth", 2), trace.SetInt("uHistory", 3);
    trace.SetInt("uCone", config_.ConeFootprint ? 1 : 0);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky);
    trace.SetInt("uSky", 4);
    trace.SetInt("uHasSky", in.Sky ? 1 : 0);
    trace.SetFloat("uSkyLod", in.SkyLod);
    trace.SetFloat("uSkyScale", in.SkyScale);
    trace.SetFloat("uHistoryScale", in.HistoryScale);
    trace.SetFloat("uFraction", config_.ScreenFraction);
    trace.SetFloat("uThickness", config_.Thickness);
    trace.SetFloat("uMaxDistance", config_.MaxDistance);
    trace.SetFloat("uMaxRay", config_.MaxRayIntensity);
    trace.SetFloat("uPixelScale", pixelScale);
    // Before the first valid gather the previous HDR frame may contain baked light.
    trace.SetInt("uSteps", in.History && historyValid_ && config_.ScreenFraction > 0.0f ? std::max(1, config_.ScreenSteps) : 0);
    trace.SetMat4("uViewProj", viewProj);
    trace.SetMat4("uPrevViewProj", in.PrevViewProj);
    trace.SetVec2("uProj", proj);
    glUniform2i(glGetUniformLocation(trace.GetID(), "uScreen"), width, height);
    glUniform1ui(glGetUniformLocation(trace.GetID(), "uFrame"), jitterFrame);
    if (split) cascades_->DispatchRays();
    else trace.Dispatch(probesX_, totalY_, 1);
    vkgl::EndOverlap();
    if (Marks) Marks->Mark("probes: trace");
    glMemoryBarrier(wrote);

    const bool keep = config_.KeepTraced || config_.DebugView == 13 || config_.DebugView == 16 || config_.DebugView == kViewGrid;
    const auto keepTraced = [&](uint32_t rays) {
        if (!keep) return;
        if (!traced_) traced_ = Make2D(GL_RGBA16F, probesX_ * 8, totalY_ * 8);
        glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
        glCopyImageSubData(rays, GL_TEXTURE_2D, 0, 0, 0, 0, traced_, GL_TEXTURE_2D, 0, 0, 0, 0, probesX_ * 8, totalY_ * 8, 1);
    };
    if (split) {
        keepTraced(rays_[0]);
        cascades_->Execute(cascades, rays_[1], sh_);
        finalRays_ = 1, probeHistory_ = false;
    } else {
        int a = 1, b = 2;
        if (a == finalRays_) a = 3;
        if (b == finalRays_) b = 3;
        composite_->Bind();
        glBindImageTexture(0, rays_[a], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        Bind2D(0, rays_[0]), Bind2D(1, rayInfo_);
        composite_->SetInt("uRaysIn", 0), composite_->SetInt("uRayInfo", 1);
        composite_->SetFloat("uMaxRay", config_.MaxRayIntensity);
        glUniform1ui(glGetUniformLocation(composite_->GetID(), "uFrame"), jitterFrame);
        composite_->Dispatch(probesX_, totalY_, 1);
        if (Marks) Marks->Mark("probes: composite");
        glMemoryBarrier(wrote);
        keepTraced(rays_[a]);

        movingShare_->Bind();
        glBindImageTexture(0, probeMoving_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
        Bind2D(0, moving_);
        movingShare_->SetInt("uMovingIn", 0);
        movingShare_->Dispatch(probesX_, totalY_, 1);
        if (Marks) Marks->Mark("probes: moving share");
        glMemoryBarrier(wrote);

        int from = a;
        filter_->Bind();
        filter_->SetInt("uRaysIn", 0), filter_->SetInt("uProbePos", 1), filter_->SetInt("uProbeMoving", 2);
        Bind2D(2, probeMoving_), Bind2D(3, probeScreen_);
        filter_->SetInt("uProbeScreen", 3);
        filter_->SetInt("uTile", tile);
        filter_->SetFloat("uFilterAngle", std::max(1.0f, config_.FilterAngle));
        glUniform2i(glGetUniformLocation(filter_->GetID(), "uProbes"), probesX_, probesY_);
        glUniform1ui(glGetUniformLocation(filter_->GetID(), "uFrame"), jitterFrame);
        Bind2D(1, probePos);
        for (int pass = 0; pass < config_.SpatialPasses; ++pass) {
            const int to = from == a ? b : a;
            glBindImageTexture(0, rays_[to], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
            Bind2D(0, rays_[from]);
            filter_->Dispatch(probesX_, totalY_, 1);
            if (Marks) Marks->Mark("probes: filter");
            glMemoryBarrier(wrote);
            from = to;
        }
        finalRays_    = from;
        probeHistory_ = true;
        lastJitter_   = jitterFrame;

        project_->Bind();
        glBindImageTexture(0, sh_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        Bind2D(0, rays_[from]), Bind2D(1, probePos), Bind2D(2, moving_);
        project_->SetInt("uRaysIn", 0), project_->SetInt("uProbePos", 1), project_->SetInt("uMovingIn", 2);
        glUniform1ui(glGetUniformLocation(project_->GetID(), "uFrame"), jitterFrame);
        project_->Dispatch(probesX_, totalY_, 1);
        if (Marks) Marks->Mark("probes: project");
        glMemoryBarrier(wrote);
    }

    const bool traceMirrors = through && integrateVoxels_ && in.Sky;
    const bool exact = traceMirrors && integrateShapes_ && voxels->HasMirrors();
    ComputeShader& integrate = exact ? *integrateShapes_ : traceMirrors ? *integrateVoxels_ : *integrate_;
    integrate.Bind();
    if (traceMirrors) {
        voxels->Bind(integrate, 8);
        voxels->BindNear(integrate, 14);
        if (exact) {
            voxels->BindShapes(integrate);
            integrate.SetVec3("uMirrorSunDir", voxels->SunDir());
            integrate.SetVec3("uMirrorSunLight", voxels->SunLight());
        }
        glActiveTexture(GL_TEXTURE10);
        glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky);
        glActiveTexture(GL_TEXTURE11);
        glBindTexture(GL_TEXTURE_CUBE_MAP, in.Environment ? in.Environment : in.Sky);
        glActiveTexture(GL_TEXTURE0);
        integrate.SetInt("uEnvironment", 11);
        integrate.SetInt("uSky", 10);
        integrate.SetFloat("uSkyMips", in.SkyMips);
        integrate.SetFloat("uSkyScale", in.SkyScale);
        integrate.SetFloat("uMaxDistance", config_.MaxDistance);
    }
    glBindImageTexture(0, now_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, specNow_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    integrate.SetVec3("uEye", glm::vec3(glm::inverse(in.View)[3]));
    Bind2D(0, in.Depth), Bind2D(1, in.Normal), Bind2D(2, sh_), Bind2D(3, probePos);
    integrate.SetInt("uDepth", 0), integrate.SetInt("uNormal", 1), integrate.SetInt("uSH", 2), integrate.SetInt("uProbePos", 3);
    integrate.SetMat4("uInvViewProj", inv);
    integrate.SetVec2("uProj", proj);
    Bind2D(7, in.Moved);
    integrate.SetInt("uMoved", 7);
    integrate.SetInt("uTile", tile);
    integrate.SetInt("uStatsOn", config_.Stats ? 1 : 0);
    integrate.SetInt("uStochastic", config_.StochasticInterpolation ? 1 : 0);
    integrate.SetInt("uAdaptive", config_.AdaptiveProbes ? 1 : 0);
    Bind2D(4, probeScreen_), Bind2D(5, tileHeader_), Bind2D(6, tileList_);
    integrate.SetInt("uProbeScreen", 4), integrate.SetInt("uTileHeader", 5), integrate.SetInt("uTileList", 6);
    glUniform1ui(glGetUniformLocation(integrate.GetID(), "uFrame"), jitterFrame);
    glUniform2i(glGetUniformLocation(integrate.GetID(), "uScreen"), width, height);
    glUniform2i(glGetUniformLocation(integrate.GetID(), "uProbes"), probesX_, probesY_);
    integrate.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: integrate");
    glMemoryBarrier(wrote);
}

bool ScreenProbeGather::Execute(int width, int height, const Inputs& in, const gi::VoxelLighting* voxels) {
    if (width <= 0 || height <= 0 || !in.Depth || !in.Normal || !in.Moved) return false;
    if (!ready_ && !Init()) return false;
    Resize(width, height);
    skyWas_ = in.Sky, skyLodWas_ = in.SkyLod, skyScaleWas_ = in.SkyScale;
    ++frame_;
    const uint32_t jitterFrame = config_.Jitter ? frame_ : 0u;
    if (!statsBuffer_) {
        const uint32_t zero[20] = {};
        glGenBuffers(1, &statsBuffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, statsBuffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof zero, zero, GL_DYNAMIC_READ);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, statsBuffer_);
    const int       tile     = Tile();
    const glm::mat4 viewProj = in.Projection * in.View, inv = glm::inverse(viewProj);
    const glm::vec2 proj(in.Projection[2][2], in.Projection[3][2]);
    const GLbitfield wrote = GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT;

    const bool world = config_.World && config_.Voxels && voxels && voxels->Ready();
    if (!(world && GatherWorld(in, *voxels))) GatherProbes(in, voxels, jitterFrame);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, statsBuffer_);

    shortAo_->Bind();
    glBindImageTexture(0, aoNow_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    shortAo_->SetInt("uDepth", 0), shortAo_->SetInt("uNormal", 1);
    shortAo_->SetMat4("uView", in.View);
    shortAo_->SetMat4("uInvProj", glm::inverse(in.Projection));
    shortAo_->SetFloat("uReach", 2.0f * static_cast<float>(std::max(4, config_.TileSize)));
    shortAo_->SetFloat("uReject", config_.ShortAoReject);
    shortAo_->SetInt("uOn", config_.ShortRangeAO ? 1 : 0);
    glUniform1ui(glGetUniformLocation(shortAo_->GetID(), "uFrame"), frame_);
    glUniform2i(glGetUniformLocation(shortAo_->GetID(), "uScreen"), width, height);
    shortAo_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: short ao");
    glMemoryBarrier(wrote);

    const int prev = cur_;
    cur_           = 1 - cur_;
    temporal_->Bind();
    glBindImageTexture(0, history_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, geo_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(2, frames_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R16F);
    glBindImageTexture(3, spec_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    if ((config_.KeepTraced || config_.DebugView > 0) && !debug_) debug_ = Make2D(GL_RGBA16F, width, height);
    // (With no debug view nothing is written to it, but what is bound must still fit.)
    glBindImageTexture(4, debug_ ? debug_ : spec_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    temporal_->SetInt("uKeepDebug", debug_ ? 1 : 0);
    Bind2D(7, specNow_), Bind2D(8, spec_[prev]);
    temporal_->SetInt("uNowSpec", 7), temporal_->SetInt("uHistorySpec", 8);
    Bind2D(0, now_), Bind2D(1, history_[prev]), Bind2D(2, geo_[prev]), Bind2D(3, in.Depth), Bind2D(4, in.Normal);
    Bind2D(5, aoNow_), Bind2D(6, frames_[prev]);
    temporal_->SetInt("uNow", 0), temporal_->SetInt("uHistory", 1), temporal_->SetInt("uHistoryGeo", 2), temporal_->SetInt("uDepth", 3), temporal_->SetInt("uNormal", 4);
    Bind2D(9, in.Moved);
    temporal_->SetInt("uAo", 5), temporal_->SetInt("uFrames", 6), temporal_->SetInt("uMoved", 9);
    temporal_->SetMat4("uInvViewProj", inv);
    temporal_->SetMat4("uPrevViewProj", in.PrevViewProj);
    temporal_->SetMat4("uPrevInvViewProj", glm::inverse(in.PrevViewProj));
    static const int borrow = [] { const char* v = std::getenv("SE_GI_BORROW_WHOLE"); return v && v[0] == '1' ? 2 : 1; }();
    temporal_->SetInt("uBorrow", config_.Borrow ? borrow : 0);
    // (SE_GI_ROUND=0: what comes into view begins from its own one frame's light, as before, for checks.)
    static const float roundAsked = [] { const char* v = std::getenv("SE_GI_ROUND"); return v && v[0] ? static_cast<float>(std::atof(v)) : -1.0f; }();
    temporal_->SetFloat("uRound", roundAsked >= 0.0f ? roundAsked : config_.RoundFrames);
    temporal_->SetFloat("uYoung", 0.6f * static_cast<float>(std::max(1, config_.MaxFrames)));
    temporal_->SetVec2("uProj", proj);
    temporal_->SetFloat("uHistoryScale", in.HistoryScale);
    temporal_->SetInt("uMaxFrames", std::max(1, config_.MaxFrames));
    temporal_->SetInt("uHistoryValid", historyValid_ ? 1 : 0);
    temporal_->SetInt("uStatsOn", config_.Stats ? 1 : 0);
    temporal_->SetFloat("uHistoryDistance", config_.HistoryDistance);
    temporal_->SetFloat("uFastFraction", config_.FastFraction);
    temporal_->SetFloat("uMaxFast", config_.FastUpdate ? config_.MaxFast : 0.0f);
    temporal_->SetInt("uCutSwitched", config_.FastUpdate && config_.CutSwitched ? 1 : 0);
    const uint32_t turn = config_.Split && !world ? cascades_->TurnTexture() : 0;
    temporal_->SetInt("uStill", world ? 1 : 0);
    if (voxels) voxels->BindChanged(*temporal_, true);
    else temporal_->SetInt("uChangedCount", 0);
    temporal_->SetInt("uTurnOn", turn ? 1 : 0);
    temporal_->SetFloat("uTurnTile", 2.0f * static_cast<float>(tile));
    Bind2D(10, turn ? turn : in.Depth), Bind2D(11, turn ? cascades_->LastPlaces() : in.Depth);
    temporal_->SetInt("uTurn", 10), temporal_->SetInt("uTurnPlace", 11);
    temporal_->SetVec3("uEye", glm::vec3(glm::inverse(in.View)[3]));
    glUniform1ui(glGetUniformLocation(temporal_->GetID(), "uFrame"), frame_);
    glUniform2i(glGetUniformLocation(temporal_->GetID(), "uScreen"), width, height);
    temporal_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    if (Marks) Marks->Mark("probes: temporal");
    glMemoryBarrier(wrote | GL_BUFFER_UPDATE_BARRIER_BIT);
    if (config_.Reference && reference_ && voxels && voxels->Ready()) {
        DrawReference(in, *voxels);
        if (Marks) Marks->Mark("probes: reference");
        if (StageDump::Active()) {
            // Both means must come from the same rays, before the temporal resolve.
            glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
            StageDump::Write("gi_reference", truth_, GL_TEXTURE_2D, 0, 4);
            StageDump::Write("gi_sky", skyTruth_, GL_TEXTURE_2D, 0, 4);
        }
    }
    // The voxel views (2, 3, 6) and, with the counts on, how many surfaces have a voxel.
    const int  view       = config_.DebugView == kViewGrid ? 2 : config_.DebugView;
    const bool voxelView  = view == 2 || view == 3 || view == 6;
    const bool haveVoxels = surface_ && voxels && voxels->Ready();
    if (haveVoxels && StageDump::Active()) {
        DrawVoxels(in, *voxels, 6, false);
        glMemoryBarrier(wrote | GL_TEXTURE_UPDATE_BARRIER_BIT);
        StageDump::Write("voxel_coverage", view_, GL_TEXTURE_2D, 0, 3);
    }
    if (haveVoxels && (voxelView || config_.Stats)) {
        DrawVoxels(in, *voxels, voxelView ? view : 0, config_.Stats);
        if (Marks) Marks->Mark("probes: surface view");
        glMemoryBarrier(wrote | GL_BUFFER_UPDATE_BARRIER_BIT);
    }
    if (config_.Stats) {
        uint32_t       c[20] = {};
        const uint32_t zero[20] = {};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, statsBuffer_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof c, c);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof zero, zero);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        const float px = static_cast<float>(std::max(c[0], 1u)), kept = static_cast<float>(std::max(c[5], 1u));  // (c[5]: the history's light)
        stats_.Pixels      = c[0];
        stats_.Ao          = static_cast<float>(c[8]) / (1000.0f * px);
        stats_.AoNow       = static_cast<float>(c[9]) / (1000.0f * px);
        stats_.Rejected    = static_cast<float>(c[1]) / px;
        stats_.Partial     = static_cast<float>(c[2]) / px;
        stats_.NoPlane     = static_cast<float>(c[6]) / static_cast<float>(std::max(c[7], 1u));
        stats_.NowChange   = static_cast<float>(c[3]) / kept;
        stats_.ShownChange = static_cast<float>(c[4]) / kept;
        const float rays = static_cast<float>(std::max(c[11] + c[12] + c[13] + c[14], 1u));
        stats_.RaysScreen  = static_cast<float>(c[11]) / rays;
        stats_.RaysVoxels  = static_cast<float>(c[12]) / rays;
        stats_.RaysCache   = static_cast<float>(c[13]) / rays;
        stats_.RaysSky     = static_cast<float>(c[14]) / rays;
        stats_.Moving       = static_cast<float>(c[15]) / px;
        stats_.MovingChange = static_cast<float>(c[16]) / static_cast<float>(std::max(c[4], 1u));
        stats_.HasVoxel      = haveVoxels ? static_cast<float>(c[17]) / px : 0.0f;
        stats_.NoVoxelStill  = haveVoxels ? static_cast<float>(c[18]) / px : 0.0f;
        stats_.NoVoxelMoving = haveVoxels ? static_cast<float>(c[19]) / px : 0.0f;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, adaptiveBuffer_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), &stats_.Adaptive);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        stats_.Adaptive = std::min(stats_.Adaptive, static_cast<uint32_t>(probesX_ * (totalY_ - probesY_)));
    }
    glActiveTexture(GL_TEXTURE0);
    historyValid_ = true;
    return true;
}

void ScreenProbeGather::GiveVoxels(gi::VoxelLighting& voxels) {
    if (!config_.World || !config_.WorldBounce) { voxels.SetArriving("", nullptr); return; }
    if (!worldKnown_) return;  // (nothing gathered yet)
    voxels.SetArriving(gi::WorldCascades::Glsl() + Glsl("probe_world_arriving.glsl"), [this](ComputeShader& shader) { world_->Bind(shader, 5, !std::getenv("XV")); });
}

gi::WorldCascades& ScreenProbeGather::World() {
    if (!world_) {
        world_ = std::make_unique<gi::WorldCascades>();
        world_->Config().Second = 2;  // (it lights voxels of a quarter of a metre: cells as fine as the rays' own left a part of them without)
    }
    return *world_;
}

gi::SplitCascades& ScreenProbeGather::Cascades() {
    if (!cascades_) cascades_ = std::make_unique<gi::SplitCascades>();
    return *cascades_;
}

void ScreenProbeGather::DrawReference(const Inputs& in, const gi::VoxelLighting& voxels) {
    if (!truth_) {
        truth_     = Make2D(GL_RGBA32F, width_, height_);
        skyTruth_  = Make2D(GL_RGBA32F, width_, height_);
        truthView_ = glm::mat4(0.0f);
    }
    if (config_.World && worldKnown_) {  // (by the grid's own rays: what its probes should add up to)
        if (!referenceWorld_) {
            const std::string common = CommonGlsl();
            referenceWorld_ = Make("#define SE_WORLD\n" + std::string(gi::VoxelLighting::TraceGlsl()) + gi::VoxelLighting::NearGlsl() + gi::VoxelLighting::ShapesGlsl() + common + gi::WorldCascades::Glsl() + Glsl("probe_world_meets.glsl") + Glsl("probe_reference.comp"), "reference by the grid's rays");
        }
        reference_ = referenceWorld_;
        if (!reference_) return;
        world_->Bind(*reference_, 5), BindHits(*reference_, voxels), voxels.BindShapes(*reference_);
        reference_->SetFloat("uFirst", world_->Config().First);
    }
    reference_->Bind();
    reference_->SetFloat("uMost", config_.World ? 4096.0f : 240.0f);
    voxels.Bind(*reference_, 6);
    voxels.BindNear(*reference_, 14);
    glBindImageTexture(2, skyTruth_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    glBindImageTexture(0, truth_, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    glBindImageTexture(1, history_[cur_], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    reference_->SetInt("uDepth", 0), reference_->SetInt("uNormal", 1);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_CUBE_MAP, in.Sky);
    reference_->SetInt("uSky", 4), reference_->SetInt("uHasSky", in.Sky ? 1 : 0);
    reference_->SetFloat("uSkyLod", in.SkyLod), reference_->SetFloat("uSkyScale", in.SkyScale);
    reference_->SetFloat("uMaxDistance", config_.MaxDistance);
    reference_->SetFloat("uPixelScale", 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height_)));
    reference_->SetMat4("uInvViewProj", glm::inverse(in.Projection * in.View));
    reference_->SetVec2("uProj", glm::vec2(in.Projection[2][2], in.Projection[3][2]));
    reference_->SetInt("uFresh", truthView_ == in.View ? 0 : 1);
    truthView_ = in.View;
    glUniform1ui(glGetUniformLocation(reference_->GetID(), "uFrame"), frame_);
    glUniform2i(glGetUniformLocation(reference_->GetID(), "uScreen"), width_, height_);
    reference_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

// The voxels where each surface is, into view_ (view 0: counted only).
void ScreenProbeGather::DrawVoxels(const Inputs& in, const gi::VoxelLighting& voxels, int view, bool count) {
    MakeViewTargets();
    surface_->Bind();
    voxels.Bind(*surface_, 6);
    glActiveTexture(GL_TEXTURE8);
    glBindTexture(GL_TEXTURE_3D, voxels.AlbedoTexture());
    surface_->SetInt("uVoxAlbedo", 8);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, statsBuffer_);
    glBindImageTexture(0, view_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    surface_->SetInt("uDepth", 0), surface_->SetInt("uNormal", 1);
    surface_->SetMat4("uInvViewProj", glm::inverse(in.Projection * in.View));
    surface_->SetVec3("uEye", glm::vec3(glm::inverse(in.View)[3]));
    surface_->SetInt("uView", view);
    surface_->SetInt("uStatsOn", count ? 1 : 0);
    glUniform2i(glGetUniformLocation(surface_->GetID(), "uScreen"), width_, height_);
    surface_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
}

bool ScreenProbeGather::DrawCache(const Inputs& in, int view) {
    if (!cacheView_ || !cache_ || !cache_->Live()) return false;
    cacheView_->Bind();
    cache_->Bind(*cacheView_, 2);
    glBindImageTexture(0, view_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Bind2D(0, in.Depth), Bind2D(1, in.Normal);
    cacheView_->SetInt("uDepth", 0), cacheView_->SetInt("uNormal", 1);
    cacheView_->SetMat4("uInvViewProj", glm::inverse(in.Projection * in.View));
    cacheView_->SetInt("uView", view);
    cacheView_->SetInt("uRound", cache_->Round());
    // (As many tiles a side as hold the probes in use, when they are counted: with Stats. Else 16.)
    const int kept = static_cast<int>(cache_->ProbesKept());
    cacheView_->SetInt("uShown", kept > 0 ? std::clamp(static_cast<int>(std::ceil(std::sqrt(kept * 1.5f))), 8, std::max(8, cache_->Config().AtlasProbes)) : 16);
    glUniform1ui(glGetUniformLocation(cacheView_->GetID(), "uFrameNo"), cache_->Frame());
    glUniform2i(glGetUniformLocation(cacheView_->GetID(), "uScreen"), width_, height_);
    cacheView_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    return true;
}

uint32_t ScreenProbeGather::DrawView(const Inputs& in, uint32_t picture, uint32_t gi, uint32_t age, int view, const gi::VoxelLighting* voxels) {
    if (view <= 0) view = config_.DebugView;
    if (view <= 0 || !gatherView_ || !ready_ || !picture || !gi || !width_) return 0;
    MakeViewTargets();
    if (view >= 18 && view <= 20 && !DrawCache(in, view)) return 0;  // (no cache: the picture as it is)
    if (gi::StageViews::Has(view)) {
        const gi::StageViews::Inputs stage{in.Depth, in.Normal, picture, viewOut_, glm::inverse(in.Projection * in.View), width_, height_};
        return stages_.Draw(view, stage, CommonGlsl(), voxels, config_.Split ? cascades_.get() : nullptr) ? viewOut_ : 0;
    }
    if (gi::ReferenceViews::Has(view)) {
        gi::ReferenceViews::Inputs reference;
        reference.Depth = in.Depth, reference.Normal = in.Normal, reference.Out = viewOut_, reference.Width = width_, reference.Height = height_;
        reference.Sky = skyWas_, reference.SkyLod = skyLodWas_, reference.SkyScale = skyScaleWas_;
        reference.MaxDistance = config_.MaxDistance, reference.MaxRay = config_.MaxRayIntensity;
        reference.PixelScale  = 2.0f / (std::max(in.Projection[1][1], 1e-6f) * static_cast<float>(height_));
        reference.InvViewProj = glm::inverse(in.Projection * in.View);
        return references_.Draw(view, reference, CommonGlsl(), voxels, config_.Split ? cascades_.get() : nullptr) ? viewOut_ : 0;
    }
    if (const int of = view == kViewGrid ? 2 : view; voxels && voxels->Ready() && surface_ && (of == 2 || of == 3 || of == 6)) {
        DrawVoxels(in, *voxels, of, false);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    }
    gatherView_->Bind();
    glBindImageTexture(0, viewOut_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    const char*    names[] = {"uDepth", "uSource", "uDebug", "uNormal", "uPicture", "uGi", "uMoved", "uVoxels", "uAge", "uTraced", "uFiltered", "uNow", "uProbePos", "uProbeScreen"};
    const uint32_t maps[]  = {in.Depth, source_, debug_, in.Normal, picture, gi, in.Moved, view_, age ? age : frames_[cur_], traced_, rays_[finalRays_], now_, probePos_[pos_], probeScreen_};
    for (int i = 0; i < 14; ++i) Bind2D(i, maps[i]), gatherView_->SetInt(names[i], i);
    gatherView_->SetInt("uView", view);
    gatherView_->SetInt("uTile", Tile());
    gatherView_->SetVec2("uProj", glm::vec2(in.Projection[2][2], in.Projection[3][2]));
    glUniform2i(glGetUniformLocation(gatherView_->GetID(), "uScreen"), width_, height_);
    glUniform2i(glGetUniformLocation(gatherView_->GetID(), "uProbes"), probesX_, probesY_);
    gatherView_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    glActiveTexture(GL_TEXTURE0);
    return viewOut_;
}

}  // namespace se
