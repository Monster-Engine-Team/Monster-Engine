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
#include <functional>
#include <memory>

#include <glm.hpp>

#include "engine/renderer/GpuMarks.h"
#include "engine/renderer/gi/MirrorRays.h"
#include "engine/renderer/gi/ReferenceViews.h"
#include "engine/renderer/gi/ShortRangeAo.h"
#include "engine/renderer/gi/StageViews.h"

namespace se {
class ComputeShader;
namespace gi {
class VoxelLighting;
class RadianceCache;
class SplitCascades;
class WorldCascades;
struct SplitCascadesConfig;
}

struct ScreenProbeConfig {
    // The probes' light by split radiance cascades (gi::SplitCascades), in place of steps 2 to 4 above: a
    // probe every SplitTile pixels, whose rays share their light with the probes round about by how far
    // off it comes from. No importance sampling, radiance cache nor filter between probes: Importance,
    // RadianceCache, SpatialPasses, FilterAngle and TileSize are for the gather without them.
    bool  WorldBounce     = true;  // a second grid of them where their rays land, which gives the voxels the light of the further bounces
    bool  WorldMirror     = true;  // a ray a pixel for what the smooth surfaces mirror
    bool  World           = false;  // the light from probes that stand in the world (gi::WorldCascades), not on the screen
    bool  Split           = true;
    int   SplitTile = 10;
    int   TileSize        = 16;     // pixels a probe (r.Lumen.ScreenProbeGather.DownsampleFactor)
    int   ScreenSteps     = 32;     // depth tests along a ray on the screen
    float ScreenFraction  = 0.2f;   // how far along the screen a ray goes (MaxScreenTraceFraction)
    float Thickness       = 0.02f;  // how far behind what is shown a ray still meets it, of its depth
    float MaxDistance     = 200.0f; // m a ray goes before it sees the sky
    float MaxRayIntensity = 10.0f;  // pre-exposed
    int   SpatialPasses   = 3;
    // Degrees: a ray takes of the next probe's light less the further apart the two hits are seen, none
    // from here on (Lumen's SpatialFilterMaxRadianceHitAngle is 10). At 10 a lamp near a wall kept its
    // probes from sharing: along the ceiling beside one the wall had blotches of 1.2 %, 0.5 % at 25, the
    // light at the feet the same to 0.4 %; past 60 the corners of a room go 5 % too light.
    float FilterAngle     = 25.0f;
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
    // How far a ray that meets the voxels counts as one that meets the meshes in Lumen, whose hits are
    // judged by their speed against the probe's (r.Lumen.TraceMeshSDFs.TraceDistance, 1.8 m); the
    // voxels hold what stands still, so there it is the probe's own speed. 0: voxel hits never change.
    float MeshReach    = 1.8f;
    float FastFraction = 0.1f;
    // Lumen's MaxFastUpdateModeAmount, 0.9: a history of one frame, with the light's own temporal
    // resolve after it (SceneRenderer::SetTemporalResolve; each pixel then takes one probe at random,
    // StochasticInterpolation). It was 0.5, chosen in the Bistro's GI view with the eye still, by how
    // much of the light trembles from frame to frame (still / a torch turning / a body walking) and
    // how much of a torch's old light is left 0.02 s after it stops:
    //   no fast update, no resolve   0.58 / 0.55 / 0.63 %   67 %
    //   0.9, no resolve              0.56 / 1.10 / 1.76 %   35 %
    //   0.5, no resolve              0.55 / 0.54 / 0.82 %   42 %
    //   0.9 and the resolve          0.17 / 0.55 / 0.81 %   38 %
    //   0.5 and the resolve          0.17 / 0.29 / 0.45 %   44 %
    // But then a probe on a moving body hardly ever counted its light as changing (MeshReach), and
    // with both a body running out of a shade carried its light along: inside its outline, against
    // the same moment held still, 7.3 % off and 4.8 % darker (standing 1.7 %). With MeshReach and 0.5,
    // 6.0 % and 3.0 %; with 0.9, 4.1 % and 0.4 %, the world round the body as steady (1.35 % of the
    // picture's light either way), the torch turning a little less steady (a step a frame of 1.03
    // against 0.87 of the beam alone) and its old light 0.45 % off where it had been 0.81 %
    // (game's render_checks trail_body and torch_gi).
    float MaxFast      = 0.9f;
    // Where the light is from a lamp switched on or off (Inputs::MovedLamps moved by 1e4 m or more) the
    // history is cut by the same share with no frame kept at the most: false, as a lamp that moved.
    bool CutSwitched = true;
    // A pixel's history is lost where the depth there differs from the one expected by more than
    // this of it, raised at grazing angles by 1 / cos and by a random 0.5 to 1.5 each pixel and frame
    // (r.Lumen.ScreenProbeGather.Temporal.DistanceThreshold and Lumen's use of it).
    float HistoryDistance = 0.01f;
    // A ray that meets something on the screen takes its light from the last picture only if what was
    // seen there was as far off as it should have been: 1 / m (r.Lumen.ScreenProbeGather.ScreenTraces.
    // HistoryDepthTestRelativeThickness, 0.005 of a depth buffer that is 0.1 m over the distance).
    float HistoryDepth = 0.05f;
    // A pixel with no history begins from the light its surface had round about it, not from one
    // frame's (off: for checks only). Lumen begins from the one frame and leaves the rest to TSR; its
    // MegaLights widens the filter there instead (r.MegaLights.Spatial.MaxDisocclusionFrames).
    bool  Borrow = true;
    // ... and from this frame's light on the same surface up to 72 pixels round, counted as so many frames. 0: not.
    float RoundFrames = 4.0f;
    // m along a ray: from there a voxel full of leaves or small things stops it as it is (voxClump). 0: never.
    float ClumpFrom = 2.0f;
    bool  Voxels = true;   // trace the voxels where the screen gives up (off: the sky there)
    bool  Jitter = true;   // move the probes and their rays each frame (off: for checks only)
    // Rays by the BRDF and last frame's light (r.Lumen.ScreenProbeGather.ImportanceSample), none where
    // the BRDF gives less than MinPdf (ImportanceSample.MinPDFToTrace).
    bool  Importance = true;
    float MinPdf     = 0.1f;
    // A ray that meets the voxels reads their light over its cone's width there, from the level
    // whose voxels are that wide (Lumen samples its surface cache at the cone's footprint).
    bool  ConeFootprint = true;
    // A voxel stops a ray only where the ray comes at the front of a surface in it, inside that
    // surface's edges (gi::VoxelLighting::NearGlsl; Lumen traces the meshes' own distance fields near
    // the probe). Off, a thing is as big as the voxels it touches.
    bool  NearPlanes = true;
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
    // Each pixel's against that of the probes its light is from: their rays have already met what is near them.
    bool  ShortAoToProbes = true;
    // Each pixel takes one of the four probes round it, picked by its weight, not their mix
    // (r.Lumen.ScreenProbeGather.StochasticInterpolation): for when the picture is resolved over time
    // after (SceneRenderer::SetTemporalResolve); the renderer sets it with that.
    bool  StochasticInterpolation = false;
    // Probes of their own where the grid's four do not lie on a pixel's surface (a railing, a leaf, an
    // edge): Lumen's adaptive probes, eight places tried a tile, up to half as many as the grid has
    // (r.Lumen.ScreenProbeGather.AdaptiveProbeAllocationFraction 0.5), found again by each pixel in
    // its corners' tiles.
    bool  AdaptiveProbes = true;
    // For checks, a picture to hold the gather against: each pixel's light from rays of its own through the
    // voxels and to the sky, none on the screen, none shared, the mean of the last few hundred frames in which the eye stood still.
    bool  Reference = false;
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
    // colour; black: none; magenta: not a number; red: no normal);
    // 11 the trail: what was uncovered in the last 32 frames against the same surface beside it that
    // was not (red: brighter, blue: darker, by 20 % or more; all the rest grey);
    // 12 the history lost this frame (orange: begun from the light round it, red: from this frame
    // alone) and since when (yellow, to black once it is whole), and what moves by itself (blue).
    // The passes in between, in view 1's units, each what the frame computed: 13 the rays as traced (the composite
    // pass's texels of the grid probe nearest each pixel on the screen, gathered for the pixel's normal with the weights the
    // integrate pass gives them: the harmonics' cosine; a plain mean over the sphere would be half of view
    // 1's under even light); 14 the same after the spatial filter; 15 each pixel's light as integrated, before
    // the short range AO and the history. (1 is after the history and, with it on, the light's temporal
    // resolve.) 16 how uneven that probe's rays are: the brightest over their mean, from 1 (black) by 4
    // (blue) and 16 (green) to 64 (red: all the light in one of the 64), the number itself in alpha.
    // 17 six at once, each a third as wide: 2, 13, 14 over 15, 1, 5.
    // The world probes' cache (gi::RadianceCache), as this frame's update left it: 18 the light it holds for the
    // surface under each pixel, 19 how old that light is (green fresh, yellow a round of its schedule, red
    // older, magenta where probes are missing), 20 its atlas, a probe a tile. With the cache off: the picture.
    // 21 to 33 the passes one by one: gi::StageViews; 34 to 41 what each should have come to: gi::ReferenceViews.
    // Drawn over the finished picture (DrawView): what is gathered does not know of them.
    int DebugView = 0;
    // Keeps the composite pass's texels, which the filter writes over, for views 13, 16 and 17 to be drawn after the
    // frame (SceneRenderer::DrawProbeViews). DebugView at one of them keeps them by itself.
    bool KeepTraced = false;
};

class ScreenProbeGather {
   public:
    struct Inputs {
        uint32_t  Depth = 0, Normal = 0;  // this frame's (G-buffer; normals in world space)
        uint32_t  Moved = 0;              // how far each pixel's surface went since the last frame (m, world space)
        uint32_t  History = 0;            // the last frame's picture, before the lens
        float     HistoryScale = 1.0f;    // this frame's pre-exposure over the history's
        uint32_t  Sky = 0;                // a cube of the sky's light (0: none)
        float     SkyLod = 0.0f, SkyScale = 1.0f, SkyMips = 0.0f;  // SkyMips: the lod of the roughest surface's sky
        glm::mat4 View{1.0f}, Projection{1.0f}, PrevViewProj{1.0f};
        // The lamps that moved since the last frame, each as it was and as it is: place and range;
        // the way it points and its cone's cosine (w -2: all round); x m and y radians it moved.
        struct MovedLamp {
            glm::vec4 PosRange{0.0f}, DirCone{0.0f, 0.0f, 0.0f, -2.0f}, By{0.0f};
        };
        MovedLamp MovedLamps[8];
        int       MovedCount = 0;
        std::function<void()> Beside;  // sends rays that only read what the probes' read, to run beside those
    };
    ScreenProbeGather();
    ~ScreenProbeGather();
    ScreenProbeGather(const ScreenProbeGather&)            = delete;
    ScreenProbeGather& operator=(const ScreenProbeGather&) = delete;

