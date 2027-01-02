#pragma once

#include "engine/renderer/GpuMarks.h"
#include "engine/lightbake/ProbeBrick.h"
#include "engine/renderer/LightCells.h"
#include "engine/renderer/MotionTracker.h"
#include "engine/renderer/AtmospherePass.h"
#include "engine/renderer/CloudPass.h"
#include "engine/renderer/DecalPictures.h"
#include "engine/renderer/LocalGiPass.h"
#include "engine/renderer/StillParts.h"
#include "engine/renderer/TextureStreaming.h"
#include <glm.hpp>
#include <gtc/quaternion.hpp>
#include <algorithm>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "engine/Camera.h"
#include "engine/Shader.h"
#include "engine/renderer/Frustum.h"
#include "engine/renderer/GBufferPass.h"
#include "engine/renderer/InstancedMesh.h"
#include "engine/renderer/Material.h"
#include "engine/renderer/OcclusionCuller.h"
#include "engine/renderer/PBRMaterial.h"
#include "engine/renderer/RadianceCascadesPass.h"
#include "engine/renderer/SceneVoxelizer.h"
#include "engine/renderer/SparseRadianceCascades.h"
#include "engine/renderer/SSGIPass.h"
#include "engine/renderer/ScreenProbeGather.h"
#include "engine/renderer/gi/StillMeshes.h"
#include "engine/renderer/gi/VoxelLighting.h"
#include "engine/renderer/SSAOPass.h"
#include "engine/renderer/CascadedShadowMap.h"
#include "engine/renderer/LensPass.h"
#include "engine/renderer/PictureHistory.h"
#include "engine/renderer/PostProcessPipeline.h"
#include "engine/renderer/VertexArray.h"
#include "engine/renderer/VolumetricPass.h"

namespace se {
namespace gi {
class FogGiVolume;
class AirLight;
class AirLightCheck;

class ScreenLight;
}

// Forward declaration
struct TextureMaterial;
class RoughGlass;
class ClusterRenderer;
class AutoClusters;
class SkinnedMesh;

struct RenderStats {
    uint32_t DrawCalls        = 0;
    uint32_t TriangleCount    = 0;
    uint32_t TotalObjects     = 0;
    uint32_t FrustumCulled    = 0;
    uint32_t OcclusionCulled  = 0;
    uint32_t VisibleObjects   = 0;
    uint32_t InstancedBatches = 0;
    uint32_t DepthReused      = 0;  // 1: the scene pass shaded what the G-buffer had laid into the depth (SetDepthFromGBuffer)
    uint32_t InstancedObjects = 0;
    // The sun's shadow maps: what was drawn into the cascades (all of them together), what was
    // left out of a cascade as outside it, and whether the single wide map was drawn as well.
    uint32_t CascadeCasters  = 0;
    uint32_t CascadeCulled   = 0;
    uint32_t SunMapDrawn     = 0;
    // SubmitBatch's copies drawn, over all passes (each pass counts those it kept).
    uint32_t BatchCopies     = 0;
    // The time the GPU took over the sun's shadow maps, ms, as it was a couple of frames ago (it is
    // read back late so that nothing waits for it, and not reset with the rest). A frame's own time
    // is a poor measure of one pass: the GPU's clock drops when it is given less to do.
    float ShadowGpuMs = 0.0f;
    // The same for the rest, in the order they are drawn: the G-buffer and what is worked out from
    // it (the occlusion, the bounce: before the picture), the picture itself (the scene pass), and
    // the glass, the particles and the lens after it.
    float DepthGpuMs = 0.0f, SceneGpuMs = 0.0f, AfterGpuMs = 0.0f;
    float GlassGpuMs = 0.0f;  // (of AfterGpuMs: the glass, what it bends and lays over the picture)
    float GlassShadowGpuMs = 0.0f;  // the glass drawn from the sun into its cascades (RenderGlassShadows)
    float PrepassGpuMs = 0.0f;  // (inside the scene's: what is cut out, laid into the depth first)
    float LocalGiGpuMs = 0.0f;  // (before the depth's: the moving light's probes, LocalGiPass)

    void Reset() {
        DrawCalls        = 0;
        TriangleCount    = 0;
        TotalObjects     = 0;
        FrustumCulled    = 0;
        OcclusionCulled  = 0;
        VisibleObjects   = 0;
        InstancedBatches = 0;
        DepthReused      = 0;
        InstancedObjects = 0;
        CascadeCasters   = 0;
        CascadeCulled    = 0;
        SunMapDrawn      = 0;
        BatchCopies      = 0;
    }
};

class SceneRenderer {
   public:
    SceneRenderer();
    ~SceneRenderer();

    // Disable copy
    SceneRenderer(const SceneRenderer&)            = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    void Init();
    void Shutdown();

    // Frame lifecycle: BeginFrame -> BeginScene -> (rendering) -> EndScene -> FinishFrame
    void BeginFrame();   // Binds HDR FBO if post-process enabled
    void BeginScene(const Camera& camera, const Matrix4& projection);
    void EndScene();
    void FinishFrame();  // Executes post-process pipeline

    void Submit(const std::shared_ptr<VertexArray>& vertexArray,
                const std::shared_ptr<Material>& material, const Matrix4& transform = Matrix4(1.0f),
                bool castsShadows = true, bool receiveShadows = true, float boundingRadius = 1.0f,
                const std::shared_ptr<TextureMaterial>& textureMaterial = nullptr,
                const Vector3& emissiveColor = Vector3(0.0f), float emissiveFactor = 0.0f);

    // One of two levels of detail drawn while the one hands over to the other (LodModel): each
    // pixel of the object is drawn by one of them only, by a fixed pattern on the screen (and in
    // the shadow maps). `fade` in (0, 1]: this level draws that share of the pixels (the one
    // coming in); in [-1, 0): the rest of them, the share -fade being the other's (the one going).
    void SubmitFaded(const std::shared_ptr<VertexArray>& vertexArray, const std::shared_ptr<Material>& material, const Matrix4& transform,
                     const std::shared_ptr<TextureMaterial>& textureMaterial, float fade, bool castsShadows = true);

    // One mesh drawn at many places in one call per pass (a forest's trees, its grass). `fades`
    // (or none: all whole) is each copy's share of the pixels as SubmitFaded takes it. Each copy is
    // left out of each view it cannot be seen in (the camera's, each shadow cascade's) by the
    // sphere round the mesh's own box, so they need not be culled before. The material's shader
    // reads the copy's transform where uInstanced is 1 (model.vert's a_Instance, location 10).
    // `seen`: false for copies that only cast shadows (what stands in for a model's shadow while an
    // impostor is drawn in its place).
    void SubmitBatch(const std::shared_ptr<VertexArray>& vertexArray, const std::shared_ptr<Material>& material,
                     const std::shared_ptr<TextureMaterial>& textureMaterial, const Matrix4* transforms, const float* fades,
                     size_t count, bool castsShadows = true, bool seen = true);

    // Whether octahedral impostors (TextureMaterial::kShadingOctahedral) are drawn: what is submitted with that look is left out where not.
    bool CanDrawOctahedral();

    // Submit instanced geometry (multiple transforms in a single draw call)
    void SubmitInstanced(const std::shared_ptr<InstancedMesh>& instancedMesh,
                         const std::shared_ptr<Material>& material, bool castsShadows = true,
                         bool receiveShadows = true,
                         const Vector3& emissiveColor = Vector3(0.0f), float emissiveFactor = 0.0f);

    // Submit skinned model for shadow casting only (uses raw VAO since SkinnedMesh doesn't use VertexArray)
    struct SkinnedSubmission {
        const SkinnedMesh*          mesh       = nullptr;
        float                       unit       = 1.0f;  // m: one unit of its bind pose
        uint32_t                    vaoId      = 0;
        uint32_t                    indexCount = 0;
        Matrix4                     transform{1.0f};
        const std::vector<Matrix4>* bones    = nullptr;  // never null once submitted; read until the frame ends
        bool                        hasBones = false;
        int                         command  = -1;  // AddFigure's
    };
    void SubmitSkinnedForShadow(const SkinnedSubmission& submission);
    // Models that stand still (StillParts.h): what Submit is given between the two is kept in `into`; EndStill tells whether
    // it can be placed again as it is, which SubmitStill does. False: it cannot any more, submit the parts.
    void BeginStill(StillParts& into);
    bool EndStill();
    bool SubmitStill(const StillParts& still);
    void FinishStill();  // after the last of a frame's
    const TextureWants& Wants() const { return textureWants_; }  // of the frame begun, for what is not given to Submit
    // A character's mesh this frame, before it is drawn: a draw for each of its levels of detail
    // (`counts`: their indices), the first one's number returned. DrawFigure draws one (number + level),
    // or nothing where the character stands behind what the G-buffer holds (SE_FIGURE_OCCLUSION=0: always).
    int  AddFigure(const Matrix4& world, const uint32_t* counts, int levels);
    void DrawFigure(uint32_t vaoId, uint32_t indexCount, int command);
    
    // Submit with per-object PBR parameters (for objects with custom materials)
    void SubmitWithPBR(const std::shared_ptr<VertexArray>& vertexArray,
                       const std::shared_ptr<Material>& material,
                       const Matrix4& transform,
                       const PBRMaterialParams& pbrParams,
                       bool castsShadows = true, bool receiveShadows = true,
                       const std::shared_ptr<TextureMaterial>& textureMaterial = nullptr);

    struct DirectionalLightData {
        Vector3 Direction{0.0f, -1.0f, 0.0f};
        Vector3 Color{1.0f, 1.0f, 1.0f};
        float   Intensity = 1.0f;
        Vector3 Position{0.0f, 0.0f, 0.0f};
        bool    CastShadows = true;
        bool    Active      = false;
    };

