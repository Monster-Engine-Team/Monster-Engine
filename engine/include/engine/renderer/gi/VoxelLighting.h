#pragma once
// Light kept in voxels around the eye, for the GI's rays to find what the screen does not show
// (Lumen's surface cache, kept in voxel clipmaps as Unreal 5.0 lit its voxels).
//
// Levels of 128^3 voxels around the eye, each twice as coarse as the one before (0.25 m to 2 m:
// from 16 to 128 m each way. Past the last, ground knows of no trees: seen from further off, the light in
// their shadow jumps by up to 40 %, so open country asks for 512 m, six levels; Lumen's global distance field has 252 a side, 0.2 m to 25 m). With 64
// a side the voxels were 1 m wide from 16 m on, and the light there changed as the eye came near.
// Each voxel keeps its six sides apart (a wall's two faces are not one surface): which sides it
// has, each side's colour, normal and place in the voxel (from the clusters, simpler
// ones for the coarser levels, with the material's mean colour), and the light each side sends back. That light is the sun and
// the lamps on it at the surface's own place, each shadowed by a ray through the voxels, sent on by
// a matt surface (colour / pi), plus what the voxel gives off itself.
//
// A level goes after the eye when it has gone more than RefillMoved of its voxels from the middle: what stays in the
// level stays where it is in the textures, and only the voxels that come into it are filled and lit, in the same frame
// (as Lumen scrolls its clipmaps). Otherwise the levels are lit again one a frame, in turn, the two furthest less often.
// Skinned meshes are left out (they move): the screen's rays see them.
//
// Meshes that are not cluster geometry go in as well (SetPlain): each from its own vertex and index
// buffers, with one colour for the whole mesh. The renderer hands over those that stand still; when
// that set changes every level is filled again, no more often than every 30 updates.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm.hpp>

namespace se { class GpuMarks; }

namespace se {
class ClusterRenderer;
struct ClusterDetail;
class ComputeShader;
namespace gi {

struct VoxelLightingConfig {
    // As many levels as it takes to reach this far from the eye (m), never fewer than there are.
    void ReachTo(float metres);

