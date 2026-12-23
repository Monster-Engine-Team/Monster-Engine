#pragma once
// The light on every surface in sight from probes that stand still in the world (Split Radiance Cascades: Freeman,
// Sannikov and Pitt-Francis 2026; the code our own).
//
// Space is cut in cells, larger the further they are from the eye, and a cell with a surface in sight has a probe,
// found by hashing its place. A probe of cascade c is a cell 2^c times as large, with 16 * 4^c directions, and answers
// for what is met between First * 4^(c - 1) and First * 4^c cells (the last: to the end). The eye may turn and walk: a
// probe stays where it is, so what it has gathered over the last frames is of the same place, with nothing to look
// for in the last picture and nothing dragged along.
//
// The split: no cascade has rays of its own. A ray starts from a surface seen in a pixel, goes all the way, and counts
// in the cells that hold its start: in the cascade within whose stretch it met something, with the light it found,
// and in those before it as one that went on. From the last cascade down, a direction has the light its rays met and,
// for those that went on, what the eight probes round it of the next cascade hold in its four directions there.
//
// Rays leave as the light on their surface counts, by the cosine: the mean of a direction's rays is then what that part
// of the half sphere gives it, however few directions there are.
//
// Further bounces: where a ray lands a coarser cell has a probe of the same kind, and some of the rays go on from
// there by one more. What a surface sends back is worked out from the probes round it, as the last frame left them,
// so each frame adds a bounce. One in four of those goes on from where last frame's landed instead: so there are
// probes on whatever light can come from, not only on what is one ray from the picture.
//
// Walls: a cell of the later cascades is wide enough to hold both sides of one, and the light of one room would count
// in the next. So a cell has up to four probes, each for the smaller cells that see the place it was made for (Blocked
// tells), and past its stretch a direction asks only probes that its own can see. Without Blocked: one probe a cell.
//
// Light that changes: what a probe has gathered over the last frames would lag behind it. While it does, every other
// ray is one of the last frame's again, from the same place the same way, and what it tells now less what it told then
// is by how much the light in its direction has changed: what was kept there is moved on by that. The two rays are the
// same, so where nothing changed they add no noise.
//
// Where the light is: some of the rays go by the cosine, some where the third cascade has the light coming from, some to
// the boxes that glow (SetGlows), and each counts for what the cosine alone would have sent that way over what the three
// do. The sum is the same; what is small and bright is no longer met by one ray in a thousand.
//
// A frame: Begin; the caller writes Origins(0) and Facing(0); Aim(0); it traces set 0 (it writes Light(0), and Origins(1) and Facing(1)
// where some of its rays landed, or for a ray that wanders what Landed holds), then Aim(1) and set 1 (Light(1), and Landed and
// LandedFacing where its rays landed); Finish. For a ray that worldRepeats the origin and the normal are those there
// already. Then worldLight tells the light on any surface seen.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <glm.hpp>

namespace se {
class ComputeShader;
class GpuMarks;
namespace gi {

struct WorldCascadesConfig {
    float CellPixels = 14.0f;  // a cell is as wide as this many pixels at the most (from half that)
    float Smallest   = 0.04f;  // ... and never smaller than this (m)
    float First      = 3.2f;   // cells, where the first cascade ends
    int   Apart      = 2;      // pixels from one ray to the next
    int   Second     = 1;      // how many times a cell is doubled for the probes where rays land
    float Kept       = 32.0f;  // frames of a probe's light kept
    float Turning    = 8.0f;   // ... while the light changes (what comes in where a door was, no ray had read)
    int   Life       = 60;     // frames a probe out of sight is remembered
    float MaxRay     = 64.0f;  // no ray brighter than this counts for more
    bool  Repeats    = true;   // ... and every other ray the last frame's again, to tell by how much
    float Ahead      = 1.0f;   // while the light changes, by how many frames' change the rays read it further on (0: as the last frame left it)
    bool  Guided     = true;   // some of the rays go where the grid has light from afar and to what glows, and count for less
};

class WorldCascades {
   public:
    static constexpr int kCascades = 4, kSets = 2;
    struct Frame {
        glm::vec3 Eye{0.0f};
        float     PixelScale = 0.001f;  // m a pixel, 1 m before the eye
        int       Width = 0, Height = 0;
        float     HistoryScale = 1.0f;  // this frame's exposure over the last one's
        bool      Turning = false;       // the light changes: half the rays are the last frame's again
    };
    WorldCascades();
    ~WorldCascades();
    WorldCascades(const WorldCascades&)            = delete;
    WorldCascades& operator=(const WorldCascades&) = delete;

    bool Begin(const Frame& in);
    // What glows, as boxes (each from -1 to 1 in its own frame) and the light it sends, exposed: the rays are sent to them
    // too, but meet whatever the caller traces. The first kMaxGlows. Before Aim.
    struct Glow {
        glm::mat4 Box{1.0f};
        glm::vec3 Light{0.0f};
    };
    static constexpr size_t kMaxGlows = 16;
    void SetGlows(const std::vector<Glow>& glows);
    void Aim(int set);  // the set's Origins and Facing are written: where its rays go
    void Finish();
    void Reset() { reset_ = true; }
    void Shutdown();