    // Point lights without shadows, drawn by the forward PBR shaders (model, instanced, skinned).
    // Up to kMaxPointLights; the list stays until it is set again.
    struct PointLightData {
        Vector3 Position{0.0f};
        float   Range = 6.0f;         // m: the light falls to nothing here
        Vector3 Color{1.0f};
        float   Intensity = 1.0f;     // as the sun's, at 1 m
        // A spot: the way it points and the cosine of its cone's half angle. ConeCos <= -1 (the
        // default): the light shines all round.
        Vector3 Direction{0.0f, -1.0f, 0.0f};
        float   ConeCos = -2.0f;
        float   Volumetric = 1.0f;    // how much of it the volumetric pass scatters in the air (0: none)
        bool    CastShadows = true;   // a spot only: one of the kMaxSpotShadows nearest the camera gets a shadow map
        // Light a surface sends on (one bounce of another light, a patch of it standing for the
        // surface): no shadow of its own, neither a map nor a ray through what stands still, and
        // its highlights spread as from a patch, not a point. Many of them cost little.
        bool    Bounce = false;
        // A beam with a bright core (a torch): inside the cone a narrower one, the cosine of its
        // half angle (below -1: none), at full Intensity; the rest of the cone at Spill times it.
        float   CoreCos = -2.0f;
        float   Spill   = 1.0f;
        // Lights the GI's voxels as well (off: its own direct light only; what the screen's rays
        // find lit by it is still sent on).
        bool    Gi = true;
        // A spot's light profile (SetLightProfile): its light by direction as a share of Intensity,
        // inside the cone and nothing outside it (no core, no fade at the cone's edge). -1: none.
        int     Profile = -1;
    };
    // Spots with a shadow map of their own (level, props and the characters near them): those
    // ChooseLampShadows picks among the spots that ask for one.
    static constexpr int kMaxSpotShadows = 8;
    static constexpr int kSpotShadowSize = 512;
    void SetSpotShadowsEnabled(bool on) { spotShadowsEnabled_ = on; }
    int  SpotShadowsDrawn() const { return spotShadowCount_; }
    // Lamps that shine all round, with a shadow map of their own: a cube of depth each, for those
    // ChooseLampShadows picks. What stands still is drawn into it once; what moves within the
    // lamp's reach is drawn over that, for two lamps a frame at most (its shadow follows a frame
    // or two late where many lamps reach it). (Without one, a lamp lit the far side of walls.)
    static constexpr int kMaxOmniShadows = 8;
    static constexpr int kOmniShadowSize = 256;
    static constexpr int kMaxPointLights = 256;  // (point_lights.glsl: MAX_POINT_LIGHTS)
    // Which lamps get a shadow map, as Unreal sizes a local light's whole-scene shadow
    // (ShadowSetup.cpp, CreateWholeSceneProjectedShadow): none for a lamp whose reach is out of
    // the view; for the rest, the texels its shadow would need on the screen (the lamp's
    // effective screen radius times r.Shadow.TexelsPerPixelSpotlight or ...Pointlight), faded
    // out from r.Shadow.FadeResolution down to r.Shadow.MinResolution (CalculateShadowFadeAlpha,
    // r.Shadow.FadeExponent). The `most` needing the most texels are kept, largest first; `spots`
    // picks among the spots, else among the lamps that shine all round. No drawing: a test can
    // ask it. A lamp left out is still shaded by what stands still (a ray through the static
    // shapes, point_lights.glsl); what it loses is the shadow of what moves.
    struct LampShadowPick {
        int   light = -1;         // its place in `lights`
        float resolution = 0.0f;  // texels its shadow would need (Unreal's unclamped resolution)
        float fade = 0.0f;        // 1: the shadow of what moves in full, toward 0 as it fades out
    };
    static constexpr float kShadowMinResolution = 32.0f, kShadowFadeResolution = 64.0f, kShadowFadeExponent = 0.25f;
    static constexpr float kShadowTexelsPerPixelSpot = 2.0f * 1.27324f, kShadowTexelsPerPixelPoint = 1.27324f;
    static int ChooseLampShadows(const std::vector<PointLightData>& lights, const Matrix4& view, const Matrix4& projection, int width, int height,
                                 bool spots, int most, LampShadowPick* picked);
    // Unreal's CalculateShadowFadeAlpha with the defaults above.
    static float ShadowFadeAlpha(float resolution);
    // The lamps sorted into the cells of the view each frame, so that a pixel works out only
    // those that reach it (on by default; off: every lamp for every pixel, as before).
    void SetLightClusters(bool on, int fromLamps = 24) { lightClusters_ = on, clusterFrom_ = fromLamps; }
    // The sorting itself, for a view and a list of lamps (no drawing: a test can ask it). `data`:
    // for each cell (x + kClusterX * (y + kClusterY * z)) where its list starts and how long it is,
    // then the lists. A cell is a tile of the picture (y from the bottom) by a slice of depth, the
    // slices from kClusterNear to kClusterFar each as much deeper than the last. False for a view
    // that is not a perspective.
    static constexpr int   kClusterX = light_cells::kX, kClusterY = light_cells::kY, kClusterZ = light_cells::kZ;
    static constexpr float kClusterNear = light_cells::kNear, kClusterFar = light_cells::kFar;
    static bool ClusterLights(const Matrix4& view, const Matrix4& projection, const std::vector<PointLightData>& lights, std::vector<uint32_t>& data);
    // The angle between two unit directions (rad): 0 for a direction and itself, for the GI to
    // tell a lamp that turned from one that did not.
    static float LampTurn(const Vector3& a, const Vector3& b);
    // The same sorting for any spheres (xyz: the middle, w: the radius): the decals use it.
    // With `cones` (one a sphere, from its middle: xyz the unit way it points, w the cosine of its half
    // angle, -1 for all round), a cell that the cone does not reach goes without it.
    static bool ClusterSpheres(const Matrix4& view, const Matrix4& projection, const std::vector<Vector4>& spheres, std::vector<uint32_t>& data, const std::vector<Vector4>* cones = nullptr);
    // The shadow maps, the picture's depth and the rest that what is drawn in colour reads: done by
    // EndScene, or here, earlier, by whoever draws something of its own before EndScene (after
    // everything that casts a shadow has been submitted).
    void RenderLightPasses();
    void SetPointLights(const std::vector<PointLightData>& lights);
    // Light profiles (Unreal's IES profiles and its atlas of them, IESTextureManager): a spot's light
    // by direction, as a share of its Intensity (1 where it is brightest), kLightProfileSize values a
    // row, as many rows: along a row the angle off the spot's axis, 0 to 180 degrees (value i at
    // (i + 0.5) / size of that); down the rows the angle round the axis, -180 to 180 degrees the same
    // way, from the side square to the axis and to world up towards the up square to both
    // (light_profile.glsl). Read with bilinear filtering, the angle round repeating.
    static constexpr int kLightProfileSize = 256, kMaxLightProfiles = 32;
    // Sets profile `layer` (0 to kMaxLightProfiles - 1); false if out of range or not size x size.
    bool SetLightProfile(int layer, const std::vector<float>& values);
    // Pre-exposure: every light given to this renderer (the sun, the lamps and what they bounce,
    // the sky's maps and numbers, the stars, the air's sun and moon, what glows) is multiplied by
    // it on the way in, so what the picture holds stays near 1 whatever the scene's light is. Its
    // targets are half floats (11 bits): in lux, noon's sun would pass their largest number and a
    // moonlit street sit among their smallest. The camera's exposure is applied after, as before.
    // Lights may then be given in their own units (lux, candela, nits over a fixed unit); 1: as given.
    void  SetPreExposure(float p);
    float GetPreExposure() const { return preExposure_; }
    // Marks laid over what stands still (include/decals.glsl): each a flat box, its z the way
    // it faces. The scenery inside it takes the mark's colour and roughness in the mark's
    // shape. The first kMaxDecals are drawn: send the ones in view. They are kept in a buffer
    // (include/decals.glsl) and sorted into the lamps' cells, so that a pixel works out only the
    // marks whose box reaches its cell, however many there are in the picture.
    struct Decal {
        Vector3   Position{0.0f};
        glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        Vector3   Half{0.1f, 0.1f, 0.03f};
        Vector4   Color{0.02f, 0.02f, 0.02f, 1.0f};
        int       Kind      = 0;  // 0 a bullet's hole, 1 a stain, 2 a tyre's skid, 3 blood, 4 soot
        float     Roughness = 0.9f;
        int       Picture   = -1;  // which of the loaded pictures gives its shape, colour and relief (Color's a: how much of it at most); -1, or none loaded: drawn from noise, by its kind
    };
    static constexpr int kMaxDecals = 1024;
    // The pictures marks are drawn with: two sheets of `columns` x `rows` square pictures, counted
    // as one reads. `colour`: sRGB, its alpha how much of the surface the mark covers. `normal`: x
    // to the picture's right, y up. false: a sheet could not be read, or is not made of squares.
    bool LoadDecalPictures(const std::string& colour, const std::string& normal, int columns, int rows) { return decalPictures_.Load(colour, normal, columns, rows); }
    // Particles: smoke, fire, sparks, chips, drops, glass, a muzzle's flash (effects/particle.frag
    // draws each kind from noise and lights it as the scene is lit). Drawn after the glass,
    // blended, the farthest first; soft where they meet what is behind them. Given each frame.
    // kParticleTrail: a piece of the thread of smoke a round leaves behind it (lit as smoke, torn
    // by noise fixed in the world, its ends soft so that pieces laid end to end make one thread);
    // kParticleTracer: the round itself.
    enum ParticleKind : int { kParticleSmoke = 0, kParticleFire, kParticleSpark, kParticleChip, kParticleDrop, kParticleGlint, kParticleFlash, kParticleTracer, kParticleTrail };
    struct ParticleData {
        Vector3 Position{0.0f};
        float   Size = 0.1f;            // m, half the quad's side
        Vector4 Color{1.0f};            // rgb: colour (what it reflects, or what it glows), a: opacity
        Vector3 Light{0.0f};            // light added to what the scene gives it (W/m2 / pi)
        float   Glow     = 0.0f;        // how bright it glows (fire, sparks, flash), x Color
        Vector3 Velocity{0.0f};         // m/s
        float   Kind     = 0.0f;        // ParticleKind
        float   Rotation = 0.0f;        // rad, turned in the picture
        float   Age      = 0.0f;        // 0..1 of its life
        float   Seed     = 0.0f;        // 0..1, its own noise
        float   Streak   = 0.0f;        // s of its motion drawn behind it (0: round)
    };
    // Clouds as volumes (CloudPass.h): a layer over the sky or a bank in a box. Off unless Enabled.
    void SetClouds(const CloudSettings& clouds) { clouds_ = clouds; }
    const CloudSettings& GetClouds() const { return clouds_; }
    Vector4 GetHeightFog() const { return {fogDensity_, fogFalloff_, fogBase_, fogFar_}; }
    const std::vector<PointLightData>& GetGivenPointLights() const { return lampsGiven_; }
    // The planet's air worked out on the GPU (AtmospherePass.h): the sky, the sun's disc and the
    // air over the world and the clouds. Off unless Enabled; when on, the sky map is not drawn.
    void SetAtmosphere(const AtmosphereSettings& air) { atmosphere_ = air; }
    void UpdateAtmosphere();
    const AtmosphereSettings& GetAtmosphere() const { return atmosphere_; }
    // Called once a frame, after the scene's own objects are submitted and before any pass draws:
    // the place for a caller that streams and picks its own meshes each frame (terrain tiles at
    // the level of detail their distance asks, instanced vegetation) to Submit them.
    void SetSubmitHook(std::function<void(SceneRenderer&)> hook) { submitHook_ = std::move(hook); }
    // The clock the shaded surfaces move by (TextureMaterial::Shading: waves, caustics), s.
    void  SetShadingTime(float seconds) { shadingTime_ = seconds; }
    float GetShadingTime() const { return shadingTime_; }
    // The camera's position this frame (after BeginScene).
    const Vector3& GetCameraPosition() const { return sceneData_.CameraPosition; }
    const Matrix4& GetViewProjection() const { return sceneData_.view_projection_matrix; }
    const Matrix4& GetProjection() const { return sceneData_.ProjectionMatrix; }
    int            GetScreenHeight() const { return screenHeight_; }
    static constexpr int kMaxParticles = 16384;
    void SetParticles(std::vector<ParticleData> particles) { particles_ = std::move(particles); }
    void SetDecals(const std::vector<Decal>& decals) { decals_.assign(decals.begin(), decals.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(decals.size(), kMaxDecals))); }
    const std::vector<PointLightData>& GetPointLights() const { return pointLights_; }
    // What stands still, as shapes a ray can be followed through (traced_shadow.glsl). Given, a
    // lamp's shadow map is read twice, loosely and strictly (point_lights.glsl); where the two
    // disagree (the foot of a thin wall, a corner, a shadow's edge, a point the map does not
    // cover) a ray is followed from the point to the lamp: exact where things meet, however thin
    // the wall. A shape may be a little smaller than what is drawn of it, never larger (a surface
    // would shadow itself). Empty: off, the maps alone.
    struct Occluder {
        Vector3   Center{0.0f};
        Vector3   Half{0.5f};                     // a ball: Half.x its radius; an upright cylinder: Half.x its radius, Half.y half its height
        glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        int       Kind = 0;                       // 0 a box, 1 a ball, 2 a cylinder along its own y
        Vector3   Color{0.0f};                    // the share of each colour it sends back (linear; for LocalGiPass's feedback; 0: none)
        Vector3   Glow{0.0f};                     // the light it sends of its own (linear): it is there for the indirect light alone, no lamp's shadow
        bool      ColorDrawn = false;             // Color is what is drawn of it all over (no picture on it): the indirect light goes by it
        float     MirrorRoughness = -1.0f;        // [0, 0.4): trace this conductor, Color is its linear F0
    };
    void SetStaticOccluders(const std::vector<Occluder>& shapes);
    // The bounce of light that moves (LocalGiPass.h): what such light falls on this frame, as
    // patches; the point the probes follow; the seconds since the last call. Call it every frame
    // while anything is lit (and after, with none, for the light to fade out).
    void SetLocalGi(const std::vector<LocalGiPatch>& patches, const Vector3& center, float dt);
    void SetLocalGiEnabled(bool on) { localGiOn_ = on; }
    // The bounces after the patches' followed by the probes themselves (LocalGiPass::SetFeedback):
    // the patches given are then the first bounce alone.
    void SetLocalGiFeedback(bool on) { localGiFeedback_ = on; }
    // What moves and stands in that light's way this frame (bodies, as capsules): it shades the
    // first bounce (LocalGiPass::First). `on` false: the first bounce stays with the probes.
    void SetLocalGiBlockers(const std::vector<LocalGiPass::Blocker>& blockers, bool on = true) { localGiBlockers_ = blockers, localGiFirst_ = on; }
    // The light those patches are of, as a cone (range 0: none): what it lights on what stands
    // still is bounced by the probes, so the screen's own bounce (SetScreenBounce) leaves it out.
    void SetLocalGiLight(const Vector3& position, const Vector3& direction, float coneCos, float range) {
        localGiLightPos_ = Vector4(position, range), localGiLightDir_ = Vector4(direction, coneCos);
    }
    const LocalGiPass* LocalGi() const { return localGi_.get(); }
    int  StaticOccluderCount() const { return occluderCount_; }
    // Sets the uniforms of point_lights.glsl and scene_light.glsl on a shader that is bound.
    // uniforms false: the maps and buffers bound, the uniforms left as the shader holds them (they
    // were set at its first draw of this pass, DrawSubmission).
    void BindLightingExtras(const Shader& shader, bool uniforms = true) const;
    // Sets the sun's cascades (sun_shadow.glsl) on a shader that is bound: for what is drawn outside this renderer's own passes.
    void BindSunShadow(const Shader& shader) const;
    // The sun through glass (sun_shadow.glsl SunThroughGlass): the glass drawn from the sun into
    // each cascade, what it lets through and how near the sun the nearest pane is; and those
    // bound for a shader (units 38 and 39; one texel of nothing when there is no glass).
    void RenderGlassShadows();
    void CreateGlassShadowNone();
    void BindGlassShadow(const Shader& shader) const;
    uint32_t glassShadowColour_ = 0, glassShadowDepth_ = 0, glassShadowNoneColour_ = 0, glassShadowNoneDepth_ = 0;
    uint32_t glassShadowFbo_[4] = {0, 0, 0, 0};
    int      glassShadowRes_ = 0;
    bool     glassShadowsOn_ = false, glassShadows_ = true;
    std::shared_ptr<Shader> glassShadowShader_;