    int   Resolution  = 128;   // voxels along a level's side
    int   Levels      = 4;     // at most kMaxLevels
    int   NearLevels  = 4;     // the ones lit in turn; those past them have one turn in nine: far light is seen small
    float FinestVoxel = 0.25f; // m, the first level's voxel; each next level's is twice
    int   RefillMoved = 4;     // voxels the eye goes along an axis before a level goes after it
    bool  Mips        = true;  // each level's voxels inside the finer one hold its mean light
    // The light that surfaces send one another (Lumen's radiosity, r.LumenScene.Radiosity): without it
    // a voxel has only the sun's and the lamps' light on it, and a wall lit by what glows, by the sky
    // or by another wall was black to every ray that met it off the screen. A probe to each side of
    // each block of two voxels, 16 rays each (HemisphereProbeResolution 4), one level an
    // update and of it one block in BounceShare (Lumen: one texel in Radiosity.UpdateFactor, 64, a
    // frame), the mean of the last BounceFrames (Temporal.MaxFramesAccumulated).
    bool  Bounce         = true;
    int   BounceFrames   = 4;
    int   BounceShare    = 4;      // (0.7 ms a frame at 164 voxels a side; every block each time 1.5 ms)
    // Of the level an update lights, one block of 4 voxels in LightShare, in turn (Lumen's surface
    // cache: one texel in DirectLighting.UpdateFactor, 32, a frame): what stands still keeps its
    // light. What a lamp that changed reaches is lit whole at the level's next turn, all of it when
    // the sun or the exposure has changed, or the level was filled again. 1: the whole level.
    int   LightShare     = 4;
    // The sun's and the lamps' light on a side is kept, and its shadow rays are sent again only where a lamp or a door has
    // changed, or in one of the block's turns in DirectShare; the other turns only add what comes from all round, which moves
    // with every bounce. 1: the rays every turn.
    int   DirectShare    = 32;
    // The most of them an update: past it the share grows, up to 64, so that a forest costs what a street does (Lumen has a
    // budget of texels a frame too). What a lamp that changed reaches comes on top.
    int   LightBudget    = 256;   // blocks of 4 voxels with a surface
    int   BounceBudget   = 2048;  // sides of blocks of 2 voxels, 16 rays each
    int   SettleFor      = 600;   // updates after a level is lit from nothing (a scene opened, the eye set down elsewhere) with four times both
    int   BounceRest     = 4;      // ... and the bounce's share this many times smaller once no lamp has changed for RestAfter updates
    // (A block has a turn in Levels * BounceShare updates, 16, and light goes one bounce further a turn: in a white room with
    // a small window it took 45 turns to settle. With 240 it rested after 15, and settled 40 s later.)
    int   RestAfter      = 960;
    // For HurryFor updates after a lamp has changed, what it reaches comes first: the level it is in
    // three updates in four, every block in its reach lit and its bounce traced each time, so that the
    // light goes a bounce further an update (in turn each bounce waited 16 updates, and a room took
    // 1.4 s to follow a lamp). The rest of the level waits BounceRest times longer meanwhile. For
    // the first HurryFresh of them nothing of the old bounce is kept. 0: no hurry.
    int   HurryFor       = 60;
    int   HurryFresh     = 10;
    int   FillFresh      = 20;    // ... of a level lit from nothing, there being no light yet to begin from: HurryBounces go on for so many
    int   FillForget     = 5;     // and for so many nothing of the last bounce is kept
    int   HurryEvery     = 1;     // updates between two turns of a block in reach
    int   HurryBudget    = 16384;  // most sides of blocks of 2 voxels an update this way; of blocks of 4 lit an eighth
    int   CarriedApart   = 16;     // most lamps on the move whose light is worked out each time, not kept with that of those that stand
    int   HurryBudgetCarried = 4096;  // the same where all that changes is lamps carried about: their trail is no longer for it, a door's is
    int   HurryBounces   = 4;     // bounces in one update while the change is fresh
    int   HurryBouncesSteady = 1;  // the same where it goes on changing
    // The histories after the voxels keep half the frames since a change nearby, and at least so many: none of the old light
    // is left in the mean, which grows as the light stays. KeepFewest 0: they do not look at the change.
    int   KeepFewest     = 2;     // of the probes' rays
    int   KeepFewestLast = 1;     // of the pixels
    int   UnlitFor       = 16;    // updates nothing is kept after a level was filled with nothing lit before
    float MoverReach     = 10.0f;  // m round a lamp that changed or a door that moves: lit again first
    float BounceMaxRay   = 40.0f;  // pre-exposed (Radiosity.MaxRayIntensity)
};

class VoxelLighting {
   public:
    static constexpr int kMaxLevels = 6;  // (as the arrays of voxel_march.glsl and voxel_bounce_read.glsl)
    // A lamp as point_lights.glsl reads it (pre-exposed): position and range; colour and
    // intensity; the way it points and 2 + its cone's cosine (w 0: all round); its kind and core.
    struct Lamp {
        glm::vec4 PosRange, ColorIntensity, DirCone, Extra;
    };

    VoxelLighting();
    ~VoxelLighting();
    VoxelLighting(const VoxelLighting&)            = delete;
    VoxelLighting& operator=(const VoxelLighting&) = delete;

