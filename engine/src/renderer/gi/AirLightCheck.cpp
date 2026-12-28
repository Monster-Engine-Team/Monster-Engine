#include "engine/renderer/gi/AirLightCheck.h"

#include <glad/glad.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "engine/ShaderPreprocessor.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/gi/VoxelLighting.h"

namespace se::gi {

namespace {

constexpr int kPlaces = 512, kGroup = 64, kColours = 16;
constexpr int kDepthUnit = 1, kSkyUnit = 2, kEyeUnit = 3, kVoxelUnit = 4, kNormalUnit = 6, kReadUnit = 43;

int Number(const char* name, int otherwise) {
    const char* v = std::getenv(name);
    return v && v[0] ? std::atoi(v) : otherwise;
}
int Batches() { return std::max(Number("SE_AIR_CHECK_RAYS", 4096) / kGroup, 1); }

std::shared_ptr<ComputeShader> Load(const char* name, const std::string& before) {
    auto shader = std::make_shared<ComputeShader>();
    if (!shader->LoadFromSource("#version 430 core\n" + before + ShaderPreprocessor::ProcessFile(std::string("assets/shaders/gi/") + name + ".comp"))) return nullptr;
    return shader;
}

uint32_t MakeBuffer(size_t vectors) {
    uint32_t buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(vectors * sizeof(glm::vec4)), nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    return buffer;
}

void BindTexture(int unit, GLenum target, uint32_t texture) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(target, texture);
    glActiveTexture(GL_TEXTURE0);
}

std::vector<glm::vec4> Read(uint32_t buffer, size_t vectors) {
    std::vector<glm::vec4> data(vectors);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(vectors * sizeof(glm::vec4)), data.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    return data;
}

}  // namespace

bool AirLightCheck::Asked() {
    static const bool asked = [] { const char* v = std::getenv("SE_AIR_CHECK"); return v && v[0]; }();
    return asked;
}

AirLightCheck::~AirLightCheck() {
    if (places_) glDeleteBuffers(1, &places_);
    if (sums_) glDeleteBuffers(1, &sums_);
}

bool AirLightCheck::Make() {
    if (places_ || failed_) return !failed_;
    place_   = Load("air_check_place", "");
    truth_   = Load("air_check_truth", std::string(VoxelLighting::TraceGlsl()) + VoxelLighting::NearGlsl());
    new_     = Load("air_check_read", "#define SE_AIR_VOLUME\n");
    present_ = Load("air_check_read", "");
    failed_  = !place_ || !truth_ || !new_ || !present_;
    if (failed_) return false;
    places_ = MakeBuffer(kPlaces);
    sums_   = MakeBuffer(static_cast<size_t>(kPlaces) * Batches() * kColours);
    if (FILE* file = std::fopen(std::getenv("SE_AIR_CHECK"), "wb")) std::fclose(file);
    return true;
}

