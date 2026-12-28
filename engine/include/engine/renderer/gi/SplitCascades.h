#pragma once
// The light round each probe of a screen's grid, shared between probes by how far off it comes from
// (Split Radiance Cascades: Freeman, Sannikov and Pitt-Francis 2026; the code our own).
//
// Light from near by changes from one probe to the next, but comes from few directions' worth of
// things; light from far off is nearly the same for probes side by side, but fine in its directions. So
// cascade c has a probe for each block of 2^c probes a side, with (8 * 2^c)^2 directions, and answers for
// what is met between First * 4^(c - 1) and First * 4^c probe spacings (the last: to the end).
//
// The split: no cascade has rays of its own. Each probe of the grid sends one ray for each of its 8 x 8
// octahedral directions, all the way, and the ray counts in every cascade, in the one of its finer
// directions it goes along: over a block of 2^c probes a side the rays cover each of the cascade's
// directions once (RaysGlsl: splitFine and splitProbe, one the other's inverse). From the last cascade
// down, four directions at a time: a ray that met something within its cascade has that light; one that
// went on takes what the next cascade holds that way, of the four blocks round its own. So a probe's far
// light is what thousands of rays saw, for 64 of its own.
//
// The first cascade's light, which holds all the others', is kept from frame to frame (Kept).
//
// Probes on a screen do not all lie on one surface: a block stands for the surface most of its
// probes lie on, the others are left out of it, and a block or a probe takes nothing from one off its own
// plane by more than PlaneShare of where that one's stretch begins (then what is seen from the two
// differs), unless it is as near as NearShare of that, as the wall and the ceiling are along a corner.
// Where nothing round it is to be had, a ray's own light all the way stands.
#include <cstdint>
#include <memory>
#include <string>

#include <glm.hpp>

namespace se {
class ComputeShader;
class GpuMarks;
namespace gi {

class VoxelLighting;

struct SplitCascadesConfig {
    float First      = 1.6f;   // probe spacings, where the first cascade ends
    float PlaneShare = 0.25f;
    float NearShare  = 1.0f;   // ... or, on any surface, how far from it (of the same)
    int   Every      = 2;      // frames in which all of a probe's directions are traced: 1 or 2 (half of them a frame)
    bool  RestShare  = true;   // a direction whose ray rests has the next cascade's light meanwhile
    int   Far        = 2;      // one in how many of those goes past the third cascade (1 or 2)
    int   Kept       = 32;     // frames of the first cascade's light kept (0: none)
    bool  Follow     = true;   // where a door or a lamp moves, the history changes by as much as the voxels' light did
    int   FollowReach = 6;     // ... told from this many blocks of 2 x 2 probes round each
};

class SplitCascades {
   public:
    static constexpr int kTop = 3, kTile = 8;  // the last cascade; probes a side of its blocks: the grid is made of whole ones

    SplitCascades();
    ~SplitCascades();
    SplitCascades(const SplitCascades&)            = delete;
    SplitCascades& operator=(const SplitCascades&) = delete;

    // common: GLSL with uFrame, pcg, octDir, rayJitter, spLum and shBasis (ScreenProbeGather's).
    bool Init(const std::string& common);
    void Shutdown();

    // GLSL, after `common`: bool splitRests(probe, cell): the direction is not traced this frame;
    // vec3 splitDir(probe, cell): where its ray goes; int splitCascade(t, ahead): the cascade that answers
    // for a hit at t metres from a probe `ahead` metres before the eye.
    static const char* RaysGlsl();
    struct Frame {
        uint32_t ProbePos = 0, ProbeNormal = 0;  // the probes: place and depth ahead (0: none), normal
        uint32_t Rays = 0, Moving = 0, Source = 0;  // written by the trace: each ray's light and distance (0: none); 1, 0.5, 0: changing light; where from
        int      Across = 0, Down = 0;           // the grid, both of whole blocks of kTile
        int      Rows   = 0;                     // with the rows under it of probes that stand alone: in no block
        uint32_t ProbeScreen = 0;                // the pixel each stands on, for those
        glm::ivec2 Jitter{0};                    // how far the grid's tiles are moved, pixels
        int      Tile    = 8;                    // pixels from one probe to the next
        float    Spacing = 0.0f;                 // the same in metres at 1 m before the eye
        uint32_t Turn    = 0;                    // uFrame
        uint32_t   Moved = 0;                    // how far each pixel's surface went since the last frame (m)
        glm::ivec2 Screen{0};
        glm::mat4  PrevViewProj{1.0f};
        float      HistoryScale = 1.0f, FastFraction = 0.1f, MaxFast = 0.9f;  // (as ScreenProbeConfig's)
        bool       HistoryValid = false, CutSwitched = true;
        const VoxelLighting* Voxels = nullptr;   // what the trace reads (null: the screen alone)
    };
    // This frame's rays into a list (SplitRays, buffer 5: args, count, list, each a probe x | y << 10 | direction << 20),
    // and what has none cleared; then the trace's own shader, bound, with 64 rays a group.
    bool Choose(const Frame& in);
    void DispatchRays() const;
    void Bind(ComputeShader& shader, const Frame& in) const;
    // The probes' light by direction (rgba16f, 8 x 8 texels a probe) and as nine harmonics (3 x 3).
    bool Execute(const Frame& in, uint32_t lightOut, uint32_t harmonicsOut);

    // What each of the frame's rays read, for the next to read again (rg32ui, image 3 of the trace; splitNote in
    // the trace's GLSL): the voxel, 7 bits an axis, its side (7: none, light that stays), level, whether it is past
    // the first cascade's beginning, and how squarely the ray left its surface (1..31; 0: no ray); its light, packed.
    uint32_t ReadTexture() const { return read_; }
    // By how much the last frame's light has changed, a texel a block of 2 x 2 probes of the last frame (0: not
    // known, nothing moves), as a share over one; and where those blocks were. After Execute.
    uint32_t TurnTexture() const { return turned_ ? turn_ : 0; }
    uint32_t LastPlaces() const { return place_[1 - cur_]; }

    // For the debug views (StageViews): each cascade's blocks as this frame's rays filled them and the first with its history
    // (0: none yet), the GLSL to find a probe's or a pixel's block in them, and its uniforms (4 texture units from `unit` on).
    uint32_t           Blocks(int cascade) const { return historyValid_ ? fours_[cascade] : 0; }
    uint32_t           Kept() const { return kept_[cur_]; }
    static std::string BlocksGlsl();
    void               BindBlocks(ComputeShader& shader, int unit) const;
    void               BindLast(ComputeShader& shader) const { Bind(shader, last_); }  // RaysGlsl's own, as the last frame had them

    SplitCascadesConfig&       Config() { return config_; }
    const SplitCascadesConfig& Config() const { return config_; }
    GpuMarks*                  Marks = nullptr;

   private:
    void Resize(int across, int down, int rows);
    void Destroy();
    void Begin(ComputeShader& shader, const Frame& in) const;

    SplitCascadesConfig            config_;
    Frame                          last_;  // Execute's
    int                            across_ = 0, down_ = 0, rows_ = 0, cur_ = 0;
    bool                           historyValid_ = false, noted_ = false, turned_ = false;
    uint32_t                       listBuf_ = 0, kept_[2] = {0, 0}, place_[2] = {0, 0};
    uint32_t                       stands_ = 0, fours_[kTop + 1] = {0, 0, 0, 0};
    uint32_t                       read_ = 0, reread_[2] = {0, 0}, turn_ = 0;
    std::shared_ptr<ComputeShader> again_, find_, choose_, stand_, join_, settle_, resolve_;
};

}  // namespace gi
}  // namespace se