    // A mesh that is not cluster geometry: its buffers' GPU names (the vertices as floats, Stride of
    // them each, the position first and the normal at NormalAt; 32-bit indices), where it stands, its
    // colour and glow, and a sphere round it (w < 0: not known).
    struct PlainMesh {
        uint32_t  Vertices = 0, Indices = 0, Stride = 8, NormalAt = 3, IndexCount = 0;
        glm::mat4 World{1.0f};
        glm::vec3 Albedo{0.5f}, Glow{0.0f};
        glm::vec4 Sphere{0.0f, 0.0f, 0.0f, -1.0f};
        uint64_t  Id = 0;  // the same for as long as its place, colour and glow are
    };
    // What moves and is as big as a door, or glows, where it is now: rays meet it as a box (Box: from a cube
    // of -1 to 1 to the world), for it is not in the voxels. Moved: it has since the last frame. For
    // the next Update; kMaxMovers of them, the first ones.
    static constexpr size_t kMaxMovers = 8;
    struct Mover {
        glm::mat4 Box{1.0f};
        glm::mat4 Was{1.0f};      // the same where it was the last frame
        bool      Moved = false;
        bool      Panel = false;  // thin, as a door: moving, it lets light in or keeps it out
        bool      Rests = false;  // it has stood where it is for a while
        glm::vec3 Color{0.5f};    // the share of each colour it sends back
        glm::vec3 Glow{0.0f};     // the light it sends of its own (before the exposure)
    };
    void SetMovers(const std::vector<Mover>& movers);
    // What glows, as boxes from -1 to 1: what stands still (SetGlows) and the movers that do; those that give most where
    // the eye is, exposed.
    struct Glowing {
        glm::mat4 Box{1.0f};
        glm::vec3 Light{0.0f};
    };
    void                 SetGlows(std::vector<Glowing> glows) { glows_ = std::move(glows); }
    std::vector<Glowing> Glows(const glm::vec3& eye, size_t most) const;
    // What stands still has changed between lo and hi (a door left its place, or came to rest): the
    // voxels there are filled again at the next Update, the rest kept.
    void Refresh(const glm::vec3& lo, const glm::vec3& hi) {
        if (refresh_.size() < 16) refresh_.push_back({lo, hi});
        else refresh_.back() = {glm::min(refresh_.back().lo, lo), glm::max(refresh_.back().hi, hi)};  // (many at once: one box round the rest)
    }
    // The plain meshes for the next Update (kept by pointer until then; null: none) and a number
    // that changes when the set does.
    void SetPlain(const std::vector<PlainMesh>* meshes, uint64_t signature) { plain_ = meshes, plainWanted_ = signature; }
    // A texture's mean colour, linear (its last mip level): read back from the GPU the first time.
    glm::vec3 MeanColour(uint32_t texture);
    size_t    LastPlain() const { return lastPlain_; }  // plain meshes put into the levels filled by the last update

