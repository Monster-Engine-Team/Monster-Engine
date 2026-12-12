#pragma once
// The light that comes to each point of the screen from all round (diffuse GI), gathered as
// Lumen's Screen Probe Gather gathers it (Unreal 5.7, LumenScreenProbeGather.cpp: the design and
// its numbers, the code our own):
//   1. a probe every 16 x 16 pixels, at a pixel of its tile that moves each frame (Hammersley);
//   2. 64 rays from each, one an octahedral texel (equal-area, its centre jittered), over the
//      half of the sphere its surface faces: first along the screen (the last frame's picture where
//      a ray meets what is shown), then through the voxels (gi::VoxelLighting) from where the
//      screen gave up, then the sky; no ray brighter than MaxRayIntensity;
//   3. three spatial passes, each ray mixed with the same ray of the 3 x 3 probes around (as far
//      as their depths and their hits agree: exp2(-1000 d^2), within 10 degrees);
//   4. each probe's light as third-order spherical harmonics;
//   5. each pixel the irradiance of the four probes around it, by their distance from its plane
//      (exp2(-200 d / depth)), for its normal, divided by pi (times the colour where it is drawn);
//   6. kept from frame to frame: each pixel mixes what it had (seen where it was last frame, if the
//      surface there is the same) with what it has now, 1 / (1 + n) of the new for n frames kept, up
//      to MaxFrames.
// The rays go where the probe's surface and last frame's light make them count (Lumen's structured
// importance sampling), and reach the probe's texels by a bilinear dither (its composite).
// Not yet: probes placed where the 16-pixel ones cannot stand in (Lumen's adaptive probes).
#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {
class ComputeShader;
namespace gi {
class VoxelLighting;
class RadianceCache;
}