    // How much of the sun a shadow takes away (scene_light.glsl). 0: the old 0.65.
    void  SetShadowStrength(float strength) { shadowStrength_ = strength; }
    float GetShadowStrength() const { return shadowStrength_; }
    // Light as it is (pbr_common.glsl, uPhysical): no cap on a specular peak below the HDR
    // target's range, so the sun's glint in chrome or water goes past white and blooms. Off: the
    // older look, every peak cut to a few times the light that falls.
    void SetPhysicalShading(bool on) { physical_ = on; }
    bool IsPhysicalShading() const { return physical_; }

    // A box of baked light probes on a regular grid (scene_light.glsl). Each probe is the light
    // arriving there as irradiance: for red, green and blue, four numbers (from all round, and
    // its lean towards +X, +Y, +Z), so that a surface facing n receives a + dot(lean, n).
    // `Red`, `Green`, `Blue`: Count.x * Count.y * Count.z probes of four floats, x fastest, then
    // y, then z. Surfaces inside the box take their indirect diffuse light from the probes in
    // place of the sky; reflections of the sky are scaled by ambient luma / SkyRef.
    struct LightProbeVolume {
        Vector3 Min{0.0f}, Max{0.0f};  // the first and the last probe
        int     CountX = 0, CountY = 0, CountZ = 0;
        float   NormalOffset = 0.3f;   // m off the surface the probes are read at
        float   SkyRef = 0.0f;         // the ambient luma of a probe under the open sky (0: reflections not scaled)
        std::vector<float> Red, Green, Blue;
        // How far each probe sees each way (scene_light.glsl): a picture ReachWidth x ReachHeight
        // of two floats a texel (the mean distance to what stands round the probe, the mean of
        // its square; a negative mean: the probe is inside something), each probe a tile of
        // ReachTile x ReachTile texels, ReachPerRow tiles to a row, in the probes' order. Up to
        // ReachMax metres. Empty: probes count by nearness alone.
        std::vector<float> Reach;
        int   ReachWidth = 0, ReachHeight = 0, ReachTile = 0, ReachPerRow = 0;
        float ReachMax = 0.0f;
        // A world volume (coarse probes over a whole open place): Sky, four numbers a probe as
        // Red's, of the sky's light (luma) arriving there, and SkyOpen the same for a probe with
        // nothing round it; Red, Green, Blue then hold only the light bounced off surfaces. The
        // shaders cut the sky's own light by how much of it is seen each way and add the bounce
        // (scene_light.glsl). Empty: Red, Green, Blue are all the light there, sky and all.
        std::vector<float> Sky;
        Vector4            SkyOpen{0.0f};
    };
    void SetLightProbes(const LightProbeVolume& volume, const std::vector<ProbeBrick>& bricks = {});
    void SetProbeBlend(size_t index, float value);
    void ClearLightProbes();
    bool HasLightProbes() const { return probeOn_; }
    // Reflections of what is on the screen (scene_light.glsl, screenReflection): a smooth surface
    // mirrors what the last frame showed where its reflected ray meets this frame's depth; where
    // it meets nothing on the screen, the room's or the sky's reflection stays. On by default.
    void SetScreenReflections(bool on) { screenReflections_ = on; }
    // The shadow of what touches (a foot on the floor, a cup on a table), followed through the
    // picture's own depth for this many metres towards each light (0: none; 0.25 is usual).
    void SetContactShadows(float metres) { contactShadow_ = metres; }
    // A rough surface's reflection of the screen, blurred by its roughness (on; off: sharp).
    void SetReflectionBlur(bool on) { reflectionBlur_ = on; }
    // Light bounced off what is not in the baked light (what moves: a car beside a wall tints it),
    // followed through the picture for this many metres (0: none; 2 is usual). BouncePass.
    void SetScreenBounce(float metres) { bounceReach_ = metres; }
    // The light the ground in the open sends back up: what falls on it (sun and sky), times its
    // colour. Added, where no baked light covers a point, to what faces the ground (scene_light.glsl).
    void SetGroundBounce(const Vector3& light) { groundBounce_ = light; }
    // The baked light (surfaces, probes) times `scale` (on), or as baked (off): light baked under
    // one sun, as the day turns past it.
    void SetBakedLightScale(const Vector3& scale, bool on) { bakedScale_ = on ? Vector4(scale, 1.0f) : Vector4(0.0f); }
    // Stars over a sky the game makes (IBLData::SkyOpen above 0): a star's peak light (0: none).
    void SetStars(float light) { stars_ = light; }
    // A lens in focus `focus` m away, sharp `range` m either side, the rest a blur up to
    // `maxBlur` of the picture's height wide (0: none; a portrait lens 0.012). For filmed scenes.
    // nearShare: how much of that blur what is nearer than the focus gets (a player's own body, kept clear in play).
    void SetDepthOfField(float focus, float range, float maxBlur, float nearShare = 1.0f) { dofFocus_ = focus, dofRange_ = range, dofMaxBlur_ = maxBlur, dofNearShare_ = nearShare; }
    // What is behind glass bent by it (the distortion passes); off: seen straight through.
    void SetGlassRefraction(bool on) { glassRefraction_ = on; }
    // The sun's light through glass coloured and dimmed by it; off: the glass casts nothing.
    void SetGlassShadows(bool on) { glassShadows_ = on; }
    // The GPU's time of each stretch of the G-buffer and GI work (the depth span), when On.
    GpuMarks&       GiMarks() { return giMarks_; }
    const GpuMarks& GiMarks() const { return giMarks_; }
    // The camera under water (LensPass.h): set every frame it is, Enabled false when it is not.
    void SetUnderwater(const UnderwaterSettings& s) { underwater_ = s; }
    const UnderwaterSettings& GetUnderwater() const { return underwater_; }
    // The camera's own movement smeared over the share of the frame its shutter is open (0:
    // none; a film camera 0.5).
    // `keepCentre` 1: only towards the picture's edges (behind a car, the car itself and the road
    // ahead stay sharp, what goes past at the sides streaks: speed, without a blurred car).
    void SetMotionBlur(float shutter, float keepCentre = 0.0f) { motionShutter_ = shutter, motionKeepCentre_ = keepCentre; }
    bool GetScreenReflections() const { return screenReflections_; }

    // A texture the caller rewrites as often as it likes (TextureMaterial::ShadingMap): width *
    // height RGBA floats, kept as half floats, read linear and clamped at its edges.
    static uint32_t CreateShadingMap(int width, int height);
    static void     UpdateShadingMap(uint32_t texture, const float* rgba, int width, int height);
    static void     DeleteTexture(uint32_t texture);

