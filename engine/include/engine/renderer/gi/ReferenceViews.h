#pragma once
// What each pass of the real-time GI should have come to, worked out from what the pass before it left (ScreenProbeGather::
// DrawView's 34 to 41, beside StageViews' 21 to 33, which show what it did come to). A pass is at fault by as much as the two
// differ, whatever was wrong before it. A tile of 8 x 8 pixels holds one value: the surface at its middle, with Rays of its
// own. Units: view 1's, irradiance / pi. Nothing is kept from frame to frame, so that they hold in motion too.
#include <memory>
#include <string>

#include <glm.hpp>

namespace se {
class ComputeShader;
namespace gi {

class SplitCascades;
class VoxelLighting;

class ReferenceViews {
   public:
    static constexpr int kTrueShapes = 34;  // rays through the exact shapes, the voxels' light where they end: off the truth, that light is wrong
    static constexpr int kVoxelRays  = 35;  // rays through the voxels, as the GI's: off 34, the voxels' shape is wrong
    // The same rays, those alone that go past where a cascade begins (StageViews' 28, 27, 26 should have these):
    static constexpr int kPastFirst  = 36;
    static constexpr int kPastSecond = 37;
    static constexpr int kPastThird  = 38;
    // Shares of the half sphere by the cosine, no light. 39: red the way to the sky that the voxels shut, green the whole
    // way to the sky by the shapes, blue what the voxels leave open and the shapes do not. 40: red a surface met that no
    // voxel holds, green one met over a voxel and a half off, blue a ray that came out through a surface's back.
    static constexpr int kOpening  = 39;
    static constexpr int kMisses   = 40;
    static constexpr int kCutRays  = 41;  // 35, no ray brighter than the probes let one be: off 35, that limit takes light

    static bool Has(int view) { return view >= kTrueShapes && view <= kCutRays; }
    static bool IsLight(int view) { return (view >= kTrueShapes && view <= kPastThird) || view == kCutRays; }

    struct Inputs {
        uint32_t  Depth = 0, Normal = 0, Out = 0;  // Out: rgba16f
        uint32_t  Sky = 0;                         // as the probes had it
        float     SkyLod = 0.0f, SkyScale = 1.0f, MaxDistance = 200.0f, MaxRay = 10.0f, PixelScale = 0.0f;
        glm::mat4 InvViewProj{1.0f};
        int       Width = 0, Height = 0;
    };
    // common: as SplitCascades::Init. False: the view needs what this frame has not (voxels, cascades, exact shapes).
    bool Draw(int view, const Inputs& in, const std::string& common, const VoxelLighting* voxels, const SplitCascades* cascades);

    static constexpr int kRays = 16384;  // a tile: a window that is 1/150 of the half sphere is met by 109

   private:
    std::shared_ptr<ComputeShader> shader_;
};

}  // namespace gi
}  // namespace se