void AirLightCheck::Place(const AirLight::Frame& frame, const AirLight::Volume& volume) {
    place_->Bind();
    BindTexture(kDepthUnit, GL_TEXTURE_2D, frame.Depth);
    place_->SetInt("uDepth", kDepthUnit);
    place_->SetVec2("uDepthTerms", glm::vec2(frame.Projection[2][2], frame.Projection[3][2]));
    place_->SetMat4("uInvViewProj", glm::inverse(volume.ViewProj));
    place_->SetVec3("uEye", glm::vec3(glm::inverse(frame.View)[3]));
    place_->SetVec3("uAxis", -glm::vec3(glm::transpose(frame.View)[2]));
    place_->SetVec3("uAirSlices", volume.Slices);
    place_->Dispatch(kPlaces / kGroup, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
}

void AirLightCheck::Truth(const AirLight::Frame& frame, const VoxelLighting& voxels) {
    truth_->Bind();
    voxels.Bind(*truth_, kVoxelUnit);
    voxels.BindNear(*truth_, kNormalUnit);
    BindTexture(kSkyUnit, GL_TEXTURE_CUBE_MAP, frame.Sky);
    truth_->SetInt("uAirSky", kSkyUnit);
    truth_->SetFloat("uAirSkyScale", frame.Sky ? frame.SkyScale : 0.0f);
    truth_->SetFloat("uAirReach", AirLightConfig{}.Reach);
    truth_->SetFloat("uAirNearReach", static_cast<float>(Number("SE_AIR_CHECK_NEAR", 200)));
    truth_->SetInt("uBatches", Batches());
    truth_->SetFloat("uForward", frame.Forward);
    truth_->SetVec3("uEye", glm::vec3(glm::inverse(frame.View)[3]));
    truth_->Dispatch(kPlaces, static_cast<uint32_t>(Batches()), 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    Write(Batches());
}

void AirLightCheck::ReadNew(const AirLight::Volume& volume) {
    new_->Bind();
    new_->SetInt("uAirLightOn", 1);
    new_->SetMat4("uAirLightViewProj", volume.ViewProj);
    new_->SetVec3("uAirSlices", volume.Slices);
    new_->SetInt("uAirToEye", kEyeUnit);
    BindTexture(kEyeUnit, GL_TEXTURE_3D, volume.ToEye);
    const uint32_t channels[] = {volume.Red, volume.Green, volume.Blue, volume.Second, volume.SecondYz};
    for (int i = 0; i < 5; ++i) BindTexture(kReadUnit + i, GL_TEXTURE_3D, channels[i]);
    new_->Dispatch(kPlaces, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    Write(1);
}

void AirLightCheck::ReadPresent(const Present& present) {
    present_->Bind();
    present_->SetInt("uAirLightOn", present.Ambient ? 1 : 0);
    present_->SetMat4("uAirLightViewProj", present.ViewProj);
    present_->SetVec2("uAirLightRange", present.Range);
    BindTexture(kReadUnit, GL_TEXTURE_3D, present.Ambient);
    BindTexture(kReadUnit + 1, GL_TEXTURE_3D, present.Directional);
    present_->Dispatch(kPlaces, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    Write(1);
}

void AirLightCheck::Write(int each) {
    const std::vector<glm::vec4> sums = Read(sums_, static_cast<size_t>(kPlaces) * each * kColours);
    std::vector<glm::vec3>       means(static_cast<size_t>(kPlaces) * kColours, glm::vec3(0.0f));
    for (int place = 0; place < kPlaces; ++place)
        for (int batch = 0; batch < each; ++batch)
            for (int c = 0; c < kColours; ++c) means[place * kColours + c] += glm::vec3(sums[(place * each + batch) * kColours + c]) / static_cast<float>(each);
    record_.append(reinterpret_cast<const char*>(means.data()), means.size() * sizeof(glm::vec3));
}

void AirLightCheck::Frame(const AirLight::Frame& frame, const AirLight::Volume& volume, const Present& present, const VoxelLighting& voxels) {
    static const int  at = Number("SE_AIR_CHECK_AT", 600), frames = Number("SE_AIR_CHECK_FRAMES", 16);
    static const bool moves = Number("SE_AIR_CHECK_MOVE", 0) != 0;
    const int         now   = seen_++ - at;
    if (now < 0 || now >= frames || !Make()) return;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, places_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, sums_);
    if (now == 0 || moves) Place(frame, volume);
    const std::vector<glm::vec4> places = Read(places_, kPlaces);
    record_.assign(reinterpret_cast<const char*>(places.data()), places.size() * sizeof(glm::vec4));
    Truth(frame, voxels);
    ReadPresent(present);
    ReadNew(volume);
    if (FILE* file = std::fopen(std::getenv("SE_AIR_CHECK"), "ab")) {
        std::fwrite(record_.data(), 1, record_.size(), file);
        std::fclose(file);
    }
    if (now + 1 == frames) std::printf("## air check: %d frames of %d places written\n", frames, kPlaces);
}

}  // namespace se::gi