    bool Init(const VoxelLightingConfig& config = {});
    void Shutdown();
    // Fills the levels the eye has left and lights a level: after ClusterRenderer::Select (this
    // frame's copies are on the GPU then). sunDir: towards the sun; sunLight: its colour times its
    // intensity, pre-exposed (zero: no sun); preExposure: what the materials' glow is multiplied by.
    void Update(ClusterRenderer& clusters, const glm::vec3& eye, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& lamps,
                float preExposure);
    // The voxels for a shader that has TraceGlsl() in it: its uniforms, and its two textures at
    // units firstUnit and firstUnit + 1.
    void Bind(ComputeShader& shader, int firstUnit) const;
    // GLSL: voxMarch (the first voxel a ray meets), voxRadiance (the light it sends back along the
    // ray), voxLevelAt and voxSize. Put after #version and before the shader's own code.
    static const char* TraceGlsl();
    // GLSL, after TraceGlsl() or MarchGlsl(): voxMarchNear, voxMarch for a ray that leaves a surface
    // (up to tNear metres the surfaces in the voxels are looked at, not the voxels: voxel_front.glsl); needs BindNear.
    static const char* NearGlsl();
    // What stands still as exact shapes (the tree of traced_shadow.glsl: SceneRenderer::SetStaticOccluders), for rays that
    // meet it as it is, not as the voxels have it. The voxels keep which of them hold anything else (bit 30 of the mask):
    // there alone such a ray asks them. A new stamp fills all the voxels again. Count 0: none, and all of it is else.
    struct Shapes {
        uint32_t Nodes = 0, Items = 0;
        int      Count = 0;
        uint32_t Stamp = 0;
        bool Mirrors = false;
    };
    bool HasMirrors() const { return shapes_.Mirrors; }
    void SetShapes(const Shapes& shapes);
    // GLSL, after NearGlsl(): traced_shadow.glsl, and voxMarchElse, voxMarchNear for what the shapes do not have. Its
    // buffers are 11 and 12.
    static const std::string& ShapesGlsl();
    void BindShapes(ComputeShader& shader) const { BindTree(shader, shapes_); }
    // The same shapes for the debug views alone (ReferenceViews): nothing the voxels hold comes from these.
    void SetTrueShapes(const Shapes& shapes) { trueShapes_ = shapes; }
    bool HasTrueShapes() const { return trueShapes_.Count > 0; }
    void BindTrueShapes(ComputeShader& shader) const { BindTree(shader, trueShapes_); }
    // The last update's: towards the sun, its light, and what glows is multiplied by.
    const glm::vec3& SunDir() const { return sunDir_; }
    const glm::vec3& SunLight() const { return sunLight_; }
    float            GlowScale() const { return glowOn_ ? exposure_ : 0.0f; }
    void BindNear(ComputeShader& shader, int unit) const;
    // The light the surfaces send one another as the blocks of voxels hold it (voxBlock, voxBounce), after NearGlsl().
    static std::string BounceGlsl();
    void BindBounce(ComputeShader& shader, int unit) const;
    // What a ray that meets nothing sees, for the next Update: a cubemap (0: black), its level, its scale.
    void SetSky(uint32_t cube, float lod, float scale) { sky_ = cube, skyLod_ = lod, skyScale_ = scale; }
    // Only voxMarch, voxLevelAt and voxSize (the mask, unit firstUnit): for a pass that writes the light.
    static const char* MarchGlsl();
    void BindMarch(ComputeShader& shader, int unit) const;

    bool  Ready() const { return ready_; }
    // What glows sends its own light (on by default). Off where a lamp already stands for each
    // glowing thing (lamps made from what glows): its light would be counted twice.
    void SetGlow(bool on) { glowOn_ = on; }
    // The sun through glass (SceneRenderer::RenderGlassShadows): the voxels behind a pane take its
    // colour, as the surfaces the eye sees do (glass is not in the voxels: the march goes through it).
    // Two 2D array textures, a layer a cascade, and the cascades' matrices; on false: the sun whole.
    void SetSunGlass(uint32_t colour, uint32_t depth, const glm::mat4* matrices, bool on) {
        sunGlassColour_ = colour, sunGlassDepth_ = depth, sunGlassOn_ = on;
        for (int i = 0; i < 4; ++i) sunGlassMatrix_[i] = matrices[i];
    }
    float VoxelSize(int level) const { return config_.FinestVoxel * static_cast<float>(1 << level); }
    // The level that holds p well inside (a voxel from its sides), -1: none.
    int                        LevelAt(const glm::vec3& p) const;
    const VoxelLightingConfig& Config() const { return config_; }
    uint32_t                   AlbedoTexture() const { return albedo_; }  // RGBA8, side by side as the light
    int                        Fills() const { return fills_; }  // levels filled since Init
    int                        LampsApart() const { return static_cast<int>(lampsNow_.size()) - standing_; }  // on the move now
    int                        Rushes() const { return rushes_; }  // times the light was hurried round a place since Init
    // The last update's triangles' clusters (filled levels only) and lamps lit by.
    size_t LastClusters() const { return lastClusters_; }
    // Frozen: once every level is filled, nothing is filled or lit again (the voxels and their light
    // stay as they are): to tell what trembles because of them from what trembles without.
    void SetFrozen(bool on) { frozen_ = on; }
    bool Frozen() const { return frozen_; }
    // The last update: the levels filled again (bit k: level k) and the level lit alone (-1: none).
    int LastRefilled() const { return lastRefilled_; }
    int LastLit() const { return lastLit_; }
    // Levels to light again at the next update besides the one lit by turn (bit k: level k): a lamp
    // switched on or off, whose light a level lit before would keep until its turn came again.
    void Relight(int levels) { relight_ |= levels; }
    // The levels the last update lit, by turn, filled or asked (bit k: level k).
    // Times each stretch of Update (filled, lit, coarser levels, bounce); null: none.
    void SetMarks(GpuMarks* marks) { marks_ = marks; }
    int LastLitLevels() const { return lastLitLevels_; }
    // Light that comes to a surface by way of others, known better than by the voxels' own bounce: GLSL with
    // vec4 voxArriving(vec3 p, vec3 n), over pi, in the exposure of the last update; a: how sure (0: not known, and
    // the voxels' own stands). bind: its uniforms, each time. Empty: none.
    // The rays of the bounce Update chose the places of: once a frame, after it. Nothing waits for them here, so
    // that they run beside others' that only read the light (vkgl::Overlap).
    void TraceBounce();
    // GLSL: changedKept(p, most), the frames of history worth keeping at p, `most` where the light has not changed lately.
    static const char* ChangedGlsl();
    void               BindChanged(ComputeShader& shader, bool pixels) const;
    void SetArriving(const std::string& glsl, std::function<void(ComputeShader&)> bind);
    // A lamp or a door moves, and the bounces' rays have been the same for the last updates: what a voxel's light
    // changed by since the last one is the light's own change, with no noise in it.
    bool Turning() const { return steadyFor_ >= 3; }
    // The last update lit its level by turn (a share of it), not whole.
    bool LastShared() const { return lastShared_; }

