#include "engine/renderer/gi/AirLight.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "engine/Log.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

constexpr int    kPointsSlot = 13, kJobsSlot = 14;    // the buffers' binding points (air_probes.glsl, air_jobs.glsl)
constexpr size_t kPointBytes = 128, kJobsHead = 32;    // AirProbe; AirJobs before its list
constexpr int    kVoxelUnit = 4, kNormalUnit = 6, kDepthUnit = 1, kSkyUnit = 2;
constexpr int    kHiddenUnit = 3, kCorners = 16;      // air_cells_of_view.glsl's kCorners
constexpr int    kCellGroup = 4, kTileGroup = 8, kChooseGroup = 64;  // the shaders' group sizes
constexpr int    kNeverAsked = 1 << 20;               // the first frame's number: far from an empty record's 0

float Number(const char* name, float otherwise) {
    const char* v = std::getenv(name);
    return v && v[0] ? static_cast<float>(std::atof(v)) : otherwise;
}

std::shared_ptr<ComputeShader> Make(const char* name, const std::string& before = "") {
    const std::string body   = ShaderPreprocessor::ProcessFile(std::string("assets/shaders/gi/") + name + ".comp");
    auto              shader = std::make_shared<ComputeShader>();
    if (body.empty() || !shader->LoadFromSource("#version 430 core\n" + before + body)) {
        SE_LOG_ERROR("[air light] the {} shader did not build", name);
        return nullptr;
    }
    shader->SetLabel(std::string("air light: ") + name);
    return shader;
}

uint32_t MakeVolume(const AirLightConfig& c, GLenum format, int slices, GLenum filtered) {
    uint32_t texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_3D, texture);
    glTexStorage3D(GL_TEXTURE_3D, 1, format, c.Columns, c.Rows, slices);
    for (const GLenum filter : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_3D, filter, static_cast<GLint>(filtered));
    for (const GLenum wrap : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R}) glTexParameteri(GL_TEXTURE_3D, wrap, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_3D, 0);
    return texture;
}

uint32_t MakeTiles(const AirLightConfig& c, GLenum format) {
    uint32_t texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, c.Columns, c.Rows);
    for (const GLenum filter : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, filter, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

uint32_t MakeBuffer(size_t bytes) {
    uint32_t buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    return buffer;
}

// Growth such that the last slice ends at Far: first * (exp(growth) - 1) = far.
float GrowthOf(const AirLightConfig& c) { return std::log(c.Far / c.FirstDepth + 1.0f); }

int PointCount(const AirLightConfig& c) { return c.Grids * c.Across * c.Across * c.Across; }
int GroupsOf(int threads, int group) { return (threads + group - 1) / group; }

void BindTexture(ComputeShader& shader, const char* name, int unit, GLenum target, uint32_t texture) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(target, texture);
    glActiveTexture(GL_TEXTURE0);
    shader.SetInt(name, unit);
}

}  // namespace

AirLightConfig AirLightConfig::FromEnvironment() {
    AirLightConfig c;
    c.Columns   = static_cast<int>(Number("SE_AIR_COLUMNS", static_cast<float>(c.Columns)));
    c.Rows      = static_cast<int>(Number("SE_AIR_ROWS", static_cast<float>(c.Rows)));
    c.Slices    = static_cast<int>(Number("SE_AIR_SLICES", static_cast<float>(c.Slices)));
    c.Grids     = static_cast<int>(Number("SE_AIR_GRIDS", static_cast<float>(c.Grids)));
    c.Across    = static_cast<int>(Number("SE_AIR_ACROSS", static_cast<float>(c.Across)));
    c.Spacing   = Number("SE_AIR_SPACING", c.Spacing);
    c.Budget    = static_cast<int>(Number("SE_AIR_BUDGET", static_cast<float>(c.Budget)));
    c.Visits    = static_cast<int>(Number("SE_AIR_VISITS", static_cast<float>(c.Visits)));
    c.NearReach = Number("SE_AIR_NEAR", c.NearReach);
    c.SkyBlur   = Number("SE_AIR_SKY_BLUR", c.SkyBlur);
    c.Truth     = static_cast<int>(Number("SE_AIR_TRUTH", 0.0f));
    return c;
}

AirLight::AirLight() : config_(AirLightConfig::FromEnvironment()) {}
AirLight::~AirLight() { Shutdown(); }

bool AirLight::Asked() {
    static const bool asked = Number("SE_AIR_LIGHT", 0.0f) > 0.0f;
    return asked;
}

bool AirLight::MakeShaders() {
    const std::string voxels = std::string(VoxelLighting::TraceGlsl()) + VoxelLighting::NearGlsl();
    deepest_ = Make("air_deep");
    widen_   = Make("air_widen");
    ask_     = Make("air_ask");
    choose_  = Make("air_choose", VoxelLighting::ChangedGlsl());
    order_   = Make("air_order");
    trace_   = Make("air_trace", voxels + VoxelLighting::ChangedGlsl());
    hide_    = Make("air_hide", voxels);
    fill_    = Make("air_fill");
    if (config_.Truth) truth_ = Make("air_truth", voxels);
    return deepest_ && widen_ && ask_ && choose_ && order_ && trace_ && hide_ && fill_ && (truth_ || !config_.Truth);
}