    // The irradiance / pi of this frame, in GetTexture (alpha: the short range AO). voxels: null, or
    // ready (Bind is called).
    bool     Execute(int width, int height, const Inputs& in, const gi::VoxelLighting* voxels);
    void     Shutdown();
    uint32_t GetTexture() const { return history_[cur_]; }
    // Config().DebugView drawn over the finished picture, as a texture (0: none to draw). in: as Execute
    // had it; gi: the light as the surfaces were given it; age: the
    // frames each pixel has been in sight for, in green (TemporalResolve::GetMemory; 0: not known). After the picture is kept for the next
    // frame: the rays read that one as light, and a view in it would be gathered as if it were.
    // view: another one than Config().DebugView (0: that), of the same frame; for the voxels' views it needs voxels.
    uint32_t DrawView(const Inputs& in, uint32_t picture, uint32_t gi, uint32_t age, int view = 0, const gi::VoxelLighting* voxels = nullptr);
    // Whether a view shows light (shown as the picture is: exposed) and not a colour that stands for something.
    static bool ViewIsLight(int view) { return view == 1 || view == 2 || view == 5 || (view >= 13 && view <= 15) || view == kViewGrid || view == 18 || view == 20 || gi::StageViews::IsLight(view) || gi::ReferenceViews::IsLight(view); }
    static constexpr int kViewGrid = 17, kViewLast = gi::ReferenceViews::kCutRays;
    // The probes' light along the way each pixel's surface mirrors the eye (irradiance / pi about
    // that way): what a rough surface reflects (Lumen's RoughSpecularIndirect, its
    // ROUGH_SPECULAR_ALONG_REFLECTION_DIRECTION path).
    uint32_t GetSpecularTexture() const { return spec_[cur_]; }
    // The probes' texels (rgb: the light, a: the nearest hit; 0: no ray), probes * 8 a side; after the
    // spatial passes.
    uint32_t GetRayTexture() const { return rays_[finalRays_]; }
    ScreenProbeConfig&       Config() { return config_; }
    const ScreenProbeConfig& Config() const { return config_; }
    // Where each pass's GPU time is marked (SceneRenderer::GiMarks), or none.
    GpuMarks* Marks = nullptr;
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
    gi::SplitCascades& Cascades();  // (made the first time it is asked for)
    gi::WorldCascades& World();     // (so is this)
    void GiveVoxels(gi::VoxelLighting& voxels);  // before their Update: the light the second grid has for them

