#include "SwayPass.h"

#include <glad/glad.h>

#include <bit>
#include <cmath>

#include "engine/Log.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/ShaderPreprocessor.h"

namespace se {

namespace {

void Send(uint32_t& buffer, const void* data, size_t bytes, GLenum usage) {
    if (!buffer) glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), data, usage);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

}  // namespace

SwayPass::~SwayPass() {
    for (const uint32_t b : {tableBuf_})
        if (b) glDeleteBuffers(1, &b);
}

void SwayPass::Begin(size_t plants, size_t bones) {
    plants_.resize(plants);
    bones_ = bones;
}

uint32_t SwayPass::Add(const std::shared_ptr<PlantSway>& plant, const glm::mat4& world) {
    auto it = firstOf_.find(plant.get());
    if (it == firstOf_.end()) {
        it = firstOf_.emplace(plant.get(), static_cast<uint32_t>(tableBones_)).first;
        known_.push_back(plant);
        tableBones_ += plant->Bones();
        tableOld_ = true;
    }
    const uint32_t first = static_cast<uint32_t>(bones_);
    plants_.push_back({world, {it->second, static_cast<uint32_t>(plant->Bones()), first,
                               std::bit_cast<uint32_t>(plant->Most())}});
    bones_ += plant->Bones();
    return first;
}

void SwayPass::Table() {
    if (!tableOld_ && tableFor_ == Wind::Speed()) return;
    std::vector<PlantSway::GpuBone> all;
    all.reserve(tableBones_);
    for (const auto& plant : known_) {
        const size_t foot = all.size();
        plant->Write(all);
        all[foot].towards.w = plant->Reach();  // (the foot never turns: plant_sway.comp reads how far the top may move here)
    }
    Send(tableBuf_, all.data(), all.size() * sizeof(PlantSway::GpuBone), GL_STATIC_DRAW);
    tableOld_ = false, tableFor_ = Wind::Speed();
}

SwayingPlants SwayPass::Since(size_t plants, size_t bones) const {
    SwayingPlants out{{plants_.begin() + static_cast<std::ptrdiff_t>(plants), plants_.end()}, bones_ - bones};
    for (GpuPlant& p : out.plants) p.bones.z -= static_cast<uint32_t>(bones);
    return out;
}

void SwayPass::AddAgain(const SwayingPlants& were) {
    const size_t from = plants_.size();
    plants_.insert(plants_.end(), were.plants.begin(), were.plants.end());
    for (size_t i = from; i < plants_.size(); ++i) plants_[i].bones.z += static_cast<uint32_t>(bones_);
    bones_ += were.bones;
}

void SwayPass::Run(uint32_t buffer, uint32_t first, double time, size_t same, const Eye& eye) {
    if (plants_.empty()) return;
    if (!shader_) {
        shader_ = std::make_shared<ComputeShader>(
            ShaderPreprocessor::ProcessFile("assets/shaders/core/plant_sway.comp"));
        shader_->SetLabel("plant_sway.comp");
        if (!shader_->IsValid())
            SE_LOG_ERROR("[wind] plant_sway.comp did not build: plants will not be drawn right");
    }
    if (!shader_->IsValid()) return;
    Table();
    plantBuf_.Send(plants_.data(), plants_.size() * sizeof(GpuPlant), {.first = same * sizeof(GpuPlant)});
    shader_->Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffer);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tableBuf_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, plantBuf_.Id());
    shader_->SetInt("uFirst", static_cast<int>(first));
    shader_->SetVec3("uTo", Wind::Direction());
    shader_->SetFloat("uSpeed", std::max(Wind::Speed(), Wind::kLeast));
    shader_->SetFloat("uAcross", Wind::kAcross);
    shader_->SetVec3("uEye", eye.at);
    shader_->SetFloat("uSeen", Wind::StillUnder() > 0.0f ? eye.pixelsAtOne / Wind::StillUnder() : 0.0f);
    for (int i = 0; i < Wind::kWaves; ++i) {
        // (The turns in doubles: a float loses them after an hour.)
        const float turns = static_cast<float>(std::fmod(time * Wind::Frequency(i), 1.0));
        shader_->SetVec4("uWaves[" + std::to_string(i) + "]",
                         {Wind::Frequency(i), turns, Wind::Phase(i), Wind::PhaseAcross(i)});
    }
    shader_->Dispatch(static_cast<uint32_t>(plants_.size()), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
}

}  // namespace se