    // The sets' textures, RayWidth x RayHeight of set. Origins (RGBA32F): where a ray starts, on the surface, and 1
    // (0: no ray). Facing (RGBA16F): the surface's normal there. Light (RGBA16F): what the ray found and how far off
    // (0: nothing to count; the sky: kWorldSky).
    uint32_t Origins(int set) const { return origins_[set]; }
    uint32_t Facing(int set) const { return facing_[set]; }
    uint32_t Light(int set) const { return light_[set]; }
    uint32_t Landed() const { return landed_[0]; }  // as Origins(1), of the last frame until set 1 writes it
    uint32_t LandedFacing() const { return landed_[1]; }
    uint32_t Way(int set) const { return way_[set]; }    // RG32UI, as Origins(set): for worldAimed, written by Aim
    uint32_t Near() const { return nearOut_; }           // RGBA16F, as Origins(0), after Finish: how much more light than its cells have the ray says its place gets (w 1: it says)
    uint32_t Then(int set) const { return then_[set]; }  // RGBA16F, as Light(set): what a ray that repeats had there the last frame (w 0: nothing to compare, as where its start has gone: whoever writes Origins puts it to 0)
    int      RayWidth(int set) const { return set ? (width_ + 1) / 2 : width_; }
    int      RayHeight(int set) const { return set ? (height_ + 1) / 2 : height_; }

    // GLSL for whoever traces or asks (Bind sets its uniforms, buffer 10 and one texture):
    //   ivec2 worldPixel(ivec2 ray)               the pixel a ray of set 0 starts from this frame
    //   bool  worldGoesOn(ivec2 ray)              whether it has a ray of set 1 where it lands, at ray / 2
    //   bool  worldWanders(ivec2 ray)             whether a ray of set 1 goes on from Landed
    //   bool  worldRepeats(ivec2 ray)             whether a ray of either set is the last frame's again
    //   vec4  worldAimed(uvec2 way)               where a ray goes, of its Way, and what it counts for (0: not at all)
    //   vec4  worldLight(vec3 p, vec3 n, int more)  what arrives at p over pi, in cells doubled `more` times (0 for what
    //                                             the eye sees, uWorldSecond where a ray lands; alpha 0: not known)
    //   void  worldLights(vec3 p, vec3 n, vec3 way, out vec4 light, out vec4 along)  that, and what a surface at p would get
    //                                             if it faced `way` (what a rough one mirrors)
    static const std::string& Glsl();
    void                      Bind(const ComputeShader& shader, int unit, bool ahead = false, int then = -1) const;  // ahead: for the rays, the light as it will be when they read it

    // GLSL with bool worldBlocked(vec3 a, vec3 b), whether something stands between, and what sets its uniforms. Before
    // the first Begin; its buffers from 9 on, and textures from unit 3 on.
    void Blocked(std::string glsl, std::function<void(ComputeShader&)> bind) { blocked_ = std::move(glsl), bindBlocked_ = std::move(bind); }

    // What the last frame used (Count on: it waits for the GPU).
    struct Counts {
        uint32_t Active[kCascades]{};
        int32_t  Free[kCascades]{};
    };
    bool          Count = false;
    const Counts& LastCounts() const { return counts_; }
    static double Megabytes();

    WorldCascadesConfig&       Config() { return config_; }
    const WorldCascadesConfig& Config() const { return config_; }
    GpuMarks*                  Marks = nullptr;

   private:
    bool Init();
    void Resize(int width, int height);
    void Use(const ComputeShader& shader) const;
    void Lists(const ComputeShader& shader, int run) const;  // as many groups as the lists say
    void Mark(const char* name) const;

    WorldCascadesConfig config_;
    Frame               frame_;
    glm::vec3           tableEye_{0.0f};
    float               tableGrow_ = 1.0f;
    bool                fresh_     = false;  // the table is this frame's
    Counts              counts_;
    std::string         blocked_;
    std::function<void(ComputeShader&)> bindBlocked_;
    std::vector<glm::vec4> glows_;  // four each: kAim
    int                 width_ = 0, height_ = 0;
    uint32_t            turn_  = 0;
    float               scaleWas_ = 1.0f;
    int                 aheadNow_ = 0;  // which of aheads_ this frame's rays read; the other: the last frame's did
    bool                reset_ = true, ready_ = false, failed_ = false, traced_ = false, repeats_ = false, both_ = false;
    int                 since_ = -1;
    uint32_t            slots_ = 0, cells_ = 0, starts_ = 0, probes_ = 0, book_ = 0, bins_ = 0, kept_ = 0, joined_ = 0, weights_ = 0, guides_ = 0, turns_ = 0, nearOut_ = 0, atlas_ = 0, aheads_[2] = {0, 0}, then_[kSets] = {0, 0}, way_[kSets] = {0, 0};
    uint32_t            origins_[kSets] = {0, 0}, facing_[kSets] = {0, 0}, light_[kSets] = {0, 0}, landed_[2] = {0, 0};
    std::shared_ptr<ComputeShader> clear_, keep_, change_, finer_, place_, number_[kCascades], link_[kCascades - 1], size_, deposit_, join_[kCascades], guide_, aim_, had_, near_;
};

}  // namespace gi
}  // namespace se
