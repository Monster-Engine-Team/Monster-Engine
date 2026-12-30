#pragma once
/**
 * SwayPass.h - The poses of a frame's swaying plants (Wind.h), worked out on the GPU
 * (plant_sway.comp): the CPU sends where each plant stands and nothing of its bones.
 */
#include <cstdint>
#include <glm.hpp>
#include <memory>
#include <unordered_map>
#include <vector>

#include "engine/renderer/DeltaBuffer.h"
#include "engine/renderer/Wind.h"

namespace se {

class ComputeShader;

struct SwayingPlants {
    struct GpuPlant {
        glm::mat4  world;
        glm::uvec4 bones;  // the plant's first in the table, how many, its first pose, PlantSway::Most
    };
    std::vector<GpuPlant> plants;
    size_t                bones = 0;
};

class SwayPass {
   public:
    SwayPass() = default;
    ~SwayPass();
    SwayPass(const SwayPass&)            = delete;
    SwayPass& operator=(const SwayPass&) = delete;

    void Begin(size_t plants = 0, size_t bones = 0);  // a new frame: no plants, or the first ones of the last frame's
    // A plant posed this frame. Returns the first of its bones' places, from 0 at Begin.
    uint32_t Add(const std::shared_ptr<PlantSway>& plant, const glm::mat4& world);
    size_t   Bones() const {
        return bones_;
    }
    size_t Plants() const { return plants_.size(); }
    // The plants added since there were `plants` and `bones`, to be added again as they are in another frame.
    SwayingPlants Since(size_t plants, size_t bones) const;
    void          AddAgain(const SwayingPlants& were);
    // Where the plants are seen from: what moves under Wind::StillUnder pixels there is not worked out.
    struct Eye {
        glm::vec3 at{0.0f};
        float     pixelsAtOne = 0.0f;  // a metre covers them a metre away; 0: not known, every plant sways
    };
    // Every plant's matrices into `buffer`, from its matrix `first` on.
    // The first `same` plants are as in the last Run.
    void Run(uint32_t buffer, uint32_t first, double time, size_t same, const Eye& eye);

   private:
    using GpuPlant = SwayingPlants::GpuPlant;
    void Table();  // sent again when a plant came or the wind's speed changed

    std::vector<GpuPlant>                          plants_;
    size_t                                         bones_ = 0;
    std::unordered_map<const PlantSway*, uint32_t> firstOf_;
    std::vector<std::shared_ptr<PlantSway>>        known_;  // in the table, in its order
    size_t                                         tableBones_ = 0;
    float                                          tableFor_   = -1.0f;  // the wind's speed
    bool                                           tableOld_   = true;
    uint32_t                                       tableBuf_ = 0;
    DeltaBuffer                                    plantBuf_;
    std::shared_ptr<ComputeShader>                 shader_;
};

}  // namespace se