   private:
    struct Box {
        glm::vec3 lo, hi;
    };
    void FillPart(ClusterRenderer& clusters, int level, const Box& part);
    void AskAgain(int level, const glm::ivec3& first, const glm::ivec3& past);
    bool RefreshPlain(const glm::vec3& eye);
    void NextParts(const glm::vec3& eye);
    static constexpr float kPartNear = 32.0f;  // m: nearer, what comes or goes is seen at once
    // The voxels from `from` to before `to` (dark: other places than before, whose light goes too).
    void FillVoxels(ClusterRenderer& clusters, int level, const glm::ivec3& from, const glm::ivec3& to, bool dark);
    void FillPlain(int level, const Box& of, const glm::ivec3& from, const glm::ivec3& to);
    void FillFrom(ComputeShader& shader, const glm::ivec3& from, const glm::ivec3& to) const;
    glm::ivec3 NewFrom(const glm::ivec3& moved, int axis) const;
    glm::ivec3 NewTo(const glm::ivec3& moved, int axis) const;
    void BindTexels(ComputeShader& shader) const;  // where each level's voxels are in the textures (voxTexel)
    std::vector<Box> refresh_;
    std::vector<Box> parts_;  // of the plain meshes that came or went, to fill again a few an update
    // The empty voxels' distance to the nearest that is not, for the march to go past empty space
    // (Lumen's global distance field, from the voxels): after each fill of a level,
    // round the voxels filled.
    void BuildDistance(int level, const glm::ivec3& from, const glm::ivec3& to);
    std::shared_ptr<ComputeShader> MakeShade() const;
    static void BindTree(ComputeShader& shader, const Shapes& shapes);
    Shapes shapes_, trueShapes_;
    std::vector<Glowing> glows_, movingGlows_;
    glm::vec3 sunDir_{0.0f, 1.0f, 0.0f}, sunLight_{0.0f};
    // Marks the voxels and blocks that hold more than one surface, from this level up (voxel_mixed.comp):
    // after the levels are filled.
    void MarkMixed(int finest, const Box* part = nullptr);
    static constexpr int kDistanceCap  = 10;  // voxels
    static constexpr int kDistanceUnit = 30;  // its texture unit in every shader that marches
    // moved: by how many voxels, since its last turn (they kept their light).
    void Light(int level, const glm::vec3& sunDir, const glm::vec3& sunLight, const std::vector<Lamp>& lamps, bool whole, const glm::ivec3& moved = glm::ivec3(0));
    // The levels round the eye, taken after it where it has gone (one an update, the furthest behind, but for those without any
    // light yet or about to be so far off that they would be filled whole).
    // Which ones, in `refilled`; by how many voxels each moved, in `carried` (kNotCarried: it is lit anew).
    // The level whose turn it is; counts the turn.
    int NextLevel(int& turn) const;
    // What fills a level: plants by voxels of half its own at most, the rest, from the third on, simplified by an eighth of one.
    ClusterDetail DetailAt(int level) const;
    // Where a level's middle is to be for this eye, and the level that is the most of its voxels away from there (-1: none).
    glm::ivec3 PlaceFor(int level, const glm::vec3& eye) const;
    int        FurthestBehind(const glm::vec3& eye) const;
    int Follow(ClusterRenderer& clusters, const glm::vec3& eye, int (&refilled)[kMaxLevels], glm::ivec3 (&carried)[kMaxLevels]);
    // What each level was last lit by, to tell what has changed since.
    struct LitBy {  // (the lights without the exposure, which drifts)
        std::vector<Lamp>    Lamps;
        std::vector<uint8_t> Apart;  // of each lamp: its light is not in the kept one
        glm::vec3         SunDir{0.0f}, SunLight{-1.0f};
        float             Exposure = 0.0f;
        float             Kept = 0.0f;  // the pre-exposure its kept direct light is in
    };
    LitBy    litBy_[kMaxLevels];
    // Places whose shadows are to be sent again at each level's next turn: where voxels were written anew or something moves.
    std::vector<glm::vec4> stale_[kMaxLevels];
    void                   Stale(const glm::vec3& at, float reach);
    // What each level's list held at its last turn and the share it was of, for the next one's share (voxel_share.glsl).
    uint32_t tallyBuf_ = 0, tallyTurn_[2 * kMaxLevels]{};
    void     BindTally(ComputeShader& shader, int slot, int budget);
    GpuMarks*            marks_ = nullptr;
    std::vector<uint8_t> lampFound_;
    uint32_t lightTurn_[kMaxLevels]{};
    bool     lastShared_ = false;
    int      freshFor_ = 0;  // updates the last change is fresh for: HurryFresh, or FillFresh
    int      settling_ = 0;  // updates left of SettleFor
    int      still_ = 0;  // updates since a lamp or the sun changed
    // The lamps that changed in the last HurryFor updates, each with the updates left to it.
    struct Hurried {
        Lamp lamp;
        int  left    = 0;
        bool carried = false;  // a lamp that moves, neither switched nor gone
        bool apart   = false;  // its light is not in the kept one: no shadow of it to send again
    };
    // Every lamp as last noted, and the updates since it moved: those on the move come last in lampsNow_, from standing_ on.
    struct Noted {
        Lamp lamp;
        int  rest  = 0;
        bool moves = false, seen = false;
    };
    std::vector<Noted> noted_;
    std::vector<Lamp>  lampsNow_;
    int                standing_ = 0;
    void               NoteLamps(const std::vector<Lamp>& lamps);
    bool               Apart(const Lamp& lamp) const;
    std::vector<Hurried> hurried_;
    std::vector<Lamp>    rushed_;  // the lamps rushed for, as they were then (their light before the exposure)
    // Where the light has changed lately, for the histories after the voxels: a ball (w its radius) and the updates since.
    struct Changed {
        glm::vec4 Ball{0.0f};
        int       Age   = 0;
        bool      Unlit = false;  // a level was filled there with nothing lit before
    };
    std::vector<Changed> changed_;
    bool                bouncesOnly_ = false;  // an extra bounce of the same update: the shadow rays are done
    uint32_t             hurryBuf_ = 0, hurryTurn_ = 0, bounceLevelTurn_[kMaxLevels]{};
    size_t               hurryCapacity_ = 0;
    std::vector<glm::vec4> moversWere_;  // the first three rows of each, the last frame
    std::vector<glm::vec4> movers_;  // each three rows, the world to its box, then its colour and its glow
    // A rush round each lamp that was switched, or that has gone, turned or changed its light by more than a sway since the
    // last: the torch of one who stands still kept the rush on for good. sent: the lamps as they are from `come` on, as they were from `gone`.
    void                 HurryLamps(const std::vector<Lamp>& sent, size_t come, size_t gone);
    void                 Hurry(const glm::vec3& at, float reach, bool carried = false, bool apart = false);  // what is in reach of `at` first, for HurryFor updates
    int                  HurryLevel() const;  // the finest level the last of them is in, -1: none
    // pass 0: the rays of a level's blocks; 1: those that were not in it when its lowest voxel was wasFirst begin anew
    void RunBounce(int level, int pass, const glm::ivec3& wasFirst);
    void BindBounceJobs(ComputeShader& shader, int level, uint32_t turn) const;
    struct {
        int  Level    = -1;  // none due
        bool Changing = false, Fresh = false;
    } bounceDue_;
    void Materials(ClusterRenderer& clusters);