    // Local reflections (scene_light.glsl): a room's own picture of itself, a prefiltered cubemap
    // (IBLProcessor) made at `Position`, shown on what is inside the box Min..Max with the
    // reflected ray followed to the box's walls (parallax-corrected). Up to kMaxReflectionProbes;
    // where boxes overlap the first of the list shows. The cubemaps stay the caller's (all of
    // one size: they are copied into one array of cubemaps, read through one texture unit).
    struct ReflectionProbe {
        Vector3  Min{0.0f}, Max{0.0f}, Position{0.0f};
        uint32_t Cubemap = 0;      // prefiltered: each mip a rougher surface's view
        int      MipLevels = 5;
        float    Ambient = 0.0f;   // the light probes' ambient luma at Position: a darker corner reflects darker (0: not scaled)
        float    Fade = 0.3f;      // m outside the box over which it fades out
    };
    static constexpr int kMaxReflectionProbes = 16;
    void SetReflectionProbes(const std::vector<ReflectionProbe>& probes);
    const std::vector<ReflectionProbe>& GetReflectionProbes() const { return reflectionProbes_; }

    // Light scattered by the air (VolumetricPass): how much it scatters per metre (0: clear air,
    // the pass does not run; a misty night about 0.03) and the light from all round it scatters.
    void  SetVolumetric(float densityPerMetre, const Vector3& ambient = Vector3(0.0f)) {
        volumetricDensity_ = densityPerMetre;
        volumetricAmbient_ = ambient;
    }
    // Fog that thins with height, in the same pass: its density per metre at `baseHeight`, and
    // how fast it thins above it (per metre). Summed to `farDistance` for the sky and what is far.
    void  SetHeightFog(float densityAtBase, float falloffPerMetre, float baseHeight, float farDistance = 600.0f) {
        fogDensity_ = densityAtBase;
        fogFalloff_ = falloffPerMetre;
        fogBase_    = baseHeight;
        fogFar_     = farDistance;
    }
    // Specks of dust in the air that catch the light where it falls (VolumetricPass): 0 none, a
    // lived-in room 1. Seen in a sunbeam or a lamp's cone, not in the shade.
    void  SetDust(float amount) { dust_ = amount; }
    float GetVolumetricDensity() const { return volumetricDensity_; }

    void                 SetDirectionalLight(const DirectionalLightData& light);
    void                 ClearDirectionalLight();
    DirectionalLightData GetDirectionalLight() const;
    float                GetSunIntensity() const { return sunGiven_; }  // as given, before the pre-exposure
    // The depth of what the last frame drew, for something to be laid over it; 0 when no pass needed it.
    uint32_t GetSceneDepthTexture() const;
    
    // Shadow map access (for external renderers like SkinnedModel)
    uint32_t GetShadowDepthTexture() const;
    Matrix4 GetLightSpaceMatrix() const;
    const Matrix4& GetProjectionMatrix() const { return sceneData_.ProjectionMatrix; }
    float GetAOStrength() const { return sceneData_.AOStrength; }
    float GetAORadius() const { return sceneData_.AORadius; }
    uint32_t GetSSAOTexture() const { return ssaoTexture_; }
    int GetScreenWidth() const { return screenWidth_; }
    bool IsShortRangeAOActive() const { return screenProbeReady_ && screenProbes_ && screenProbes_->Config().ShortRangeAO; }
    bool IsShadowsEnabled() const;
    void SetShadowsEnabled(bool enabled) { sceneData_.ShadowsEnabled = enabled; }
    void SetSSAOEnabled(bool enabled) { ssaoEnabled_ = enabled; }
    bool IsSSAOEnabled() const { return ssaoEnabled_; }
    float GetHeightFogDensity() const { return fogDensity_; }
    void  SetHeightFogDensity(float densityAtBase) { fogDensity_ = densityAtBase; }

    void SetShadowMapSize(int width, int height);
    void SetShadowDistance(float distance);
    void SetShadowOrthoSize(float size);
    void SetAmbientStrength(float strength);
    void SetAOStrength(float strength);
    void SetAORadius(float radius);
    // The occlusion's blur keeps to each pixel's own surface (SSAOPass::SetBilateral); off: a
    // plain box across depth edges, to compare.
    void SetAOBilateral(bool on) { aoBilateral_ = on; }
    void SetAOBlur(int r) { aoBlur_ = r; }  // the blur's square, 2 r + 1 pixels a side (0: SSAOPass's own)

    // What the camera saw at a world point in the frame just drawn, before the post: the scene's
    // radiance (the HDR target, linear, no exposure) and the screen-space occlusion, each the
    // mean of a square of 2 r + 1 pixels round where the point lands. For test rooms whose
    // numbers have a closed form: no tone curve and no 8 bits between the light and the check.
    // Reads the GPU back (a stall): for captures, not every frame.
    struct PointReading {
        bool      onScreen = false;  // in front of the camera and inside the picture
        bool      hidden   = false;  // a nearer surface covers it there
        glm::vec2 pixel{0.0f};       // where it lands, from the bottom left
        glm::vec3 radiance{0.0f};
        float     ao       = 1.0f;   // 1: nothing occludes it (also when there is no SSAO)
        float     aoNoise  = 0.0f;   // the occlusion's spread about a plane fitted over the square (grain, not slope)
        float     depthGap = 0.0f;   // the point's distance less the depth buffer's there, m
        // The world point the depth buffer has at the middle of the pixels read: where the light
        // read came from (a pixel's middle is up to half a pixel from where the point lands).
        glm::vec3 sampled{0.0f};
    };
    PointReading ReadPoint(const glm::vec3& world, int r = 2) const;
    
    // PBR Environment lighting
    void SetEnvironmentLighting(const IBLData& ibl);
    const IBLData& GetEnvironmentLighting() const { return iblData_; }
    const IBLData& GetGivenEnvironmentLighting() const { return iblGiven_; }  // as set, before the pre-exposure
    
    // HDR Exposure control
    void SetExposure(float exposure) { sceneData_.Exposure = exposure; }
    float GetExposure() const { return sceneData_.Exposure; }
    
    // Radiance Cascades (Global Illumination) - 2D Screen-Space
    void SetRadianceCascadesEnabled(bool enabled);
    bool IsRadianceCascadesEnabled() const;
    RadianceCascadeConfig& GetRadianceCascadeConfig();
    const RadianceCascadeConfig& GetRadianceCascadeConfig() const;
    RadianceCascadesPass* GetRadianceCascadesPass() { return radianceCascades_.get(); }
    
    // Sparse Radiance Cascades (Global Illumination) - 3D World-Space
    void SetSparseRCEnabled(bool enabled);
    bool IsSparseRCEnabled() const;
    SparseRCConfig& GetSparseRCConfig();
    SparseRadianceCascades* GetSparseRadianceCascades() { return sparseRC_.get(); }
    SceneVoxelizer* GetSceneVoxelizer() { return voxelizer_.get(); }
    
    // SSGI (Screen Space Global Illumination) - HBIL
    void SetSSGIEnabled(bool enabled);
    bool IsSSGIEnabled() const;
    SSGIConfig& GetSSGIConfig();
    const SSGIConfig& GetSSGIConfig() const;
    SSGIPass* GetSSGIPass() { return ssgiPass_.get(); }
    // The diffuse GI of screen probes traced on the screen and through lit voxels (Lumen's Screen
    // Probe Gather: ScreenProbeGather.h, gi/VoxelLighting.h). When on it takes the place of the
    // sky's diffuse light and the fills (its rays that meet nothing see the sky), and of SSGI. On unless
    // turned off: the engine's own GI, its probes sharing their rays as split radiance cascades
    // (gi/SplitCascades.h; ScreenProbeConfig::Split).
    void SetScreenProbeGi(bool on) { screenProbeGi_ = on; }
    bool IsScreenProbeGi() const { return screenProbeGi_; }
    // The screen probes' light on every surface times this (1: as gathered). Above 1 their rays leave
    // the last picture out and take the voxels' light alone: that picture has the light so multiplied
    // in it, and it would grow from frame to frame.
    void  SetScreenProbeIntensity(float times) { screenProbeIntensity_ = times > 0.0f ? times : 0.0f; }
    float GetScreenProbeIntensity() const { return screenProbeIntensity_; }
    // The voxels' own glow (gi::VoxelLighting::SetGlow): off where the lamps stand for what glows.
    void SetScreenProbeGlow(bool on) { screenProbeGlow_ = on; }
    bool ScreenProbeGiDrawn() const { return screenProbeReady_; }  // this frame
    ScreenProbeGather& ScreenProbes() {  // (made the first time it is asked for, to set it up)
        if (!screenProbes_) screenProbes_ = std::make_unique<ScreenProbeGather>();
        return *screenProbes_;
    }
    gi::VoxelLighting*  GetVoxelLighting() { return voxelLighting_.get(); }
    // The screen probes' GI as it is in a game just begun: the voxels made anew round the eye at the next frame,
    // no history. (Moved with the eye instead, a level stays where it was filled until the eye has gone
    // some voxels: what a place reads then depends, by some 3 %, on where the eye came from.)
    void ResetGi();
    // The frame just drawn, once more in each of these views of the screen probes (ScreenProbeConfig::
    // DebugView's numbers): `shown` gets each finished picture as it would have been with that view on (RGB
    // rows from the bottom, w x h). Called between two frames, the frame's textures still as it left them;
    // nothing of it reaches the next one. With StageDump active each view's light goes there too, linear and
    // pre-exposed (view_NN), and view 16's number (spread). Views 13, 16 and 17 need KeepTraced set
    // before the frame. Not steadied with TAA on. Reads the GPU back: for captures. False: nothing to draw.
    bool DrawProbeViews(const std::vector<int>& views, const std::function<void(int view, std::vector<uint8_t> pixels, int w, int h)>& shown);
    // The screen probes' light steadied from frame to frame before it is used (TemporalResolve.h):
    // what hides the noise they leave where they cut their history short.
    void SetTemporalResolve(bool on) { temporalResolveOn_ = on; }
    // The fog lit by the light from round about where it is (gi/FogGiVolume.h), with the screen probes.
    void SetFogGi(bool on) { fogGiOn_ = on; }
    // The G-buffer without its position and emissive targets when nothing reads them (on by
    // default; off: all five drawn every frame, as before).
    void SetLeanGBuffer(bool on) { leanGBuffer_ = on; }
    bool IsFogGi() const { return fogGiOn_; }
    // Temporal anti-aliasing of the whole picture: drawn a fraction of a pixel aside each frame (8 places
    // in turn) and mixed with what it was (Unreal's TAA: its jitter and its 4 % of the new frame).
    // Off by default: it softens the picture while the eye moves.
    void SetTaa(bool on) { taaOn_ = on; }
    bool IsTaa() const { return taaOn_; }
    // The scene drawn at this share of the picture's width and height, and the picture put together from several frames'
    // pixels (TemporalUpscale.h). Needs SetTaa and the post-processing; 1: as many pixels as are shown.
    void  SetRenderScale(float share) { renderScale_ = std::clamp(share, 0.5f, 1.0f); }
    float RenderScale() const { return renderScale_; }
    bool IsTemporalResolve() const { return temporalResolveOn_; }
    // The voxels' finest size (m) and how many a level has along a side: made again with them at the
    // next frame (0: as they are by default, or by SE_GI_VOXEL and SE_GI_VOXEL_RES).
    void  SetGiVoxels(float finest, int resolution) { giVoxelSize_ = finest, giVoxelRes_ = resolution; }
    float GiVoxelSize() const { return giVoxelSize_; }
    // The finest size the scene asks for (m, 0: the default), under SE_GI_VOXEL and SetGiVoxels: 0.125 for rooms, whose windows and
    // doors it has to tell apart; 0.25 for open country, where it reaches twice as far.
    void  SetSceneGiVoxel(float finest) { giVoxelScene_ = finest; }
    float SceneGiVoxel() const { return giVoxelScene_; }
    // How far from the eye the scene asks its voxels to reach (m, 0: four levels), under SE_GI_VOXEL_LEVELS: each level past the
    // fourth takes 220 MB. For open country seen from above; levels of a city or rooms change their light with it.
    void  SetSceneGiReach(float metres) { giReachScene_ = metres; }
    int   GiVoxelRes() const { return giVoxelRes_; }
    
