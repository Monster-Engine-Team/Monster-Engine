#pragma once
// The light that comes to the air from all round, for the haze and for what hangs in it.
//
// It is worked out at points fixed in the world, in nested grids round the eye (an irradiance volume, Greger et al.
// 1998, kept in clipmaps, Losasso and Hoppe 2004): only at those that some air in view is blended from, a budget of
// them a frame, each with rays through the lit voxels all round it. A point keeps the first three
// bands of its light, and gathers them over its visits: it does not move with the eye, so nothing is reprojected.
// Then each cell of a volume laid out before the eye takes the points round it, less those behind a wall.
#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {
class ComputeShader;
class GpuMarks;
namespace gi {
class VoxelLighting;

struct AirLightConfig {
    int   Columns = 48, Rows = 27, Slices = 48;  // cells of the volume before the eye
    float FirstDepth = 2.65f;                    // m: a slice at the eye is FirstDepth * growth / Slices thick (0.2 m)
    float Far        = 80.0f;                    // m: the haze's stepped 70 m, and the last 15 % fade
    int   Grids      = 6;                        // of points; the last reaches past Far
    int   Across     = 32;                       // points along a grid's side
    float Spacing    = 0.25f;                    // m between the finest grid's points: a voxel
    int   Budget     = 256;                      // points traced a frame in the long run, 64 rays each
    int   Visits     = 32;                       // that a point's light is the mean of
    float NearReach  = 4.0f;                     // m that rays meet surfaces as they are, not as their voxels: all the way was no closer
    float Reach      = 200.0f;                   // m a ray goes
    float SkyBlur    = 0.35f;                    // share of the sky's mips: a lobe as wide as a ray's part of the sphere
    int   Truth      = 0;                        // frames until brute force takes over, summed from then on, for pictures to compare with (0: never)
    static AirLightConfig FromEnvironment();     // SE_AIR_*
};

class AirLight {
   public:
    struct Frame {
        int       Width = 0, Height = 0;
        uint32_t  Depth = 0;  // hardware depth
        glm::mat4 View{1.0f}, Projection{1.0f};
        uint32_t  Sky     = 0;  // prefiltered cube (0: black)
        float     SkyMips = 0.0f, SkyScale = 1.0f;
        float     HistoryScale = 1.0f;  // this frame's exposure over the last's
        float     Forward      = 0.0f;  // how much the air scatters forwards (Henyey and Greenstein's g)
    };
    // The volume, for its readers (include/air_volume_read.glsl).
    struct Volume {
        uint32_t  Red = 0, Green = 0, Blue = 0, Second = 0, SecondYz = 0;  // in the order of the readers' units, from 43 on
        uint32_t  ToEye = 0;
        glm::mat4 ViewProj{1.0f};
        glm::vec3 Slices{1.0f};
    };

    AirLight();
    ~AirLight();
    AirLight(const AirLight&)            = delete;
    AirLight& operator=(const AirLight&) = delete;

    // Whether SE_AIR_LIGHT asks for this volume in place of FogGiVolume.
    static bool Asked();

    // What the air in view needs traced. The rays: Trace, at any time before Finish, beside others' that only read the voxels.
    void Begin(const Frame& frame, const VoxelLighting& voxels);
    void Trace(const VoxelLighting& voxels);
    bool Finish(const VoxelLighting& voxels);  // true: Get() has this frame's light
    void Reset();                              // no history from here on
    void Shutdown();

    const Volume& Get() const { return volume_; }
    const Frame&  Last() const { return frame_; }
    float         Far() const { return config_.Far; }
    GpuMarks*     Marks = nullptr;

   private:
    bool Ready();
    bool MakeShaders();
    void MakeStorage();
    void ClearPoints();
    void FindDeep(const Frame& frame);
    void FindHidden(const VoxelLighting& voxels);
    void FillWithTruth(const VoxelLighting& voxels);
    void SetRays(ComputeShader& shader, const VoxelLighting& voxels) const;
    void SetPoints(ComputeShader& shader) const;
    void SetCells(ComputeShader& shader) const;
    void Mark(const char* name) const;

    AirLightConfig config_;
    Frame          frame_;
    Volume         volume_;
    glm::vec3      eye_{0.0f};
    int            frameNumber_ = 0;
    uint32_t       epoch_       = 0;     // 1..3, another after each Reset: what the points held before has another name
    float          exposed_     = 1.0f;  // this frame's exposure over that of the first since Reset
    bool           failed_ = false, traced_ = false, clear_ = true;
    uint32_t       points_ = 0, jobs_ = 0, deep_ = 0, wide_ = 0, hidden_ = 0, truthSum_ = 0;
    int            truthFrames_ = 0;

    std::shared_ptr<ComputeShader> deepest_, widen_, ask_, choose_, order_, trace_, hide_, fill_, truth_;
};

}  // namespace gi
}  // namespace se
