#pragma once
// The light that comes from round about to the air itself, for the fog to scatter: a grid fixed to
// the view. Lumen's translucency volume as its volumetric fog reads it
// (LumenTranslucencyVolumeLighting.cpp / .usf, VolumetricFog.usf: the design and its numbers, the code
// our own), pass by pass:
//   - Cells CellPixels wide on the screen and Slices deep, from Near to Far ahead of the eye, each
//     slice further by the same ratio. A cell's point is moved about in the cell each frame (Halton
//     2, 3, 5: FrameJitterOffset) and, where the scene's surface lies within a slice behind it, drawn
//     back to DepthOffset slices in front of that surface (GridCenterOffsetFromDepthBuffer). A cell
//     wholly behind what the screen shows is left out (IsFroxelVisible).
//   - The cells that are seen mark the probes of the volume's own radiance cache (a gi::RadianceCache
//     of 24^3 cells a clipmap and 8 x 8 texels a probe).
//   - 3 x 3 rays a cell over the sphere (their places in the texels one of 8 in turn), through the
//     lit voxels as far as the cache's probes take over, then the cache; without it the voxels all
//     the way, then the sky. No ray brighter than MaxRayIntensity.
//   - Each ray mixed with the same ray of the cells either side: 7 cells along x, then y, then the
//     slices (a Gaussian of SpatialDeviation cells).
//   - The 9 rays as two bands of spherical harmonics: the ambient band's three colours in one texture,
//     the three directional coefficients, weighed over the colours by their luminance, in another.
//   - Mixed with what each cell's place held last frame, HistoryWeight of it (Lumen's
//     TranslucencyGIVolumeHistory). Unreal's volumetric fog reads the volume before this and keeps 0.9
//     of its own scattering volume instead; our fog is marched a pixel at a time and keeps only a
//     picture, held to the pixels round it, which lets a change of the whole volume through: so it
//     reads the kept volume (without the four times Lumen brightens that one by for translucent
//     surfaces).
#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {
class ComputeShader;
class GpuMarks;
namespace gi {
class VoxelLighting;
class RadianceCache;

struct FogGiConfig {
    int   CellPixels       = 32;     // r.Lumen.TranslucencyVolume.GridPixelSize
    int   Slices           = 32;
    float Near             = 0.5f;   // m
    float Far              = 80.0f;  // m (.EndDistanceFromCamera 8000)
    float MaxRayIntensity  = 20.0f;  // .MaxRayIntensity (pre-exposed)
    float MaxDistance      = 200.0f; // m a ray goes before it sees the sky
    float DepthOffset      = 0.5f;   // slices (.GridCenterOffsetFromDepthBuffer)
    float DepthOffsetReach = 1.0f;   // slices (.OffsetThresholdToAcceptDepthBufferOffset)
    int   SpatialSamples   = 3;      // cells each side (.SpatialFilter.SampleCount)
    float SpatialDeviation = 5.0f;   // cells (.SpatialFilter.StandardDeviation)
    bool  SpatialFilter    = true;   // .SpatialFilter
    float HistoryWeight    = 0.9f;   // .Temporal.HistoryWeight
    bool  RadianceCache    = false;  // .RadianceCache (on there; here to tell which of its probes each cell sees took 0.8 ms in a forest, and the rays all the way took 0.03 ms more)
};

struct FogGiFrame {
    int       Width = 0, Height = 0;
    uint32_t  Depth = 0;  // the scene's depth buffer
    glm::mat4 View{1.0f}, Projection{1.0f};
    uint32_t  Sky = 0;  // a cube (0: none)
    float     SkyLod = 0.0f, SkyScale = 1.0f, HistoryScale = 1.0f;  // HistoryScale: this frame's pre-exposure over the last's
};

class FogGiVolume {
   public:
    // Where Update marks its passes' GPU time (SceneRenderer::GiMarks), or none.
    GpuMarks* Marks = nullptr;
    FogGiVolume();
    ~FogGiVolume();
    FogGiVolume(const FogGiVolume&)            = delete;
    FogGiVolume& operator=(const FogGiVolume&) = delete;

    // A frame's update in three parts, voxels ready: the cells and the cache's probes to trace, those probes'
    // rays (nothing waits for them here, vkgl::Overlap), and the rest. False: not ready to be read.
    bool Begin(const FogGiFrame& in, const VoxelLighting& voxels);
    void TraceCache(const VoxelLighting& voxels);
    bool Finish(const VoxelLighting& voxels);
    void Shutdown();
    void Reset();  // (its history and its cache's probes: after a cut)

    // What a shader needs to read it. A point p: clip = ViewProj * p, uv = clip.xy / clip.w / 2 + 0.5,
    // the slice log(clip.w / Near) / log(Far / Near). Ambient: the harmonics' first band (rgb).
    // Directional: the second band's y, z, x coefficients, each weighed over the three colours by their
    // luminance; a colour's own is that times ambient / luminance(ambient) (Lumen's
    // GetTranslucencyGIVolumeLighting). The light scattered towards the eye along a way v by a phase of
    // anisotropy g: ambient + g (y v.y + z v.z + x v.x) for each colour, none below zero
    // (VolumetricFog.usf's RotatedHGZonalHarmonic).
    uint32_t         GetAmbientTexture() const { return gi0_[cur_]; }
    uint32_t         GetDirectionalTexture() const { return gi1_[cur_]; }
    const glm::mat4& ViewProj() const { return viewProj_; }
    glm::vec2        Range() const { return {config_.Near, config_.Far}; }
    FogGiConfig&     Config() { return config_; }

   private:
    bool Init();
    void Common(ComputeShader& s) const;
    FogGiConfig config_;
    FogGiFrame  in_;
    std::shared_ptr<ComputeShader> far_, place_, trace_, traceDirect_, filter_, integrate_;
    std::unique_ptr<RadianceCache> cache_;
    uint32_t  farthest_ = 0, pos_ = 0, rays_[2] = {0, 0}, gi0_[2] = {0, 0}, gi1_[2] = {0, 0};
    int       gx_ = 0, gy_ = 0, gz_ = 0, cur_ = 0;
    uint32_t  frame_ = 0;
    bool      failed_ = false, valid_ = false, begun_ = false, cacheChosen_ = false;
    glm::mat4 viewProj_{1.0f}, wasViewProj_{1.0f};
};

}  // namespace gi
}  // namespace se
