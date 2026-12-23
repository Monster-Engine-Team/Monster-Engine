#pragma once
// A square of texels glows on the ceiling of a closed cube of n x n texels a face, all of one matt grey,
// and a box, matt too, may stand on its floor. Several ways to find the light that arrives at every texel,
// each on the GPU, held against the exact answer where there is one (to 32 texels a side).
#include <algorithm>
#include <bit>
#include <cstdint>
#include <glm.hpp>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "Occluders.h"
#include "WorldProbes.h"
#include "StressScene.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/GpuMarks.h"

namespace lab {

enum Method { kRandomRays, kFixedRays, kWideRays, kCacheRays, kSplitCascades, kCascadesCache, kPatchesMethod, kWorld, kMethods };
extern const char* const kNames[kMethods];

struct Settings {
    Occluders Mesh;
    bool Stress = false;
    float FirstRange = 1.5958f, ContactRadius = 3.0f;
    int ProbeGrid = 1;
    int ContactGrid = 2;  // subdivisions per axis of each of the 16 directions
    int WorldBudget = 128;
    float CacheMs = 0.0f;
    glm::vec3 Focus{0.5f, 0.1f, 0.5f};
    int   N      = 16;      // texels a side of a face: a power of two, 16 to 1024
    int   Side   = 8;       // rays a side of the fixed, wide and cache rays: Side * Side a texel
    float Glow   = 30.0f;   // of one texel alone: a larger square gives off as much in all
    float Albedo = 0.7f;
    float Slack  = 0.003f;  // the error allowed to a patch or a direction, as a share of a texel's light
    // Which light is looked for. 0: all of it, each method from its own earlier answer. For finding where a
    // method goes wrong, from the exact light on the walls, one gathering: 1 the glowing texels' alone, 2 the walls'.
    int   Part     = 0;
    bool  Box      = true;  // a box of an eighth of the room's side stands on the floor
    float BoxAlbedo = 0.7f; // (0: black, it stops light and gives none back)
    int   Balls     = 0;    // that stand by the back wall, 10 at the most: they take light, stop it and give it back as matt ones do
    float BallAlbedo = 0.7f;
    bool  Contact  = true;  // the cascades look again, from ever smaller cells, where another surface is near
    int   Cascades = 0;     // of the split cascades (0: 3, or 4 from 64 texels a side)
    int   Gap      = 0;     // texels from one of the cascades' probes to the next, a power of two (0: a 16th of a face, 8 at the most)
    float Bright   = 4.0f;  // the cascades leave to patches what is this many times brighter than the usual wall (0: nothing)
    bool  Refine   = false; // the cascades and their cache split a direction where its light is uneven
    bool  Timed    = false; // wait for the GPU after each stretch of an update and time it (slower: for finding what costs)
    bool  Parallax = true;  // the cascades ask each cache probe for what the texel sees, not for the same direction
};

// Where the box and the light stand on their rounds (a quarter of the room from its middle), and
// the texels a side of the square that glows.
struct Scene {
    int  Box = 0, Light = 0, Size = 1;
    float Opening = 1.0f, Phase = 0.0f;
    auto Key() const { return std::tuple(Box, Light, Size); }
};

// In percent of the exact light at each texel, over the updates since the light settled.
struct Report {
    double Noise  = 0.0;  // how far a texel goes from its own mean from update to update (rms)
    double Error  = 0.0;  // of what an update shows (rms)
    double Fixed  = 0.0;  // of the mean over the updates (rms), and at the worst texel
    double Worst  = 0.0;
    double Uneven = 0.0;  // how much that error differs between texels side by side (rms): blotches
    double Energy = 0.0;  // all the light that arrives
    double Reads  = 0.0;  // rays (or patches) a texel an update
    double Ms     = 0.0;  // on the GPU, an update
    int    Settle = 0;    // updates until all the light is within 5 % of where it settles
    int    Over   = 0;    // updates measured
};

class Lab {
   public:
    static constexpr int kSteps     = 32;   // places on a round
    static constexpr int kSettled   = 192;  // updates left to the light to settle before anything is measured
    static constexpr int kExactMost = 32;   // the exact answer holds every pair of texels: no larger cube has one

