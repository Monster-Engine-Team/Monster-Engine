#pragma once
// Debug views of the real-time GI one pass at a time, from what the frame left in each (ScreenProbeGather::DrawView's 21
// to 33). Those of light are in view 1's units, irradiance / pi as on white, and nothing in them is smoothed: a block of
// voxels or of probes shows as the block it is, so that the first pass with a blotch in it can be told from those that
// only pass it on.
#include <cstdint>
#include <memory>
#include <string>

#include <glm.hpp>

namespace se {
class ComputeShader;
namespace gi {

class SplitCascades;
class VoxelLighting;

class StageViews {
   public:
    // The voxels, on the side of each that faces as the pixel's surface does:
    static constexpr int kBounceRead  = 21;  // the light from other surfaces and the sky, as the voxel is given it (between blocks)
    static constexpr int kBounceBlock = 22;  // ... as the block holds it: the mean of the rays it sent
    static constexpr int kVoxelLight  = 23;  // all that comes to it: what it sends back over its colour
    static constexpr int kBlockState  = 24;  // green: the updates in the block's mean; blue: it holds two surfaces; red: no light yet
    static constexpr int kBlockUneven = 25;  // the block against the eight round it: red brighter, blue darker, full at twice
    // The split cascades, on the block the pixel is in (dim magenta: it stands for another surface):
    static constexpr int kCascade3     = 26;  // the light from where the third cascade begins on, this frame's rays
    static constexpr int kCascade2     = 27;  // ... from the second
    static constexpr int kCascade1     = 28;  // ... from the first
    static constexpr int kCascade1Kept = 29;  // the first with its history
    static constexpr int kCoverage     = 30;  // green: the share of the directions with light; blue: frames kept; red: a probe no block answers for
    static constexpr int kFromHowFar   = 31;  // where the nearest probe's light is from: red before the first cascade, green to the third, blue from there on

    // The voxels as a ray of the GI meets them, a ray from the eye through each pixel (the picture where it meets none):
    static constexpr int kRaysSee  = 32;  // the light it takes there
    static constexpr int kRaysMeet = 33;  // red, green, blue: a side that faces along x, y, z, a voxel in two darker; magenta: a surface's back on the way

    static bool Has(int view) { return view >= kBounceRead && view <= kRaysMeet; }
    static bool OfVoxels(int view) { return view <= kBlockUneven || view >= kRaysSee; }
    static bool IsLight(int view) { return (view >= kBounceRead && view <= kVoxelLight) || (view >= kCascade3 && view <= kCascade1Kept) || view == kRaysSee; }

    struct Inputs {
        uint32_t  Depth = 0, Normal = 0, Picture = 0;  // the picture: shown where there is no surface
        uint32_t  Out = 0;                             // rgba16f
        glm::mat4 InvViewProj{1.0f};
        int       Width = 0, Height = 0;
    };
    // common: as SplitCascades::Init. False: the view needs what this frame has not (voxels, cascades).
    bool Draw(int view, const Inputs& in, const std::string& common, const VoxelLighting* voxels, const SplitCascades* cascades);

   private:
    std::shared_ptr<ComputeShader> voxelView_, cascadeView_;
};

}  // namespace gi
}  // namespace se