   private:
    bool Init();
    void Resize(int width, int height);
    void Destroy();
    int  Tile() const { return config_.Split ? (config_.SplitTile > 4 ? config_.SplitTile : 4) : (config_.TileSize > 4 ? config_.TileSize : 4); }
    bool GatherWorld(const Inputs& in, const gi::VoxelLighting& voxels);
    void TraceShortAo(const Inputs& in);
    void GatherProbes(const Inputs& in, const gi::VoxelLighting* voxels, uint32_t jitterFrame);
    void DrawReference(const Inputs& in, const gi::VoxelLighting& voxels);  // over GetTexture
    static void BindHits(ComputeShader& shader, const gi::VoxelLighting& voxels);  // what kWorldMeets lights a hit by
    std::shared_ptr<ComputeShader> referenceWorld_;
    void DrawVoxels(const Inputs& in, const gi::VoxelLighting& voxels, int view, bool count);
    bool DrawCache(const Inputs& in, int view);  // views 18 to 20 into view_ (false: no cache this frame)

    ScreenProbeConfig config_;
    bool              ready_ = false, historyValid_ = false;
    bool              split_ = false;  // what the textures were made for
    int               tile_ = 0;
    uint32_t          truth_ = 0;      // Reference's sums
    glm::mat4         truthView_{0.0f};
    int               totalY_ = 0;  // the grid's rows and the adaptive probes' under them
    uint32_t          probeScreen_ = 0, tileHeader_ = 0, tileList_ = 0, placeMask_ = 0, adaptiveBuffer_ = 0;
    int               width_ = 0, height_ = 0, probesX_ = 0, probesY_ = 0, cur_ = 0, finalRays_ = 1, pos_ = 0;
    uint32_t          frame_ = 0, statsBuffer_ = 0, lastJitter_ = 0;
    int               cacheHurry_ = 0;        // frames the world probes are still traced fast for
    bool              probeHistory_ = false;  // rays_[finalRays_] and probePos_[1 - pos_] hold last frame's
    Stats             stats_;
    // rays_[0] the traced rays; 1 to 3 the texels, in turn (one kept for the next frame's sampling).
    uint32_t          probePos_[2] = {0, 0}, probeNormal_ = 0, rayInfo_ = 0, rays_[4] = {0, 0, 0, 0}, sh_ = 0, now_ = 0, history_[2] = {0, 0}, geo_[2] = {0, 0};
    uint32_t          source_ = 0, debug_ = 0, view_ = 0, viewOut_ = 0, traced_ = 0;  // each ray's source; the temporal pass's numbers; the voxels' views; the view drawn; the texels before the filter (KeepTraced)
    uint32_t          aoShown_ = 0, frames_[2] = {0, 0}, moving_ = 0, probeMoving_ = 0, specNow_ = 0, near_[2] = {0, 0}, spec_[2] = {0, 0};  // moving_: 1 where a ray's light is changing; probeMoving_: each probe's share of such rays
    std::unique_ptr<gi::RadianceCache> cache_;
    std::unique_ptr<gi::SplitCascades> cascades_;
    gi::StageViews                     stages_;
    gi::ReferenceViews                 references_;
    uint32_t                           skyWas_ = 0;  // the last frame's sky, for the reference views
    float                              skyLodWas_ = 0.0f, skyScaleWas_ = 1.0f;
    std::unique_ptr<gi::WorldCascades> world_;
    const gi::VoxelLighting*           worldVoxels_ = nullptr;  // this frame's, while the probes ask what stands between them
    float                              worldScale_ = 1.0f;
    gi::ShortRangeAo                   shortAo_;
    gi::MirrorRays                     mirrors_;  // for the probes on the screen (those in the world: worldMirror_)
    std::shared_ptr<ComputeShader>     worldRays_, worldStarts_, worldPixels_, worldNear_, worldOn_, worldMirror_;
    bool                               worldKnown_ = false;  // the grid holds a frame's light
    int  nearCur_ = 0;
    std::shared_ptr<ComputeShader> place_, generate_, trace_, traceScreen_, traceSplit_, traceSplitScreen_, reference_, composite_, filter_, project_, integrate_, temporal_, surface_, cacheView_, gatherView_, movingShare_, mark_, spawn_;
};

}  // namespace se