void AirLight::MakeStorage() {
    points_ = MakeBuffer(static_cast<size_t>(PointCount(config_)) * kPointBytes);
    jobs_   = MakeBuffer(kJobsHead + 2 * static_cast<size_t>(config_.Budget) * sizeof(uint32_t));
    for (uint32_t* texture : {&volume_.Red, &volume_.Green, &volume_.Blue, &volume_.ToEye, &volume_.Second}) *texture = MakeVolume(config_, GL_RGBA16F, config_.Slices, GL_LINEAR);
    volume_.SecondYz = MakeVolume(config_, GL_R16F, config_.Slices, GL_LINEAR);
    hidden_ = MakeVolume(config_, GL_R8UI, config_.Slices * kCorners, GL_NEAREST);
    if (config_.Truth) truthSum_ = MakeVolume(config_, GL_RGBA32F, config_.Slices, GL_NEAREST);
    deep_   = MakeTiles(config_, GL_RGBA32F);
    wide_   = MakeTiles(config_, GL_RGBA32F);
}

bool AirLight::Ready() {
    if (failed_) return false;
    if (points_) return true;
    failed_ = !MakeShaders();
    if (!failed_) MakeStorage(), ClearPoints();
    return !failed_;
}

// All records empty: no point has a name, a frame or light.
void AirLight::ClearPoints() {
    const std::vector<uint8_t> none(static_cast<size_t>(PointCount(config_)) * kPointBytes, 0);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, points_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(none.size()), none.data());
    const uint32_t head[kJobsHead / sizeof(uint32_t)] = {};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, jobs_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(head), head);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

void AirLight::SetPoints(ComputeShader& shader) const {
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kPointsSlot, points_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kJobsSlot, jobs_);
    shader.SetInt("uAirGrids", config_.Grids);
    shader.SetInt("uAirAcross", config_.Across);
    shader.SetFloat("uAirSpacing", config_.Spacing);
    shader.SetVec3("uAirEye", eye_);
    shader.SetInt("uAirFrame", frameNumber_);
    glUniform1ui(glGetUniformLocation(shader.GetID(), "uAirEpoch"), epoch_ << 30u);
    shader.SetInt("uAirBudget", config_.Budget);
    shader.SetInt("uAirVisits", config_.Visits);
    shader.SetFloat("uAirExposed", exposed_);
}

void AirLight::SetCells(ComputeShader& shader) const {
    glUniform3i(glGetUniformLocation(shader.GetID(), "uAirCells"), config_.Columns, config_.Rows, config_.Slices);
    shader.SetVec3("uAirSlices", volume_.Slices);
    shader.SetMat4("uAirInvViewProj", glm::inverse(volume_.ViewProj));
    shader.SetVec2("uAirScreen", glm::vec2(static_cast<float>(frame_.Width), static_cast<float>(frame_.Height)));
    shader.SetVec3("uAirAxis", -glm::vec3(glm::transpose(frame_.View)[2]));
    BindTexture(shader, "uAirDeep", kDepthUnit, GL_TEXTURE_2D, wide_);
}

void AirLight::Mark(const char* name) const {
    if (Marks) Marks->Mark(name);
}