    // Screen size management (needed for GBuffer and RC)
    void SetScreenSize(int width, int height);

    // Culling settings
    // What is cut out (leaves, grass, impostors' cards) laid into the depth first, with no colour,
    // then shaded only where it is the nearest: each pixel of a crown shaded once, not once a layer
    // of leaves. On by default.
    void SetCutoutDepthPrepass(bool on) { cutoutPrepass_ = on; }
    bool CutoutDepthPrepass() const { return cutoutPrepass_; }
    // The scene pass starts from the G-buffer's depth, copied, when the G-buffer was drawn this
    // frame at the picture's size: every surface in it (opaque and cut out) is then shaded only
    // where it is the nearest, and nothing is laid into the depth a second time (the cut-out
    // pre-pass is not drawn). Off: the pre-pass, to compare. On by default.
    void SetDepthFromGBuffer(bool on) { depthFromGBuffer_ = on; }
    bool DepthFromGBuffer() const { return depthFromGBuffer_; }

    void SetFrustumCullingEnabled(bool enabled) {
        frustumCullingEnabled_ = enabled;
    }
    void SetOcclusionCullingEnabled(bool enabled);
    bool IsFrustumCullingEnabled() const {
        return frustumCullingEnabled_;
    }
    bool IsOcclusionCullingEnabled() const {
        return occlusionCullingEnabled_;
    }

    OcclusionCuller& GetOcclusionCuller() {
        return occlusionCuller_;
    }

    RenderStats GetStats() const {
        return stats_;
    }
    void ResetStats() {
        stats_.Reset();
    }
    
    // Global PBR material override for testing
    void SetGlobalMaterialOverride(PBRMaterialParams* params) {
        globalMaterialOverride_ = params;
    }
    void ClearGlobalMaterialOverride() {
        globalMaterialOverride_ = nullptr;
    }
    PBRMaterialParams* GetGlobalMaterialOverride() const {
        return globalMaterialOverride_;
    }
    
    // Cascaded Shadow Maps control
    void SetCSMEnabled(bool enabled) { csmEnabled_ = enabled; }
    // The single wide shadow map of the sun is what is read when the cascades are off; with them
    // drawn it is not read at all, and is left undrawn. `always`: drawn anyway (to compare).
    void SetSunMapAlways(bool always) { sunMapAlways_ = always; }
    // Each cascade drawn with only what can shadow what it holds (a mesh that knows its box);
    // off: everything into every cascade (to compare).
    void SetCascadeCulling(bool on) { cascadeCulling_ = on; }
    // A caster drawn into a cascade only if it stands near enough up the sun's rays to shade
    // what the cascade holds (its height over the cascade, along the sun's elevation); off: every
    // caster in the light's column, 600 m long (to compare).
    void SetCasterReachCulling(bool on) { casterReachCull_ = on; }
    // How far from the camera the cascades reach (m). 100 by default.
    void  SetCascadeDistance(float metres) { cascadeFar_ = metres > 1.0f ? metres : 1.0f; }
    float GetCascadeDistance() const { return cascadeFar_; }
    // How far the sun's shadows go past the cascades' distance, in two coarser maps (m; 0: no further).
    void SetSunFar(float metres) { sunFar_ = metres; }
    // Cluster geometry (ClusterRenderer.h): meshes added once, their copies placed each frame
    // between BeginScene and EndScene; drawn in every pass as the scene's own meshes are.
    ClusterRenderer& Clusters();
    // Every static mesh submitted made cluster geometry and drawn as it (AutoClusters.h).
    AutoClusters& AutoClustering();
    bool IsCSMEnabled() const { return csmEnabled_; }
    void SetVisualizeCascades(bool enabled) { visualizeCascades_ = enabled; }
    bool IsVisualizeCascadesEnabled() const { return visualizeCascades_; }
    void SetCSMSplitLambda(float lambda);
    
    // Debug visualization modes: 0=off, 1=AO, 2=Normals, 3=Roughness, 4=Metallic
    void SetDebugMode(int mode) { debugMode_ = mode; }
    int GetDebugMode() const { return debugMode_; }
    // A debug view that model.frag alone draws is on: plain meshes are then drawn with it one by one, not in batches.
    bool DebugAsksModelShader() const { return debugMode_ > 6 || visualizeCascades_; }

    // The picture without light, for runs that are not about how it looks: every surface in its own
    // colour (unlit.glsl) under a flat sky. No shadow map, G-buffer, GI, occlusion, air, clouds,
    // history or lens is drawn. Taken at the next BeginFrame.
    void SetUnlit(bool on) { unlitAsked_ = on; }
    bool IsUnlit() const { return unlit_; }
    // The shader to draw with: its SE_UNLIT variant while the picture is unlit, else itself.
    std::shared_ptr<Shader> UnlitOr(const std::shared_ptr<Shader>& shader) const;

   private:
    struct Submission {
        std::shared_ptr<VertexArray> vertex_array;
        std::shared_ptr<Material>    material;
        Matrix4                      Transform{1.0f};
        bool                         CastsShadows   = true;
        bool                         ReceiveShadows = true;
        float                        BoundingRadius = 1.0f;
        Vector3                      Center{0.0f};
        bool                         BoundsKnown = false;  // Center and BoundingRadius from the mesh's own box
        uint32_t                     ObjectId = 0;
        std::shared_ptr<TextureMaterial> textureMaterial;  // PBR texture data
        Vector3                      EmissiveColor{0.0f, 0.0f, 0.0f};  // Emissive for GI
        float                        EmissiveFactor = 0.0f;             // Emission intensity
        
        // Per-object PBR material override
        bool                         UseCustomPBR = false;
        Vector4                      BaseColor{1.0f, 1.0f, 1.0f, 1.0f};
        float                        Metallic = 0.0f;
        float                        Roughness = 0.5f;
        float                        Reflectance = 0.5f;
        float                        AO = 1.0f;
        float                        LodFade = 0.0f;  // SubmitFaded's; 0: drawn whole
        int                          Batch   = -1;    // SubmitBatch's: its copies are batches_[Batch]
        bool                         Seen    = true;  // false: drawn into the shadow maps only
        int                          Cluster = -1;    // >= 0: a ClusterRenderer material list (vertex_array a stand-in)
        bool                         Merged  = false; // ... drawn with the rest of them by a shadow map (CullShadowClusters, DrawSunClusters)
    };
    // The program to draw a submission with: for a cluster list the shader's SE_CLUSTERS variant (its
    // vertex shader reads cluster geometry, cluster_fetch.glsl; and SE_CLUSTER_BONES while skinned
    // copies are placed), else the shader itself. That code in every program held registers at every
    // vertex of every draw (the shadow's: 90 of them, 23 without).
    Shader&                 ShaderFor(Shader& shader, const Submission& s) const;
    // The plain cluster casters in a shadow map's planes, culled on the GPU (-1: not this time, each
    // list is drawn on its own); then drawn with one command.
    int  CullShadowClusters(const Vector4 planes[6], const Matrix4& lightSpace, int size);
    void DrawShadowClusters(int view, const Matrix4& lightSpace);
    std::shared_ptr<Shader> ClusterVariant(const Shader& shader) const;

    bool TracksMovers() const { return gi::StillMeshes::MoversOn() && screenProbeGi_; }
    void NoteStill(const std::shared_ptr<VertexArray>& mesh, const ClusterRenderer::Look& look, const Matrix4& world);
    std::vector<const StillParts::Part*> stillAsks_;  // this frame's
    StillParts*                                        stillInto_ = nullptr;  // between BeginStill and EndStill
    bool TrackMover(VertexArray& mesh, const glm::mat4& world, const TextureMaterial* look, const glm::vec3& glow);
    void GatherStill();
    gi::StillMeshes                              still_;
    std::vector<gi::VoxelLighting::Mover>       moversNow_;     // this frame's
    std::vector<std::pair<glm::vec3, glm::vec3>> moverRefresh_;  // boxes of the voxels to fill again
    uint64_t                                    placeFrame_ = 1;
    std::vector<glm::vec3>                      panelsMoved_;  // doors that moved this frame, for the screen probes

    struct SceneData {
        Matrix4                 ViewMatrix;
        Matrix4                 ProjectionMatrix;
        Matrix4                 view_projection_matrix;
        DirectionalLightData    directional_light;
        Matrix4                 LightSpaceMatrix{1.0f};
        glm::ivec2              ShadowMapSize{1024, 1024};
        unsigned int            ShadowFramebuffer  = 0;
        unsigned int            ShadowDepthTexture = 0;
        std::shared_ptr<Shader> ShadowShader;
        std::shared_ptr<Shader> InstancedShadowShader;
        std::shared_ptr<Shader> SkinnedShadowShader;
        std::shared_ptr<Shader> CutoutShadowShader;  // what is cut out or fading (IsCutout)
        float                   ShadowDistance  = 100.0f;
        float                   ShadowOrthoSize = 10.0f;
        float                   AmbientStrength = 0.2f;
        float                   AOStrength      = 0.5f;
        float                   AORadius        = 1.0f;
        float                   Exposure        = 1.0f;  // HDR exposure (1.0 = neutral)
        bool                    ShadowsEnabled  = true;
        Vector3                 CameraPosition{0.0f};    // For GI occlusion
        const Camera*           CurrentCamera = nullptr; // For CSM
        std::vector<Submission> Submissions;
    };
    