struct ScreenProbeConfig {
    int   TileSize        = 16;     // pixels a probe (r.Lumen.ScreenProbeGather.DownsampleFactor)
    int   ScreenSteps     = 32;     // depth tests along a ray on the screen
    float ScreenFraction  = 0.2f;   // how far along the screen a ray goes (MaxScreenTraceFraction)
    float Thickness       = 0.02f;  // how far behind what is shown a ray still meets it, of its depth
    float MaxDistance     = 200.0f; // m a ray goes before it sees the sky
    float MaxRayIntensity = 10.0f;  // pre-exposed
    int   SpatialPasses   = 3;
    int   MaxFrames       = 10;
    // Where the light is changing the history is cut short (Lumen's fast update mode): a ray's light
    // is changing if it meets, on the screen, what moves at another speed than its probe by more than
    // MovingSpeed of the probe's depth a frame (skinned meshes: Temporal.RelativeSpeedDifferenceTo-
    // ConsiderLightingMoving), or, our own, if a lamp that moved lights what it meets (Inputs::Moved).
    // The history kept falls from MaxFrames by the share of a pixel's light that is changing over
    // FastFraction (FractionOfLightingMovingForFastUpdateMode), by no more than MaxFast of it.
    // Where a probe's light is changing its rays are also mixed with twelve probes round it, not four,
    // by their depths alone (Lumen: "increase spatial filtering when temporal filter will be reduced").
    bool  FastUpdate   = true;
    float MovingSpeed  = 0.005f;
    float FastFraction = 0.1f;
    // Lumen's MaxFastUpdateModeAmount is 0.9, a history of one frame, with TSR after it. Ours is 0.5,
    // with the light's own temporal resolve after it (SceneRenderer::SetTemporalResolve; each pixel
    // then takes one probe at random, StochasticInterpolation). Measured in the Bistro's GI view with
    // the eye still, how much of the light trembles from frame to frame (still / a torch turning / a
    // body walking) and how much of a torch's old light is left 0.02 s after it stops:
    //   no fast update, no resolve   0.58 / 0.55 / 0.63 %   67 %
    //   0.9, no resolve              0.56 / 1.10 / 1.76 %   35 %
    //   0.5, no resolve              0.55 / 0.54 / 0.82 %   42 %
    //   0.9 and the resolve          0.17 / 0.55 / 0.81 %   38 %
    //   0.5 and the resolve          0.17 / 0.29 / 0.45 %   44 %
    float MaxFast      = 0.5f;
    // A pixel's history is lost where the depth there differs from the one expected by more than
    // this of it, raised at grazing angles by 1 / cos and by a random 0.5 to 1.5 each pixel and frame
    // (r.Lumen.ScreenProbeGather.Temporal.DistanceThreshold and Lumen's use of it).
    float HistoryDistance = 0.01f;
    bool  Voxels = true;   // trace the voxels where the screen gives up (off: the sky there)
    bool  Jitter = true;   // move the probes and their rays each frame (off: for checks only)
    // Rays by the BRDF and last frame's light (r.Lumen.ScreenProbeGather.ImportanceSample), none where
    // the BRDF gives less than MinPdf (ImportanceSample.MinPDFToTrace).
    bool  Importance = true;
    float MinPdf     = 0.1f;
    // A ray that meets the voxels reads their light over its cone's width there, from the level
    // whose voxels are that wide (Lumen samples its surface cache at the cone's footprint).
    bool  ConeFootprint = true;
    // How much of each pixel's sky the surfaces within two probe tiles of it on the screen hide
    // (Lumen's short range AO: a horizon search, SliceCount 2, StepsPerSlice 3, samples nearer the eye
    // than ShortAoReject of the depth let go), kept from frame to frame with the GI; in GetTexture's
    // alpha (1: none). Lumen puts it in place of the renderer's own SSAO.
    // Rays go a little way (a radiance cache cell's diagonal past its probes' TMin) and then take
    // the light along them from the world probes round their screen probe (gi::RadianceCache), where
    // all eight are traced (r.Lumen.ScreenProbeGather.RadianceCache).
    bool  RadianceCache = true;
    bool  ShortRangeAO  = true;
    float ShortAoReject = 0.3f;
    // Each pixel takes one of the four probes round it, picked by its weight, not their mix
    // (r.Lumen.ScreenProbeGather.StochasticInterpolation): for when the picture is resolved over time
    // after (SceneRenderer::SetTemporalResolve); the renderer sets it with that.
    bool  StochasticInterpolation = false;
    // Probes of their own where the grid's four do not lie on a pixel's surface (a railing, a leaf, an
    // edge): Lumen's adaptive probes, eight places tried a tile, up to half as many as the grid has
    // (r.Lumen.ScreenProbeGather.AdaptiveProbeAllocationFraction 0.5), found again by each pixel in
    // its corners' tiles.
    bool  AdaptiveProbes = true;
    bool  Stats  = false;  // count what the temporal pass keeps (LastStats; reads the GPU back)
    // 0 off; 1 the GI alone (irradiance / pi, as on white); 2 the voxels' light where each pixel's
    // surface is (the side facing the eye: Lumen's "Lumen Scene" view); 3 the voxels' colour there;
    // 4 the short range AO; 5 the GI times the short range AO; 6 which voxel level each surface is in
    // (green the finest, cyan, blue, violet; yellow: no voxel and it moves; red: no voxel and it
    // stands still; dark grey: outside every level; so are 2 and 3 where there is no voxel); 7 where
    // the rays of the probe nearest each pixel got their light (red the screen, green the voxels and
    // the world probes, blue the sky); 8 how much the light shown changed from the last frame's (black
    // none, red 10 %, yellow 20 % and over); 9 the history (green by the frames kept, blue by the fast
    // update, red where it was lost); 10 the surfaces the gather is given (the G-buffer's normal as a
    // colour; black: none; magenta: not a number; red: no normal). 2, 3 and 6 to 10 are drawn in place of the GI (Overlay), which
    // goes on being gathered and kept under them.
    int DebugView = 0;
};

class ScreenProbeGather {
   public:
    struct Inputs {
        uint32_t  Depth = 0, Normal = 0;  // this frame's (G-buffer; normals in world space)
        uint32_t  History = 0;            // the last frame's picture, before the lens
        float     HistoryScale = 1.0f;    // this frame's pre-exposure over the history's
        uint32_t  Sky = 0;                // a cube of the sky's light (0: none)
        float     SkyLod = 0.0f, SkyScale = 1.0f;
        glm::mat4 View{1.0f}, Projection{1.0f}, PrevViewProj{1.0f};
        // The lamps that moved since the last frame, each as it was and as it is: place and range;
        // the way it points and its cone's cosine (w -2: all round); x m and y radians it moved.
        struct MovedLamp {
            glm::vec4 PosRange{0.0f}, DirCone{0.0f, 0.0f, 0.0f, -2.0f}, By{0.0f};
        };
        MovedLamp Moved[8];
        int       MovedCount = 0;
    };
    ScreenProbeGather();
    ~ScreenProbeGather();
    ScreenProbeGather(const ScreenProbeGather&)            = delete;
    ScreenProbeGather& operator=(const ScreenProbeGather&) = delete;

