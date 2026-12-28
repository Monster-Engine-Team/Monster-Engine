#pragma once
// Holds the light in the air to the truth, for checks alone (SE_AIR_CHECK=<file>): at places spread over the air in view,
// thousands of rays through the same voxels against what gi::AirLight and gi::FogGiVolume give their readers there,
// both worked out in the same frame. scripts/air_check.py reads the file: for each frame and place its x, y, z and depth, then the
// truth, the present volume and the new one, sixteen colours each (facing +x -x +y -y +z -z, sent to
// the eye, the mean, and that of light times x, y, z, xx, yy, xy, xz, yz, a third off the squares; -1: none).
//   SE_AIR_CHECK_AT      frames of light before the first one written (600)
//   SE_AIR_CHECK_FRAMES  frames written (16)
//   SE_AIR_CHECK_RAYS    of the truth, a place and frame (4096)
//   SE_AIR_CHECK_NEAR    m that its rays meet surfaces as they are, not as their voxels (200)
//   SE_AIR_CHECK_MOVE    1: other places each frame, those then in view
#include <cstdint>
#include <memory>
#include <string>

#include <glm.hpp>

#include "engine/renderer/gi/AirLight.h"

namespace se::gi {

class AirLightCheck {
   public:
    // The present volume as include/air_volume.glsl reads it.
    struct Present {
        uint32_t  Ambient = 0, Directional = 0;
        glm::mat4 ViewProj{1.0f};
        glm::vec2 Range{0.0f};
    };

    static bool Asked();
    ~AirLightCheck();
    void Frame(const AirLight::Frame& frame, const AirLight::Volume& volume, const Present& present, const VoxelLighting& voxels);

   private:
    bool Make();
    void Place(const AirLight::Frame& frame, const AirLight::Volume& volume);
    void Truth(const AirLight::Frame& frame, const VoxelLighting& voxels);
    void ReadNew(const AirLight::Volume& volume);
    void ReadPresent(const Present& present);
    void Write(int each);  // the sums, a mean over `each` groups a place, after the places' own

    std::shared_ptr<ComputeShader> place_, truth_, new_, present_;
    uint32_t    places_ = 0, sums_ = 0;
    int         seen_   = 0;
    bool        failed_ = false;
    std::string record_;
};

}  // namespace se::gi