    explicit Lab(const Settings& s);
    ~Lab();
    Lab(const Lab&)            = delete;
    Lab& operator=(const Lab&) = delete;

    void   Restart();
    void   SetWorld(int budget, glm::vec3 focus, float ms) {
        s_.CacheMs = ms;
        s_.WorldBudget = std::clamp(budget, 0, WorldProbes::kCapacity);
        s_.Focus = glm::clamp(focus, glm::vec3(0.0f), glm::vec3(1.0f));
    }
    void SetSplitSampling(const Settings& source) {
        // Discard delayed GPU samples from the previous configuration before reporting its replacement.
        resetSplitTiming_ = 3;
        marks_.Reset();
        s_.ProbeGrid = std::clamp(source.ProbeGrid, 1, 4);
        s_.Contact = source.Contact;
        s_.FirstRange = std::clamp(source.FirstRange, 0.5f, 4.0f);
        s_.ContactRadius = std::clamp(source.ContactRadius, 1.0f, 6.0f);
        s_.ContactGrid = std::clamp(source.ContactGrid, 1, 4);
    }
    const WorldProbes& World() const { return world_; }
    bool ExtraGeometry(int m) const { return s_.Stress ? m == kSplitCascades : m == kWorld && !s_.Mesh.vertices.empty(); }
    void   Update();
    // exact: work out the exact answer for it if there is none yet (a while, from 32 texels a side).
    void   Place(const Scene& scene, bool exact);
    void   SetOn(int method, bool on);  // a method that is off holds no memory
    bool   On(int method) const { return on_[method]; }
    Report Measure(int method) const;
    std::vector<se::GpuMarks::Mean> Times() const;  // each stretch of an update, ms on the GPU

    void BindStress(unsigned program) const {
        stress_.Bind(program, static_cast<float>(s_.N));
        glUniform1f(glGetUniformLocation(program, "uPower"), s_.Glow);
    }
    const Settings& Get() const { return s_; }
    const Scene&    Where() const { return scene_; }
    bool            HasExact() const { return hasExact_; }
    int             Room() const { return 6 * s_.N * s_.N; }
    int             Count() const { return Room() + 6 * (s_.N / 8) * (s_.N / 8); }  // the room's texels, then the box's
    int             Updates() const { return updates_; }
    int             CacheStep() const { return std::max(4, s_.N / 16); }
    int             Cascades(int m) const;
    int             MostGap() const { return std::min(s_.N / 16, 16); }  // (the last cascade is left two probes a side)
    int             Gap() const { return s_.Gap > 0 ? std::min(static_cast<int>(std::bit_floor(static_cast<unsigned>(s_.Gap))), MostGap()) : std::min(s_.N / 16, 8); }
    double          Megabytes() const;  // held on the GPU
    double          ExactEnergy() const { return exactEnergy_; }  // of glow / (1 - albedo): 1 with no box
    const std::vector<float>& Exact() const { return exact_; }
    glm::vec3        Lit() const { return {static_cast<float>(litCol_), static_cast<float>(litRow_), static_cast<float>(scene_.Size)}; }
    const glm::vec3& BoxLo() const { return boxLo_; }
    const glm::vec3& BoxHi() const { return boxHi_; }
    glm::vec4        Ball(int i) const;  // centre and radius
    uint32_t         Leaves(int m) const { return leaves_[m]; }
    uint32_t         Bright(int m) const { return bright_[m]; }
    bool             Lights(int m) const { return m == kCascadesCache && s_.Bright > 0.0f; }  // it takes the lights out of the rest
    uint32_t         Arrives(int m) const { return arrives_[m]; }
    uint32_t         Before(int m) const { return before_[m]; }
    // What the methods should find, and the light their error is a share of: the exact answer, or
    // with none the patches' (0: neither).
    uint32_t WantedBuffer() const { return hasExact_ ? wantedBuf_ : arrives_[kPatchesMethod]; }
    uint32_t ExactBuffer() const { return hasExact_ ? exactBuf_ : arrives_[kPatchesMethod]; }