    // The irradiance / pi of this frame, in GetTexture (alpha: the short range AO). voxels: null, or
    // ready (Bind is called).
    bool     Execute(int width, int height, const Inputs& in, const gi::VoxelLighting* voxels);
    void     Shutdown();
    uint32_t GetTexture() const { return overlay_ ? view_ : history_[cur_]; }
    // The last Execute drew a debug view (not the GI) into GetTexture: not to be resolved over time.
    bool     Overlay() const { return overlay_; }
    // The probes' light along the way each pixel's surface mirrors the eye (irradiance / pi about
    // that way): what a rough surface reflects (Lumen's RoughSpecularIndirect, its
    // ROUGH_SPECULAR_ALONG_REFLECTION_DIRECTION path).
    uint32_t GetSpecularTexture() const { return spec_[cur_]; }
    // The probes' texels (rgb: the light, a: the nearest hit; 0: no ray), probes * 8 a side; after the
    // spatial passes.
    uint32_t GetRayTexture() const { return rays_[finalRays_]; }
    ScreenProbeConfig&       Config() { return config_; }
    const ScreenProbeConfig& Config() const { return config_; }
    void                     ResetHistory() { historyValid_ = false; }
    // The last frame's counts (Config().Stats), as fractions of the pixels with a surface.
    struct Stats {
        uint32_t Pixels   = 0;
        float    Rejected = 0.0f;  // history lost
        float    Partial  = 0.0f;  // history lost at some of the four pixels it is read from
        float    NoPlane  = 0.0f;  // no probe round the pixel on its plane
        float    NowChange = 0.0f, ShownChange = 0.0f;  // sum |new - history| / sum history: gathered, shown
        float    Ao = 1.0f, AoNow = 1.0f;               // the mean short range AO: kept, this frame's
        uint32_t Adaptive = 0;                          // adaptive probes put this frame
        // Where the rays got their light, of the rays traced.
        float RaysScreen = 0.0f, RaysVoxels = 0.0f, RaysCache = 0.0f, RaysSky = 0.0f;
        float Moving       = 0.0f;  // pixels whose history is cut short (fast update)
        float MovingChange = 0.0f;  // their share of the change shown
        // Surfaces with a voxel; with none and standing still (a gap); with none and moving (meant).
        float HasVoxel = 0.0f, NoVoxelStill = 0.0f, NoVoxelMoving = 0.0f;
    };
    const Stats& LastStats() const { return stats_; }
    gi::RadianceCache* Cache() { return cache_.get(); }

   private:
    bool Init();
    void Resize(int width, int height);
    void Destroy();

    ScreenProbeConfig config_;
    bool              ready_ = false, historyValid_ = false, overlay_ = false;
    int               totalY_ = 0;  // the grid's rows and the adaptive probes' under them
    uint32_t          probeScreen_ = 0, tileHeader_ = 0, tileList_ = 0, placeMask_ = 0, adaptiveBuffer_ = 0;
    int               width_ = 0, height_ = 0, probesX_ = 0, probesY_ = 0, cur_ = 0, finalRays_ = 1, pos_ = 0;
    uint32_t          frame_ = 0, statsBuffer_ = 0, lastJitter_ = 0;
    int               cacheHurry_ = 0;        // frames the world probes are still traced fast for
    bool              probeHistory_ = false;  // rays_[finalRays_] and probePos_[1 - pos_] hold last frame's
    Stats             stats_;
    // rays_[0] the traced rays; 1 to 3 the texels, in turn (one kept for the next frame's sampling).
    uint32_t          probePos_[2] = {0, 0}, probeNormal_ = 0, rayInfo_ = 0, rays_[4] = {0, 0, 0, 0}, sh_ = 0, now_ = 0, history_[2] = {0, 0}, geo_[2] = {0, 0};
    uint32_t          source_ = 0, debug_ = 0, view_ = 0;  // each ray's source; the temporal pass's numbers; the debug view drawn
    uint32_t          aoNow_ = 0, frames_[2] = {0, 0}, moving_ = 0, probeMoving_ = 0, specNow_ = 0, spec_[2] = {0, 0};  // moving_: 1 where a ray's light is changing; probeMoving_: each probe's share of such rays
    std::unique_ptr<gi::RadianceCache> cache_;
    std::shared_ptr<ComputeShader> place_, generate_, trace_, traceScreen_, composite_, filter_, project_, shortAo_, integrate_, temporal_, surface_, gatherView_, movingShare_, mark_, spawn_;
};

}  // namespace se