    IBLData iblData_;  // as drawn with: iblGiven_ at the pre-exposure
    std::vector<PointLightData> pointLights_;  // as drawn with: lampsGiven_ at the pre-exposure
    // The lamps' uniform block (BindLightingExtras), written again when lampBlockAge_ moves on: the
    // lamps were set, or their shadow maps given out.
    mutable uint32_t lampBlock_        = 0;
    mutable uint64_t lampBlockWritten_ = 0;
    uint64_t         lampBlockAge_     = 1;
    mutable bool     lampCubes_        = false;
    // Moves on where the uniforms every draw of a pass shares may change (a frame, the scene pass, the
    // glass pass): DrawSubmission sets them again at each shader's first draw after (Shader::PassStamp).
    uint64_t passStamp_ = 1;
    // What was given, before the pre-exposure (each set again from these when it changes).
    float                       preExposure_ = 1.0f;
    IBLData                     iblGiven_;
    std::vector<PointLightData> lampsGiven_;
    float                       sunGiven_ = 0.0f;  // the sun's intensity as given
    float    shadowStrength_ = 0.0f;
    bool     physical_ = false;
    // Light probes: one 3D texture on unit 15, the probes' red, green, blue (and, for a world
    // volume, sky) numbers one block of z after the other (probeSlabs_ blocks).
    bool     probeOn_ = false;
    uint32_t probeTexture_ = 0;
    int      probeSlabs_ = 3;
    int      brickCount_ = 0;
    Vector4  brickCenter_[ProbeBrick::MaxBricks]{}, brickHalf_[ProbeBrick::MaxBricks]{}, brickSize_[ProbeBrick::MaxBricks]{};
    Vector4  probeSkyOpen_{0.0f};
    Vector3  probeMin_{0.0f}, probeInvSpan_{0.0f}, probeCount_{1.0f};
    float    probeNormalOffset_ = 0.3f, probeSkyRef_ = 0.0f;
    uint32_t probeReachTexture_ = 0;   // unit 24
    // The last frame's picture before the lens (unit 26), and how the world was seen then.
    bool     screenReflections_ = true;
    PictureHistory history_;
    uint32_t picture_ = 0;  // this frame's, before the lens: hdrColorTexture_, or what the temporal pass made of it
    float    contactShadow_ = 0.0f, bounceReach_ = 0.0f;
    Vector3  groundBounce_{0.0f};
    Vector4  bakedScale_{0.0f};
    float    stars_ = 0.0f;
    void     BuildLightClusters();
    void     BuildDecalBuffers();  // the marks and their cells, once a frame
    uint32_t decalBuffer_ = 0, decalCellBuffer_ = 0;
    DecalPictures decalPictures_;  // (unit 45)
    TextureWants  textureWants_;
    bool     decalCells_ = false;
    bool     lightClusters_ = true, clusterReady_ = false, reflectionBlur_ = true;
    bool     lightPassesDone_ = false;
    int      clusterFrom_ = 24;
    uint32_t clusterBuffer_ = 0;
    Vector4  clusterInfo_{0.0f};
    float    dofFocus_ = 4.0f, dofRange_ = 1.0f, dofMaxBlur_ = 0.0f, dofNearShare_ = 1.0f, motionShutter_ = 0.0f, motionKeepCentre_ = 0.0f;
    UnderwaterSettings underwater_;
    Matrix4  lensPrevViewProj_{1.0f};
    bool     lensPrevValid_ = false;
    std::vector<Decal> decals_;
    bool     bounceReady_ = false;
    bool     ssgiReady_   = false;  // SSGI traced this frame (it needs last frame's picture)
    float    screenProbeIntensity_ = 1.0f;
    bool     screenProbeGi_ = true, screenProbeReady_ = false, screenProbeGlow_ = true;
    std::unique_ptr<ScreenProbeGather>  screenProbes_;
    std::unique_ptr<gi::ScreenLight>    screenLight_;  // SE_SCREEN_LIGHT=1: in place of the probes' two textures
    bool RunScreenLight(const ScreenProbeGather::Inputs& from);
    // The post passes over hdrColorTexture_ into a framebuffer, set for a view of the probes (0: the picture).
    void RunPost(uint32_t picture, int giView, uint32_t framebuffer, int width, int height);
    std::unique_ptr<gi::VoxelLighting>  voxelLighting_;
    // The lamps as the GI last saw them, in the order given (the same lamp at the same place in the
    // list: else it moved), and the voxel levels lit since a lamp was last switched on or off.
    struct LampPose {
        Vector3 at{0.0f}, dir{0.0f};
        float   range = 0.0f, cone = -2.0f;
    };
    std::vector<LampPose> lampPoses_;
    int                   voxelLitSinceSwitch_ = 0;
    std::unique_ptr<gi::FogGiVolume>    fogGi_;
    // The same by gi::AirLight, with SE_AIR_LIGHT=1; both, held to the truth, with SE_AIR_CHECK.
    std::unique_ptr<gi::AirLight>       airLight_;
    std::unique_ptr<gi::AirLightCheck>  airCheck_;
    bool                                airLightReady_ = false;
    void                                BeginAirLight(bool on, uint32_t sky, const glm::vec3& skyMipsScaleHistory);
    void                                FinishAirLight(bool on);
    void                                BindAirLight(const Shader& shader) const;
    bool                                fogGiOn_ = true, fogGiReady_ = false;
    std::unique_ptr<class TemporalResolve> temporalResolve_, taaResolve_, viewResolve_;
    bool                                taaOn_    = false;
    uint32_t                            taaFrame_ = 0;
    float                               renderScale_ = 1.0f;
    glm::vec2                           drawnJitter_{0.0f};  // where this frame's pixels stand, from their middles
    std::unique_ptr<class TemporalUpscale> upscale_;
    bool                                Upscales() const;
    glm::ivec2                          DrawnSize(int width, int height);
    glm::vec2                           PictureJitter();
    bool                                UpscalePicture();
    Matrix4                             taaPlainProjection_{1.0f};  // this frame's projection without the jitter
    bool                                temporalResolveOn_ = true;
    uint32_t                            probeGiTexture_    = 0;  // what the shaders read as the probes' light this frame
    uint32_t                            probeGiSpecTexture_ = 0; // ... and as their light along the mirrored way
    uint32_t                            lightProfiles_ = 0;      // SetLightProfile: a 2D array texture, one layer each
    float                               giVoxelSize_ = 0.0f;  // 0: the default
    float                               giReachScene_ = 0.0f;  // (SetSceneGiReach)
    float                               giVoxelScene_ = 0.0f;  // the scene's own (SetSceneGiVoxel)
    int                                 giVoxelRes_  = 0;
    std::unique_ptr<class BouncePass> bouncePass_;
    // Which way each still lamp is shut in (LampReach.h); off: SE_LAMP_REACH=0.
    std::unique_ptr<class LampReach> lampReach_;
    std::unique_ptr<class SunReach>  sunReach_;
    // The tiles of the cascades the picture reads (sun_census.comp), worked out from this frame's
    // depth: the cascades are then drawn after the G-buffer. False: not told, all of each is drawn.
    bool CountSun();
    // Whether telling them can pay: the sun's reach is known, or trees sway in the cascades drawn every frame.
    bool SunWorthCounting() const;
    bool SunReachKnown() const;
    std::shared_ptr<class ComputeShader> sunCensus_;
    uint32_t sunTiles_       = 0;
    bool     sunDepthThere_  = false;  // this frame's depth is drawn (RenderLightPasses)
    bool     sunTilesTold_   = false, sunCensusTried_ = false;
    uint64_t sunCounted_     = 0;  // frames told, over the run
    Vector3  occluderLo_{0.0f}, occluderHi_{0.0f};  // the box round what stands still
    uint64_t sunDark_ = 0;                          // casters left out of the cascades by it, over the run (not the clusters)
    Vector4  probeReachInfo_{0.0f};
    std::vector<ReflectionProbe> reflectionProbes_;
    uint32_t reflectionArray_ = 0;   // their cubemaps, one after the other, on unit 19
    bool     spotShadowsEnabled_ = true;
    // What stands still, for the lamps' traced shadows: a tree of boxes (SSBO binding 4) over the
    // shapes (binding 5).
    uint32_t occluderNodes_ = 0, occluderShapes_ = 0, occluderStamp_ = 0;
    std::vector<gi::VoxelLighting::Glowing> occluderGlows_;  // those that glow
    std::unique_ptr<LocalGiPass> localGi_;
    std::unique_ptr<ClusterRenderer> clusters_;
    std::unique_ptr<AutoClusters>    autoClusters_;
    // Submit without AutoClusters: drawn as it is.
    void SubmitPlain(const std::shared_ptr<VertexArray>& vertexArray, const std::shared_ptr<Material>& material, const Matrix4& transform,
                     bool castsShadows, bool receiveShadows, float boundingRadius, const std::shared_ptr<TextureMaterial>& textureMaterial,
                     const Vector3& emissiveColor, float emissiveFactor);
    bool                         localGiFeedback_ = false, localGiFirst_ = false;
    std::vector<LocalGiPass::Blocker> localGiBlockers_;
    std::vector<LocalGiPatch>   localGiPatches_;
    Vector3  localGiCenter_{0.0f};
    float    localGiDt_ = 0.0f;
    bool     localGiOn_ = true, localGiSet_ = false;
    Vector4  localGiLightPos_{0.0f}, localGiLightDir_{0.0f};
    bool     leanGBuffer_ = true;
    bool     hasMirrorShapes_ = false;
    int      occluderCount_ = 0;
    void     RenderSpotShadowPass();
    void     RenderOmniShadowPass();
    void     UpdateLampReach();  // which way each still lamp is shut in, before the scene is lit
    struct OmniSlot {
        Vector3  position{0.0f};
        float    range = 0.0f;
        bool     ready = false;  // its cube of what stands still is drawn
        bool     stale = false;  // the cube that is read holds something that moved: to be redone
        uint64_t drawn = 0;      // the frame the cube that is read was last redone
    };
    uint32_t omniShadowFBO_ = 0, omniShadowArray_ = 0;   // the cubes, on unit 25
    OmniSlot omniSlots_[kMaxOmniShadows];
    int      omniShadowOf_[kMaxPointLights] = {};        // for each point light: its cube; -1: none
    uint64_t omniFrame_ = 0;
    // Clear glass (a TextureMaterial with Glass over 0): left out of the scene pass, the G-buffer
    // and the depth, and drawn last, blended (RenderGlassPass).
    static bool IsGlass(const Submission& s);
    // Glass the sun's light goes through (into the glass maps, not the cascades: it casts no dark
    // shadow, whatever its CastsShadows says): not water, not a cluster.
    bool PassesSun(const Submission& s) const;
    void        DrawSubmission(const Submission& submission);
    // What DrawSubmission is made of (SceneRendererDraw.cpp). `pass`: the shader's first draw of the pass.
    struct Program {
        std::shared_ptr<Shader> Use;
        bool Layered = false, Cutout = false, Own = false;  // Own: not the material's shader itself, a variant of it
    };
    Program PickProgram(const Submission& submission) const;
    void    SendShading(Shader& shader, const Submission& submission, bool layered) const;
    void    SendPass(Shader& shader) const;
    void    SendLook(Shader& shader, const Submission& submission) const;
    void    SendOverride(Shader& shader) const;
    void    SendCustomLook(Shader& shader, const Submission& submission) const;
    void    BindOcclusion(Shader& shader, bool pass) const;
    void    BindSky(Shader& shader, bool pass) const;
    void    BindIndirect(Shader& shader, bool pass) const;
    void    BindCascades(Shader& shader, bool pass) const;
    void    DrawShaded(Shader& shader, const Submission& submission, bool cutout);
    void        RenderGlassPass();
    // SceneRendererGlass.cpp: the glass, with what is seen through it by RoughGlass where SE_GLASS=1.
    void                        RenderGlass();
    void                        RenderSeenThroughGlass();
    void                        DrawGlassFacts(bool solidsOnly);
    static bool                 Spreads(const Submission& s);
    glm::ivec4                  PixelsOf(const Submission& s, glm::ivec2 size) const;
    std::shared_ptr<RoughGlass> roughGlass_;
    std::vector<const Submission*> glassQueue_;
    // Open water (TextureMaterial::Shading water): drawn with the glass, then laid into the
    // G-buffer's depth so that the air, the occlusion and the lens see its surface, not the floor.
    static bool IsWater(const Submission& s);
    void        WriteWaterDepth();
    // Cut out by its colour's alpha, two-sided, lit through, or fading between levels of detail
    // (TextureMaterial::Cutout, SubmitFaded): drawn by the shaders' SE_CUTOUT variants.
    static bool IsCutout(const Submission& s);
    // An impostor's card (TextureMaterial::kShadingImpostor): placed by the vertex shader.
    static bool IsImpostor(const Submission& s);
    // OctahedralCard.cpp: whether they can be drawn as the renderer is set, and what their shader reads.
    static bool IsOctahedral(const TextureMaterial* look);
    static void BindOctahedral(Shader& shader, const TextureMaterial& look);
    // Surfaces lit once a pixel (KeptSurfaces.cpp): a wood's triangles are smaller than a pixel, and shading each
    // of them lit most pixels several times over. The G-buffer keeps such a surface whole (packed_surface.glsl), and one
    // triangle over the screen lights them all, with the same model.frag. SE_KEEP_SURFACES=0: off.
    bool CanKeepSurfaces() const;
    bool KeepsSurface(const Submission& s) const;       // a batch's copies, or a cut-out cluster list, of a plain material
    void DrawKeptSurfaces(const Frustum* view, bool clustersOnly = false);  // into the G-buffer; view: what is off it is left out
    void LightKeptSurfaces(const Submission& any);      // in the scene pass, its depth taken from the G-buffer
    void DrawKeptLight(const Shader& shader);
    static void BindSurfaceMaps(const Shader& shader, const TextureMaterial& look);  // surface_maps.glsl's maps
    bool        keepSurfaces_ = false, lightingKept_ = false;
    // Whether the scene pass is lit as nearly every one is, with what pass_facts.glsl takes as given: its opaque draws then use
    // model.frag's SE_FIXED_PASS, without the code of what is off. Only with SE_FIXED_PASS=1.
    bool PassIsUsual() const;
    bool passIsUsual_ = false;
    // Whether a submission is laid into the depth before the scene pass shades it (SetCutoutDepthPrepass):
    // cut out, seen, not glass, not moved by the wind (foliage: left to the scene pass, as before
    // the G-buffer's shader swayed it too).
    static bool Prepassed(const Submission& s);
    bool        cutoutPrepass_ = true, cutoutPrepassDone_ = false;
    // SetDepthFromGBuffer: whether it is on, whether the G-buffer was drawn this frame, whether
    // the scene pass took its depth; the copy's shader and its empty vertex array.
    bool                    depthFromGBuffer_ = true, gbufferDrawn_ = false, depthReused_ = false;
    std::shared_ptr<Shader> depthCopyShader_;
    uint32_t                depthCopyVao_ = 0;
    bool                    CopyGBufferDepth();
    // The uniforms the cut-out shaders read, and its colour map on unit 1 (the shadows' and the
    // G-buffer's; the scene pass binds its own maps).
    static void BindCutout(Shader& shader, const Submission& s, bool colourMap);
    // SubmitBatch's copies this frame: each one's transform (its share of the pixels in [0][3])
    // and the sphere it lies in; each batch's run of them. What one view keeps of them (CullBatches)
    // is copied, batch after batch, into a buffer of the view's own.
    struct BatchRun {
        uint32_t first = 0, count = 0;
        bool     casts = true;  // (batches_' own: whether it casts shadows)
    };
    struct BatchView {
        uint32_t               buffer = 0;
        std::vector<BatchRun>  runs;  // by batch
        std::vector<glm::mat4> kept;
    };
    std::vector<glm::mat4> batchTransforms_;
    std::vector<glm::vec4> batchSpheres_;
    std::vector<BatchRun>  batches_;
    BatchView              batchAll_, batchCamera_, batchCascade_;
    bool                   batchAllReady_ = false, batchCameraReady_ = false;
    // Fills `view` with the copies whose sphere `keep` keeps (all of them: no `keep`), of the
    // batches that cast shadows only if `castersOnly`.
    void CullBatches(BatchView& view, const std::function<bool(const glm::vec4&)>& keep, bool castersOnly);
    const BatchView& AllBatches();
    const BatchView& CameraBatches();
    // Draws a submission's mesh with `shader` (bound): at its transform, or, a batch, the copies
    // `view` keeps of it (each pass's own; none: all of them).
    void DrawGeometry(Shader& shader, const Submission& s, const BatchView* view = nullptr);
    std::function<void(SceneRenderer&)> submitHook_;
    float    shadingTime_ = 0.0f;
    uint32_t glassBehind_ = 0;
    CloudSettings             clouds_;
    AtmosphereSettings        atmosphere_;
    CloudPass::Shade          cloudShade_;
    std::vector<ParticleData> particles_;
    std::shared_ptr<Shader>   particleShader_;
    uint32_t                  particleVao_ = 0, particleVbo_ = 0;
    size_t                    particleCapacity_ = 0;
    void                      RenderParticlePass();
    bool                      ParticlesTakeLight() const;
    int      glassBehindW_ = 0, glassBehindH_ = 0, glassBehindFormat_ = 0;
    bool     glassBehindOn_ = false;
    int      glassPass_     = 0;  // what a pane's draw writes (model.frag uGlassPass): 1 its let-through, 2 its own light, 3 its offsets
    // The glass's offsets of what is seen through it, summed over the panes (RGBA16F, the size of
    // the picture, tested against its depth), and the pass that reads the picture bent by them.
    uint32_t glassDistortTex_ = 0, glassDistortFbo_ = 0;
    int      glassDistortW_ = 0, glassDistortH_ = 0;
    uint32_t glassDistortDepth_ = 0;  // the picture's depth it was made with
    bool     glassRefraction_   = true;
    // Behind rough glass (Unreal's r.Refraction.Blur): the nearest pane's distance (R16F, blended
    // by min), and the picture's mips, each blurred by 2 of its pixels, its distance in alpha; made
    // from a plain halving of the one above (glassDown_), blurred across (glassAcross_), then up.
    uint32_t glassClosestTex_ = 0, glassClosestFbo_ = 0;
    uint32_t glassChain_ = 0;
    int      glassChainLevels_ = 0, glassChainW_ = 0, glassChainH_ = 0;
    std::vector<uint32_t> glassChainFbo_, glassDown_, glassDownFbo_, glassAcross_, glassAcrossFbo_;
    std::shared_ptr<Shader> glassCopyShader_, glassDownShader_, glassBlurShader_;
    uint32_t glassFrame_ = 0;
    void ReleaseGlassChain();
    uint32_t glassEmptyVao_ = 0;
    std::shared_ptr<Shader> glassRefractShader_;
    struct SpotSlot {
        Vector3 position{0.0f}, direction{0.0f};
        float   range = 0.0f, cone = 0.0f;
        bool    ready = false;  // its layer of what stands still is drawn
        bool    stale = false;  // the layer that is read is to be made again (it held what moved, or is new)
    };
    SpotSlot spotSlots_[kMaxSpotShadows];
    uint32_t spotShadowFBO_ = 0, spotShadowArray_ = 0;
    int      spotShadowCount_ = 0;
    Matrix4  spotShadowMatrix_[kMaxSpotShadows];
    int      spotShadowOf_[kMaxPointLights] = {};  // for each point light: its layer in the array + 1 is sent; -1 here: none
    // For each point light with a map (spot or cube): how much of the shadow of what moves it
    // gives (ChooseLampShadows' fade; 1 in full).
    float    lampShadowFade_[kMaxPointLights] = {};
    float    volumetricDensity_ = 0.0f;
    Vector3  volumetricAmbient_{0.0f};
    float    fogDensity_ = 0.0f, fogFalloff_ = 0.2f, fogBase_ = 0.0f, fogFar_ = 600.0f;
    float    dust_ = 0.0f;

