#pragma once
// What the smooth surfaces mirror of the place: one ray a pixel along the mirrored way through the voxels. The probes' light is
// too soft for them, and the sky's picture alone shows the sky under trees and roofs where there is none.
#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {
class ComputeShader;
namespace gi {

class VoxelLighting;

class MirrorRays {
   public:
    struct Inputs {
        int       Width = 0, Height = 0;
        uint32_t  Depth = 0, Normal = 0, Moved = 0;  // the G-buffer's (Moved's alpha: roughness)
        uint32_t  Sky = 0;                           // a cubemap (0: black), blurred for roughness 1 at mip SkyMips
        float     SkyMips = 0.0f, SkyScale = 1.0f;
        float     MaxDistance = 200.0f;              // m
        glm::mat4 View{1.0f}, Projection{1.0f};
    };
    // Into `light`: where the roughness is under 0.4, what the ray met, mixed from 0.3 on with what was there, and alpha 1.
    void Trace(const Inputs& in, const VoxelLighting& voxels, uint32_t light);

   private:
    std::shared_ptr<ComputeShader> shader_;
    bool                           failed_ = false;
};

}  // namespace gi
}  // namespace se