   private:
    int resetSplitTiming_ = 0;
    StressScene stress_;
    WorldProbes world_;
    uint32_t worldTimes_[6]{};
    int worldBatches_[3]{}, worldSlot_ = 0;
    void UpdateWorld();
    struct Solved {
        std::vector<float> exact, direct;
        double             energy = 0.0;
    };
    void   SolveShares();
    void   SharesWithBox();
    Solved Solve() const;
    bool   IsLit(int i) const;
    float  Glow() const { return s_.Glow / static_cast<float>(scene_.Size * scene_.Size); }
    void   Allocate(int m);
    void   Free(int m);
    void   Run(const se::ComputeShader& s, size_t threads) const;
    // The program of a pass (-1: the shader has no uPass), with the uniforms that all share set.
    const se::ComputeShader& Use(const char* body, const char* name, int pass, bool refine, int side, bool world = false);
    size_t ExtraCells() const { return BallCells() + (s_.Stress ? StressScene::kCells : 0); }
    size_t BallCells() const { return static_cast<size_t>(s_.Balls) * 512; }  // they follow the texels in arrives_
    void   Common(const se::ComputeShader& s, int side) const;
    size_t CacheRays() const;
    int    BoxProbes(int m) const { return std::max(s_.N / 8 / Gap(), 1 << (Cascades(m) - 1)); }  // a side of the box
    size_t Probes(int m) const { return static_cast<size_t>(6) * ((s_.N / Gap()) * (s_.N / Gap()) + BoxProbes(m) * BoxProbes(m)); }
    size_t Cells(int s) const { return static_cast<size_t>(6) * ((s_.N / s) * (s_.N / s) + (s_.N / 8 / s) * (s_.N / 8 / s)); }  // of s texels a side
    // What the cascades hold: directions, means of four, each probe's light and near rays, and the grids between probes and texels.
    size_t Held(int m) const {
        size_t v = Probes(m) * (20 * Cascades(m) + 2);
        for (int s = 2; s < Gap(); s *= 2) v += Cells(s);
        return v;
    }
    size_t Listed() const {  // the lists of cells near a surface
        size_t v = 32;
        for (int s = 1; s < Gap(); s *= 2) v += Cells(s);
        return v;
    }
    struct Spot { int f, col, row; };
    Spot       At(int i) const;  // a texel's face (6 to 11 the box's), column and row
    glm::dvec3 PointOn(int f, double col, double row) const;

    Settings  s_;
    Scene     scene_;
    int       litCol_ = 0, litRow_ = 0, updates_ = 0, levels_ = 0, measured_ = 0;
    bool      hasExact_ = false, on_[kMethods]{};
    double    exactEnergy_ = 0.0;
    glm::vec3 boxLo_{0.0f}, boxHi_{0.0f};
    std::vector<float>                   exact_, direct_, wanted_;  // with the box and the light where they are now
    std::vector<uint8_t>                 hidden_;                   // texels that nothing lights: under the box, and its underside
    std::shared_ptr<std::vector<double>> share_;                    // each texel's share of each other's view, the room empty
    std::vector<double>                  shareBox_;                 // the same with the box at shareBoxAt_
    int                                  shareBoxAt_ = -1;
    std::map<std::tuple<int, int, int>, Solved> solved_;
    std::map<std::string, std::shared_ptr<se::ComputeShader>> programs_;
    uint32_t            leaves_[kMethods]{}, arrives_[kMethods]{}, before_[kMethods]{}, kept_[kMethods]{}, cache_[kMethods]{}, bright_[kMethods]{};
    uint32_t            exactBuf_ = 0, wantedBuf_ = 0, todo_ = 0;
    se::GpuMarks        marks_;
    std::map<std::string, double> timed_;  // Settings::Timed: ms in all, each stretch
    double              timedFrom_ = 0.0;
    std::vector<double> sum_[kMethods], square_[kMethods], total_[kMethods];  // total_: all the light, each update
    double              wrong_[kMethods]{};
    double              patchReads_ = 0.0;
};

}  // namespace lab