    // Instanced submission for batched rendering
    struct InstancedSubmission {
        std::shared_ptr<InstancedMesh> instancedMesh;
        std::shared_ptr<Material>      material;
        bool                           castsShadows   = true;
        bool                           receiveShadows = true;
        glm::vec3                      EmissiveColor = glm::vec3(0.0f);
        float                          EmissiveFactor = 0.0f;
    };

    std::vector<InstancedSubmission> instancedSubmissions_;
    // Whether each batch of copies stands still, for the lamps' shadows (drawn once with what
    // stands still, or every frame with what moves): still once its copies have not changed for
    // kInstancedSettle frames. A batch that starts or stops moving, or is no longer submitted,
    // has the lamps' kept maps it reaches drawn again (TrackInstanced, before the shadow passes).
    // (Before, any batch at all counted as moving: every lamp with a map redrew its moving layer
    // every frame wherever the batch was.)
    struct InstancedTrack {
        std::weak_ptr<InstancedMesh> mesh;
        uint64_t                     version = 0, seen = 0;
        int                          stillFrames = 0;
        bool                         still = false, bounded = false;
        Vector3                      centre{0.0f};
        float                        radius = 0.0f;
    };
    static constexpr int kInstancedSettle = 8;
    std::unordered_map<const InstancedMesh*, InstancedTrack> instancedTrack_;
    uint64_t instancedFrame_ = 0;
    void TrackInstanced();
    void ForgetKeptShadows(bool bounded, const Vector3& centre, float radius);
    // The batch stands still (TrackInstanced); `reaches`: what of it may be in the lamp's reach.
    bool InstancedStill(const InstancedSubmission& s) const;
    bool InstancedReaches(const InstancedSubmission& s, const Vector3& at, float range) const;
    void DrawInstancedShadows(const Matrix4& lightSpace, const Frustum& inView, const PointLightData& l, bool moves);

    // Skinned model submission for shadow casting
   public:
    // The ball a character is taken to be in, wherever its limbs are: 2 m round where it stands (one
    // lying down is within that of its root), more for one drawn larger than life.
    static Vector4 SkinnedSphere(const Matrix4& world) {
        const float scale = std::max({glm::length(Vector3(world[0])), glm::length(Vector3(world[1])), glm::length(Vector3(world[2])), 1.0f});
        return Vector4(Vector3(world[3]), 2.0f * scale);
    }
    // Whether a character placed so can be on the screen this frame (SetFrustumCullingEnabled).
    bool SkinnedInView(const Matrix4& world) const;