    VoxelLightingConfig config_;
    bool                ready_ = false, glowOn_ = true, frozen_ = false;
    int                 rushes_ = 0;
    int                 lastRefilled_ = 0, lastLit_ = -1, relight_ = 0, lastLitLevels_ = 0, steadyFor_ = 0;
    uint32_t            mask_ = 0, albedo_ = 0, normal_ = 0, light_ = 0, direct_ = 0, glow_ = 0;  // 3D textures
    uint32_t            dist_ = 0, distWork_[2] = {0, 0};
    uint32_t            bounds_ = 0;
    uint32_t            workBuf_ = 0, matBuf_ = 0, lampBuf_ = 0;
    size_t              workCapacity_ = 0, matCount_ = 0, lampCapacity_ = 0;
    glm::ivec3          centre_[kMaxLevels]{};  // the voxel each level was filled around
    glm::vec3           lowest_[kMaxLevels]{};  // each level's lowest corner
    bool                filled_[kMaxLevels]{};
    bool                again_[kMaxLevels]{};  // what stands in it is not what it was filled with
    int                 nextLight_ = 0, fills_ = 0;
    uint32_t            bounceTex_ = 0, jobBuf_ = 0, lightJobBuf_ = 0, sky_ = 0, bounceTurn_ = 0;
    uint32_t            sunGlassColour_ = 0, sunGlassDepth_ = 0;
    bool                sunGlassOn_ = false;
    glm::mat4           sunGlassMatrix_[4] = {glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)};
    float               skyLod_ = 0.0f, skyScale_ = 1.0f, exposure_ = 1.0f, exposureWas_ = 0.0f;
    std::string         arriving_;
    std::function<void(ComputeShader&)> bindArriving_;
    float               bounceExposure_[kMaxLevels]{};  // the pre-exposure each level's was kept at
    bool                bounceKnown_[kMaxLevels]{};
    int                 bounceFresh_[kMaxLevels] = {};  // turns left in which its blocks without light are looked for
    int                 nextBounce_ = 0;
    size_t              lastClusters_ = 0;
    std::vector<glm::uvec2> work_;
    std::shared_ptr<ComputeShader> clear_, voxelize_, voxelizePlain_, shade_, lightSelect_, down_, mean_, select_, bounce_, distance_, mixed_;
    const std::vector<PlainMesh>*  plain_ = nullptr;
    uint64_t                       plainWanted_ = 0, plainSignature_ = 0;
    struct PlainIn {
        glm::vec4 Sphere;
        bool      Here = true;
        int       Gone = -1;  // the count of fills when it left the list and stayed in the voxels, -1: it is in the list
    };
    std::unordered_map<uint64_t, PlainIn> plainIn_;  // the plain meshes in the voxels, by their Id
    int                            plainAge_ = 1000;  // updates since the levels were filled again for the plain meshes
    size_t                         lastPlain_ = 0;
    uint32_t                       meanBuf_ = 0;
    std::unordered_map<uint32_t, glm::vec3> means_;
};

}  // namespace gi
}  // namespace se