// The farthest depth of each tile, and round it.
void AirLight::FindDeep(const Frame& frame) {
    deepest_->Bind();
    BindTexture(*deepest_, "uDepth", kDepthUnit, GL_TEXTURE_2D, frame.Depth);
    deepest_->SetVec2("uDepthTerms", glm::vec2(frame.Projection[2][2], frame.Projection[3][2]));
    deepest_->SetFloat("uFar", config_.Far);
    deepest_->BindImageTexture(0, deep_, GL_WRITE_ONLY, GL_RGBA32F);
    deepest_->Dispatch(GroupsOf(config_.Columns, kTileGroup), GroupsOf(config_.Rows, kTileGroup), 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
    widen_->Bind();
    BindTexture(*widen_, "uFrom", kDepthUnit, GL_TEXTURE_2D, deep_);
    widen_->BindImageTexture(0, wide_, GL_WRITE_ONLY, GL_RGBA32F);
    widen_->Dispatch(GroupsOf(config_.Columns, kTileGroup), GroupsOf(config_.Rows, kTileGroup), 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
}

void AirLight::Begin(const Frame& frame, const VoxelLighting& voxels) {
    traced_ = false;
    if (!voxels.Ready() || !Ready()) return;
    frame_ = frame;
    exposed_ = clear_ ? 1.0f : exposed_ * frame.HistoryScale;
    epoch_   = clear_ ? epoch_ % 3 + 1 : epoch_;
    clear_   = false;
    frameNumber_     = std::max(frameNumber_ + 1, kNeverAsked);
    eye_             = glm::vec3(glm::inverse(frame.View)[3]);
    volume_.ViewProj = frame.Projection * frame.View;
    volume_.Slices   = glm::vec3(config_.FirstDepth, GrowthOf(config_), config_.Far);

    FindDeep(frame);

    ask_->Bind();
    SetPoints(*ask_), SetCells(*ask_);
    ask_->Dispatch(GroupsOf(config_.Columns, kCellGroup), GroupsOf(config_.Rows, kCellGroup), GroupsOf(config_.Slices, kCellGroup));
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

    choose_->Bind();
    SetPoints(*choose_);
    voxels.BindChanged(*choose_, false);
    choose_->Dispatch(GroupsOf(PointCount(config_), kChooseGroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

    order_->Bind();
    SetPoints(*order_);
    order_->Dispatch(1, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    Mark("air: what is asked for");
}

// What air_ray.glsl reads.
void AirLight::SetRays(ComputeShader& shader, const VoxelLighting& voxels) const {
    voxels.Bind(shader, kVoxelUnit);
    voxels.BindNear(shader, kNormalUnit);
    BindTexture(shader, "uAirSky", kSkyUnit, GL_TEXTURE_CUBE_MAP, frame_.Sky);
    shader.SetFloat("uAirSkyLod", config_.SkyBlur * frame_.SkyMips);
    shader.SetFloat("uAirSkyScale", frame_.Sky ? frame_.SkyScale : 0.0f);
    shader.SetFloat("uAirReach", config_.Reach);
    shader.SetFloat("uAirNearReach", config_.NearReach);
}

void AirLight::Trace(const VoxelLighting& voxels) {
    if (failed_ || !points_ || !voxels.Ready() || traced_) return;
    trace_->Bind();
    SetPoints(*trace_);
    SetRays(*trace_, voxels);
    voxels.BindChanged(*trace_, false);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, jobs_);
    glDispatchComputeIndirect(0);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    traced_ = true;
    Mark("air: rays");
}

void AirLight::FindHidden(const VoxelLighting& voxels) {
    hide_->Bind();
    SetPoints(*hide_), SetCells(*hide_);
    voxels.Bind(*hide_, kVoxelUnit);
    voxels.BindNear(*hide_, kNormalUnit);
    glBindImageTexture(0, hidden_, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R8UI);
    hide_->Dispatch(GroupsOf(config_.Columns, kCellGroup), GroupsOf(config_.Rows, kCellGroup), GroupsOf(config_.Slices * kCorners, kCellGroup));
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
    Mark("air: what hides points");
}

bool AirLight::Finish(const VoxelLighting& voxels) {
    if (!traced_) return false;
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    FindHidden(voxels);
    fill_->Bind();
    SetPoints(*fill_), SetCells(*fill_);
    BindTexture(*fill_, "uHidden", kHiddenUnit, GL_TEXTURE_3D, hidden_);
    fill_->SetFloat("uAirForward", frame_.Forward);
    const uint32_t to[] = {volume_.Red, volume_.Green, volume_.Blue, volume_.ToEye, volume_.Second};
    for (uint32_t i = 0; i < 5; ++i) {
        glBindImageTexture(i, to[i], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    }
    glBindImageTexture(5, volume_.SecondYz, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R16F);
    fill_->Dispatch(GroupsOf(config_.Columns, kCellGroup), GroupsOf(config_.Rows, kCellGroup), GroupsOf(config_.Slices, kCellGroup));
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
    Mark("air: cells");
    if (config_.Truth) FillWithTruth(voxels);
    return true;
}

void AirLight::FillWithTruth(const VoxelLighting& voxels) {
    const int now = truthFrames_++ - config_.Truth;
    if (now < 0) return;
    truth_->Bind();
    SetPoints(*truth_), SetCells(*truth_), SetRays(*truth_, voxels);
    truth_->SetFloat("uAirNearReach", config_.Reach);
    truth_->SetFloat("uAirForward", frame_.Forward);
    truth_->SetInt("uFrames", now);
    glBindImageTexture(0, volume_.ToEye, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glBindImageTexture(1, truthSum_, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA32F);
    truth_->Dispatch(GroupsOf(config_.Columns, kCellGroup), GroupsOf(config_.Rows, kCellGroup), GroupsOf(config_.Slices, kCellGroup));
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
    Mark("air: truth");
}

void AirLight::Reset() {
    clear_       = true;
    traced_      = false;
    truthFrames_ = 0;
}

void AirLight::Shutdown() {
    for (uint32_t* buffer : {&points_, &jobs_}) {
        if (*buffer) glDeleteBuffers(1, buffer);
        *buffer = 0;
    }
    for (uint32_t* texture : {&volume_.Red, &volume_.Green, &volume_.Blue, &volume_.Second, &volume_.SecondYz, &volume_.ToEye, &deep_, &wide_, &hidden_, &truthSum_}) {
        if (*texture) glDeleteTextures(1, texture);
        *texture = 0;
    }
    for (auto* shader : {&deepest_, &widen_, &ask_, &choose_, &order_, &trace_, &hide_, &fill_, &truth_}) shader->reset();
    clear_ = true;
}

}  // namespace se::gi