   private:
    // The characters a lamp reaches, into one view of its map: `fov` radians wide, `size` texels.
    void DrawLampFigures(const Matrix4& lightSpace, const Frustum& inView, const PointLightData& l, float fov, int size);
    std::vector<SkinnedSubmission> skinnedSubmissions_;
    std::vector<uint32_t>          figureCommands_;  // glDrawElementsIndirect's five numbers each
    std::vector<Vector4>           figureBoxes_;     // centre, half size, for each command
    uint32_t                       figureCommandBuf_ = 0, figureBoxBuf_ = 0;
    bool                           figuresTested_    = false;  // this frame's commands are on the GPU, the hidden ones' emptied
    void                           TestFigures();
    // Where what is drawn into the G-buffer was last frame (its movement target): the submissions;
    // the skinned meshes, with their transforms and bones then.
    struct SkinnedPose {
        Matrix4  transform{1.0f};
        uint32_t first = 0, count = 0;  // its bones in lastBones_
    };
    MotionTracker            submissionMotion_, skinnedMotion_;
    std::vector<SkinnedPose> lastPoses_;
    std::vector<Matrix4>     lastBones_;
    uint32_t                 lastBoneBuffer_  = 0;
    float                    lastShadingTime_ = 0.0f;

    void InitializeShadowResources();
    void DestroyShadowResources();
    void RenderShadowPass();
    void RenderGBufferPass();  // Renders scene to G-Buffer for deferred lighting
    void RenderScenePass();

    SceneData       sceneData_;
    RenderStats     stats_;
    OcclusionCuller occlusionCuller_;
    bool            initialized_             = false;
    bool            frustumCullingEnabled_   = true;
    bool            aoBilateral_             = true;
    int             aoBlur_                  = 0;
    bool            occlusionCullingEnabled_ = true;
    uint32_t        nextObjectId_            = 1;
    
    // Radiance Cascades (Global Illumination) - 2D Screen-Space
    std::unique_ptr<RadianceCascadesPass> radianceCascades_;
    
    // Sparse Radiance Cascades (Global Illumination) - 3D World-Space
    std::shared_ptr<SceneVoxelizer> voxelizer_;
    std::unique_ptr<SparseRadianceCascades> sparseRC_;
    
    // G-Buffer for deferred lighting
    std::unique_ptr<GBufferPass> gbuffer_;
    std::shared_ptr<Shader> gbufferShader_;
    std::shared_ptr<Shader> octahedral_;  // SE_SHADOW: into the sun's maps
    bool                    octahedralTried_ = false, octahedralRefused_ = false;
    std::shared_ptr<Shader> gbufferInstancedShader_;
    std::shared_ptr<Shader> gbufferSkinnedShader_;
    
    // SSGI (Screen Space Global Illumination)
    std::unique_ptr<SSGIPass> ssgiPass_;
    
    // Screen dimensions for RC initialization
    int screenWidth_ = 1280;
    int screenHeight_ = 720;
    
    // Global PBR material override for testing
    PBRMaterialParams* globalMaterialOverride_ = nullptr;
    
    // Skybox rendering
    std::shared_ptr<Shader> skyboxShader_;
    uint32_t skyboxVAO_ = 0;
    uint32_t skyboxVBO_ = 0;
    bool skyboxInitialized_ = false;
    
    void InitSkybox();
    void RenderSkybox();
    
    // Cascaded Shadow Maps
    std::unique_ptr<CascadedShadowMap> csm_;
    bool csmEnabled_ = true;
    bool sunMapAlways_ = false;
    bool cascadeCulling_ = true;
    bool casterReachCull_ = true;
    float cascadeFar_ = 100.0f;
    float sunFar_     = 1600.0f;
    float SunFar() const;
    uint32_t shadowTimer_[6] = {};  // GPU timestamps round the sun's shadow maps: three frames of a start and an end
    // A span of the frame timed on the GPU (RenderStats' *GpuMs): its start and end each frame, read
    // back three frames later, when the GPU is long done with them.
    struct GpuSpan {
        uint32_t queries[6] = {};
        uint32_t frames     = 0;
        void     Begin(float& ms);
        void     End();
        void     Release();
    };
    GpuSpan depthSpan_, sceneSpan_, afterSpan_, prepassSpan_, localGiSpan_, glassSpan_, glassShadowSpan_;
    GpuMarks giMarks_;
    uint32_t shadowTimerFrames_ = 0;
    bool visualizeCascades_ = false;
    int debugMode_ = 0;  // 0=off, 1=AO, 2=Normals, 3=Roughness, 4=Metallic
    bool unlitAsked_ = false, unlit_ = false;  // SetUnlit; as this frame is drawn
    bool Lit() const { return debugMode_ == 0 && !unlit_; }
    void TakeUnlit();
    // The end of a frame (SceneRendererFinish.cpp).
    void FinishUnlitFrame();
    void SetUpOcclusion();
    void SetUpLens();
    void SetUpClouds();
    void SetUpAir();
    void FillAirSun(VolumetricPass::Frame& f) const;
    void FillAirLamps(VolumetricPass::Frame& f) const;
    void ResolvePicture();
    bool KeepsPicture() const;
    void KeepPicture();
    void CopyPicture(uint32_t from, uint32_t to) const;
    void ShowProbeView();
    // A lamp as the shaders read it (point_lights.glsl's block, air_light.glsl).
    struct LampRows {
        Vector4 PosRange, Color, DirCone, Extra;
    };
    LampRows LampForShaders(size_t i) const;
    bool RenderCSMPass();  // false: the cascades were not drawn this frame
    // The sun's cascades kept from frame to frame, as Unreal's r.Shadow.CSMCaching keeps them: each
    // cascade's map of what stays put (the level's meshes, the batches' copies) is kept in the
    // cascade map's cache layer, and each frame copied back (scrolled by the texels the cascade moved
    // on its grid; its depths do not move: CascadedShadowMap), the strip it scrolled in and the tiles
    // where something changed drawn again (Unreal's scrolling draws the strip; it draws the whole
    // cache again where we draw the tiles), and what moves drawn over it. Drawn again whole when the
    // sun turns, the cascade's size changes, it moves past a quarter of its map, or the casters' reach
    // leaves the band it was drawn with. SE_SUN_CACHE=0: every frame drawn whole; 2: what is kept is
    // drawn anew in every frame (to compare: the same picture, or a tile is stale).
    struct SunCacheItem {
        uint64_t  key;
        glm::vec4 sphere;  // w < 0: no bounds known
    };
    struct SunCacheSlot {
        bool      valid = false;
        glm::mat4 matrix{1.0f};  // the cache layer's texels are where this one put them
        glm::vec3 dir{0.0f};
        float     radius = 0.0f, lo = 0.0f, hi = 0.0f;  // the band along the sun its casters were kept from
        int       res = 0;
        // What stays put in the cascade, in triangles, when it was last drawn whole; kept only past
        // SE_SUN_CACHE_MIN of them (the copy back costs 0.2 ms a cascade: under it, drawing them is cheaper).
        uint64_t  triangles = 0;
        bool      worth     = false;
        // What came or went since the cascade was last drawn (its frames may be skipped).
        std::vector<glm::vec4> owed;
        bool                   owedUnbounded = false;  // ... one of them with no bounds
        void Owe(const std::vector<glm::vec4>& changed, bool unbounded) {
            constexpr size_t kMost = 4096;  // (past it, drawn again whole)
            valid = valid && owed.size() + changed.size() <= kMost;
            if (!valid) owed.clear(), owedUnbounded = false;
            else owed.insert(owed.end(), changed.begin(), changed.end()), owedUnbounded = owedUnbounded || unbounded;
        }
    };
    void                      PrepareSunCache();
    enum class SunCasters { All, Still, Moving };
    int                       DrawSunClusters(SunCasters which, int cascade, const Matrix4& lightSpace, const Matrix4& region);
    float                     SunTexel(int cascade) const;  // metres
    bool                      sunClusters_ = true;  // the cascade being drawn has clusters to draw list by list
    glm::vec3                 sunDirWas_{0.0f};     // the last frame's
    std::vector<SunCacheItem> sunItems_, sunItemsWere_;
    std::vector<SunCacheItem> sunStill_;  // the clusters' part of them, of ClusterRenderer::StillVersion sunStillOf_
    std::vector<ClusterRenderer::StillCopy> sunStillCopies_;
    uint64_t                  sunStillOf_ = 0, sunStillOrder_ = 0;
    void                      FillSunStill();
    uint64_t                  sunOrder_ = 0;  // a number for the last frame's, in the order they came
    std::vector<glm::vec4>    sunChanged_;  // the spheres of what came or went since the last frame
    bool                      sunUnbounded_ = false;  // ... one of them with no bounds
    SunCacheSlot              sunCache_[CASCADE_COUNT];
    // The two far cascades drawn every other frame, in turn (RenderCSMPass): how each was last drawn.
    struct SunTurn {
        CascadeData data;
        glm::vec3   dir{0.0f};
        uint64_t    drawn = 0;  // the turn it was drawn in (0: never)
        int         res   = 0;
    };
    SunTurn                   sunTurns_[CASCADE_COUNT];
    bool                      KeepFarCascade(int cascade, const SunTurn& was, const glm::vec3& lightDir) const;
    uint64_t                  sunTurn_ = 0;
    uint64_t                  sunKept_ = 0;  // cascades kept as they were, over the run
    void                      SendCascades(const Shader& shader) const;
    uint64_t                  sunCacheCounts_[5] = {};  // cascades kept as they were, patched, drawn again; tiles' rectangles drawn; drawn whole as before (not worth keeping)
    uint64_t                  sunCacheTriangles_[CASCADE_COUNT] = {}, sunCacheFrames_ = 0;  // what stays put in each cascade, summed over the frames
    uint64_t                  sunCacheWhy_[9]    = {};  // why drawn again (RenderCSMPass)
    
    // Post-Processing Pipeline
    std::unique_ptr<PostProcessPipeline> postProcessPipeline_;
    bool postProcessEnabled_ = true;
    
    // Screen-Space Ambient Occlusion (standalone, not in post-process pipeline)
    std::unique_ptr<SSAOPass> ssaoPass_;
    bool ssaoEnabled_ = true;
    GLuint ssaoTexture_ = 0;  // Cached texture from ssaoPass_
    
    // HDR Scene Framebuffer (for post-processing input)
    GLuint hdrFBO_ = 0;
    static constexpr GLint kHdrFormat = GL_RGBA16F;  // the picture before the lens
    GLuint hdrColorTexture_ = 0;
    int hdrWidth_ = 0, hdrHeight_ = 0;  // as it was made
    GLuint hdrDepthRBO_ = 0;
    void InitHDRFramebuffer();
    void DestroyHDRFramebuffer();
    
    // Frame state for post-process restoration
    GLint originalFBO_ = 0;
    GLint storedViewport_[4] = {0, 0, 0, 0};
    
public:
    // Post-process access
    PostProcessPipeline* GetPostProcessPipeline() { return postProcessPipeline_.get(); }
    void SetPostProcessEnabled(bool enabled) { postProcessEnabled_ = enabled; }
    bool IsPostProcessEnabled() const { return postProcessEnabled_; }
};

}  // namespace se
