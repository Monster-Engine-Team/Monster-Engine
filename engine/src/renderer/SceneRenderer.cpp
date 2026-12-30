#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/TemporalResolve.h"
#include "engine/renderer/LampShadowFade.h"
#include "engine/renderer/gi/FogGiVolume.h"
#include "engine/renderer/gi/AirLight.h"
#include "engine/renderer/gi/AirLightCheck.h"

#include "engine/renderer/gi/ScreenLight.h"
#include "engine/renderer/gi/SplitCascades.h"
#include "engine/renderer/gi/WorldCascades.h"
#include "engine/renderer/PreExposure.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <glad/glad.h>
#include <stb_image.h>

#include <gtc/matrix_transform.hpp>
#include <gtc/type_ptr.hpp>
#include <vector>

#include "engine/Log.h"
#include "engine/ShaderPreprocessor.h"
#include "engine/core/Project.h"
#include "engine/debug/FrameProfiler.h"
#include "engine/renderer/AutoClusters.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/Frustum.h"
#include "engine/renderer/BakedLight.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/GBufferPass.h"
#include "engine/renderer/InstancedMesh.h"
#include "engine/renderer/LocalGiPass.h"
#include "engine/renderer/RadianceCascadesPass.h"
#include "engine/renderer/RenderCommand.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/LayeredMaterial.h"
#include "engine/renderer/OceanSurface.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/SSGIPass.h"
#include "engine/renderer/BouncePass.h"
#include "engine/renderer/LampReach.h"
#include "engine/renderer/SunReach.h"
#include "engine/renderer/ComputeShader.h"
#include "engine/renderer/LensPass.h"
#include "engine/renderer/SSAOPass.h"
#include "engine/renderer/VolumetricPass.h"
#include "engine/animation/SkinnedMesh.h"
#include "engine/renderer/StageDump.h"
#include "engine/renderer/BloomPass.h"
#include "engine/renderer/TonemappingPass.h"
#include "engine/renderer/FXAAPass.h"
#include "engine/renderer/PictureMeter.h"
#include "engine/renderer/ScreenBlurPass.h"
#include "engine/renderer/ColorGradingPass.h"

namespace {
constexpr const char* kShadowVertexSource = R"(#version 430 core
layout(location = 0) in vec3 a_Position;
layout(location = 10) in mat4 a_Instance;  // SubmitBatch's copy (model.vert)

uniform mat4 uLightSpaceMatrix;
uniform mat4 uModel;
uniform int  uInstanced;
//SE_CLUSTER_FETCH

void main() {
    mat4 model    = uModel;
    vec3 position = a_Position;
    if (uInstanced == 1) {
        model       = a_Instance;
        model[0][3] = 0.0, model[1][3] = 0.0, model[2][3] = 0.0;
    }
#ifdef SE_CLUSTER_FETCH
    vec3 n, t, b;
    vec2 uv;
    if (uClusters >= 1 && !seClusterFetch(model, position, n, uv, t, b)) {
        gl_Position = seClusterNowhere();
        return;
    }
#endif
    gl_Position = uLightSpaceMatrix * model * vec4(position, 1.0);
}
)";

// What is cut out by its colour's alpha or fading between levels of detail: its shadow has the
// same holes (TextureMaterial::AlphaCutoff, SceneRenderer::SubmitFaded).
constexpr const char* kCutoutShadowVertexSource = R"(#version 430 core
layout(location = 0) in vec3 a_Position;
layout(location = 2) in vec2 a_TexCoord;
layout(location = 10) in mat4 a_Instance;  // SubmitBatch's copy (model.vert)

uniform mat4  uLightSpaceMatrix;
uniform mat4  uModel;
uniform int   uInstanced;
uniform float uLodFade;
// An impostor's card (TextureMaterial::kShadingImpostor; as impostor.glsl places it for the eye):
// turned to the sun, its picture the one taken from the sun's side.
uniform int   uShading;
uniform vec4  uShadingParams[2];
uniform vec3  uToLight;
out vec2 v_TexCoord;
flat out float v_LodFade;
//SE_CLUSTER_FETCH

void main() {
    mat4 model    = uModel;
    vec3 position = a_Position;
    vec2 texCoord = a_TexCoord;
    v_LodFade     = uLodFade;
    if (uInstanced == 1) {
        model       = a_Instance;
        v_LodFade   = model[0][3];
        model[0][3] = 0.0, model[1][3] = 0.0, model[2][3] = 0.0;
    }
#ifdef SE_CLUSTER_FETCH
    vec3 n, t, b;
    if (uClusters >= 1 && !seClusterFetch(model, position, n, texCoord, t, b)) {
        gl_Position = seClusterNowhere();
        return;
    }
#endif
    v_TexCoord = texCoord;
    if (uShading == 5) {
        vec4  P0    = uShadingParams[0], P1 = uShadingParams[1];
        float s     = length(model[1].xyz);
        vec3  foot  = (model * vec4(P0.x, P0.w, P0.y, 1.0)).xyz;
        vec3  L     = normalize(uToLight);
        vec3  d     = vec3(L.x, 0.0, L.z);
        vec3  toSun = length(d) > 1e-4 ? normalize(d) : vec3(0.0, 0.0, 1.0);
        vec3  right = vec3(toSun.z, 0.0, -toSun.x);
        vec3  local = transpose(mat3(model)) * toSun;  // (the turn undone; its scale does not change the angle)
        float view  = mod(floor(atan(local.x, local.z) / 6.2831853 * P1.w + 0.5) + P1.w, P1.w);
        // Leant back to face the sun itself, about the picture's middle, and as long across the
        // sun's rays as the tree is: its height seen slanting, and a quarter of its crown's width
        // seen from above. Upright, a high sun saw only the crown's side: a forest's floor 12%
        // brighter than under the leaves themselves; with the whole width, 21% darker (a crown is
        // not a box); with a quarter, the same within 1% (forest_clearing, exposure fixed).
        float h     = (P1.x - P0.w) * s;
        float span  = h * length(d) + 0.5 * P0.z * s * max(L.y, 0.0);
        vec3  up    = normalize(cross(L, right));
        vec3  world = foot + vec3(0.0, 0.5 * h, 0.0) + right * (position.x * P0.z * s) + up * ((position.y - 0.5) * span);
        v_TexCoord  = (vec2(mod(view, P1.y), floor(view / P1.y + 1e-3)) + texCoord) / P1.yz;
        gl_Position = uLightSpaceMatrix * vec4(world, 1.0);
        return;
    }
    gl_Position = uLightSpaceMatrix * model * vec4(position, 1.0);
}
)";

constexpr const char* kCutoutShadowFragmentSource = R"(#version 330 core
in vec2 v_TexCoord;
flat in float v_LodFade;     // 0: whole; > 0: the share of the texels this level draws; < 0: the rest
uniform sampler2D uAlbedoMap;
uniform float uAlphaCutoff;  // 0: whole
float seDither(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
void main() {
    if (v_LodFade != 0.0) {
        float d = seDither(gl_FragCoord.xy);
        if (v_LodFade > 0.0 ? d >= v_LodFade : d < -v_LodFade) discard;
    }
    if (uAlphaCutoff > 0.0 && texture(uAlbedoMap, v_TexCoord).a < uAlphaCutoff) discard;
}
)";

// The G-buffer's depth into the scene pass's (SetDepthFromGBuffer), the nearer of the two kept:
// the characters, drawn before the scene pass, are in it already and not in the G-buffer.
constexpr const char* kDepthCopyVertexSource = R"(#version 330 core
void main() {
    vec2 p      = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));  // one triangle over the screen
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

constexpr const char* kDepthCopyFragmentSource = R"(#version 330 core
uniform sampler2D uDepth;
void main() {
    gl_FragDepth = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
}
)";

constexpr const char* kShadowFragmentSource = R"(#version 330 core
void main() {
    // depth only
}
)";

// Instanced shadow shader - reads transform from instance buffer
constexpr const char* kInstancedShadowVertexSource = R"(#version 330 core
layout(location = 0) in vec3 a_Position;

// Per-instance data (Mat4 uses locations 3-6)
layout(location = 3) in mat4 a_InstanceTransform;

uniform mat4 uLightSpaceMatrix;

void main() {
    vec4 world_pos = a_InstanceTransform * vec4(a_Position, 1.0);
    gl_Position = uLightSpaceMatrix * world_pos;
}
)";

// Skinned shadow shader - includes bone matrix transforms
// MUST match vertex attribute layout from skinned_model.vert:
// location 5 = a_BoneIds, location 6 = a_BoneWeights
constexpr int MAX_SHADOW_BONES = 128;
constexpr const char* kSkinnedShadowVertexSource = R"(#version 330 core
layout(location = 0) in vec3 a_Position;
layout(location = 5) in ivec4 a_BoneIds;
layout(location = 6) in vec4 a_BoneWeights;

uniform mat4 uLightSpaceMatrix;
uniform mat4 uModel;
uniform mat4 uBoneMatrices[128];
uniform int uHasBones;

void main() {
    vec4 localPos = vec4(a_Position, 1.0);
    
    if (uHasBones == 1) {
        mat4 boneTransform = mat4(0.0);
        for (int i = 0; i < 4; i++) {
            int boneId = a_BoneIds[i];
            float weight = a_BoneWeights[i];
            if (boneId >= 0 && boneId < 128 && weight > 0.0) {
                boneTransform += uBoneMatrices[boneId] * weight;
            }
        }
        // Handle case where no weights were applied
        if (boneTransform[0][0] == 0.0 && boneTransform[1][1] == 0.0 && 
            boneTransform[2][2] == 0.0 && boneTransform[3][3] == 0.0) {
            boneTransform = mat4(1.0);
        }
        localPos = boneTransform * localPos;
    }
    
    gl_Position = uLightSpaceMatrix * uModel * localPos;
}
)";

constexpr GLint kHdrFormat = GL_RGBA16F;  // the picture before the lens

// Pre-computed uniform names to avoid string allocations in render loop
constexpr const char* kCascadeMatrixNames[se::CASCADE_COUNT] = {
    "uCascadeMatrices[0]", "uCascadeMatrices[1]", "uCascadeMatrices[2]",
    "uCascadeMatrices[3]", "uCascadeMatrices[4]", "uCascadeMatrices[5]"
};
constexpr const char* kCascadeSplitNames[se::CASCADE_COUNT] = {
    "uCascadeSplits[0]", "uCascadeSplits[1]", "uCascadeSplits[2]",
    "uCascadeSplits[3]", "uCascadeSplits[4]", "uCascadeSplits[5]"
};
constexpr const char* kShadingParamNames[6] = {"uShadingParams[0]", "uShadingParams[1]", "uShadingParams[2]",
                                               "uShadingParams[3]", "uShadingParams[4]", "uShadingParams[5]"};
constexpr const char* kSpotShadowMatrixNames[8] = {"uSpotShadowMatrix[0]", "uSpotShadowMatrix[1]", "uSpotShadowMatrix[2]", "uSpotShadowMatrix[3]",
                                                   "uSpotShadowMatrix[4]", "uSpotShadowMatrix[5]", "uSpotShadowMatrix[6]", "uSpotShadowMatrix[7]"};
constexpr float kUnlitSky[4] = {0.42f, 0.55f, 0.70f, 1.0f};  // behind everything in a picture without light (linear)

// What the scene pass starts from, whatever the passes before it left.
void SetScenePassState() {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

// The units the frame's passes share, empty for the next frame.
void UnbindFrameTextures() {
    for (int i = 0; i < 8; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glActiveTexture(GL_TEXTURE0);
}

// Particles in a picture without light: an even grey light all round, no sun, no lamps, no probes.
void SetUnlitParticles(const se::Shader& particles) {
    particles.setFloat("uAmbientStrength", 4.0f);  // (particle.frag's own sky colour times 0.3 of it: near 0.8)
    particles.setFloat("uLightIntensity", 0.0f);
    particles.setInt("uHasIBLCubemaps", 0);
    particles.setInt("uPointLightCount", 0);
    particles.setInt("uProbeOn", 0);
}
}  // namespace

namespace se {

// A lamp's kind for the shaders (uPointLightExtra.z, uLightExtra.z): 0 a lamp, 1 light a surface
// sends on (PointLightData::Bounce), 2 + its Spill for a beam with a core, 4 + its layer for a spot
// with a light profile; and w, 2 + the cosine of the core's half angle (0: no core).
// (acos of the dot gave 0.000345 rad between a direction and itself: its dot came out 0.99999994.
// A still spot then counted as turning every frame, and the GI hurried all the time.)
float SceneRenderer::LampTurn(const Vector3& a, const Vector3& b) {
    return std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b));
}

float SceneRenderer::ShadowFadeAlpha(float resolution) {
    if (resolution > kShadowFadeResolution) return 1.0f;
    if (resolution <= kShadowMinResolution) return 0.0f;
    // (Rescaled so that the first step below the fade resolution is no jump: Unreal's own words.)
    const float inverse = 1.0f / (kShadowFadeResolution - kShadowMinResolution);
    const float first   = std::pow(inverse, kShadowFadeExponent);
    const float ratio   = (resolution - kShadowMinResolution) * inverse;
    return std::clamp((std::pow(ratio, kShadowFadeExponent) - first) / (1.0f - first), 0.0f, 1.0f);
}

// Whether any of a lamp's light (the ball of its reach, or for a spot the part of it inside its
// cone) is in front of each of a view's six planes, `planes` as Gribb and Hartmann take them from
// its matrix (xyz pointing in, w the offset). Per plane, the farthest the lit part reaches along
// the plane's normal: the apex plus the reach times the cosine of the narrowest angle between the
// normal and a direction in the cone (none past 90 degrees off: then the apex alone). Unreal's
// bounding sphere of a cone (ComputeBoundingSphereForCone) holds 16 m round a 28 m torch's middle:
// a torch pointing away from just behind the camera passed for seen.
static bool LampLightInView(const glm::vec4 planes[6], const Vector3& at, float range, const Vector3& dir, float coneCos) {
    const bool  cone = coneCos > -1.0f;
    const float half = cone ? std::acos(std::clamp(coneCos, -1.0f, 1.0f)) : 0.0f;
    for (int k = 0; k < 6; ++k) {
        const Vector3 n(planes[k]);
        const float   apex = glm::dot(n, at) + planes[k].w;
        float         reach = 1.0f;
        if (cone) {
            const float off = std::acos(std::clamp(glm::dot(n, dir), -1.0f, 1.0f)) - half;
            reach           = off <= 0.0f ? 1.0f : std::max(std::cos(off), 0.0f);
        }
        if (apex + range * reach < 0.0f) return false;
    }
    return true;
}

int SceneRenderer::ChooseLampShadows(const std::vector<PointLightData>& lights, const Matrix4& view, const Matrix4& projection, int width, int height, bool spots,
                                     int most, LampShadowPick* picked) {
    if (most <= 0 || !picked) return 0;
    const Matrix4 vp = projection * view;
    glm::vec4     planes[6];
    for (int k = 0; k < 3; ++k) {
        const glm::vec4 row(vp[0][k], vp[1][k], vp[2][k], vp[3][k]), last(vp[0][3], vp[1][3], vp[2][3], vp[3][3]);
        planes[2 * k] = last + row, planes[2 * k + 1] = last - row;
    }
    for (glm::vec4& p : planes) p /= std::max(glm::length(Vector3(p)), 1e-12f);
    const Vector3 eye = Vector3(glm::inverse(view)[3]);
    // Pixels per metre at a metre off (Unreal's ScreenScale: half the picture over the projection's scale).
    const float screenScale = std::max(0.5f * static_cast<float>(width) * std::abs(projection[0][0]), 0.5f * static_cast<float>(height) * std::abs(projection[1][1]));
    // SE_SHADOW_FADE=1: LampShadowFade.h's size and fade in place of the ones here.
    const bool        ownFade = LampShadowFade::Wanted();
    constexpr float   kFinestAsked = 1.0e6f;  // texels: over any map there is, so that near lamps still sort by size
    std::vector<LampShadowPick> all;
    for (size_t i = 0; i < lights.size() && i < static_cast<size_t>(kMaxPointLights); ++i) {
        const PointLightData& l    = lights[i];
        const float           len  = glm::length(l.Direction);
        const bool            spot = l.ConeCos > -1.0f && len >= 1e-5f;
        if (!l.CastShadows || l.Bounce || spot != spots || l.Range <= 0.0f) continue;
        const Vector3 dir = spot ? l.Direction / len : Vector3(0.0f, 0.0f, 1.0f);
        if (!LampLightInView(planes, l.Position, l.Range, dir, spot ? l.ConeCos : -2.0f)) continue;
        // Its size on the screen: the lamp's reach for one that shines all round; for a spot, as
        // Unreal takes it (SpotLightComponent.cpp, GetEffectiveScreenRadius), the sphere inscribed
        // at the cone's end (the reach alone would ask a spot for far more texels than it lights).
        // A cone of 90 degrees or more: as a lamp.
        Vector3     middle = l.Position;
        float       radius = l.Range;
        const float c      = std::clamp(l.ConeCos, -1.0f, 1.0f);
        if (spot && c > 0.0f) middle = l.Position + dir * (l.Range * c), radius = l.Range * std::sqrt(std::max(1.0f - c * c, 0.0f));
        LampShadowPick p;
        p.light      = static_cast<int>(i);
        p.resolution = screenScale * radius / std::max(glm::length(middle - eye), 1.0f) * (spot ? kShadowTexelsPerPixelSpot : kShadowTexelsPerPixelPoint);
        p.fade       = ShadowFadeAlpha(p.resolution);
        if (ownFade) {
            p.resolution = LampShadowTexels({.eye = eye, .lamp = l.Position, .reach = l.Range, .focalPixels = 0.5f * static_cast<float>(height) * std::abs(projection[1][1]),
                                             .most = kFinestAsked, .axis = dir, .cosHalfAngle = spot ? l.ConeCos : -1.0f});
            p.fade       = LampShadowFade::Share(p.resolution);
        }
        if (p.fade > 0.0f) all.push_back(p);
    }
    std::stable_sort(all.begin(), all.end(), [](const LampShadowPick& a, const LampShadowPick& b) { return a.resolution > b.resolution; });
    const int count = std::min(most, static_cast<int>(all.size()));
    for (int k = 0; k < count; ++k) picked[k] = all[static_cast<size_t>(k)];
    return count;
}

// What a lamp's shaders read of its shadow map (point_lights.glsl, air_light.glsl): 0 for none,
// else 1 + its layer, plus 0.45 times how far the shadow of what moves has faded out.
static float ShadowLayerCode(int layer, float fade) {
    return layer < 0 ? 0.0f : static_cast<float>(layer + 1) + 0.45f * (1.0f - std::clamp(fade, 0.0f, 1.0f));
}

static bool Profiled(const SceneRenderer::PointLightData& l) {
    return !l.Bounce && l.Profile >= 0 && l.Profile < SceneRenderer::kMaxLightProfiles && l.ConeCos > -1.0f;
}
static float BeamKind(const SceneRenderer::PointLightData& l) {
    if (l.Bounce) return 1.0f;
    if (Profiled(l)) return 4.0f + static_cast<float>(l.Profile);
    return l.CoreCos > -1.0f && l.ConeCos > -1.0f ? 2.0f + std::clamp(l.Spill, 0.0f, 0.999f) : 0.0f;
}
static float BeamCore(const SceneRenderer::PointLightData& l) {
    return !l.Bounce && !Profiled(l) && l.CoreCos > -1.0f && l.ConeCos > -1.0f ? 2.0f + std::min(std::max(l.CoreCos, l.ConeCos + 1e-4f), 0.9999f) : 0.0f;
}


SceneRenderer::SceneRenderer() {}

SceneRenderer::~SceneRenderer() {
    if (initialized_) { Shutdown(); }
}

void SceneRenderer::Init() {
    if (initialized_) {
        SE_LOG_WARN("SceneRenderer already initialized");
        return;
    }

    SE_LOG_INFO("Initializing SceneRenderer");
    InitializeShadowResources();
    occlusionCuller_.Init();
    
    // Initialize default IBL for outdoor lighting
    iblData_.SetDefaultOutdoor();
    
    // Initialize G-Buffer (will be resized on first frame)
    gbuffer_ = std::make_unique<GBufferPass>();
    
    // Load G-Buffer shaders (may fail if files don't exist, handle gracefully)
    try {
        gbufferShader_ = Shader::CreateFromFiles("assets/shaders/deferred/gbuffer.vert", "assets/shaders/deferred/gbuffer.frag");
        SE_LOG_INFO("G-Buffer shader loaded");
    } catch (const std::exception& e) {
        SE_LOG_ERROR("Error loading gbuffer shader: {}", e.what());
        gbufferShader_.reset();
    }
    
    try {
        gbufferInstancedShader_ = Shader::CreateFromFiles("assets/shaders/deferred/gbuffer_instanced.vert", "assets/shaders/deferred/gbuffer_instanced.frag");
        gbufferSkinnedShader_   = Shader::CreateFromFiles("assets/shaders/deferred/gbuffer_skinned.vert", "assets/shaders/deferred/gbuffer_skinned.frag");
        SE_LOG_INFO("G-Buffer instanced shader loaded");
    } catch (const std::exception& e) {
        SE_LOG_ERROR("Error loading gbuffer instanced shader: {}", e.what());
        gbufferInstancedShader_.reset();
    }
    
    // TODO(GI): Re-enable Radiance Cascades initialization when feature is ready
    // radianceCascades_ = std::make_unique<RadianceCascadesPass>();
    
    // Initialize SSGI pass (will be initialized on first frame with dimensions)
    ssgiPass_ = std::make_unique<SSGIPass>();
    SE_LOG_INFO("SSGI pass created (lazy init)");
    
    // Initialize Cascaded Shadow Maps
    csm_ = std::make_unique<CascadedShadowMap>();
    csm_->Init(2048);  // 2048x2048 per cascade
    CreateGlassShadowNone();
    
    // Initialize Post-Processing Pipeline (will add passes on first frame)
    postProcessPipeline_ = std::make_unique<PostProcessPipeline>();
    SE_LOG_INFO("Post-process pipeline created (lazy init)");
    
    initialized_ = true;
}

void SceneRenderer::Shutdown() {
    if (decalPictures_) glDeleteTextures(1, &decalPictures_);
    decalPictures_ = 0, decalPictureCount_ = 0;
    if (sunCacheFrames_ > 0)
        std::printf("## sun cascades: what stays put, triangles a frame: %.0f %.0f %.0f %.0f; drawn whole as before %llu\n", double(sunCacheTriangles_[0]) / double(sunCacheFrames_),
                    double(sunCacheTriangles_[1]) / double(sunCacheFrames_), double(sunCacheTriangles_[2]) / double(sunCacheFrames_), double(sunCacheTriangles_[3]) / double(sunCacheFrames_),
                    static_cast<unsigned long long>(sunCacheCounts_[4]));
    if (sunReach_) std::printf("## sun reach: %s, filled %d times, %.1f %% open to the sky, %llu casters left out, tiles told in %llu frames%s", sunReach_->Ready() ? "ready" : "not ready", sunReach_->Fills(), 100.0f * sunReach_->LitShare(), static_cast<unsigned long long>(sunDark_), static_cast<unsigned long long>(sunCounted_), "\n");
    if (sunTurn_ > 0) std::printf("## sun turns: %llu far cascades kept in %llu frames%s", static_cast<unsigned long long>(sunKept_), static_cast<unsigned long long>(sunTurn_), "\n");
    if (sunCacheCounts_[0] + sunCacheCounts_[1] + sunCacheCounts_[2] > 0)
        std::printf("## sun cache: cascades kept %llu, patched %llu, drawn again %llu (first %llu, sun or size %llu, reach %llu, unbounded %llu, off grid %llu, moved %llu, tiles %llu, rectangles %llu, depth step %llu); rectangles drawn %llu\n",
                    static_cast<unsigned long long>(sunCacheCounts_[0]), static_cast<unsigned long long>(sunCacheCounts_[1]), static_cast<unsigned long long>(sunCacheCounts_[2]),
                    static_cast<unsigned long long>(sunCacheWhy_[0]), static_cast<unsigned long long>(sunCacheWhy_[1]), static_cast<unsigned long long>(sunCacheWhy_[2]),
                    static_cast<unsigned long long>(sunCacheWhy_[3]), static_cast<unsigned long long>(sunCacheWhy_[4]), static_cast<unsigned long long>(sunCacheWhy_[5]),
                    static_cast<unsigned long long>(sunCacheWhy_[6]), static_cast<unsigned long long>(sunCacheWhy_[7]), static_cast<unsigned long long>(sunCacheWhy_[8]),
                    static_cast<unsigned long long>(sunCacheCounts_[3]));
    for (BatchView* v : {&batchAll_, &batchCamera_, &batchCascade_})
        if (v->buffer != 0) glDeleteBuffers(1, &v->buffer), v->buffer = 0;
    depthSpan_.Release(), sceneSpan_.Release(), afterSpan_.Release(), prepassSpan_.Release(), localGiSpan_.Release(), glassSpan_.Release(), glassShadowSpan_.Release();
    giMarks_.Release();
    if (particleVbo_ != 0) glDeleteBuffers(1, &particleVbo_), particleVbo_ = 0;
    if (glassDistortTex_ != 0) glDeleteTextures(1, &glassDistortTex_), glassDistortTex_ = 0;
    if (glassDistortFbo_ != 0) glDeleteFramebuffers(1, &glassDistortFbo_), glassDistortFbo_ = 0;
    if (glassEmptyVao_ != 0) glDeleteVertexArrays(1, &glassEmptyVao_), glassEmptyVao_ = 0;
    if (glassClosestTex_ != 0) glDeleteTextures(1, &glassClosestTex_), glassClosestTex_ = 0;
    if (glassClosestFbo_ != 0) glDeleteFramebuffers(1, &glassClosestFbo_), glassClosestFbo_ = 0;
    if (lightProfiles_ != 0) glDeleteTextures(1, &lightProfiles_), lightProfiles_ = 0;
    ReleaseGlassChain();
    for (uint32_t* tex : {&glassShadowColour_, &glassShadowDepth_, &glassShadowNoneColour_, &glassShadowNoneDepth_})
        if (*tex != 0) glDeleteTextures(1, tex), *tex = 0;
    for (uint32_t& f : glassShadowFbo_)
        if (f != 0) glDeleteFramebuffers(1, &f), f = 0;
    glassShadowRes_ = 0;
    if (lastBoneBuffer_ != 0) glDeleteBuffers(1, &lastBoneBuffer_), lastBoneBuffer_ = 0;
    if (particleVao_ != 0) glDeleteVertexArrays(1, &particleVao_), particleVao_ = 0;
    if (depthCopyVao_ != 0) glDeleteVertexArrays(1, &depthCopyVao_), depthCopyVao_ = 0;
    depthCopyShader_.reset();
    particleCapacity_ = 0;
    if (!initialized_) return;

    SE_LOG_INFO("Shutting down SceneRenderer");
    
    if (gbuffer_) {
        gbuffer_->Shutdown();
        gbuffer_.reset();
    }
    
    if (radianceCascades_) {
        radianceCascades_->Shutdown();
        radianceCascades_.reset();
    }
    
    if (sparseRC_) {
        sparseRC_->Shutdown();
        sparseRC_.reset();
    }
    
    if (voxelizer_) {
        voxelizer_->Shutdown();
        voxelizer_.reset();
    }
    
    if (ssgiPass_) {
        ssgiPass_->Shutdown();
        ssgiPass_.reset();
    }
    
    if (postProcessPipeline_) {
        postProcessPipeline_->Shutdown();
        postProcessPipeline_.reset();
    }
    
    DestroyHDRFramebuffer();
    SetStaticOccluders({});

    gbufferShader_.reset();
    occlusionCuller_.Shutdown();
    DestroyShadowResources();
    initialized_ = false;
}

void SceneRenderer::BeginFrame() {
    SE_PROFILE_SCOPE_COLOR("SceneRenderer::BeginFrame", ProfilerColors::Clouds);
    TakeUnlit();
    
    // Get viewport dimensions (needed by other code)
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    int width = viewport[2];
    int height = viewport[3];
    
    // Store original FBO to restore later (used by FinishFrame)
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &originalFBO_);
    storedViewport_[0] = viewport[0];
    storedViewport_[1] = viewport[1];
    storedViewport_[2] = viewport[2];
    storedViewport_[3] = viewport[3];
    
    // Lazy initialization of resources when viewport dimensions change
    if (width > 0 && height > 0 && (screenWidth_ != width || screenHeight_ != height)) {
        screenWidth_ = width;
        screenHeight_ = height;
        
        // Resize existing resources
        if (gbuffer_ && gbuffer_->IsInitialized()) {
            gbuffer_->Resize(width, height);
        }
        
        // Resize SSGI if already initialized
        if (ssgiPass_ && ssgiPass_->IsInitialized()) {
            ssgiPass_->Resize(width, height);
        }
        
        // Resize HDR framebuffer if it exists
        if (hdrFBO_ != 0) {
            DestroyHDRFramebuffer();
        }
        
        // Resize post-process pipeline
        if (postProcessPipeline_ && postProcessPipeline_->IsInitialized()) {
            postProcessPipeline_->Resize(width, height);
        }
        
        // Resize SSAO pass if already initialized
        if (ssaoPass_) {
            ssaoPass_->Resize(width, height);
        }
    } else if (width > 0 && height > 0) {
        // Just update screen size if no resize needed
        screenWidth_ = width;
        screenHeight_ = height;
    }
    
    // Initialize GBuffer if needed but not yet initialized
    if (width > 0 && height > 0 && gbuffer_ && !gbuffer_->IsInitialized()) {
        gbuffer_->Init(width, height);
        SE_LOG_INFO("[GBuffer] Lazy init: {}x{}", width, height);
    }
    
    // Initialize SSGI if enabled but not yet initialized
    if (width > 0 && height > 0 && ssgiPass_ && ssgiPass_->IsEnabled() && !ssgiPass_->IsInitialized()) {
        ssgiPass_->Init(width, height);
        SE_LOG_INFO("[SSGI] Lazy init: {}x{}", width, height);
    }
    
    // Initialize HDR framebuffer and post-process pipeline if enabled
    if (postProcessEnabled_ && width > 0 && height > 0) {
        // Create HDR FBO if not yet initialized
        if (hdrFBO_ == 0) {
            InitHDRFramebuffer();
            SE_LOG_INFO("[PostProcess] HDR FBO initialized: {}x{}", width, height);
        }
        
        // Initialize post-process pipeline with passes
        if (postProcessPipeline_ && !postProcessPipeline_->IsInitialized()) {
            // The planet's air over the world (off until SetAtmosphere): first, on the picture as
            // the scene drew it; the local air, the clouds and the lens come after it.
            postProcessPipeline_->AddPass<AtmospherePass>();
            postProcessPipeline_->AddPass<VolumetricPass>();  // Light scattered by the air (off until SetVolumetric)
            // Clouds as volumes (off until SetClouds). After the air, not before it: the air pass
            // takes a pixel of sky for something infinitely far and lays all its mist over it, and
            // a cloud drawn there first was wiped out by it (a bank cut in two where the ground
            // behind it gave way to the sky). The clouds fade into the distance by themselves.
            postProcessPipeline_->AddPass<CloudPass>();
            postProcessPipeline_->AddPass<UnderwaterPass>();    // The camera under water (off until SetUnderwater)
            postProcessPipeline_->AddPass<DepthOfFieldPass>();  // A lens in focus at one distance (off until SetDepthOfField)
            postProcessPipeline_->AddPass<MotionBlurPass>();    // The camera's own movement, smeared (off until SetMotionBlur)
            postProcessPipeline_->AddPass<BloomPass>();  // HDR bloom effect
            postProcessPipeline_->AddPass<ColorGradingPass>();  // Color adjustments
            postProcessPipeline_->AddPass<TonemappingPass>();  // HDR->LDR conversion
            postProcessPipeline_->AddPass<FXAAPass>();   // Anti-aliasing, on the picture as it is shown (on HDR it misses bright edges)
            postProcessPipeline_->AddPass<ScreenBlurPass>();  // The whole picture blurred under a menu (off until enabled)
            postProcessPipeline_->AddPass<PictureMeter>();  // A histogram and the exposure (off until enabled); last: it reads the picture as shown
            postProcessPipeline_->Init(screenWidth_, screenHeight_);
            SE_LOG_INFO("[PostProcess] Pipeline initialized with Bloom, FXAA, ColorGrading, Tonemapping");
        }
        
        // Initialize standalone SSAO pass (generates AO texture for scene shaders)
        if (ssaoEnabled_ && !ssaoPass_) {
            ssaoPass_ = std::make_unique<SSAOPass>();
            ssaoPass_->Init(screenWidth_, screenHeight_);
            SE_LOG_INFO("[SSAO] Standalone pass initialized: {}x{}", screenWidth_, screenHeight_);
        }
        
        // Bind HDR FBO for scene rendering - all rendering until FinishFrame goes here
        if (hdrFBO_ != 0) {
            // Save the current (external) FBO and viewport before binding HDR FBO
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &originalFBO_);
            glGetIntegerv(GL_VIEWPORT, storedViewport_);
            
            glBindFramebuffer(GL_FRAMEBUFFER, hdrFBO_);
            glViewport(0, 0, screenWidth_, screenHeight_);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            if (unlit_) glClearBufferfv(GL_COLOR, 0, kUnlitSky);
        }
    }
}

// The change SetUnlit asked for. What lit frames keep from one to the next (kept shadow maps, voxels,
// histories) is dropped with it: it holds things where they stood when it was made.
void SceneRenderer::TakeUnlit() {
    if (unlit_ == unlitAsked_) return;
    unlit_        = unlitAsked_;
    historyValid_ = gbufferDrawn_ = bounceReady_ = ssgiReady_ = screenProbeReady_ = fogGiReady_ = airLightReady_ = clusterReady_ = false;
    ssaoTexture_  = 0;
    for (TemporalResolve* resolve : {temporalResolve_.get(), taaResolve_.get(), viewResolve_.get()})
        if (resolve) resolve->Reset();
    if (fogGi_) fogGi_->Reset();
    if (airLight_) airLight_->Reset();
    for (SunTurn& turn : sunTurns_) turn = SunTurn{};
    ForgetKeptShadows(false, Vector3(0.0f), 0.0f);
    ResetGi();
    stats_.ShadowGpuMs = stats_.DepthGpuMs = stats_.LocalGiGpuMs = stats_.PrepassGpuMs = stats_.GlassGpuMs = stats_.GlassShadowGpuMs = 0.0f;
}

std::shared_ptr<Shader> SceneRenderer::UnlitOr(const std::shared_ptr<Shader>& shader) const {
    std::shared_ptr<Shader> flat = unlit_ && shader ? shader->Variant("SE_UNLIT") : nullptr;
    return flat ? flat : shader;
}

void SceneRenderer::BeginScene(const Camera& camera, const Matrix4& projection) {
    ++placeFrame_;
    moversNow_.clear();
    StageDump::BeginFrame();  // (an armed dump writes this frame's layers)
    ++passStamp_;
    sceneData_.ViewMatrix             = camera.getViewMatrix();
    sceneData_.ProjectionMatrix       = projection;
    taaPlainProjection_               = projection;
    // Temporal anti-aliasing: the picture drawn a fraction of a pixel aside each frame, one of 8 places
    // in turn (Unreal's r.TemporalAASamples 8: Halton points of bases 2 and 3 turned into a normal
    // spread of sigma 0.47 px, kept within half a pixel), for the resolve at the frame's end to average.
    if (taaOn_ && Lit() && screenWidth_ > 0 && screenHeight_ > 0 && projection[3][3] == 0.0f) {
        const auto halton = [](int index, int base) {
            float f = 1.0f, r = 0.0f;
            for (int i = index; i > 0; i /= base) f /= static_cast<float>(base), r += f * static_cast<float>(i % base);
            return r;
        };
        const int   index = static_cast<int>(taaFrame_++ % 8u) + 1;
        const float u1 = halton(index, 2), u2 = halton(index, 3), sigma = 0.47f;
        const float inside = std::exp(-0.5f * (0.5f / sigma) * (0.5f / sigma));
        const float r      = sigma * std::sqrt(-2.0f * std::log((1.0f - u1) * inside + u1));
        sceneData_.ProjectionMatrix[2][0] += 2.0f * r * std::cos(6.2831853f * u2) / static_cast<float>(screenWidth_);
        sceneData_.ProjectionMatrix[2][1] += 2.0f * r * std::sin(6.2831853f * u2) / static_cast<float>(screenHeight_);
    }
    sceneData_.view_projection_matrix = sceneData_.ProjectionMatrix * sceneData_.ViewMatrix;
    sceneData_.CameraPosition         = glm::inverse(sceneData_.ViewMatrix)[3];  // Extract camera world position
    sceneData_.CurrentCamera          = &camera;  // Store for CSM
    sceneData_.Submissions.clear();
    batchTransforms_.clear(), batchSpheres_.clear(), batches_.clear();
    batchAllReady_ = batchCameraReady_ = false;
    instancedSubmissions_.clear();
    skinnedSubmissions_.clear();
    figureCommands_.clear(), figureBoxes_.clear(), figuresTested_ = false;
    lightPassesDone_ = false;
    if (clusters_) clusters_->BeginScene();
    // Meshes gone and cluster builds done, before anything is submitted.
    if (AutoClusters::Enabled()) AutoClustering().Update(Clusters());

    // Prepare directional light data and shadow matrix
    if (!sceneData_.directional_light.Active) {
        sceneData_.directional_light.Direction = Vector3(0.0f, -1.0f, 0.0f);
        sceneData_.directional_light.Intensity = 0.0f;
        sceneData_.directional_light.Color     = Vector3(1.0f);
        sceneData_.ShadowsEnabled              = false;
        sceneData_.LightSpaceMatrix            = Matrix4(1.0f);
    } else {
        Vector3 lightDir = sceneData_.directional_light.Direction;
        if (glm::length(lightDir) <= 0.0f) { lightDir = Vector3(0.0f, -1.0f, 0.0f); }
        lightDir                               = glm::normalize(lightDir);
        sceneData_.directional_light.Direction = lightDir;

        sceneData_.ShadowsEnabled = sceneData_.directional_light.CastShadows &&
                                    sceneData_.directional_light.Intensity > 0.0f;

        if (sceneData_.ShadowsEnabled) {
            // Shadow frustum follows camera position for consistent shadow coverage
            Vector3       cameraPos  = glm::inverse(sceneData_.ViewMatrix)[3];
            const Vector3 focusPoint = Vector3(cameraPos.x, 0.0f, cameraPos.z);
            const Vector3 lightPos   = focusPoint - lightDir * sceneData_.ShadowDistance;
            Vector3       up         = Vector3(0.0f, 1.0f, 0.0f);
            if (glm::abs(glm::dot(up, lightDir)) > 0.95f) { up = Vector3(0.0f, 0.0f, 1.0f); }
            Matrix4 lightView = glm::lookAt(lightPos, focusPoint, up);
            Matrix4 lightProj = glm::ortho(-sceneData_.ShadowOrthoSize, sceneData_.ShadowOrthoSize,
                                           -sceneData_.ShadowOrthoSize, sceneData_.ShadowOrthoSize,
                                           0.1f, sceneData_.ShadowDistance * 2.0f);
            sceneData_.LightSpaceMatrix = lightProj * lightView;
        } else {
            sceneData_.LightSpaceMatrix = Matrix4(1.0f);
        }
    }

    ResetStats();
}

// The passes everything drawn afterwards reads: the sun's and the lamps' shadow maps, the lamps
// sorted by where they reach, the picture's depth (G-buffer) and what is worked out from it. Once
// a frame, after everything has been submitted and before anything is drawn in colour: what is
// drawn first (the characters: RenderSystem draws them itself) must not read the last frame's
// maps. It did: a body that moves was then shadowed by itself as it stood a frame ago, a few
// centimetres behind, and its back went dark and speckled whenever it walked away from the sun.
void SceneRenderer::RenderLightPasses() {
    if (lightPassesDone_) return;
    lightPassesDone_ = true;
    if (submitHook_) submitHook_(*this);  // what the caller streams in itself, before anything is drawn
    GLint target = 0, viewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target);
    glGetIntegerv(GL_VIEWPORT, viewport);
    // Cluster geometry: what of it is drawn this frame chosen on the GPU, from the camera, then a
    // submission for each material list, drawn by every pass as any mesh is (DrawGeometry). Its
    // sphere so wide that no culling of the CPU's leaves a list out: the GPU culls its clusters.
    if (clusters_ && clusters_->Copies() > 0 && ClusterRenderer::Enabled()) {
        std::array<float, ClusterRenderer::kSunCascades> texels{};
        static_assert(ClusterRenderer::kSunCascades == CASCADE_COUNT);
        for (int c = 0; csm_ && c < CASCADE_COUNT; ++c) texels[c] = SunTexel(c);
        clusters_->SetSunTexels(texels);
        clusters_->Select(sceneData_.ViewMatrix, sceneData_.ProjectionMatrix, static_cast<float>(viewport[3]),
                          std::max({cascadeFar_, sceneData_.ShadowDistance, csmEnabled_ ? 1.5f * SunFar() : 0.0f}));
        static thread_local std::vector<uint32_t> mergedLists;  // which of them a shadow map draws all at once
        mergedLists.assign(clusters_->BucketCount(), 0u);
        for (int list : clusters_->Lists()) {
            const ClusterRenderer::Bucket& b = clusters_->GetBucket(list);
            Submission                     s;
            s.vertex_array    = clusters_->Stub();
            s.material        = b.Shading;
            s.textureMaterial = b.Look;
            s.EmissiveColor   = b.Emissive;
            s.EmissiveFactor  = b.EmissiveFactor;
            s.ReceiveShadows  = b.ReceiveShadows;
            s.CastsShadows    = !b.Look || b.Look->CastsShadows;
            // Around its copies this frame: a pass that can see none of them leaves the list out.
            const glm::vec4 sphere = clusters_->ListSphere(list);
            s.Center          = glm::vec3(sphere);
            s.BoundingRadius  = sphere.w;
            s.BoundsKnown     = true;
            s.Cluster         = list;
            s.Merged          = s.CastsShadows && !IsCutout(s) && !IsImpostor(s);
            mergedLists[static_cast<size_t>(list)] = s.Merged ? 1u : 0u;
            sceneData_.Submissions.push_back(std::move(s));
        }
        clusters_->SetMerged(mergedLists);
    }
    giMarks_.Frame();  // (from here: the sun's cascades are marked too)
    if (unlit_) {
        BuildDecalBuffers();
        SetScenePassState();
        return;
    }
    const auto sunMaps = [&] {
    if (sceneData_.ShadowsEnabled) { 
        SE_PROFILE_GPU_COLOR("ShadowPass", ProfilerColors::Amethyst);
        // (Timed on the GPU: a start and an end each frame, read back three frames later, when
        // the GPU is long done with them.)
        if (!shadowTimer_[0]) glGenQueries(6, shadowTimer_);
        const uint32_t slot = (shadowTimerFrames_ % 3u) * 2u;
        if (shadowTimerFrames_ >= 3) {
            GLint ready = 0;
            glGetQueryObjectiv(shadowTimer_[slot + 1], GL_QUERY_RESULT_AVAILABLE, &ready);
            if (ready) {
                GLuint64 began = 0, ended = 0;
                glGetQueryObjectui64v(shadowTimer_[slot], GL_QUERY_RESULT, &began);
                glGetQueryObjectui64v(shadowTimer_[slot + 1], GL_QUERY_RESULT, &ended);
                stats_.ShadowGpuMs = ended > began ? static_cast<float>(ended - began) * 1e-6f : 0.0f;
            }
        }
        glQueryCounter(shadowTimer_[slot], GL_TIMESTAMP);
        // The cascades, and the single wide map only if they were not drawn (it is read only
        // then: every shader that takes the sun's shadow reads the cascades when they are on).
        const bool cascades = RenderCSMPass();
        if (cascades && StageDump::Active()) StageDump::Write("sun_cascades", csm_->GetTextureArray(), GL_TEXTURE_2D_ARRAY, 0, 1, true);
        if (!cascades || sunMapAlways_) {
            RenderShadowPass();
            stats_.SunMapDrawn = 1;
        }
        glQueryCounter(shadowTimer_[slot + 1], GL_TIMESTAMP);
        ++shadowTimerFrames_;
    }
    };
    // After the G-buffer where its depth can tell which of their tiles are read (CountSun).
    const bool sunLater = sunReach_ && sunReach_->Ready() && gbuffer_ && gbuffer_->IsInitialized() && (screenProbeGi_ || taaOn_);
    sunDepthThere_      = false;
    if (!sunLater) sunMaps();
    TrackInstanced();
    RenderSpotShadowPass();  // the lamps' own shadows (they need no sun)
    RenderOmniShadowPass();
    UpdateLampReach();
    ++lampBlockAge_;         // (which lamps have a map: in their block)
    // The bounce of light that moves: its probes, for this frame.
    if (localGiSet_ && localGiOn_ && (localGi_ || !localGiPatches_.empty())) {
        if (!localGi_) localGi_ = std::make_unique<LocalGiPass>();
        localGiSpan_.Begin(stats_.LocalGiGpuMs);
        localGi_->SetFeedback(localGiFeedback_);
        localGi_->Update(localGiPatches_, localGiCenter_, localGiDt_, occluderNodes_, occluderShapes_, occluderCount_, occluderStamp_);
        localGiSpan_.End();
        localGiSet_ = false;
    }
    giMarks_.Mark("lamps' shadows");
    depthSpan_.Begin(stats_.DepthGpuMs);
    BuildLightClusters();  // which lamps reach which part of the view
    BuildDecalBuffers();   // ... and which marks
    giMarks_.Mark("lamps and marks");
    
    // Step 1: Render scene to G-Buffer (for GI and SSAO)
    bool needGBuffer = (radianceCascades_ && radianceCascades_->IsEnabled()) ||
                       (sparseRC_ && sparseRC_->IsEnabled()) ||
                       (ssgiPass_ && ssgiPass_->IsReady()) || screenProbeGi_ || taaOn_ ||
                       (ssaoEnabled_ && ssaoPass_);
    
    const bool hadProbeGi = screenProbeReady_;
    if (hadProbeGi && !screenProbeGi_) historyValid_ = false;
    screenProbeReady_ = false;
    gbufferDrawn_ = false;
    if (gbuffer_ && gbuffer_->IsInitialized() && needGBuffer) {
        SE_PROFILE_GPU_COLOR("GBufferPass", ProfilerColors::Carrot);
        RenderGBufferPass();
        gbufferDrawn_ = true;
        giMarks_.Mark("gbuffer");
        if (sunLater) sunDepthThere_ = true, sunMaps();
        if (StageDump::Active()) {
            StageDump::Write("depth", gbuffer_->GetDepthTexture(), GL_TEXTURE_2D, 0, 1, true);
            StageDump::Write("normal", gbuffer_->GetNormalTexture(), GL_TEXTURE_2D, 0, 4);
            StageDump::Write("albedo", gbuffer_->GetAlbedoTexture(), GL_TEXTURE_2D, 0, 4);
        }
        // Light bounced off what is not baked, from the last frame's picture (BouncePass; SSGI
        // does the same further out, and takes its place when on).
        // The moving light's first bounce, point by point, past what moves (LocalGiPass::First).
        if (localGi_) {
            if (localGiFirst_ && localGiOn_ && Lit())
                localGi_->First(static_cast<uint32_t>(screenWidth_), static_cast<uint32_t>(screenHeight_), gbuffer_->GetDepthTexture(), gbuffer_->GetNormalTexture(),
                                sceneData_.ProjectionMatrix * sceneData_.ViewMatrix, Vector4(sceneData_.ProjectionMatrix[2][2], sceneData_.ProjectionMatrix[3][2], 0.0f, 0.0f),
                                Vector3(glm::inverse(sceneData_.ViewMatrix)[3]), localGiBlockers_,
                                occluderNodes_, occluderShapes_, occluderCount_);
            else localGi_->DropFirst();
            giMarks_.Mark("moving light's first bounce");
        }
        bounceReady_ = false;
        const bool ssgiOn = ssgiPass_ && ssgiPass_->IsReady() && !screenProbeGi_;
        if (bounceReach_ > 0.0f && !ssgiOn && !screenProbeGi_ && historyValid_ && historyTexture_ != 0 && Lit()) {
            if (!bouncePass_) bouncePass_ = std::make_unique<BouncePass>();
            bounceReady_ = bouncePass_->Execute(static_cast<uint32_t>(screenWidth_), static_cast<uint32_t>(screenHeight_), gbuffer_->GetDepthTexture(), gbuffer_->GetNormalTexture(),
                                                gbuffer_->GetAlbedoTexture(), historyTexture_, sceneData_.ProjectionMatrix * sceneData_.ViewMatrix, historyViewProj_,
                                                Vector4(sceneData_.ProjectionMatrix[2][2], sceneData_.ProjectionMatrix[3][2], 0.0f, 0.0f), bounceReach_,
                                                glm::dot(groundBounce_, groundBounce_) > 0.0f,
                                                localGi_ && localGi_->Active() && localGiOn_ ? localGiLightPos_ : Vector4(0.0f), localGiLightDir_, occluderNodes_, occluderShapes_,
                                                occluderCount_, localGiFeedback_ && localGi_ && localGi_->Active() && localGiOn_ ? localGi_.get() : nullptr);
            giMarks_.Mark("bounce pass");
        }
        
        // Voxelize from GBuffer for world-space GI
        if (sparseRC_ && sparseRC_->IsEnabled() && voxelizer_ && voxelizer_->IsInitialized()) {
            SE_PROFILE_GPU_COLOR("Voxelize", ProfilerColors::Alizarin);
            voxelizer_->VoxelizeFromGBuffer(
                gbuffer_->GetPositionTexture(),
                gbuffer_->GetAlbedoTexture(),
                gbuffer_->GetEmissiveTexture(),
                screenWidth_, screenHeight_);
        }
        
        // Screen-space bounce, out to the SSGI reach (needs last frame's picture).
        ssgiReady_ = false;
        if (ssgiOn && historyValid_ && historyTexture_ != 0 && Lit()) {
            SE_PROFILE_GPU_COLOR("SSGI", ProfilerColors::PeterRiver);
            glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
            ssgiPass_->Resize(screenWidth_, screenHeight_);
            ssgiReady_ = ssgiPass_->Execute(gbuffer_->GetDepthTexture(), gbuffer_->GetNormalTexture(), gbuffer_->GetAlbedoTexture(), historyTexture_,
                                            sceneData_.ProjectionMatrix, sceneData_.ViewMatrix, historyViewProj_, glm::dot(groundBounce_, groundBounce_) > 0.0f);
            giMarks_.Mark("ssgi");
        }
        // Screen probes (Lumen's gather): the voxels lit first, then the probes' rays.
        if (screenProbeGi_ && Lit()) {
            SE_PROFILE_GPU_COLOR("ScreenProbeGi", ProfilerColors::PeterRiver);
            glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
            if (!screenProbes_) screenProbes_ = std::make_unique<ScreenProbeGather>();
            {
                // (SE_GI_VOXEL=<m>: the finest voxel; SE_GI_VOXEL_RES=<n>: voxels along a level's
                // side: for checks of what the voxels' size does. SetGiVoxels over both.)
                gi::VoxelLightingConfig voxelConfig;
                if (giVoxelScene_ > 0.0f) voxelConfig.FinestVoxel = giVoxelScene_;
                if (const char* v = std::getenv("SE_GI_VOXEL")) voxelConfig.FinestVoxel = std::max(0.02f, static_cast<float>(std::atof(v)));
                if (const char* v = std::getenv("SE_GI_BOUNCE")) voxelConfig.Bounce = v[0] != '0';  // (0: no light from surface to surface)
                if (const char* v = std::getenv("SE_GI_VOXEL_RES")) voxelConfig.Resolution = std::clamp(std::atoi(v), 16, 256);
                if (giVoxelSize_ > 0.0f) voxelConfig.FinestVoxel = std::max(0.02f, giVoxelSize_);
                if (giVoxelRes_ > 0) voxelConfig.Resolution = std::clamp(giVoxelRes_, 16, 256);
                voxelConfig.Resolution = std::max(8, voxelConfig.Resolution / 4 * 4);
                const bool changed = voxelLighting_ && (voxelLighting_->Config().FinestVoxel != voxelConfig.FinestVoxel || voxelLighting_->Config().Resolution != voxelConfig.Resolution);
                if (!voxelLighting_ || changed) {
                    if (!voxelLighting_) voxelLighting_ = std::make_unique<gi::VoxelLighting>();
                    if (!voxelLighting_->Init(voxelConfig)) SE_LOG_ERROR("[gi] the voxels could not be made: the screen probes trace the screen only");
                    if (changed && screenLight_) screenLight_->ResetHistory();
                    if (changed) screenProbes_->ResetHistory();  // (and its world probes with it: they hold the old voxels' light)
                }
            }
            // What is not cluster geometry goes into the voxels from its own buffers, if it has stood where
            // it stands for 30 frames (a weapon in a guard's hand is drawn twice at one place between two
            // steps of the game's clock: taken as still for that, every level was filled again and again,
            // 25 ms each time). What moves is left to the screen's rays, as skinned meshes
            // are. They are the submissions, each copy of a batch, each copy of the instanced ones. Not glass,
            // water, what is cut out by a map's alpha, foliage or impostors.
            static thread_local std::vector<gi::VoxelLighting::PlainMesh> plain;
            uint64_t plainSignature = 0;
            plain.clear();
            if (voxelLighting_->Ready()) {
                struct Stood {
                    glm::mat4 world;
                    int       frames;
                    bool      moves = false;  // it has moved since it came
                };
                // What is as big as a door and moves is a box to the rays while it does and for 5 s after, a panel
                // for good while there is room: the voxels, thicker than it, close 9 mm of the gap it leaves
                // (left out till it had stood for 30 frames, the sun came through a hatch half a second
                // after it was shut, and in all at once as it began to open). SE_GI_MOVERS=0: left out.
                static const bool moversOn = [] { const char* v = std::getenv("SE_GI_MOVERS"); return !(v && v[0] == '0'); }();
                static thread_local std::vector<gi::VoxelLighting::Mover> movers;
                movers.swap(moversNow_);  // (those placed as cluster geometry: TrackMover)
                moversNow_.clear();
                for (const auto& [lo, hi] : moverRefresh_) voxelLighting_->Refresh(lo, hi);
                moverRefresh_.clear();
                const glm::vec3 eyeAt = glm::vec3(glm::inverse(sceneData_.ViewMatrix)[3]);
                constexpr int kMoverStill = 300;
                constexpr int kStill = 30;
                static thread_local std::unordered_map<uint64_t, Stood> was, is;
                static thread_local std::unordered_map<const void*, uint64_t> times;
                // For how long something has stood at each place, whichever of its levels of detail is drawn, and what of it
                // is counted: a tree at the edge of two levels fell out of the voxels, and back in, as the eye swayed.
                // SE_GI_BY_PLACE=0: each level of detail a thing of its own, as before, for checks.
                static const bool byPlace = [] { const char* v = std::getenv("SE_GI_BY_PLACE"); return !(v && v[0] == '0'); }();
                static thread_local std::unordered_map<uint64_t, int> stoodWas, stoodIs;
                static thread_local std::unordered_set<uint64_t> counted;
                is.clear(), times.clear(), stoodIs.clear(), counted.clear();
                static thread_local bool wasEmpty = true;
                const bool opened = wasEmpty && !stoodWas.empty();  // (the second frame of a scene: what has not moved since the first)
                wasEmpty          = stoodWas.empty();
                const auto mix = [](uint64_t h, const float* of, int count) {
                    for (int i = 0; i < count; ++i) h = (h ^ std::bit_cast<uint32_t>(of[i])) * 1099511628211ull;
                    return h;
                };
                auto yields = [&](const glm::mat4& box) { return std::find(moverYields_.begin(), moverYields_.end(), box) != moverYields_.end(); };
                auto add = [&](const std::shared_ptr<VertexArray>& va, const glm::mat4& world, const glm::vec3& albedo, const glm::vec3& glow, const glm::vec4& sphere) {
                    if (!va || va->GetVertexBuffers().empty() || !va->GetIndexBuffer()) return;
                    const auto& vb       = va->GetVertexBuffers()[0];
                    const auto& elements = vb->GetLayout().GetElements();
                    if (vb->IsDynamic() || elements.size() < 2 || elements[0].Type != ShaderDataType::Float3 || vb->GetLayout().GetStride() % 4 != 0) return;
                    const uint64_t key = reinterpret_cast<uint64_t>(va.get()) * 0x9E3779B97F4A7C15ull + times[va.get()]++;
                    const auto before  = was.find(key);
                    const uint64_t place = mix(1469598103934665603ull, &world[0][0], 16);
                    const auto     stood = stoodWas.find(place);
                    // (In a scene just opened what has not moved in a frame stands: lit for half a second without its trees, a wood kept the sky's light half a minute.)
                    const int      since = !byPlace || stood == stoodWas.end() ? 0 : opened ? kStill : std::min(stood->second + 1, kStill);
                    // (Another copy's place, where that one stood already: the batch's order has changed, nothing moved.)
                    const bool known = before != was.end() && (before->second.world == world || since < kStill), moved = known && before->second.world != world;
                    const int  frames  = !known || moved ? 0 : std::min(before->second.frames + 1, kMoverStill);
                    bool       moves   = moved || (known && before->second.moves && frames < kMoverStill);
                    if (((known && before->second.moves) || moves) && moversOn && va->HasLocalBounds()) {
                        const glm::vec3 mid = 0.5f * (va->LocalBoundsMin() + va->LocalBoundsMax()), half = 0.5f * (va->LocalBoundsMax() - va->LocalBoundsMin());
                        const glm::vec3 size(half.x * glm::length(glm::vec3(world[0])), half.y * glm::length(glm::vec3(world[1])), half.z * glm::length(glm::vec3(world[2])));
                        const float     least = std::min({size.x, size.y, size.z}), most = std::max({size.x, size.y, size.z}), middle = size.x + size.y + size.z - least - most;
                        if (middle >= (glm::dot(glow, glow) > 0.0f ? 0.05f : 0.35f) && glm::distance(glm::vec3(world * glm::vec4(mid, 1.0f)), eyeAt) < 30.0f) {
                            const glm::mat4 box = glm::translate(glm::mat4(1.0f), mid) * glm::scale(glm::mat4(1.0f), glm::max(half, glm::vec3(1e-3f)));
                            moves = moves || (least <= 0.15f && !yields(world * box));
                            if (moves) {
                                movers.push_back({world * box, (known ? before->second.world : world) * box, moved, least <= 0.15f, frames >= kMoverStill, glm::min(albedo, glm::vec3(1.0f)), glow});
                                is[key] = {world, frames, true};
                                return;
                            }
                        }
                    }
                    is[key] = {world, frames, moves};
                    const int still = std::max(frames, since);
                    stoodIs[place]  = std::max(stoodIs[place], std::min(still, kStill));
                    if (still < kStill) return;
                    gi::VoxelLighting::PlainMesh m;
                    m.Vertices   = vb->GetId();
                    m.Indices    = va->GetIndexBuffer()->GetId();
                    m.IndexCount = va->GetIndexBuffer()->GetCount();
                    m.Stride     = vb->GetLayout().GetStride() / 4;
                    m.NormalAt   = elements[1].Offset / 4;
                    for (const BufferElement& e : elements)
                        if (e.Type == ShaderDataType::Float3 && e.Name.find("ormal") != std::string::npos) {
                            m.NormalAt = e.Offset / 4;
                            break;
                        }
                    m.World  = world;
                    m.Albedo = glm::dot(albedo, albedo) < 1e-4f ? glm::vec3(0.5f) : glm::min(albedo, glm::vec3(1.0f));
                    m.Glow   = glow;
                    m.Sphere = sphere;
                    // (and its colour and glow: changed in place, the voxels kept sending the old light)
                    const uint64_t h = mix(mix(place, &m.Albedo[0], 3), &m.Glow[0], 3);
                    m.Id = h;
                    plain.push_back(m);
                    if (!byPlace || counted.insert(h).second) plainSignature += h;
                };
                const glm::vec4 unknown(0.0f, 0.0f, 0.0f, -1.0f);
                for (const Submission& s : sceneData_.Submissions) {
                    if (!s.vertex_array || s.Cluster >= 0 || IsGlass(s)) continue;
                    const TextureMaterial* tm = s.textureMaterial.get();
                    if (tm && (tm->AlphaCutoff > 0.0f || tm->Shading == TextureMaterial::kShadingFoliage || tm->Shading == TextureMaterial::kShadingImpostor)) continue;
                    // (the colour as the G-buffer pass takes it, times the map's mean where there is one)
                    glm::vec3 albedo = s.UseCustomPBR ? glm::vec3(s.BaseColor) : tm ? (tm->HasAlbedo() ? glm::vec3(1.0f) : glm::vec3(tm->BaseColor)) : glm::vec3(0.5f);
                    if (tm && tm->HasAlbedo()) albedo *= voxelLighting_->MeanColour(tm->Albedo->GetId()) * tm->Tint;
                    const glm::vec3 glow = s.EmissiveColor * s.EmissiveFactor;
                    if (s.Batch >= 0 && s.Batch < static_cast<int>(batches_.size())) {
                        const BatchRun& run = batches_[s.Batch];
                        for (uint32_t i = 0; i < run.count; ++i) {
                            glm::mat4 world = batchTransforms_[run.first + i];
                            world[0][3] = world[1][3] = world[2][3] = 0.0f;  // (a copy's fade is kept there)
                            add(s.vertex_array, world, albedo, glow, batchSpheres_[run.first + i]);
                        }
                    } else {
                        add(s.vertex_array, s.Transform, albedo, glow, s.BoundsKnown ? glm::vec4(s.Center, s.BoundingRadius) : unknown);
                    }
                }
                for (const InstancedSubmission& batch : instancedSubmissions_) {
                    if (!batch.instancedMesh) continue;
                    for (const InstanceData& copy : batch.instancedMesh->Instances())
                        add(batch.instancedMesh->GetVertexArray(), copy.Transform, glm::vec3(copy.Color), batch.EmissiveColor * batch.EmissiveFactor, unknown);
                }
                was.swap(is), stoodWas.swap(stoodIs);
                std::stable_sort(movers.begin(), movers.end(), [&](const auto& a, const auto& b) { return a.Rests != b.Rests ? b.Rests : glm::distance(glm::vec3(a.Box[3]), eyeAt) < glm::distance(glm::vec3(b.Box[3]), eyeAt); });
                // (two places are kept free for what begins to move: the furthest of those at rest yield)
                moverYields_.clear();
                for (size_t i = gi::VoxelLighting::kMaxMovers - 2; i < movers.size(); ++i)
                    if (movers[i].Rests) moverYields_.push_back(movers[i].Box);
                voxelLighting_->SetGlows(occluderGlows_);
                voxelLighting_->SetMovers(movers);
                panelsMoved_.clear();
                for (const auto& m : movers)
                    if (m.Moved && m.Panel && panelsMoved_.size() < 2) panelsMoved_.push_back(glm::vec3(m.Box[3]));
            }
            const bool clusterGeometry = clusters_ && clusters_->Copies() > 0 && ClusterRenderer::Enabled();
            const bool voxels          = voxelLighting_->Ready() && (clusterGeometry || !plain.empty());
            // Lamps switched on or off since the last frame: the list grew or shrank at its end (the
            // game puts the lamps that last a moment there, a shot's flash for one frame). Each level
            // of voxels lit since the last switch keeps the old light until its turn comes again, so
            // those are lit again now, with the two finest (what the eye's surroundings read).
            const size_t lampsKept     = std::min(lampPoses_.size(), pointLights_.size());
            const bool   lampsSwitched = lampPoses_.size() != pointLights_.size();
            if (voxels) {
                if (lampsSwitched) voxelLighting_->Relight(3 | voxelLitSinceSwitch_);
                static thread_local std::vector<gi::VoxelLighting::Lamp> lamps;
                lamps.clear();
                for (const PointLightData& l : pointLights_) {
                    if (!l.Gi) continue;
                    const float len = glm::length(l.Direction);
                    lamps.push_back({glm::vec4(l.Position, l.Range), glm::vec4(l.Color, l.Intensity),
                                     l.ConeCos <= -1.0f || len < 1e-5f ? glm::vec4(0.0f) : glm::vec4(l.Direction / len, 2.0f + std::min(l.ConeCos, 0.9999f)),
                                     glm::vec4(0.0f, 0.0f, BeamKind(l), BeamCore(l))});
                }
                const auto& sun = sceneData_.directional_light;
                voxelLighting_->SetGlow(screenProbeGlow_);
                voxelLighting_->SetMarks(&giMarks_);
                {
                    glm::mat4 cascades[4] = {glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)};
                    if (csm_)
                        for (int c = 0; c < NEAR_CASCADES; ++c) cascades[c] = csm_->GetCascadeMatrix(c);
                    voxelLighting_->SetSunGlass(glassShadowsOn_ ? glassShadowColour_ : glassShadowNoneColour_, glassShadowsOn_ ? glassShadowDepth_ : glassShadowNoneDepth_, cascades,
                                                glassShadowsOn_);
                }
                voxelLighting_->SetPlain(&plain, plainSignature);
                // (The sky as it is, as many rays meet it. Smeared, as a surface of roughness 0.35 has it, what a window showed of it was
                // the dark under the horizon too: a room lit by one window had 15 % less light.)
                voxelLighting_->SetSky(iblData_.PrefilteredCubemap, 0.0f, iblData_.Intensity);
                if (screenProbes_) {
                    screenProbes_->GiveVoxels(*voxelLighting_);
                    // SE_GI_SHAPES=0: the rays of the voxels' bounce and of the grid meet what stands still as the voxels have it,
                    // not its exact shapes.
                    static const bool exact = [] { const char* v = std::getenv("SE_GI_SHAPES"); return !v || std::atof(v) > 0.0; }();
                    const bool given = exact && occluderCount_ > 0;
                    const gi::VoxelLighting::Shapes shapes{occluderNodes_, occluderShapes_, occluderCount_, occluderStamp_};
                    voxelLighting_->SetTrueShapes(shapes);
                    voxelLighting_->SetShapes(given ? shapes : gi::VoxelLighting::Shapes{});
                }
                voxelLighting_->Update(Clusters(), glm::vec3(glm::inverse(sceneData_.ViewMatrix)[3]), -sun.Direction, sun.Color * sun.Intensity, lamps, preExposure_);
                voxelLitSinceSwitch_ = (lampsSwitched ? 0 : voxelLitSinceSwitch_) | voxelLighting_->LastLitLevels();
            }
            giMarks_.Mark("voxels");
            ScreenProbeGather::Inputs in;
            in.Depth        = gbuffer_->GetDepthTexture();
            in.Normal       = gbuffer_->GetNormalTexture();
            in.Moved        = gbuffer_->GetMovedTexture();
            in.History      = hadProbeGi && historyValid_ && screenProbeIntensity_ <= 1.0f ? historyTexture_ : 0;
            in.HistoryScale = preExposure_ / std::max(historyPreExposure_, 1e-12f);
            in.Sky          = iblData_.PrefilteredCubemap;
            in.SkyMips      = static_cast<float>(std::max(iblData_.PrefilteredMipLevels - 1, 0));
            in.SkyLod       = 0.0f;  // (as the voxels' bounce has it, above)
            in.SkyScale     = iblData_.Intensity;
            in.View         = sceneData_.ViewMatrix;
            in.Projection   = sceneData_.ProjectionMatrix;
            in.PrevViewProj = historyViewProj_;
            // The lamps that moved since the last frame (the same lamps in the same order), and those
            // switched on or off at the list's end: their light comes or goes at once, as from a lamp
            // that came from far away (moved by kSwitchedBy).
            {
                constexpr float kSwitchedBy = 1.0e4f;
                const auto      poseOf      = [](const PointLightData& l) {
                    const float len = glm::length(l.Direction);
                    LampPose    p;
                    p.at    = l.Position;
                    p.dir   = len > 1e-5f ? l.Direction / len : Vector3(0.0f);
                    p.range = l.Range;
                    p.cone  = l.ConeCos <= -1.0f || len < 1e-5f ? -2.0f : std::min(l.ConeCos, 0.9999f);
                    return p;
                };
                // A door that moves: the light round it changes, as from a lamp that moved fast (z: the voxels
                // tell by how much, and the split cascades' history follows it).
                for (const glm::vec3& at : panelsMoved_)
                    in.MovedLamps[in.MovedCount++] = {glm::vec4(at, voxelLighting_->Config().MoverReach), glm::vec4(0.0f, 0.0f, 0.0f, -2.0f), glm::vec4(100.0f, 0.0f, 1.0f, 0.0f)};
                for (size_t i = 0; i < lampsKept && in.MovedCount + 2 <= 8; ++i) {
                    const PointLightData& l    = pointLights_[i];
                    const LampPose        now  = poseOf(l);
                    const LampPose&       was  = lampPoses_[i];
                    const float           by   = glm::length(now.at - was.at);
                    const float           turn = LampTurn(now.dir, was.dir);
                    if ((by < 1e-4f && (now.cone <= -1.5f || turn < 1e-4f)) || std::abs(BeamKind(l) - 1.0f) < 0.5f) continue;
                    in.MovedLamps[in.MovedCount++] = {glm::vec4(now.at, l.Range), glm::vec4(now.dir, now.cone), glm::vec4(by, turn, 0.0f, 0.0f)};
                    in.MovedLamps[in.MovedCount++] = {glm::vec4(was.at, l.Range), glm::vec4(was.dir, now.cone), glm::vec4(by, turn, 0.0f, 0.0f)};
                }
                for (size_t i = lampsKept; i < pointLights_.size() && in.MovedCount < 8; ++i) {
                    const LampPose p = poseOf(pointLights_[i]);
                    in.MovedLamps[in.MovedCount++] = {glm::vec4(p.at, p.range), glm::vec4(p.dir, p.cone), glm::vec4(kSwitchedBy, 0.0f, 0.0f, 0.0f)};
                }
                for (size_t i = lampsKept; i < lampPoses_.size() && in.MovedCount < 8; ++i) {
                    const LampPose& p = lampPoses_[i];
                    in.MovedLamps[in.MovedCount++] = {glm::vec4(p.at, p.range), glm::vec4(p.dir, p.cone), glm::vec4(kSwitchedBy, 0.0f, 0.0f, 0.0f)};
                }
                lampPoses_.resize(pointLights_.size());
                for (size_t i = 0; i < pointLights_.size(); ++i) lampPoses_[i] = poseOf(pointLights_[i]);
            }
            // (For checks: SE_GI_SPLIT=0 the probes without the split cascades, _TILE=<pixels a probe>, _EVERY=<1|2>,
            // _FAR=<1|2>, _KEPT=<frames>, _FIRST=<probe spacings>, _PLANE=<share>, _NEAR=<share>, _FOLLOW=<0|1>, _REST=<0|1>; SE_GI_REFERENCE=1 each pixel's light from rays of its own.)
            static const bool asked = [this] {
                const auto number = [](const char* name, float& to) {
                    if (const char* v = std::getenv(name); v && v[0]) to = static_cast<float>(std::atof(v));
                };
                auto& gather = screenProbes_->Config();
                auto& split  = screenProbes_->Cascades().Config();
                float on = gather.Split ? 1.0f : 0.0f, reference = 0.0f, tile = static_cast<float>(gather.SplitTile), every = static_cast<float>(split.Every);
                number("SE_GI_SPLIT", on), number("SE_GI_REFERENCE", reference), number("SE_GI_SPLIT_TILE", tile), number("SE_GI_SPLIT_EVERY", every);
                number("SE_GI_SPLIT_FIRST", split.First), number("SE_GI_SPLIT_PLANE", split.PlaneShare), number("SE_GI_SPLIT_NEAR", split.NearShare);
                float kept = static_cast<float>(split.Kept), beyond = static_cast<float>(split.Far);
                number("SE_GI_SPLIT_FAR", beyond);
                split.Far = static_cast<int>(beyond);
                number("SE_GI_SPLIT_KEPT", kept);
                split.Kept = static_cast<int>(kept);
                float follow = split.Follow ? 1.0f : 0.0f;
                number("SE_GI_SPLIT_FOLLOW", follow);
                split.Follow = follow > 0.0f;
                float rest = split.RestShare ? 1.0f : 0.0f;
                number("SE_GI_SPLIT_REST", rest);
                split.RestShare = rest > 0.0f;
                if (follow > 1.0f) split.FollowReach = static_cast<int>(follow);  // (over 1: how far round)
                // SE_GI_WORLD=1 the probes that stand in the world (gi::WorldCascades), _CELL=<pixels>, _SMALLEST=<m>,
                // _FIRST=<cells>, _APART=<pixels>, _KEPT=<frames>, _TURNING=<frames>, _LIFE=<frames>; _BOUNCE=0 no
                // second grid where the rays land, _SECOND=<n> its cells so many times doubled, _GUIDED=0 all rays by the cosine, _REPEATS=0 no ray again, _AHEAD=<frames> how far ahead they read light that changes, _MIRROR=0 no rays for what
                // the smooth surfaces mirror.
                float world = gather.World ? 1.0f : 0.0f;
                number("SE_GI_WORLD", world);
                gather.World = world > 0.0f;
                auto& grid = screenProbes_->World().Config();
                float apart = static_cast<float>(grid.Apart), life = static_cast<float>(grid.Life);
                number("SE_GI_WORLD_CELL", grid.CellPixels), number("SE_GI_WORLD_SMALLEST", grid.Smallest), number("SE_GI_WORLD_FIRST", grid.First);
                number("SE_GI_WORLD_KEPT", grid.Kept), number("SE_GI_WORLD_TURNING", grid.Turning), number("SE_GI_WORLD_APART", apart), number("SE_GI_WORLD_LIFE", life);
                float second = static_cast<float>(grid.Second), onward = gather.WorldBounce ? 1.0f : 0.0f;
                number("SE_GI_WORLD_SECOND", second), number("SE_GI_WORLD_BOUNCE", onward);
                float mirrors = gather.WorldMirror ? 1.0f : 0.0f, guided = grid.Guided ? 1.0f : 0.0f, repeats = grid.Repeats ? 1.0f : 0.0f;
                number("SE_GI_WORLD_AHEAD", grid.Ahead), number("SE_GI_WORLD_REPEATS", repeats), grid.Repeats = repeats > 0.0f, number("SE_GI_WORLD_GUIDED", guided), grid.Guided = guided > 0.0f;
                number("SE_GI_WORLD_MIRROR", mirrors), gather.WorldMirror = mirrors > 0.0f;
                grid.Second = static_cast<int>(second), gather.WorldBounce = onward > 0.0f;
                grid.Apart = static_cast<int>(apart), grid.Life = static_cast<int>(life);
                gather.Split = on > 0.0f, gather.Reference = reference > 0.0f, gather.SplitTile = static_cast<int>(tile), split.Every = static_cast<int>(every);
                return true;
            }();
            (void)asked;
            screenProbes_->Config().StochasticInterpolation = temporalResolveOn_;
            screenProbes_->Marks = &giMarks_;
            // The same voxels' light where the air is, for the fog: only for air that is drawn. The volumetric pass
            // reads it where the air has haze or fog (VolumetricPass::Execute), and the particles where some hang
            // in it that show the light of what is round them.
            const bool airDrawn = (volumetricDensity_ > 0.0f || fogDensity_ > 0.0f || ParticlesTakeLight()) && Lit();
            const bool airWanted = fogGiOn_ && voxels && airDrawn, checked = gi::AirLightCheck::Asked();
            const bool airLight = airWanted && (gi::AirLight::Asked() || checked), fogGi = airWanted && (!gi::AirLight::Asked() || checked);
            if (fogGi) {
                if (!fogGi_) fogGi_ = std::make_unique<gi::FogGiVolume>();
                fogGi_->Marks = &giMarks_;
                fogGi_->Begin({screenWidth_, screenHeight_, gbuffer_->GetDepthTexture(), sceneData_.ViewMatrix, sceneData_.ProjectionMatrix, in.Sky,
                               0.35f * in.SkyMips,  // (nine rays all round: a smeared sky)
                               in.SkyScale, in.HistoryScale},
                              *voxelLighting_);
            } else if (fogGi_) {
                fogGi_->Reset();
            }
            BeginAirLight(airLight, in.Sky, glm::vec3(in.SkyMips, in.SkyScale, in.HistoryScale));
            // The long rays of all three at the same time: few enough each that alone they leave most of the GPU idle.
            bool besideSent = false;
            in.Beside       = [&] {
                besideSent = true;
                if (voxels) voxelLighting_->TraceBounce();
                if (fogGi) fogGi_->TraceCache(*voxelLighting_);
                if (airLight) airLight_->Trace(*voxelLighting_);
            };
            // SE_SCREEN_LIGHT=1: gi::ScreenLight makes the light; the old probes run beside it only for their debug views.
            const bool ownLight = gi::ScreenLight::Asked() && voxels && RunScreenLight(in);
            if (ownLight) in.Beside = [] {};
            screenProbeReady_ = ownLight;
            if (!ownLight || screenProbes_->Config().DebugView > 0 || screenProbes_->Config().KeepTraced)
                screenProbeReady_ = screenProbes_->Execute(screenWidth_, screenHeight_, in, voxels ? voxelLighting_.get() : nullptr) || ownLight;
            if (!besideSent) in.Beside();
            fogGiReady_ = fogGi && fogGi_->Finish(*voxelLighting_);
            if (fogGi) giMarks_.Mark("fog's light");
            FinishAirLight(airLight);
            // Their light steadied from frame to frame before the surfaces' colours are on it (on the
            // finished picture the same resolve took a third of its detail while the eye moved).
            probeGiTexture_     = ownLight ? screenLight_->Diffuse() : screenProbeReady_ ? screenProbes_->GetTexture() : 0;
            probeGiSpecTexture_ = ownLight ? screenLight_->Mirrored() : screenProbeReady_ ? screenProbes_->GetSpecularTexture() : 0;
            if (temporalResolveOn_ && screenProbeReady_ && !ownLight) {  // (its own is steadied already)
                if (!temporalResolve_) temporalResolve_ = std::make_unique<TemporalResolve>();
                temporalResolve_->Surfaces() = true;
                const glm::mat4 viewProj = sceneData_.ProjectionMatrix * sceneData_.ViewMatrix;
                if (temporalResolve_->Execute(screenWidth_, screenHeight_, probeGiTexture_, gbuffer_->GetDepthTexture(), gbuffer_->GetMovedTexture(), viewProj, preExposure_, probeGiSpecTexture_))
                    probeGiTexture_ = temporalResolve_->GetTexture(), probeGiSpecTexture_ = temporalResolve_->GetSecond();
                giMarks_.Mark("temporal resolve");
            } else {
                if (temporalResolve_) temporalResolve_->Reset();
            }
        }
        
        if (StageDump::Active() && screenProbeReady_) {
            StageDump::Write("gi_diffuse", probeGiTexture_, GL_TEXTURE_2D, 0, 3);
            StageDump::Write("ao", probeGiTexture_, GL_TEXTURE_2D, 3, 1);  // (the short range AO: its alpha)
            StageDump::Write("gi_specular", probeGiSpecTexture_, GL_TEXTURE_2D, 0, 3);
        }
        // Execute standalone SSAO pass (generates AO texture for scene shaders). Not where the
        // screen probes make their short range AO: the scene reads that instead (DrawSubmission),
        // and this one went unread.
        const bool probeAo = screenProbeReady_ && screenProbes_ && screenProbes_->Config().ShortRangeAO;
        if (ssaoEnabled_ && ssaoPass_ && ssaoPass_->IsEnabled() && !probeAo) {
            SE_PROFILE_GPU_COLOR("SSAO", ProfilerColors::Turquoise);
            
            ssaoPass_->SetDepthTexture(gbuffer_->GetDepthTexture());
            ssaoPass_->SetNormalTexture(gbuffer_->GetNormalTexture());
            ssaoPass_->SetProjectionMatrix(sceneData_.ProjectionMatrix);
            ssaoPass_->SetViewMatrix(sceneData_.ViewMatrix);
            ssaoPass_->SetBilateral(aoBilateral_);
            if (aoBlur_ > 0) ssaoPass_->SetBlurSize(aoBlur_);
            
            // Execute SSAO (renders to internal FBO)
            ssaoPass_->Execute(0, 0);  // Input not used, output not used (uses internal FBOs)
            giMarks_.Mark("ssao");
            
            // Cache the blurred AO texture for scene shaders
            ssaoTexture_ = ssaoPass_->GetAOTexture();
            if (StageDump::Active()) StageDump::Write("ao", ssaoTexture_, GL_TEXTURE_2D, 0, 1);
        } else {
            ssaoTexture_ = 0;  // No SSAO available
        }
    }

    // A mode change or failed gather breaks the history shared by reflections and TAA.
    if (hadProbeGi != screenProbeReady_) {
        historyValid_ = false;
        if (taaResolve_) taaResolve_->Reset();
        if (viewResolve_) viewResolve_->Reset();
        if (!screenProbeReady_) {
            if (screenProbes_) screenProbes_->ResetHistory();
            if (screenLight_) screenLight_->ResetHistory();
            if (temporalResolve_) temporalResolve_->Reset();
            if (fogGi_) fogGi_->Reset();
            if (airLight_) airLight_->Reset();
        }
    }

    // Step 2: Execute Radiance Cascades with G-Buffer data
    if (radianceCascades_ && radianceCascades_->IsEnabled()) {
        SE_PROFILE_GPU_COLOR("RadianceCascades", ProfilerColors::SunFlower);
        uint32_t sceneColorTex = 0;
        uint32_t sceneDepthTex = sceneData_.ShadowDepthTexture;
        uint32_t scenePositionTex = 0;
        
        if (gbuffer_ && gbuffer_->IsInitialized()) {
            sceneColorTex = gbuffer_->GetEmissiveTexture();
            sceneDepthTex = gbuffer_->GetDepthTexture();
            scenePositionTex = gbuffer_->GetPositionTexture();
        }
        
        // Get voxel data if available
        uint32_t voxelAlbedoTex = 0;
        uint32_t voxelEmissiveTex = 0;
        glm::vec3 voxelGridCenter = glm::vec3(0.0f);
        float voxelGridSize = 50.0f;
        int voxelResolution = 128;
        
        if (voxelizer_ && voxelizer_->IsInitialized()) {
            voxelAlbedoTex = voxelizer_->GetVoxelTexture();
            voxelEmissiveTex = voxelizer_->GetVoxelEmissiveTexture();
            voxelGridCenter = voxelizer_->GetConfig().Center;
            voxelGridSize = voxelizer_->GetConfig().WorldSize;
            voxelResolution = voxelizer_->GetConfig().Resolution;
        }
        
        radianceCascades_->Execute(sceneColorTex, sceneDepthTex, scenePositionTex,
                                   sceneData_.ProjectionMatrix, sceneData_.ViewMatrix,
                                   sceneData_.CameraPosition,
                                   voxelAlbedoTex, voxelEmissiveTex,
                                   voxelGridCenter, voxelGridSize, voxelResolution);
    }
    
    // Step 2b: Execute Sparse Radiance Cascades (World-Space GI) if enabled
    static uint32_t frameNumber = 0;
    frameNumber++;
    
    if (sparseRC_ && sparseRC_->IsEnabled()) {
        SE_PROFILE_GPU_COLOR("SparseRC", ProfilerColors::Amethyst);
        // Provide GBuffer access
        if (gbuffer_ && gbuffer_->IsInitialized()) {
            sparseRC_->SetGBufferPass(gbuffer_.get());
        }
        
        if (voxelizer_ && voxelizer_->IsInitialized()) {
            voxelizer_->SetCenter(glm::vec3(0.0f, 1.0f, 0.0f));
        }
        
        sparseRC_->Execute(sceneData_.ProjectionMatrix, sceneData_.ViewMatrix,
                           sceneData_.CameraPosition, frameNumber);
    }
    
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(target));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    SetScenePassState();
    giMarks_.Mark("the rest");
    depthSpan_.End();
}

void SceneRenderer::GpuSpan::Begin(float& ms) {
    if (!queries[0]) glGenQueries(6, queries);
    const uint32_t slot = (frames % 3u) * 2u;
    if (frames >= 3) {
        GLint ready = 0;
        glGetQueryObjectiv(queries[slot + 1], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (ready) {
            GLuint64 began = 0, ended = 0;
            glGetQueryObjectui64v(queries[slot], GL_QUERY_RESULT, &began);
            glGetQueryObjectui64v(queries[slot + 1], GL_QUERY_RESULT, &ended);
            ms = ended > began ? static_cast<float>(ended - began) * 1e-6f : 0.0f;
        }
    }
    glQueryCounter(queries[slot], GL_TIMESTAMP);
}

void SceneRenderer::GpuSpan::End() {
    if (!queries[0]) return;
    glQueryCounter(queries[(frames % 3u) * 2u + 1u], GL_TIMESTAMP);
    ++frames;
}

void SceneRenderer::GpuSpan::Release() {
    if (queries[0]) glDeleteQueries(6, queries);
    *this = GpuSpan{};
}

void SceneRenderer::EndScene() {
    SE_PROFILE_SCOPE("SceneRenderer::EndScene");
    
    RenderLightPasses();  // (unless they were asked for already)

    // Step 3: Render final scene with GI applied
    {
        SE_PROFILE_GPU_COLOR("ScenePass", ProfilerColors::Emerald);
        giMarks_.Mark("scene: before it");  // (the characters: RenderSystem)
        sceneSpan_.Begin(stats_.SceneGpuMs);
        RenderScenePass();
        sceneSpan_.End();
        giMarks_.Mark("scene");
    }
    
    // Step 3.4: the air's tables for this frame (AtmospherePass), which the sky is drawn from.
    if (!unlit_) UpdateAtmosphere();

    // Step 3.5: Render skybox (after scene, uses depth test LEQUAL trick)
    if (!unlit_) {
        SE_PROFILE_GPU_COLOR("Skybox", ProfilerColors::PeterRiver);
        InitSkybox();
        RenderSkybox();
        giMarks_.Mark("sky");
    }
    
    // Step 4: Render debug visualization for Sparse RC
    if (sparseRC_ && sparseRC_->IsEnabled()) {
        glm::mat4 viewProj = sceneData_.ProjectionMatrix * sceneData_.ViewMatrix;
        sparseRC_->RenderDebug(viewProj);
    }
    
    // Note: SkinnedModels are rendered by RenderSystem AFTER EndScene
    // Post-processing is executed in FinishFrame() after all rendering is complete
}

// Clear glass, after everything else is drawn (the characters too): blended over what is behind
// it (model.frag: what it mirrors, plus what is there times what it lets through), tested against
// the depth but not written into it, so that the air, the reflections of the screen and the
// ambient occlusion see what is behind the glass. The faces turned away are not drawn: a pane is
// seen once, not twice.
void SceneRenderer::ReleaseGlassChain() {
    for (std::vector<uint32_t>* fbos : {&glassChainFbo_, &glassDownFbo_, &glassAcrossFbo_})
        for (uint32_t& f : *fbos)
            if (f != 0) glDeleteFramebuffers(1, &f);
    for (std::vector<uint32_t>* texs : {&glassDown_, &glassAcross_})
        for (uint32_t& t : *texs)
            if (t != 0) glDeleteTextures(1, &t);
    if (glassChain_ != 0) glDeleteTextures(1, &glassChain_);
    glassChain_ = 0, glassChainLevels_ = glassChainW_ = glassChainH_ = 0;
    glassChainFbo_.clear(), glassDownFbo_.clear(), glassAcrossFbo_.clear(), glassDown_.clear(), glassAcross_.clear();
}

namespace {
// Unreal's (Substrate.ush, GetVarianceFromRoughness): the spread of light let through a surface
// this rough, none below a roughness of some 0.17.
float GlassVariance(float r) {
    const float r2 = r * r, r3 = r2 * r, r4 = r2 * r2;
    return std::clamp(-0.000332564f * r - 0.0168059f * r2 + 0.115569f * r3 - 0.0526336f * r4, 0.0f, 1.0f);
}
}  // namespace

void SceneRenderer::RenderGlassPass() {
    if (glassQueue_.empty()) return;
    ++passStamp_;
    SE_PROFILE_GPU_COLOR("Glass", ProfilerColors::PeterRiver);
    GLboolean wasBlend = glIsEnabled(GL_BLEND), wasCull = glIsEnabled(GL_CULL_FACE);
    GLint     cullMode = GL_BACK;
    glGetIntegerv(GL_CULL_FACE_MODE, &cullMode);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_FALSE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sceneData_.ShadowsEnabled && sceneData_.ShadowDepthTexture ? sceneData_.ShadowDepthTexture : 0);
    // What is behind the panes, as drawn so far: a copy the glass reads to show it a little
    // bent (unit 31). Only where the picture is being drawn into the renderer's own target.
    GLint target = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target);
    glassBehindOn_ = false;
    if (hdrFBO_ != 0 && hdrColorTexture_ != 0 && static_cast<GLuint>(target) == hdrFBO_ && Lit()) {
        // (As InitHDRFramebuffer made it: asked of the texture, the frame waited for all it had queued.)
        const GLint w = hdrWidth_, h = hdrHeight_, format = kHdrFormat;
        if (w > 0 && h > 0) {
            if (glassBehind_ == 0 || w != glassBehindW_ || h != glassBehindH_ || format != glassBehindFormat_) {
                if (glassBehind_ != 0) glDeleteTextures(1, &glassBehind_);
                glGenTextures(1, &glassBehind_);
                glBindTexture(GL_TEXTURE_2D, glassBehind_);
                glTexStorage2D(GL_TEXTURE_2D, 1, static_cast<GLenum>(format), w, h);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glassBehindW_ = w, glassBehindH_ = h, glassBehindFormat_ = format;
            }
            glCopyImageSubData(hdrColorTexture_, GL_TEXTURE_2D, 0, 0, 0, 0, glassBehind_, GL_TEXTURE_2D, 0, 0, 0, 0, w, h, 1);
            glActiveTexture(GL_TEXTURE31);
            glBindTexture(GL_TEXTURE_2D, glassBehind_);
            glActiveTexture(GL_TEXTURE0);
            glassBehindOn_ = true;
        }
        glBindTexture(GL_TEXTURE_2D, sceneData_.ShadowsEnabled && sceneData_.ShadowDepthTexture ? sceneData_.ShadowDepthTexture : 0);
    }
    // The farthest first, so that a pane seen through another is under it.
    std::vector<const Submission*> order = glassQueue_;
    std::sort(order.begin(), order.end(), [&](const Submission* a, const Submission* b) {
        return glm::length(a->Center - sceneData_.CameraPosition) > glm::length(b->Center - sceneData_.CameraPosition);
    });
    // What is behind the glass, bent by it (Unreal's distortion passes): each pane's offsets summed
    // where it is in front of what is drawn, then the picture read at them where glass is; the
    // glass is laid over that.
    bool anyGlass = false;
    for (const Submission* glass : order) anyGlass = anyGlass || (glass->textureMaterial && glass->textureMaterial->Glass > 0.0f);
    if (anyGlass && glassBehindOn_ && glassRefraction_) {
        if (glassDistortTex_ == 0 || glassDistortW_ != glassBehindW_ || glassDistortH_ != glassBehindH_ || glassDistortDepth_ != hdrDepthRBO_) {
            if (glassDistortTex_ != 0) glDeleteTextures(1, &glassDistortTex_);
            if (glassDistortFbo_ != 0) glDeleteFramebuffers(1, &glassDistortFbo_);
            glGenTextures(1, &glassDistortTex_);
            glBindTexture(GL_TEXTURE_2D, glassDistortTex_);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, glassBehindW_, glassBehindH_);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &glassDistortFbo_);
            glBindFramebuffer(GL_FRAMEBUFFER, glassDistortFbo_);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, glassDistortTex_, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, hdrDepthRBO_);
            glassDistortW_ = glassBehindW_, glassDistortH_ = glassBehindH_, glassDistortDepth_ = hdrDepthRBO_;
        }
        if (!glassRefractShader_) glassRefractShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/glass_refract.vert", "assets/shaders/postprocess/glass_refract.frag");
        if (glassEmptyVao_ == 0) glGenVertexArrays(1, &glassEmptyVao_);
        GLfloat clear[4];
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
        glBindFramebuffer(GL_FRAMEBUFFER, glassDistortFbo_);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glClearColor(clear[0], clear[1], clear[2], clear[3]);
        glBlendFunc(GL_ONE, GL_ONE);
        glassPass_ = 3;
        for (const Submission* glass : order)
            if (glass->textureMaterial && glass->textureMaterial->Glass > 0.0f) DrawSubmission(*glass);
        glassPass_ = 0;
        // Rough glass in view: what is behind it is read blurred (Unreal's rough refraction).
        bool rough = false;
        for (const Submission* glass : order) {
            const TextureMaterial* m = glass->textureMaterial.get();
            rough = rough || (m && m->Glass > 0.0f && (m->HasRoughness() || GlassVariance(m->RoughnessFactor) > 0.0f));
        }
        rough = rough && gbuffer_ && gbuffer_->IsInitialized() && gbuffer_->GetDepthTexture() != 0;
        const float maxMip = std::log2(std::max(0.05f * static_cast<float>(glassBehindW_) / 2.0f, 1.0f));
        if (rough) {
            if (glassClosestTex_ == 0 || glassChainW_ != glassBehindW_ || glassChainH_ != glassBehindH_ || glassDistortDepth_ != hdrDepthRBO_) {
                if (glassClosestTex_ != 0) glDeleteTextures(1, &glassClosestTex_);
                if (glassClosestFbo_ != 0) glDeleteFramebuffers(1, &glassClosestFbo_);
                glGenTextures(1, &glassClosestTex_);
                glBindTexture(GL_TEXTURE_2D, glassClosestTex_);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_R16F, glassBehindW_, glassBehindH_);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glGenFramebuffers(1, &glassClosestFbo_);
                glBindFramebuffer(GL_FRAMEBUFFER, glassClosestFbo_);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, glassClosestTex_, 0);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, hdrDepthRBO_);
                // The mips: to the one whose blur is the most allowed, and at least to the fifth
                // (the distance is read from it too).
                ReleaseGlassChain();
                const int most = 1 + static_cast<int>(std::floor(std::log2(static_cast<float>(std::min(glassBehindW_, glassBehindH_)))));
                glassChainLevels_ = std::min(most, std::max(5, static_cast<int>(std::ceil(maxMip)) + 1));
                glassChainW_ = glassBehindW_, glassChainH_ = glassBehindH_;
                glGenTextures(1, &glassChain_);
                glBindTexture(GL_TEXTURE_2D, glassChain_);
                glTexStorage2D(GL_TEXTURE_2D, glassChainLevels_, GL_RGBA16F, glassChainW_, glassChainH_);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, glassChainLevels_ - 1);
                glassChainFbo_.assign(glassChainLevels_, 0), glassDown_.assign(glassChainLevels_, 0), glassDownFbo_.assign(glassChainLevels_, 0);
                glassAcross_.assign(glassChainLevels_, 0), glassAcrossFbo_.assign(glassChainLevels_, 0);
                for (int i = 0; i < glassChainLevels_; ++i) {
                    glGenFramebuffers(1, &glassChainFbo_[i]);
                    glBindFramebuffer(GL_FRAMEBUFFER, glassChainFbo_[i]);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, glassChain_, i);
                    if (i == 0) continue;
                    const int w = std::max(1, glassChainW_ >> i), h = std::max(1, glassChainH_ >> i);
                    for (auto [tex, fbo] : {std::pair{&glassDown_[i], &glassDownFbo_[i]}, std::pair{&glassAcross_[i], &glassAcrossFbo_[i]}}) {
                        glGenTextures(1, tex);
                        glBindTexture(GL_TEXTURE_2D, *tex);
                        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, w, h);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                        glGenFramebuffers(1, fbo);
                        glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
                        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
                    }
                }
            }
            if (!glassCopyShader_) {
                glassCopyShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/glass_refract.vert", "assets/shaders/postprocess/glass_rough_copy.frag");
                glassDownShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/glass_refract.vert", "assets/shaders/postprocess/glass_rough_down.frag");
                glassBlurShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/glass_refract.vert", "assets/shaders/postprocess/glass_rough_blur.frag");
            }
            // The nearest pane's distance: the least over the panes.
            glBindFramebuffer(GL_FRAMEBUFFER, glassClosestFbo_);
            glClearColor(65000.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glClearColor(clear[0], clear[1], clear[2], clear[3]);
            glBlendEquation(GL_MIN);
            glassPass_ = 4;
            for (const Submission* glass : order)
                if (glass->textureMaterial && glass->textureMaterial->Glass > 0.0f) DrawSubmission(*glass);
            glassPass_ = 0;
            glBlendEquation(GL_FUNC_ADD);
            // The picture before the glass, clipped as it will be shown, and its blurred mips.
            GLint view[4];
            glGetIntegerv(GL_VIEWPORT, view);
            glDisable(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glBindVertexArray(glassEmptyVao_);
            float  exposure = 1.0f, key = 0.18f, least = 0.5f, most = 3.0f;
            GLuint adapted  = 0;
            if (postProcessPipeline_)
                if (auto* tone = postProcessPipeline_->GetPass<TonemappingPass>()) {
                    const TonemappingPass::Applied a = tone->GetApplied();
                    auto* grade = postProcessPipeline_->GetPass<ColorGradingPass>();
                    exposure = a.scale * (grade && grade->IsEnabled() ? grade->Exposure() : 1.0f);
                    adapted = a.adapted, key = a.key, least = a.minExposure, most = a.maxExposure;
                }
            glBindFramebuffer(GL_FRAMEBUFFER, glassChainFbo_[0]);
            glViewport(0, 0, glassChainW_, glassChainH_);
            glassCopyShader_->bind();
            glassCopyShader_->setInt("uBehind", 0);
            glassCopyShader_->setInt("uDepth", 1);
            glassCopyShader_->setInt("uAdapted", 2);
            glassCopyShader_->setVec4("uProj", Vector4(sceneData_.ProjectionMatrix[2][2], sceneData_.ProjectionMatrix[3][2], sceneData_.ProjectionMatrix[0][0], sceneData_.ProjectionMatrix[1][1]));
            glassCopyShader_->setFloat("uExposure", exposure);
            glassCopyShader_->setFloat("uAuto", adapted != 0 ? 1.0f : 0.0f);
            glassCopyShader_->setVec3("uKeyRange", Vector3(key, least, most));
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, glassBehind_);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, gbuffer_->GetDepthTexture());
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, adapted);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE0);
            glassDownShader_->bind();
            glassDownShader_->setInt("uSource", 0);
            for (int i = 1; i < glassChainLevels_; ++i) {
                glBindFramebuffer(GL_FRAMEBUFFER, glassDownFbo_[i]);
                glViewport(0, 0, std::max(1, glassChainW_ >> i), std::max(1, glassChainH_ >> i));
                glBindTexture(GL_TEXTURE_2D, i == 1 ? glassChain_ : glassDown_[i - 1]);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            glassBlurShader_->bind();
            glassBlurShader_->setInt("uSource", 0);
            for (int i = 1; i < glassChainLevels_; ++i) {
                const int w = std::max(1, glassChainW_ >> i), h = std::max(1, glassChainH_ >> i);
                glViewport(0, 0, w, h);
                glBindFramebuffer(GL_FRAMEBUFFER, glassAcrossFbo_[i]);
                glBindTexture(GL_TEXTURE_2D, glassDown_[i]);
                glassBlurShader_->setVec2("uStep", glm::vec2(1.0f / static_cast<float>(w), 0.0f));
                glDrawArrays(GL_TRIANGLES, 0, 3);
                glBindTexture(GL_TEXTURE_2D, 0);
                glBindFramebuffer(GL_FRAMEBUFFER, glassChainFbo_[i]);
                glBindTexture(GL_TEXTURE_2D, glassAcross_[i]);
                glassBlurShader_->setVec2("uStep", glm::vec2(0.0f, 1.0f / static_cast<float>(h)));
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            glBindTexture(GL_TEXTURE_2D, 0);
            glBindVertexArray(0);
            glViewport(view[0], view[1], view[2], view[3]);
        }
        ++glassFrame_;
        glBindFramebuffer(GL_FRAMEBUFFER, hdrFBO_);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glassRefractShader_->bind();
        glassRefractShader_->setInt("uBehind", 0);
        glassRefractShader_->setInt("uDistort", 1);
        glassRefractShader_->setInt("uClosest", 2);
        glassRefractShader_->setInt("uRough", rough ? 1 : 0);
        glassRefractShader_->setVec2("uTanHalf", glm::vec2(1.0f / sceneData_.ProjectionMatrix[0][0], 1.0f / sceneData_.ProjectionMatrix[1][1]));
        glassRefractShader_->setFloat("uMaxMip", maxMip);
        glUniform1ui(glGetUniformLocation(glassRefractShader_->getID(), "uFrame"), glassFrame_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, rough ? glassChain_ : glassBehind_);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, glassDistortTex_);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, rough ? glassClosestTex_ : 0);
        glBindVertexArray(glassEmptyVao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, sceneData_.ShadowsEnabled && sceneData_.ShadowDepthTexture ? sceneData_.ShadowDepthTexture : 0);
        glEnable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    // A pane, as Unreal's thin translucent glass: what is behind it times what it lets through, a
    // colour (its dual-source blend; here two draws, the same sum): first that product, then its
    // own light (what it mirrors, its dirt) added. Water is laid over in one draw, by its alpha.
    for (const Submission* glass : order) {
        if (glass->textureMaterial && glass->textureMaterial->Glass > 0.0f) {
            glBlendFunc(GL_ZERO, GL_SRC_COLOR);
            glassPass_ = 1;
            DrawSubmission(*glass);
            glBlendFunc(GL_ONE, GL_ONE);
            glassPass_ = 2;
            DrawSubmission(*glass);
            glassPass_ = 0;
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        } else {
            DrawSubmission(*glass);
        }
    }
    glassBehindOn_ = false;
    glDepthMask(GL_TRUE);
    if (!unlit_) WriteWaterDepth();
    if (!wasBlend) glDisable(GL_BLEND);
    if (!wasCull) glDisable(GL_CULL_FACE);
    glCullFace(cullMode);
}

// gi::AirLight's part of the frame (its switch: SE_AIR_LIGHT): what the air in view needs, before the long rays.
void SceneRenderer::BeginAirLight(bool on, uint32_t sky, const glm::vec3& skyMipsScaleHistory) {
    if (!on) {
        if (airLight_) airLight_->Reset();
        return;
    }
    if (!airLight_) airLight_ = std::make_unique<gi::AirLight>();
    airLight_->Marks = &giMarks_;
    auto*                  air = postProcessPipeline_ ? postProcessPipeline_->GetPass<VolumetricPass>() : nullptr;
    gi::AirLight::Frame    frame;
    frame.Width        = static_cast<int>(screenWidth_);
    frame.Height       = static_cast<int>(screenHeight_);
    frame.Depth        = gbuffer_->GetDepthTexture();
    frame.View         = sceneData_.ViewMatrix;
    frame.Projection   = sceneData_.ProjectionMatrix;
    frame.Sky          = sky;
    frame.SkyMips      = skyMipsScaleHistory.x;
    frame.SkyScale     = skyMipsScaleHistory.y;
    frame.HistoryScale = skyMipsScaleHistory.z;
    frame.Forward      = air ? air->Anisotropy() : 0.0f;
    airLight_->Begin(frame, *voxelLighting_);
}

void SceneRenderer::FinishAirLight(bool on) {
    airLightReady_ = on && airLight_->Finish(*voxelLighting_);
    if (!airLightReady_ || !fogGiReady_ || !gi::AirLightCheck::Asked()) return;
    if (!airCheck_) airCheck_ = std::make_unique<gi::AirLightCheck>();
    airCheck_->Frame(airLight_->Last(), airLight_->Get(), {fogGi_->GetAmbientTexture(), fogGi_->GetDirectionalTexture(), fogGi_->ViewProj(), fogGi_->Range()}, *voxelLighting_);
}

// The volume for include/air_volume_read.glsl.
void SceneRenderer::BindAirLight(const Shader& shader) const {
    constexpr int kFirstUnit = 43;
    const bool    on         = airLightReady_ && airLight_ && screenProbeGi_;
    shader.setInt("uAirLightOn", on ? 1 : 0);
    if (!on) return;
    const gi::AirLight::Volume& volume = airLight_->Get();
    shader.setMat4("uAirLightViewProj", volume.ViewProj);
    shader.setVec3("uAirSlices", volume.Slices);
    const uint32_t channels[] = {volume.Red, volume.Green, volume.Blue, volume.Second, volume.SecondYz};
    for (int i = 0; i < 5; ++i) {
        glActiveTexture(GL_TEXTURE0 + kFirstUnit + i);
        glBindTexture(GL_TEXTURE_3D, channels[i]);
    }
    glActiveTexture(GL_TEXTURE0);
}

// Whether some particle in view, near enough for the air's light volume, is lit by its surroundings (smoke,
// trails, chips, drops, glass) and not only by itself.
bool SceneRenderer::ParticlesTakeLight() const {
    const glm::mat4 viewProj = sceneData_.ProjectionMatrix * sceneData_.ViewMatrix;
    const float     reach    = airLight_ ? airLight_->Far() : fogGi_ ? fogGi_->Range().y : gi::FogGiConfig{}.Far;
    for (const ParticleData& p : particles_) {
        const int kind = static_cast<int>(p.Kind + 0.5f);
        if (kind == kParticleFire || kind == kParticleSpark || kind == kParticleFlash || kind == kParticleTracer || p.Color.a < 0.004f) continue;
        const glm::vec4 c = viewProj * glm::vec4(p.Position, 1.0f);
        if (c.w > -p.Size && c.w < reach && std::abs(c.x) < c.w + 2.0f * p.Size && std::abs(c.y) < c.w + 2.0f * p.Size) return true;
    }
    return false;
}

void SceneRenderer::RenderParticlePass() {
    if (particles_.empty()) return;
    SE_PROFILE_GPU_COLOR("Particles", ProfilerColors::PeterRiver);
    static_assert(sizeof(ParticleData) == 20 * sizeof(float), "ParticleData is read by the GPU as five vec4");
    if (!particleShader_) {
        particleShader_ = Shader::CreateFromFiles("assets/shaders/effects/particle.vert", "assets/shaders/effects/particle.frag");
        if (!particleShader_) return;
    }
    if (particles_.size() > static_cast<size_t>(kMaxParticles)) particles_.resize(static_cast<size_t>(kMaxParticles));
    // The farthest first.
    const Vector3 eye = sceneData_.CameraPosition;
    std::sort(particles_.begin(), particles_.end(), [&](const ParticleData& a, const ParticleData& b) {
        const Vector3 da = a.Position - eye, db = b.Position - eye;
        return glm::dot(da, da) > glm::dot(db, db);
    });
    if (particleVao_ == 0) {
        glGenVertexArrays(1, &particleVao_);
        glGenBuffers(1, &particleVbo_);
        glBindVertexArray(particleVao_);
        glBindBuffer(GL_ARRAY_BUFFER, particleVbo_);
        for (GLuint i = 0; i < 5; ++i) {
            glEnableVertexAttribArray(i);
            glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(ParticleData), reinterpret_cast<const void*>(static_cast<uintptr_t>(i * 4 * sizeof(float))));
            glVertexAttribDivisor(i, 1);
        }
        glBindVertexArray(0);
    }
    glBindBuffer(GL_ARRAY_BUFFER, particleVbo_);
    const size_t bytes = particles_.size() * sizeof(ParticleData);
    if (particles_.size() > particleCapacity_) {
        particleCapacity_ = std::max(particles_.size(), particleCapacity_ * 2);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(particleCapacity_ * sizeof(ParticleData)), nullptr, GL_STREAM_DRAW);
    }
    glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), particles_.data());
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    GLboolean wasBlend = glIsEnabled(GL_BLEND), wasCull = glIsEnabled(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);

    const std::shared_ptr<Shader> newAir = gi::AirLight::Asked() ? particleShader_->Variant("SE_AIR_VOLUME") : nullptr;
    const Shader& sh = newAir ? *newAir : *particleShader_;
    sh.bind();
    sh.setMat4("uView", sceneData_.ViewMatrix);
    sh.setMat4("uProj", sceneData_.ProjectionMatrix);
    sh.setVec3("uEye", eye);
    BindLightingExtras(sh);
    BindSunShadow(sh);
    sh.setVec3("uLightDirection", -sceneData_.directional_light.Direction);
    sh.setVec3("uLightColor", sceneData_.directional_light.Color);
    sh.setFloat("uLightIntensity", sceneData_.directional_light.Active ? sceneData_.directional_light.Intensity : 0.0f);
    sh.setFloat("uAmbientStrength", sceneData_.AmbientStrength);
    sh.setFloat("uShadowsEnabled", sceneData_.ShadowsEnabled && sceneData_.directional_light.Active ? 1.0f : 0.0f);
    sh.setFloat("uIBLIntensity", iblData_.Intensity);
    sh.setInt("uIrradianceMap", 9);
    if (iblData_.HasCubemaps()) {
        sh.setInt("uHasIBLCubemaps", 1);
        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_CUBE_MAP, iblData_.IrradianceCubemap);
        glActiveTexture(GL_TEXTURE0);
    } else {
        sh.setInt("uHasIBLCubemaps", 0);
    }
    if (unlit_) SetUnlitParticles(sh);
    sh.setInt("uHasSceneDepth", gbuffer_ && gbuffer_->IsInitialized() && Lit() ? 1 : 0);
    const bool airLight = fogGiReady_ && fogGi_ && screenProbeGi_;
    sh.setInt("uAirLightOn", airLight ? 1 : 0);
    if (newAir) {
        BindAirLight(sh);
    } else if (airLight) {
        sh.setMat4("uAirLightViewProj", fogGi_->ViewProj());
        sh.setVec2("uAirLightRange", fogGi_->Range());
        glActiveTexture(GL_TEXTURE0 + 43);
        glBindTexture(GL_TEXTURE_3D, fogGi_->GetAmbientTexture());
        glActiveTexture(GL_TEXTURE0 + 44);
        glBindTexture(GL_TEXTURE_3D, fogGi_->GetDirectionalTexture());
        glActiveTexture(GL_TEXTURE0);
    }
    glBindVertexArray(particleVao_);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(particles_.size()));
    glBindVertexArray(0);
    sh.unbind();

    glDepthMask(GL_TRUE);
    if (!wasBlend) glDisable(GL_BLEND);
    if (wasCull) glEnable(GL_CULL_FACE);
}

void SceneRenderer::FinishFrame() {
    SE_PROFILE_SCOPE("SceneRenderer::FinishFrame");
    if (unlit_) return FinishUnlitFrame();
    afterSpan_.Begin(stats_.AfterGpuMs);
    giMarks_.Mark("after: what came before");
    glassSpan_.Begin(stats_.GlassGpuMs);
    RenderGlass();
    glassSpan_.End();
    giMarks_.Mark("after: glass");
    RenderParticlePass();
    giMarks_.Mark("after: particles");
    if (StageDump::Active()) StageDump::Write("scene_hdr", hdrColorTexture_, GL_TEXTURE_2D, 0, 3);
    
    bool usePostProcess = postProcessEnabled_ && postProcessPipeline_ && 
                          postProcessPipeline_->IsInitialized() && hdrFBO_ != 0;
    
    if (usePostProcess) {
        // Unbind HDR framebuffer (post-process reads from it)
        glBindFramebuffer(GL_FRAMEBUFFER, originalFBO_);
        glViewport(storedViewport_[0], storedViewport_[1], storedViewport_[2], storedViewport_[3]);
        
        // Set SSAO textures if GBuffer is available
        auto* ssaoPass = postProcessPipeline_->GetPass<SSAOPass>();
        if (ssaoPass && gbuffer_ && gbuffer_->IsInitialized()) {
            ssaoPass->SetDepthTexture(gbuffer_->GetDepthTexture());
            ssaoPass->SetNormalTexture(gbuffer_->GetNormalTexture());
            ssaoPass->SetProjectionMatrix(sceneData_.ProjectionMatrix);
            ssaoPass->SetViewMatrix(sceneData_.ViewMatrix);
        }
        
        // Light scattered by the air: on while the air has a density, fed with this frame's
        // depth, sun, shadow cascades and lamps.
        // The lens and the shutter (LensPass.h): off unless asked for.
        {
            const bool    depthThere = gbuffer_ && gbuffer_->IsInitialized() && Lit();
            const Matrix4 viewProj   = sceneData_.ProjectionMatrix * sceneData_.ViewMatrix;
            if (auto* sea = postProcessPipeline_->GetPass<UnderwaterPass>()) {
                sea->SetEnabled(depthThere && underwater_.Enabled);
                if (sea->IsEnabled()) {
                    sea->Depth()       = gbuffer_->GetDepthTexture();
                    sea->InvViewProj() = glm::inverse(viewProj);
                    sea->Settings()    = underwater_;
                    sea->CameraPos()   = sceneData_.CameraPosition;
                    sea->ToSun()       = -sceneData_.directional_light.Direction;
                    sea->SunLight()    = sceneData_.directional_light.Color * (sceneData_.directional_light.Active ? sceneData_.directional_light.Intensity : 0.0f);
                    sea->Time()        = shadingTime_;
                }
            }
            if (auto* focus = postProcessPipeline_->GetPass<DepthOfFieldPass>()) {
                focus->SetEnabled(depthThere && dofMaxBlur_ > 0.0f);
                if (focus->IsEnabled()) {
                    focus->Depth()   = gbuffer_->GetDepthTexture();
                    focus->Proj()    = Vector4(sceneData_.ProjectionMatrix[2][2], sceneData_.ProjectionMatrix[3][2], 0.0f, 0.0f);
                    focus->Focus()   = dofFocus_;
                    focus->Range()   = dofRange_;
                    focus->MaxBlur() = dofMaxBlur_;
                    focus->NearShare() = dofNearShare_;
                }
            }
            if (auto* smear = postProcessPipeline_->GetPass<MotionBlurPass>()) {
                smear->SetEnabled(depthThere && motionShutter_ > 0.0f && lensPrevValid_);
                if (smear->IsEnabled()) {
                    smear->Depth()        = gbuffer_->GetDepthTexture();
                    smear->InvViewProj()  = glm::inverse(viewProj);
                    smear->PrevViewProj() = lensPrevViewProj_;
                    smear->Shutter()      = motionShutter_;
                    smear->KeepCentre()   = motionKeepCentre_;
                }
            }
            lensPrevViewProj_ = viewProj;
            lensPrevValid_    = true;
        }
        if (auto* clouds = postProcessPipeline_->GetPass<CloudPass>()) {
            const bool on = clouds_.Enabled && gbuffer_ && gbuffer_->IsInitialized() && Lit();
            clouds->SetEnabled(on);
            if (!on) clouds->ClearShade();
            cloudShade_ = clouds->ShadeMap();  // what the next frame's surfaces read
            if (on) {
                clouds->Settings()  = clouds_;
                CloudPass::Frame& f = clouds->FrameData();
                f.DepthTexture      = gbuffer_->GetDepthTexture();
                f.InvViewProj       = glm::inverse(sceneData_.ProjectionMatrix * sceneData_.ViewMatrix);
                f.CameraPos         = sceneData_.CameraPosition;
                f.ToSun             = glm::normalize(-sceneData_.directional_light.Direction);
                f.SunLight          = sceneData_.directional_light.Color * (sceneData_.directional_light.Active ? sceneData_.directional_light.Intensity : 0.0f);
                f.SkyCubemap        = iblData_.HasCubemaps() ? iblData_.PrefilteredCubemap : 0;
                f.SkyLod            = static_cast<float>(std::max(iblData_.PrefilteredMipLevels - 1, 0));
                f.SkyGain           = iblGiven_.SkyIntensity;  // (the sky as the skybox draws it: how dim, not how bright)
                const AtmospherePass* air = postProcessPipeline_->GetPass<AtmospherePass>();
                f.Atmosphere = air && atmosphere_.Enabled && air->Ready() ? air : nullptr;
            }
        }
        if (auto* air = postProcessPipeline_->GetPass<VolumetricPass>()) {
            const bool on = (volumetricDensity_ > 0.0f || fogDensity_ > 0.0f || dust_ > 0.0f) && gbuffer_ && gbuffer_->IsInitialized() && Lit();
            air->SetEnabled(on);
            // Under the planet's air the sky already holds the haze out to space: this pass lays
            // only its near air over it, and the same over the clouds (which come after it).
            const AtmospherePass* planet = postProcessPipeline_->GetPass<AtmospherePass>();
            const bool            atm    = planet && atmosphere_.Enabled && planet->Ready();
            air->SkyNear()               = atm;
            if (auto* clouds = postProcessPipeline_->GetPass<CloudPass>()) clouds->FrameData().LocalAir = on && atm ? air : nullptr;
            if (on) {
                VolumetricPass::Frame& f = air->FrameData();
                f.DepthTexture = gbuffer_->GetDepthTexture();
                f.InvViewProj  = glm::inverse(sceneData_.ProjectionMatrix * sceneData_.ViewMatrix);
                f.View         = sceneData_.ViewMatrix;
                f.CameraPos    = sceneData_.CameraPosition;
                f.ToSun        = -sceneData_.directional_light.Direction;
                f.SunColor     = sceneData_.directional_light.Color;
                f.SunIntensity = sceneData_.directional_light.Active ? sceneData_.directional_light.Intensity : 0.0f;
                f.UseCSM       = sceneData_.ShadowsEnabled && csmEnabled_ && csm_ && csm_->IsInitialized();
                // (The clouds' shade, in the air as on the ground: the last frame's maps.)
                f.CloudShade   = cloudShade_;
                f.CloudShadeOn = cloudShade_.Texture != 0 && clouds_.Enabled && clouds_.Shadows;
                f.CascadeArray = f.UseCSM ? csm_->GetTextureArray() : 0;
                f.CascadeCount = NEAR_CASCADES;
                for (int i = 0; i < NEAR_CASCADES && f.UseCSM; ++i) {
                    f.Sun = sunReach_.get();
                    f.CascadeMatrices[i] = csm_->GetCascadeMatrix(i);
                    f.CascadeSplits[i]   = csm_->GetCascadeSplit(i);
                }
                f.LightCount = static_cast<int>(std::min<size_t>(pointLights_.size(), VolumetricPass::kMaxLights));
                for (int i = 0; i < f.LightCount; ++i) {
                    const PointLightData& l = pointLights_[static_cast<size_t>(i)];
                    const float           len = glm::length(l.Direction);
                    f.LightPosRange[i] = Vector4(l.Position, l.Range);
                    f.LightColor[i]    = Vector4(l.Color, l.Intensity * l.Volumetric);
                    f.LightDirCone[i]  = l.ConeCos <= -1.0f || len < 1e-5f ? Vector4(0.0f) : Vector4(l.Direction / len, 2.0f + std::min(l.ConeCos, 0.9999f));
                    f.LightExtra[i]    = Vector4(ShadowLayerCode(spotShadowCount_ > 0 && spotShadowOf_[i] < spotShadowCount_ ? spotShadowOf_[i] : -1, lampShadowFade_[i]), 0.0f,
                                                 BeamKind(l), BeamCore(l));
                }
                f.SpotShadowArray = spotShadowArray_;
                f.SpotShadowCount = spotShadowCount_;
                for (int i = 0; i < spotShadowCount_ && i < 8; ++i) f.SpotShadowMatrices[i] = spotShadowMatrix_[i];
                f.FogGi            = fogGiReady_ && fogGi_ && screenProbeGi_ ? fogGi_->GetAmbientTexture() : 0;
                f.FogGiDirectional = f.FogGi ? fogGi_->GetDirectionalTexture() : 0;
                if (f.FogGi) f.FogGiViewProj = fogGi_->ViewProj(), f.FogGiRange = fogGi_->Range();
                f.NewAir           = gi::AirLight::Asked();
                f.Air              = airLightReady_ && airLight_ && screenProbeGi_ ? airLight_->Get() : gi::AirLight::Volume{};
                air->Density()     = volumetricDensity_;
                air->Ambient()     = volumetricAmbient_;
                air->FogDensity()  = fogDensity_;
                air->FogFalloff()  = fogFalloff_;
                air->FogBase()     = fogBase_;
                air->FarDistance() = fogFar_;
                air->Dust()        = dust_;
                f.OccluderNodes    = occluderNodes_;
                f.OccluderShapes   = occluderShapes_;
                f.OccluderCount    = occluderCount_;
            }
        }

        // Temporal anti-aliasing: the jittered picture mixed with what it was (TemporalResolve.h), 4 % of
        // the new one a frame (r.TemporalAACurrentFrameWeight).
        if (taaOn_ && gbuffer_ && gbufferDrawn_ && hdrColorTexture_ != 0 && Lit()) {
            SE_PROFILE_GPU_COLOR("TemporalAA", ProfilerColors::PeterRiver);
            if (!taaResolve_) taaResolve_ = std::make_unique<TemporalResolve>();
            taaResolve_->CurrentWeight() = 0.04f;
            taaResolve_->MovingWeight()  = 0.2f;
            glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
            // (Where each pixel was is worked out without the jitter: with the eye still the history is
            // read at the same pixel, not between pixels, and stays sharp as it gathers the 8 places.)
            if (taaResolve_->Execute(screenWidth_, screenHeight_, hdrColorTexture_, gbuffer_->GetDepthTexture(), gbuffer_->GetMovedTexture(), taaPlainProjection_ * sceneData_.ViewMatrix, preExposure_))
                glCopyImageSubData(taaResolve_->GetTexture(), GL_TEXTURE_2D, 0, 0, 0, 0, hdrColorTexture_, GL_TEXTURE_2D, 0, 0, 0, 0, screenWidth_, screenHeight_, 1);
            glActiveTexture(GL_TEXTURE0);
        } else if (taaResolve_) {
            taaResolve_->Reset();
        }
        giMarks_.Mark("after: taa");

        // The picture as it is now, before the lens, kept for the next frame's reflections of
        // what is on the screen (a copy: the post-process passes write over their input's chain).
        if ((screenReflections_ || (ssgiPass_ && ssgiPass_->IsReady()) || screenProbeGi_) && hdrColorTexture_ != 0) {
            // (As InitHDRFramebuffer made it: asked of the texture, the frame waited for all it had queued.)
            const GLint w = hdrWidth_, h = hdrHeight_, format = kHdrFormat;
            if (w > 0 && h > 0) {
                if (historyTexture_ == 0 || w != historyWidth_ || h != historyHeight_ || format != historyFormat_) {
                    if (historyTexture_ != 0) glDeleteTextures(1, &historyTexture_);
                    glGenTextures(1, &historyTexture_);
                    glBindTexture(GL_TEXTURE_2D, historyTexture_);
                    // With smaller copies of itself: a rough surface mirrors a blur of it.
                    glTexStorage2D(GL_TEXTURE_2D, 6, static_cast<GLenum>(format), w, h);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 5);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    historyWidth_ = w, historyHeight_ = h, historyFormat_ = format;
                }
                glCopyImageSubData(hdrColorTexture_, GL_TEXTURE_2D, 0, 0, 0, 0, historyTexture_, GL_TEXTURE_2D, 0, 0, 0, 0, w, h, 1);
                glBindTexture(GL_TEXTURE_2D, historyTexture_);
                glGenerateMipmap(GL_TEXTURE_2D);
                historyViewProj_    = sceneData_.ProjectionMatrix * sceneData_.ViewMatrix;
                historyPreExposure_ = preExposure_;
                historyValid_       = Lit();
            }
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        giMarks_.Mark("after: history copy");

        // A debug view of the probes' light, over the finished picture and after that was kept for the
        // next frame: the probes' rays read the kept one as light, and the surfaces are lit as always, so
        // looking at the light does not change it. Steadied as the picture is.
        if (screenProbeReady_ && screenProbes_ && screenProbes_->Config().DebugView > 0 && hdrColorTexture_ != 0) {
            ScreenProbeGather::Inputs in;
            in.Depth = gbuffer_->GetDepthTexture(), in.Normal = gbuffer_->GetNormalTexture(), in.Moved = gbuffer_->GetMovedTexture();
            in.View = sceneData_.ViewMatrix, in.Projection = sceneData_.ProjectionMatrix;
            if (uint32_t view = screenProbes_->DrawView(in, hdrColorTexture_, probeGiTexture_, temporalResolveOn_ && temporalResolve_ ? temporalResolve_->GetMemory() : 0, 0, voxelLighting_.get())) {
                const int kind = screenProbes_->Config().DebugView;
                if (taaOn_ && (kind == 1 || kind == 4 || kind == 5)) {
                    if (!viewResolve_) viewResolve_ = std::make_unique<TemporalResolve>();
                    viewResolve_->CurrentWeight() = 0.04f;
                    viewResolve_->MovingWeight()  = 0.2f;
                    if (viewResolve_->Execute(screenWidth_, screenHeight_, view, gbuffer_->GetDepthTexture(), gbuffer_->GetMovedTexture(), taaPlainProjection_ * sceneData_.ViewMatrix, preExposure_))
                        view = viewResolve_->GetTexture();
                }
                glCopyImageSubData(view, GL_TEXTURE_2D, 0, 0, 0, 0, hdrColorTexture_, GL_TEXTURE_2D, 0, 0, 0, 0, screenWidth_, screenHeight_, 1);
            }
            glActiveTexture(GL_TEXTURE0);
        } else if (viewResolve_) {
            viewResolve_->Reset();
        }

        RunPost(screenProbeReady_ && screenProbes_ ? screenProbes_->Config().DebugView : 0, static_cast<uint32_t>(originalFBO_), storedViewport_[2], storedViewport_[3]);

        UnbindFrameTextures();
    }
    afterSpan_.End();
}

// The end of a frame without light: what is seen through, the particles, and the picture shown as its
// colours are.
void SceneRenderer::FinishUnlitFrame() {
    afterSpan_.Begin(stats_.AfterGpuMs);
    RenderGlassPass();
    RenderParticlePass();
    if (postProcessEnabled_ && postProcessPipeline_ && postProcessPipeline_->IsInitialized() && hdrFBO_ != 0) {
        postProcessPipeline_->ExecutePlain(hdrColorTexture_, static_cast<GLuint>(originalFBO_), storedViewport_[2], storedViewport_[3]);
        UnbindFrameTextures();
    }
    afterSpan_.End();
}

void SceneRenderer::RunPost(int giView, uint32_t framebuffer, int width, int height) {
    // Temporarily disable Bloom when debug mode is active
    auto* bloomPass       = postProcessPipeline_->GetPass<BloomPass>();
    bool  bloomWasEnabled = bloomPass ? bloomPass->IsEnabled() : false;
    // (The probes' views that are colours, not light: the same from frame to frame, whatever the
    // exposure does.)
    const bool colours = giView > 0 && !ScreenProbeGather::ViewIsLight(giView);
    if (auto* tone = postProcessPipeline_->GetPass<TonemappingPass>()) tone->SetFixedExposure(colours ? 1.0f : 0.0f);
    if (bloomPass && (debugMode_ > 0 || colours)) bloomPass->SetEnabled(false);
    postProcessPipeline_->Marks = giMarks_.On ? &giMarks_ : nullptr;
    if (LensFlare::Wanted() && gbuffer_) {
        const DirectionalLightData& sun = sceneData_.directional_light;
        const Vector3 light = sun.Active ? sun.Color * sun.Intensity : Vector3(0.0f);
        postProcessPipeline_->SetFlareSun(LensFlare::Sun::Of(-glm::normalize(sun.Direction), light, sceneData_.ViewMatrix, sceneData_.ProjectionMatrix, gbuffer_->GetDepthTexture()));
    }
    postProcessPipeline_->Execute(hdrColorTexture_, 0, framebuffer, width, height);
    if (bloomPass) bloomPass->SetEnabled(bloomWasEnabled);
}

// This frame's light on the screen by gi::ScreenLight, from what the old probes would have taken.
bool SceneRenderer::RunScreenLight(const ScreenProbeGather::Inputs& from) {
    if (!screenLight_) screenLight_ = std::make_unique<gi::ScreenLight>();
    gi::ScreenLight::Inputs in;
    in.Depth = from.Depth, in.Normal = from.Normal, in.Moved = from.Moved;
    in.Sky = from.Sky, in.SkyLod = from.SkyLod, in.SkyScale = from.SkyScale, in.HistoryScale = from.HistoryScale;
    in.View = from.View, in.Projection = from.Projection, in.PrevViewProj = from.PrevViewProj;
    in.LampCount = std::min(static_cast<int>(from.MovedCount), gi::ScreenLight::kMaxLamps);
    for (int i = 0; i < in.LampCount; ++i) {
        const auto& [at, way, change] = from.MovedLamps[i];
        in.Lamps[i] = {at, way, change};
    }
    in.Beside           = from.Beside;
    screenLight_->Marks = &giMarks_;
    return screenLight_->Execute(screenWidth_, screenHeight_, in, voxelLighting_.get());
}

void SceneRenderer::ResetGi() {
    voxelLighting_.reset();
    if (screenLight_) screenLight_->ResetHistory();
    if (screenProbes_) screenProbes_->ResetHistory();
}

bool SceneRenderer::DrawProbeViews(const std::vector<int>& views, const std::function<void(int view, std::vector<uint8_t> pixels, int w, int h)>& shown) {
    if (!screenProbeReady_ || !screenProbes_ || !postProcessPipeline_ || !postProcessEnabled_ || hdrColorTexture_ == 0 || !gbuffer_) return false;
    GLint viewport[4], framebuffer = 0, format = 0, pack = 4;
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    const int w = storedViewport_[2], h = storedViewport_[3];
    // The frame's own light put aside, and a target the size of the window.
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, hdrColorTexture_);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
    GLuint made[2] = {0, 0}, target = 0;
    glGenTextures(2, made);
    glBindTexture(GL_TEXTURE_2D, made[0]);
    glTexStorage2D(GL_TEXTURE_2D, 1, static_cast<GLenum>(format), screenWidth_, screenHeight_);
    glBindTexture(GL_TEXTURE_2D, made[1]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &target);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, made[1], 0);
    const auto copy = [&](uint32_t from, uint32_t to) { glCopyImageSubData(from, GL_TEXTURE_2D, 0, 0, 0, 0, to, GL_TEXTURE_2D, 0, 0, 0, 0, screenWidth_, screenHeight_, 1); };
    copy(hdrColorTexture_, made[0]);

    ScreenProbeGather::Inputs in;
    in.Depth = gbuffer_->GetDepthTexture(), in.Normal = gbuffer_->GetNormalTexture(), in.Moved = gbuffer_->GetMovedTexture();
    in.View = sceneData_.ViewMatrix, in.Projection = sceneData_.ProjectionMatrix;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (int view : views) {
        const uint32_t drawn = screenProbes_->DrawView(in, made[0], probeGiTexture_, temporalResolveOn_ && temporalResolve_ ? temporalResolve_->GetMemory() : 0, view, voxelLighting_.get());
        if (!drawn) continue;
        if (StageDump::Active()) {
            StageDump::Write(("view_" + std::string(view < 10 ? "0" : "") + std::to_string(view)).c_str(), drawn, GL_TEXTURE_2D, 0, 3);
            if (view == 16) StageDump::Write("spread", drawn, GL_TEXTURE_2D, 3, 1);
        }
        copy(drawn, hdrColorTexture_);
        RunPost(view, target, w, h);
        std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 3);
        glBindFramebuffer(GL_FRAMEBUFFER, target);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
        shown(view, std::move(pixels), w, h);
    }
    copy(made[0], hdrColorTexture_);

    glPixelStorei(GL_PACK_ALIGNMENT, pack);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(framebuffer));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glDeleteFramebuffers(1, &target);
    glDeleteTextures(2, made);
    for (int i = 0; i < 16; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glActiveTexture(GL_TEXTURE0);
    return true;
}

namespace {
// A submission whose mesh knows the box its vertices lie in: the sphere round that box, placed by
// the transform (the centre moved, the radius scaled by the largest scale). Without the box the
// sphere stays at the transform's origin. (Meshes built in world coordinates, as a level's are,
// have their origin at the world's: culled by that, they vanished or were never culled.)
template <class S>
void BoundByMesh(S& s) {
    if (!s.vertex_array || !s.vertex_array->HasLocalBounds()) return;
    const glm::vec3 lo = s.vertex_array->LocalBoundsMin(), hi = s.vertex_array->LocalBoundsMax();
    const float     scale = glm::max(glm::max(glm::length(glm::vec3(s.Transform[0])), glm::length(glm::vec3(s.Transform[1]))), glm::length(glm::vec3(s.Transform[2])));
    s.Center         = glm::vec3(s.Transform * glm::vec4(0.5f * (lo + hi), 1.0f));
    s.BoundingRadius = 0.5f * glm::length(hi - lo) * scale;
    s.BoundsKnown    = true;
}

// Off the screen: a submission that knows its box, the sphere round it (a quarter of a metre over
// it, for what sways in the wind: model.vert's foliage) outside the camera's view. One that does
// not know its box is never off: its sphere is at the transform's origin, which for a mesh built
// in world coordinates says nothing about where the mesh is.
template <class S>
bool OffScreen(const S& s, const Frustum& view) {
    return s.BoundsKnown && !view.IsSphereInside(s.Center, s.BoundingRadius + 0.25f);
}

// Whether a sphere can cast a shadow into what an orthographic light's view holds: inside its
// sides, and not beyond its far end (nothing there is between the light and what it lights). What
// is nearer the light than its near end is kept: the near end is where the view was put, not where
// casters stop.
// What the sun cache keeps (SceneRenderer::SunCacheSlot): the batches' copies, and the meshes drawn
// where they are (no transform of their own: the lamps' shadow cache's rule). Anything else, a
// prop, a car, a door, what a character holds, moves, and is drawn over the cache each frame: a
// change of one of those without known bounds had every cascade drawn again each frame.
template <class S>
bool StaysPut(const S& s) {
    return s.Batch >= 0 || (s.Cluster < 0 && std::abs(s.Transform[3][0]) + std::abs(s.Transform[3][1]) + std::abs(s.Transform[3][2]) < 1e-6f);
}

bool InLightView(const glm::mat4& m, const glm::vec3& centre, float radius) {
    const glm::vec4 c  = m * glm::vec4(centre, 1.0f);
    const float     rx = radius * glm::length(glm::vec3(m[0][0], m[1][0], m[2][0]));
    const float     ry = radius * glm::length(glm::vec3(m[0][1], m[1][1], m[2][1]));
    const float     rz = radius * glm::length(glm::vec3(m[0][2], m[1][2], m[2][2]));
    return std::abs(c.x) <= 1.0f + rx && std::abs(c.y) <= 1.0f + ry && c.z <= 1.0f + rz;
}
}  // namespace

void SceneRenderer::Submit(const std::shared_ptr<VertexArray>& vertexArray,
                           const std::shared_ptr<Material>& material, const Matrix4& transform,
                           bool castsShadows, bool receiveShadows, float boundingRadius,
                           const std::shared_ptr<TextureMaterial>& textureMaterial,
                           const Vector3& emissiveColor, float emissiveFactor) {
    // A static mesh made cluster geometry is placed there instead (AutoClusters.h).
    if (vertexArray && material && AutoClusters::Enabled()) {
        ClusterRenderer::Look look;
        look.Shading        = material;
        look.Texture        = textureMaterial;
        look.Emissive       = emissiveColor;
        look.EmissiveFactor = emissiveFactor;
        look.ReceiveShadows = receiveShadows;
        const size_t before = Clusters().Copies();
        if (AutoClustering().Place(Clusters(), vertexArray, look, transform, castsShadows)) {
            if (Clusters().Copies() > before && TrackMover(*vertexArray, transform, textureMaterial.get(), emissiveColor * emissiveFactor)) Clusters().LastMoves();
            return;
        }
    }
    SubmitPlain(vertexArray, material, transform, castsShadows, receiveShadows, boundingRadius, textureMaterial, emissiveColor, emissiveFactor);
}

// Whether a copy placed as cluster geometry is one that moves: as big as a door (or it glows), and not where it was
// within the last kMoverStill frames. Those are kept out of the GI's voxels, which are filled once and
// held a door where it stood then, and met by its rays as boxes (gi::VoxelLighting::SetMovers). A thin
// one stays a box at rest while there is room (moverYields_). Where
// one leaves, or comes to rest, the voxels are filled again. SE_GI_MOVERS=0: none.
bool SceneRenderer::TrackMover(VertexArray& mesh, const glm::mat4& world, const TextureMaterial* look, const glm::vec3& glow) {
    static const bool on = [] { const char* v = std::getenv("SE_GI_MOVERS"); return !(v && v[0] == '0'); }();
    constexpr int     kMoverStill = 300;
    constexpr float   kPanelHalf  = 0.15f;  // m
    if (!on || !screenProbeGi_ || !mesh.HasLocalBounds()) return false;
    const glm::vec3 mid = 0.5f * (mesh.LocalBoundsMin() + mesh.LocalBoundsMax()), half = 0.5f * (mesh.LocalBoundsMax() - mesh.LocalBoundsMin());
    const glm::vec3 size(half.x * glm::length(glm::vec3(world[0])), half.y * glm::length(glm::vec3(world[1])), half.z * glm::length(glm::vec3(world[2])));
    const float middle = size.x + size.y + size.z - std::min({size.x, size.y, size.z}) - std::max({size.x, size.y, size.z});
    if (middle < (glm::dot(glow, glow) > 0.0f ? 0.05f : 0.35f)) return false;
    VertexArray::PlacesKept& kept = mesh.Places();
    const bool               first = kept.frame == 0;
    if (kept.frame != placeFrame_) {
        kept.was.swap(kept.now);
        kept.now.clear();
        if (kept.frame + 1 != placeFrame_) kept.was.clear();
        kept.frame = placeFrame_;
    }
    // The same copy last frame: at the same turn, else wherever one stood there; else the one near by that went.
    const size_t                        at = kept.now.size();
    VertexArray::PlacesKept::One        is{world, 0, false};
    const VertexArray::PlacesKept::One* was = at < kept.was.size() && kept.was[at].world == world ? &kept.was[at] : nullptr;
    for (size_t i = 0; i < kept.was.size() && !was; ++i)
        if (kept.was[i].world == world) was = &kept.was[i];
    const glm::mat4 toBox = glm::translate(glm::mat4(1.0f), mid) * glm::scale(glm::mat4(1.0f), glm::max(half, glm::vec3(1e-3f)));
    auto            stale = [&](const glm::mat4& where) {
        const glm::mat4 box = where * toBox;
        const glm::vec3 c(box[3]), r = glm::abs(glm::vec3(box[0])) + glm::abs(glm::vec3(box[1])) + glm::abs(glm::vec3(box[2]));
        moverRefresh_.push_back({c - r, c + r});
    };
    const bool panel = std::min({size.x, size.y, size.z}) <= kPanelHalf;
    bool       moved = false;
    if (was) {
        is.frames = std::min(was->frames + 1, kMoverStill);
        is.moves  = was->moves && (is.frames < kMoverStill || (panel && std::find(moverYields_.begin(), moverYields_.end(), world * toBox) == moverYields_.end()));
        if (was->moves && !is.moves) stale(world);
    } else {
        float nearest = 0.5f;
        for (const auto& o : kept.was)
            if (const float d = glm::distance(glm::vec3(o.world[3]), glm::vec3(world[3])); d < nearest) nearest = d, was = &o;
        moved = is.moves = was != nullptr;
        if (was && !was->moves) stale(was->world);
        if (first) stale(world);  // (made cluster geometry after the voxels round it were filled)
    }
    kept.now.push_back(is);
    if (is.moves) {
        const glm::vec3 color = !look ? glm::vec3(0.5f) : look->HasAlbedo() ? (voxelLighting_ ? voxelLighting_->MeanColour(look->Albedo->GetId()) : glm::vec3(0.5f)) * look->Tint : glm::vec3(look->BaseColor);
        moversNow_.push_back({world * toBox, (was ? was->world : world) * toBox, moved, panel, is.frames >= kMoverStill, glm::min(color, glm::vec3(1.0f)), glow});
    }
    return is.moves;
}

void SceneRenderer::SubmitPlain(const std::shared_ptr<VertexArray>& vertexArray, const std::shared_ptr<Material>& material, const Matrix4& transform,
                                bool castsShadows, bool receiveShadows, float boundingRadius, const std::shared_ptr<TextureMaterial>& textureMaterial,
                                const Vector3& emissiveColor, float emissiveFactor) {
    Submission submission;
    submission.vertex_array    = vertexArray;
    submission.material        = material;
    submission.Transform       = transform;
    submission.CastsShadows    = castsShadows;
    submission.ReceiveShadows  = receiveShadows;
    submission.textureMaterial = textureMaterial;
    submission.EmissiveColor   = emissiveColor;
    submission.EmissiveFactor  = emissiveFactor;

    // Extract position from transform
    submission.Center = Vector3(transform[3]);

    // Create stable ObjectId based on position hash (for occlusion query tracking)
    // This ensures the same object gets the same ID across frames
    auto hashFloat      = [](float f) -> uint32_t { return *reinterpret_cast<uint32_t*>(&f); };
    submission.ObjectId = hashFloat(submission.Center.x) ^ (hashFloat(submission.Center.y) << 8) ^
                          (hashFloat(submission.Center.z) << 16);
    if (submission.ObjectId == 0) submission.ObjectId = 1;  // 0 is reserved

    // Calculate bounding radius considering scale
    float scaleX   = glm::length(Vector3(transform[0]));
    float scaleY   = glm::length(Vector3(transform[1]));
    float scaleZ   = glm::length(Vector3(transform[2]));
    float maxScale = glm::max(glm::max(scaleX, scaleY), scaleZ);

    // For a unit cube, bounding sphere radius is sqrt(3)/2 ≈ 0.866
    submission.BoundingRadius = boundingRadius * maxScale;
    BoundByMesh(submission);

    sceneData_.Submissions.emplace_back(std::move(submission));
}

void SceneRenderer::SubmitFaded(const std::shared_ptr<VertexArray>& vertexArray, const std::shared_ptr<Material>& material, const Matrix4& transform,
                                const std::shared_ptr<TextureMaterial>& textureMaterial, float fade, bool castsShadows) {
    // (All of the pixels: drawn whole. None of them: not drawn.)
    if (fade >= 1.0f) fade = 0.0f;
    if (fade <= -1.0f) return;
    if (fade == 0.0f) return Submit(vertexArray, material, transform, castsShadows, true, 1.0f, textureMaterial);
    // (Fading: each pixel by one level only, which cluster geometry does not do. Drawn as it is.)
    SubmitPlain(vertexArray, material, transform, castsShadows, true, 1.0f, textureMaterial, Vector3(0.0f), 0.0f);
    sceneData_.Submissions.back().LodFade = fade;
}

void SceneRenderer::SubmitBatch(const std::shared_ptr<VertexArray>& vertexArray, const std::shared_ptr<Material>& material,
                                const std::shared_ptr<TextureMaterial>& textureMaterial, const Matrix4* transforms, const float* fades,
                                size_t count, bool castsShadows, bool seen) {
    if (!vertexArray || !transforms || count == 0 || (!seen && !castsShadows)) return;
    const bool      bounded = vertexArray->HasLocalBounds();
    const glm::vec3 lo = bounded ? vertexArray->LocalBoundsMin() : glm::vec3(0.0f), hi = bounded ? vertexArray->LocalBoundsMax() : glm::vec3(0.0f);
    const glm::vec3 middle = 0.5f * (lo + hi);
    // (A quarter of a metre over the box: what sways in the wind, model.vert's foliage, strays as far.)
    const float     reach  = 0.5f * glm::length(hi - lo);
    BatchRun        run;
    run.first = static_cast<uint32_t>(batchTransforms_.size());
    run.count = 0;
    glm::vec3 boxLo(1e30f), boxHi(-1e30f);
    bool      fading = false;
    for (size_t i = 0; i < count; ++i) {
        float fade = fades ? fades[i] : 0.0f;
        if (fade >= 1.0f) fade = 0.0f;  // (as SubmitFaded: all of the pixels is whole, none is not drawn)
        if (fade <= -1.0f) continue;
        glm::mat4 m = transforms[i];
        m[0][3]     = fade;
        fading      = fading || fade != 0.0f;
        const glm::mat3 basis(transforms[i]);
        const float     scale  = std::max({glm::length(basis[0]), glm::length(basis[1]), glm::length(basis[2])});
        const glm::vec3 centre = glm::vec3(transforms[i] * glm::vec4(middle, 1.0f));
        const float     radius = bounded ? reach * scale + 0.25f : 1e6f;
        batchTransforms_.push_back(m);
        batchSpheres_.emplace_back(centre, radius);
        boxLo = glm::min(boxLo, centre - glm::vec3(radius)), boxHi = glm::max(boxHi, centre + glm::vec3(radius));
        ++run.count;
    }
    if (run.count == 0) return;
    run.casts = castsShadows;
    Submission s;
    s.vertex_array    = vertexArray;
    s.material        = material;
    s.textureMaterial = textureMaterial;
    s.CastsShadows    = castsShadows;
    s.Seen            = seen;
    s.Batch           = static_cast<int>(batches_.size());
    s.LodFade         = fading ? 1.0f : 0.0f;  // (any copy fading: drawn by the cut-out shaders, which read each copy's own)
    s.Center          = 0.5f * (boxLo + boxHi);
    s.BoundingRadius  = 0.5f * glm::length(boxHi - boxLo);
    s.BoundsKnown     = bounded;
    auto hashFloat    = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; };
    s.ObjectId        = (hashFloat(s.Center.x) ^ (hashFloat(s.Center.y) << 8) ^ (hashFloat(s.Center.z) << 16)) | 1u;
    batches_.push_back(run);
    batchAllReady_ = batchCameraReady_ = false;
    sceneData_.Submissions.emplace_back(std::move(s));
}

void SceneRenderer::CullBatches(BatchView& view, const std::function<bool(const glm::vec4&)>& keep, bool castersOnly) {
    view.runs.assign(batches_.size(), BatchRun{});
    view.kept.clear();
    for (size_t b = 0; b < batches_.size(); ++b) {
        BatchRun& run = view.runs[b];
        run.first     = static_cast<uint32_t>(view.kept.size());
        if (castersOnly && !batches_[b].casts) continue;
        const BatchRun& all = batches_[b];
        for (uint32_t i = all.first; i < all.first + all.count; ++i)
            if (!keep || keep(batchSpheres_[i])) view.kept.push_back(batchTransforms_[i]);
        run.count = static_cast<uint32_t>(view.kept.size()) - run.first;
    }
    if (view.kept.empty()) return;
    if (view.buffer == 0) glGenBuffers(1, &view.buffer);
    glBindBuffer(GL_ARRAY_BUFFER, view.buffer);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(view.kept.size() * sizeof(glm::mat4)), view.kept.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

const SceneRenderer::BatchView& SceneRenderer::AllBatches() {
    if (!batchAllReady_) CullBatches(batchAll_, nullptr, false), batchAllReady_ = true;
    return batchAll_;
}

ClusterRenderer& SceneRenderer::Clusters() {
    if (!clusters_) clusters_ = std::make_unique<ClusterRenderer>();
    return *clusters_;
}

AutoClusters& SceneRenderer::AutoClustering() {
    if (!autoClusters_) autoClusters_ = std::make_unique<AutoClusters>();
    return *autoClusters_;
}

const SceneRenderer::BatchView& SceneRenderer::CameraBatches() {
    if (!batchCameraReady_) {
        Frustum view;
        view.ExtractPlanes(sceneData_.view_projection_matrix);
        CullBatches(batchCamera_, [&](const glm::vec4& s) { return view.IsSphereInside(glm::vec3(s), s.w); }, false);
        batchCameraReady_ = true;
    }
    return batchCamera_;
}

void SceneRenderer::DrawGeometry(Shader& shader, const Submission& s, const BatchView* view) {
    // A cluster list: the camera's clusters for the camera's passes, the shadows' for the rest.
    if (s.Cluster >= 0) {
        if (clusters_) clusters_->Draw(shader, s.Cluster, view != &batchCamera_);
        return;
    }
    if (s.Batch < 0) {
        shader.setMat4("uModel", s.Transform);
        RenderCommand::DrawIndexed(s.vertex_array.get());
        return;
    }
    const BatchView& v = view ? *view : AllBatches();
    if (s.Batch >= static_cast<int>(v.runs.size()) || v.buffer == 0) return;
    const BatchRun run = v.runs[static_cast<size_t>(s.Batch)];
    if (run.count == 0) return;
    // The copies' transforms on locations 10 to 13 (a mat4, one a copy), from this run's first.
    constexpr GLuint kAt = 10;
    s.vertex_array->Bind();
    glBindBuffer(GL_ARRAY_BUFFER, v.buffer);
    for (GLuint c = 0; c < 4; ++c) {
        glEnableVertexAttribArray(kAt + c);
        glVertexAttribPointer(kAt + c, 4, GL_FLOAT, GL_FALSE, sizeof(glm::mat4),
                              reinterpret_cast<const void*>(static_cast<uintptr_t>(run.first) * sizeof(glm::mat4) + c * sizeof(glm::vec4)));
        glVertexAttribDivisor(kAt + c, 1);
    }
    shader.setInt("uInstanced", 1);
    glDrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(s.vertex_array->GetIndexBuffer()->GetCount()), GL_UNSIGNED_INT, nullptr,
                            static_cast<GLsizei>(run.count));
    shader.setInt("uInstanced", 0);  // (what is drawn next with it has a uModel of its own)
    for (GLuint c = 0; c < 4; ++c) {
        glVertexAttribDivisor(kAt + c, 0);
        glDisableVertexAttribArray(kAt + c);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    stats_.BatchCopies += run.count;
}

void SceneRenderer::SubmitInstanced(const std::shared_ptr<InstancedMesh>& instancedMesh,
                                    const std::shared_ptr<Material>& material, bool castsShadows,
                                    bool receiveShadows,
                                    const glm::vec3& emissiveColor, float emissiveFactor) {
    if (!instancedMesh || !material) {
        SE_LOG_WARN("SubmitInstanced called with null instancedMesh or material");
        return;
    }

    InstancedSubmission submission;
    submission.instancedMesh   = instancedMesh;
    submission.material        = material;
    submission.castsShadows    = castsShadows;
    submission.receiveShadows  = receiveShadows;
    submission.EmissiveColor   = emissiveColor;
    submission.EmissiveFactor  = emissiveFactor;
    instancedSubmissions_.emplace_back(std::move(submission));
}

bool SceneRenderer::SkinnedInView(const Matrix4& world) const {
    if (!frustumCullingEnabled_) return true;
    Frustum view;
    view.ExtractPlanes(sceneData_.view_projection_matrix);
    const Vector4 s = SkinnedSphere(world);
    return view.IsSphereInside(Vector3(s), s.w);
}

void SceneRenderer::SubmitSkinnedForShadow(const SkinnedSubmission& submission) {
    if (submission.vaoId == 0 || submission.indexCount == 0 || !submission.bones) return;
    skinnedSubmissions_.push_back(submission);
}

int SceneRenderer::AddFigure(const Matrix4& world, const uint32_t* counts, int levels) {
    const int     first  = static_cast<int>(figureCommands_.size() / 5);
    const Vector4 sphere = SkinnedSphere(world);
    for (int i = 0; i < levels; ++i) {
        figureCommands_.insert(figureCommands_.end(), {counts[i], 1u, 0u, 0u, 0u});
        figureBoxes_.push_back(sphere), figureBoxes_.emplace_back(Vector3(sphere.w), 0.0f);
    }
    return first;
}

void SceneRenderer::DrawFigure(uint32_t vaoId, uint32_t indexCount, int command) {
    glBindVertexArray(vaoId);
    if (figuresTested_ && command >= 0) {
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, figureCommandBuf_);
        glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, reinterpret_cast<const void*>(static_cast<uintptr_t>(command) * 20u));
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
    } else {
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(indexCount), GL_UNSIGNED_INT, nullptr);
    }
    glBindVertexArray(0);
}

void SceneRenderer::TestFigures() {
    static const bool on = [] {
        const char* v = std::getenv("SE_FIGURE_OCCLUSION");
        return !v || v[0] != '0';
    }();
    if (!on || figureCommands_.empty()) return;
    if (!figureCommandBuf_) glGenBuffers(1, &figureCommandBuf_), glGenBuffers(1, &figureBoxBuf_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, figureCommandBuf_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(figureCommands_.size() * sizeof(uint32_t)), figureCommands_.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, figureBoxBuf_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(figureBoxes_.size() * sizeof(Vector4)), figureBoxes_.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    clusters_->OccludeFigures(figureCommandBuf_, figureBoxBuf_, static_cast<int>(figureCommands_.size() / 5));
    figuresTested_ = true;
    // SE_FIGURE_LOG=1: how many of them stand in front, once every two seconds or so.
    static const bool log = [] {
        const char* v = std::getenv("SE_FIGURE_LOG");
        return v && v[0] == '1';
    }();
    if (static int frame = 0; log && ++frame % 120 == 0) {
        std::vector<uint32_t> back(figureCommands_.size());
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, figureCommandBuf_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(back.size() * sizeof(uint32_t)), back.data());
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        int shown = 0, all = 0;
        for (const SkinnedSubmission& s : skinnedSubmissions_)
            if (s.command >= 0) ++all, shown += back[static_cast<size_t>(s.command) * 5u + 1u] != 0u;
        std::printf("## figures: %d of %d in front\n", shown, all);
        std::fflush(stdout);
    }
}

void SceneRenderer::SetOcclusionCullingEnabled(bool enabled) {
    occlusionCullingEnabled_ = enabled;
    occlusionCuller_.SetEnabled(enabled);
}

void SceneRenderer::SubmitWithPBR(const std::shared_ptr<VertexArray>& vertexArray,
                                  const std::shared_ptr<Material>& material,
                                  const Matrix4& transform,
                                  const PBRMaterialParams& pbrParams,
                                  bool castsShadows, bool receiveShadows,
                                  const std::shared_ptr<TextureMaterial>& textureMaterial) {
    Submission submission;
    submission.vertex_array    = vertexArray;
    submission.material        = material;
    submission.Transform       = transform;
    submission.CastsShadows    = castsShadows;
    submission.ReceiveShadows  = receiveShadows;
    submission.EmissiveColor   = pbrParams.EmissiveColor;
    submission.EmissiveFactor  = pbrParams.EmissiveFactor;
    
    // Per-object PBR override
    submission.UseCustomPBR    = true;
    submission.BaseColor       = pbrParams.BaseColor;
    submission.Metallic        = pbrParams.Metallic;
    submission.Roughness       = pbrParams.Roughness;
    submission.Reflectance     = pbrParams.Reflectance;
    submission.AO              = pbrParams.AO;
    
    // Texture material for PBR textures
    submission.textureMaterial = textureMaterial;

    // Extract position from transform
    submission.Center = Vector3(transform[3]);

    // Create stable ObjectId based on position hash
    auto hashFloat      = [](float f) -> uint32_t { return *reinterpret_cast<uint32_t*>(&f); };
    submission.ObjectId = hashFloat(submission.Center.x) ^ (hashFloat(submission.Center.y) << 8) ^
                          (hashFloat(submission.Center.z) << 16);
    if (submission.ObjectId == 0) submission.ObjectId = 1;

    // Calculate bounding radius considering scale
    float scaleX   = glm::length(Vector3(transform[0]));
    float scaleY   = glm::length(Vector3(transform[1]));
    float scaleZ   = glm::length(Vector3(transform[2]));
    float maxScale = glm::max(glm::max(scaleX, scaleY), scaleZ);
    submission.BoundingRadius = 0.866f * maxScale;  // Unit cube bounding sphere
    BoundByMesh(submission);

    sceneData_.Submissions.emplace_back(std::move(submission));
}

void SceneRenderer::SetDirectionalLight(const DirectionalLightData& light) {
    sceneData_.directional_light        = light;
    sceneData_.directional_light.Active = true;

    if (glm::length(sceneData_.directional_light.Direction) <= 0.0f) {
        sceneData_.directional_light.Direction = Vector3(0.0f, -1.0f, 0.0f);
    } else {
        sceneData_.directional_light.Direction =
            glm::normalize(sceneData_.directional_light.Direction);
    }

    sunGiven_                              = glm::max(light.Intensity, 0.0f);
    sceneData_.directional_light.Intensity = sunGiven_ * preExposure_;
}

void SceneRenderer::ClearDirectionalLight() {
    sceneData_.directional_light = DirectionalLightData{};
    sceneData_.ShadowsEnabled    = false;
    sceneData_.LightSpaceMatrix  = Matrix4(1.0f);
}

uint32_t SceneRenderer::GetSceneDepthTexture() const {
    return gbufferDrawn_ && gbuffer_ ? gbuffer_->GetDepthTexture() : 0;
}

SceneRenderer::DirectionalLightData SceneRenderer::GetDirectionalLight() const {
    return sceneData_.directional_light;
}

uint32_t SceneRenderer::GetShadowDepthTexture() const {
    return sceneData_.ShadowDepthTexture;
}

Matrix4 SceneRenderer::GetLightSpaceMatrix() const {
    return sceneData_.LightSpaceMatrix;
}

bool SceneRenderer::IsShadowsEnabled() const {
    return sceneData_.ShadowsEnabled;
}

void SceneRenderer::SetShadowMapSize(int width, int height) {
    if (width <= 0 || height <= 0) {
        SE_LOG_WARN("Invalid shadow map size: {}x{}, using default 1024x1024", width, height);
        width  = 1024;
        height = 1024;
    }

    if (sceneData_.ShadowMapSize.x != width || sceneData_.ShadowMapSize.y != height) {
        sceneData_.ShadowMapSize = glm::ivec2(width, height);
        if (initialized_) {
            DestroyShadowResources();
            InitializeShadowResources();
        }
    }
}

void SceneRenderer::SetShadowDistance(float distance) {
    sceneData_.ShadowDistance = glm::max(distance, 1.0f);
}

void SceneRenderer::SetShadowOrthoSize(float size) {
    sceneData_.ShadowOrthoSize = glm::max(size, 1.0f);
}

void SceneRenderer::SetAmbientStrength(float strength) {
    sceneData_.AmbientStrength = glm::clamp(strength, 0.0f, 1.0f);
}

void SceneRenderer::SetAOStrength(float strength) {
    sceneData_.AOStrength = glm::clamp(strength, 0.0f, 1.0f);
}

void SceneRenderer::SetAORadius(float radius) {
    sceneData_.AORadius = glm::max(radius, 0.1f);
}

namespace {
float gPreExposure = 1.0f;
}

float PreExposure() { return gPreExposure; }

void SceneRenderer::SetEnvironmentLighting(const IBLData& ibl) {
    iblGiven_   = ibl;
    const float k = preExposure_ / (ibl.PreExposed > 0.0f ? ibl.PreExposed : 1.0f);
    iblData_      = ibl;
    iblData_.Intensity *= k;
    for (auto& sh : iblData_.SphericalHarmonics) sh *= k;
    iblData_.SkyColor *= k;
    iblData_.GroundColor *= k;
    iblData_.SkyIntensity *= k;
    iblData_.SkyZenith *= k;
    iblData_.SkyHorizon *= k;
    iblData_.SkyBelow *= k;
    iblData_.PreExposed = preExposure_;
}

void SceneRenderer::SetPointLights(const std::vector<PointLightData>& lights) {
    lampsGiven_.assign(lights.begin(), lights.begin() + std::min<size_t>(lights.size(), kMaxPointLights));
    pointLights_ = lampsGiven_;
    for (PointLightData& l : pointLights_) l.Intensity *= preExposure_;
    ++lampBlockAge_;
    // The light profiles on their unit for every pass that lights by the lamps (the scene, the air,
    // the GI's voxels): nothing else takes unit 40.
    if (lightProfiles_) {
        glActiveTexture(GL_TEXTURE0 + 40);
        glBindTexture(GL_TEXTURE_2D_ARRAY, lightProfiles_);
        glActiveTexture(GL_TEXTURE0);
    }
}

bool SceneRenderer::SetLightProfile(int layer, const std::vector<float>& values) {
    constexpr int n = kLightProfileSize;
    if (layer < 0 || layer >= kMaxLightProfiles || values.size() != static_cast<size_t>(n) * n) return false;
    if (!lightProfiles_) {
        glGenTextures(1, &lightProfiles_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, lightProfiles_);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_R32F, n, n, kMaxLightProfiles, 0, GL_RED, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    glBindTexture(GL_TEXTURE_2D_ARRAY, lightProfiles_);
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, layer, n, n, 1, GL_RED, GL_FLOAT, values.data());
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glActiveTexture(GL_TEXTURE0 + 40);
    glBindTexture(GL_TEXTURE_2D_ARRAY, lightProfiles_);
    glActiveTexture(GL_TEXTURE0);
    return true;
}

void SceneRenderer::SetPreExposure(float p) {
    p = std::max(p, 1e-12f);
    if (p == preExposure_) return;
    preExposure_ = gPreExposure = p;
    SetEnvironmentLighting(iblGiven_);
    pointLights_ = lampsGiven_;
    for (PointLightData& l : pointLights_) l.Intensity *= preExposure_;
    ++lampBlockAge_;
    sceneData_.directional_light.Intensity = sunGiven_ * preExposure_;
}

// Which lamps reach which cell of the view (point_lights.glsl): 16 x 9 tiles by 16 slices in
// depth, from 10 cm to 100 m, each slice as much deeper than the last. A lamp is in every cell its
// range touches (the cell taken as the box round it, in the eye's own axes: a few cells too many,
// never one too few).
bool SceneRenderer::ClusterLights(const Matrix4& view, const Matrix4& projection, const std::vector<PointLightData>& lights, std::vector<uint32_t>& data) {
    static thread_local std::vector<Vector4> spheres, cones;
    spheres.clear(), cones.clear();
    for (const PointLightData& l : lights) {
        const float length = glm::length(l.Direction);
        const bool  round  = l.Bounce || l.ConeCos <= 0.0f || length < 1e-5f;  // (wider than half a sphere: as all round)
        spheres.push_back(Vector4(l.Position, l.Range));
        cones.push_back(round ? Vector4(0.0f, 0.0f, 0.0f, -1.0f) : Vector4(l.Direction / length, std::min(l.ConeCos, 0.9999f)));
    }
    return ClusterSpheres(view, projection, spheres, data, &cones);
}

namespace {
// Whether a cone from `tip` along `way` (unit; `cosHalf` of its half angle, under 90 degrees) may reach
// the box lo..hi, taken as the ball round it: never no where it does.
bool ConeReaches(const Vector3& tip, const Vector3& way, float cosHalf, const Vector3& lo, const Vector3& hi) {
    const Vector3 to     = (lo + hi) * 0.5f - tip;
    const float   radius = glm::length(hi - lo) * 0.5f, along = glm::dot(to, way);
    const float   aside  = std::sqrt(std::max(glm::dot(to, to) - along * along, 0.0f));
    return along > -radius && aside * cosHalf - along * std::sqrt(std::max(1.0f - cosHalf * cosHalf, 0.0f)) <= radius;
}
}  // namespace

bool SceneRenderer::ClusterSpheres(const Matrix4& view, const Matrix4& projection, const std::vector<Vector4>& spheres, std::vector<uint32_t>& data, const std::vector<Vector4>* cones) {
    const int count = static_cast<int>(spheres.size());
    constexpr int   kX = kClusterX, kY = kClusterY, kZ = kClusterZ;
    constexpr float kNear = kClusterNear, kFar = kClusterFar;
    const float     px = projection[0][0], py = projection[1][1];
    if (std::abs(projection[3][3]) > 1e-6f || px <= 0.0f || py <= 0.0f) return false;  // not a perspective view
    const float step = std::log(kFar / kNear) / static_cast<float>(kZ);
    static thread_local std::vector<std::vector<uint32_t>> cells;
    cells.resize(static_cast<size_t>(kX) * kY * kZ);
    for (auto& c : cells) c.clear();
    // Each slice's depths, and the cells' sides there.
    float zLo[kZ], zHi[kZ], xLo[kZ][kX], xHi[kZ][kX], yLo[kZ][kY], yHi[kZ][kY];
    for (int z = 0; z < kZ; ++z) {
        // (The last slice goes on for ever: what is further than 100 m is in it.)
        const float d0 = zLo[z] = kNear * std::exp(step * static_cast<float>(z)), d1 = zHi[z] = z == kZ - 1 ? 1e6f : kNear * std::exp(step * static_cast<float>(z + 1));
        auto sides = [&](int cell, int of, float p, float& lo, float& hi) {
            const float a = (static_cast<float>(cell) / static_cast<float>(of) * 2.0f - 1.0f) / p, b = (static_cast<float>(cell + 1) / static_cast<float>(of) * 2.0f - 1.0f) / p;
            lo = std::min(std::min(a * d0, a * d1), std::min(b * d0, b * d1)), hi = std::max(std::max(a * d0, a * d1), std::max(b * d0, b * d1));
        };
        for (int x = 0; x < kX; ++x) sides(x, kX, px, xLo[z][x], xHi[z][x]);
        for (int y = 0; y < kY; ++y) sides(y, kY, py, yLo[z][y], yHi[z][y]);
    }
    const float offX = std::sqrt(px * px + 1.0f), offY = std::sqrt(py * py + 1.0f);
    for (int i = 0; i < count; ++i) {
        const Vector4& l = spheres[static_cast<size_t>(i)];
        const Vector3  c = Vector3(view * Vector4(Vector3(l), 1.0f));
        const float    ahead = -c.z, r = l.w;
        if (ahead + r <= kNear) continue;  // all of it behind the eye
        if (std::abs(c.x) * px - ahead > r * offX || std::abs(c.y) * py - ahead > r * offY) continue;  // ... or off one side of the view
        const int z0 = std::clamp(static_cast<int>(std::floor(std::log(std::max(ahead - r, kNear) / kNear) / step)), 0, kZ - 1);
        const int z1 = std::clamp(static_cast<int>(std::floor(std::log(std::max(ahead + r, kNear) / kNear) / step)), 0, kZ - 1);
        const Vector4  cone = cones ? (*cones)[static_cast<size_t>(i)] : Vector4(0.0f, 0.0f, 0.0f, -1.0f);
        const Vector3  way  = Vector3(view * Vector4(Vector3(cone), 0.0f));
        // The part of a cell within the sphere's own box: what of it the cone has to reach.
        auto inCone = [&](int x, int y, int z) {
            if (cone.w <= 0.0f) return true;
            const Vector3 lo(std::max(xLo[z][x], c.x - r), std::max(yLo[z][y], c.y - r), std::max(-zHi[z], c.z - r));
            const Vector3 hi(std::min(xHi[z][x], c.x + r), std::min(yHi[z][y], c.y + r), std::min(-zLo[z], c.z + r));
            return ConeReaches(c, way, cone.w, lo, hi);
        };
        for (int z = z0; z <= z1; ++z) {
            const float dz = ahead - std::clamp(ahead, zLo[z], zHi[z]);
            for (int y = 0; y < kY; ++y) {
                const float dy = c.y - std::clamp(c.y, yLo[z][y], yHi[z][y]);
                if (dy * dy > r * r) continue;
                for (int x = 0; x < kX; ++x) {
                    const float dx = c.x - std::clamp(c.x, xLo[z][x], xHi[z][x]);
                    if (dx * dx + dy * dy + dz * dz <= r * r && inCone(x, y, z)) cells[static_cast<size_t>(x + kX * (y + kY * z))].push_back(static_cast<uint32_t>(i));
                }
            }
        }
    }
    data.assign(cells.size() * 2, 0u);
    for (size_t c = 0; c < cells.size(); ++c) {
        data[c * 2]     = static_cast<uint32_t>(data.size());
        data[c * 2 + 1] = static_cast<uint32_t>(cells[c].size());
        data.insert(data.end(), cells[c].begin(), cells[c].end());
    }
    return true;
}

void SceneRenderer::BuildLightClusters() {
    clusterReady_ = false;
    static thread_local std::vector<uint32_t> data;
    // Worth it from a couple of dozen lamps on: with fewer, sorting them and reading the lists
    // costs a pixel more than working them all out does (measured: 0.2 to 0.4 ms a frame).
    if (!lightClusters_ || static_cast<int>(pointLights_.size()) < clusterFrom_ || !ClusterLights(sceneData_.ViewMatrix, sceneData_.ProjectionMatrix, pointLights_, data)) return;
    if (!clusterBuffer_) glGenBuffers(1, &clusterBuffer_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, clusterBuffer_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(data.size() * sizeof(uint32_t)), data.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    clusterInfo_  = Vector4(1.0f, kClusterNear, 1.0f / std::log(kClusterFar / kClusterNear), 0.0f);
    clusterReady_ = true;
}

// The marks (include/decals.glsl): four vec4 each in one buffer (binding 8), and for each of the
// lamps' cells the marks whose box reaches it (binding 9; the same layout as the lamps' lists).
// Without cells (no perspective), every pixel goes through all of them.
void SceneRenderer::BuildDecalBuffers() {
    decalCells_ = false;
    if (decals_.empty()) return;
    static thread_local std::vector<Vector4> packed, spheres;
    static thread_local std::vector<uint32_t> cells;
    packed.clear(), spheres.clear();
    for (const Decal& d : decals_) {
        packed.push_back(Vector4(d.Position, static_cast<float>(d.Kind + 16 * (std::max(d.Picture, -1) + 1))));
        packed.push_back(Vector4(d.Rotation.x, d.Rotation.y, d.Rotation.z, d.Rotation.w));
        packed.push_back(Vector4(d.Half, d.Roughness));
        packed.push_back(d.Color);
        spheres.push_back(Vector4(d.Position, glm::length(d.Half)));
    }
    if (!decalBuffer_) glGenBuffers(1, &decalBuffer_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, decalBuffer_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(packed.size() * sizeof(Vector4)), packed.data(), GL_STREAM_DRAW);
    if (ClusterSpheres(sceneData_.ViewMatrix, sceneData_.ProjectionMatrix, spheres, cells)) {
        if (!decalCellBuffer_) glGenBuffers(1, &decalCellBuffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, decalCellBuffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(cells.size() * sizeof(uint32_t)), cells.data(), GL_STREAM_DRAW);
        decalCells_ = true;
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

bool SceneRenderer::LoadDecalPictures(const std::string& colour, const std::string& normal, int columns, int rows) {
    if (decalPictures_) glDeleteTextures(1, &decalPictures_);
    decalPictures_ = 0, decalPictureCount_ = 0;
    stbi_set_flip_vertically_on_load(true);  // (as every other reader here: the lowest row first)
    int      w[2]{}, h[2]{}, n = 0;
    uint8_t* sheet[2] = {stbi_load(colour.c_str(), &w[0], &h[0], &n, 4), stbi_load(normal.c_str(), &w[1], &h[1], &n, 4)};
    const int  size = columns > 0 ? w[0] / columns : 0;
    const bool fits = sheet[0] && sheet[1] && w[0] == w[1] && h[0] == h[1] && size > 0 && size * columns == w[0] && size * rows == h[0];
    if (fits) {
        int levels = 1;
        while ((size >> levels) > 0) ++levels;
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &decalPictures_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, decalPictures_);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, levels, GL_RGBA8, size, size, 2 * columns * rows);
        const size_t         line = static_cast<size_t>(size) * 4u;
        std::vector<uint8_t> one(line * static_cast<size_t>(size));
        for (int k = 0; k < columns * rows; ++k) {
            const int left = (k % columns) * size, low = (rows - 1 - k / columns) * size;
            for (int s = 0; s < 2; ++s) {
                for (int y = 0; y < size; ++y) std::memcpy(one.data() + line * static_cast<size_t>(y), sheet[s] + (static_cast<size_t>(low + y) * static_cast<size_t>(w[0]) + static_cast<size_t>(left)) * 4u, line);
                glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 2 * k + s, size, size, 1, GL_RGBA, GL_UNSIGNED_BYTE, one.data());
            }
        }
        glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        float maxAniso = 0.0f;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
        if (maxAniso > 1.0f) glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY, std::min(maxAniso, 8.0f));
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        decalPictureCount_ = columns * rows;
        SE_LOG_INFO("Decal pictures: {}, {} px each", decalPictureCount_, size);
    } else {
        SE_LOG_WARN("Decal pictures: {} and {} not read as {} x {} squares: marks are drawn from noise", colour, normal, columns, rows);
    }
    for (uint8_t* s : sheet) stbi_image_free(s);
    return fits;
}

void SceneRenderer::BindLightingExtras(const Shader& shader, bool uniforms) const {
    const int count = static_cast<int>(pointLights_.size());
    if (uniforms) shader.setInt("uPointLightCount", count);
    if (uniforms) shader.setVec3("uEyePos", Vector3(glm::inverse(sceneData_.ViewMatrix)[3]));  // (the vertex shaders' v_ViewPos)
    if (uniforms) shader.setFloat("uAmbientFloorCut", iblData_.AmbientFloorCut);
    if (uniforms) shader.setFloat("uShadowStrength", shadowStrength_);
    if (uniforms) shader.setInt("uPhysical", physical_ ? 1 : 0);
    // The screen probes' light, for what is drawn outside the scene pass too (skinned meshes): the
    // scene pass sets the same again, or another GI's map, after this.
    const bool probeGi = screenProbeReady_ && screenProbes_;
    if (uniforms) shader.setInt("uGIMap", 8);
    if (uniforms) shader.setInt("uGISpecMap", 37);
    if (probeGi) {
        glActiveTexture(GL_TEXTURE8);
        glBindTexture(GL_TEXTURE_2D, probeGiTexture_);
        glActiveTexture(GL_TEXTURE0 + 37);
        glBindTexture(GL_TEXTURE_2D, probeGiSpecTexture_);
        glActiveTexture(GL_TEXTURE0);
        if (uniforms) shader.setFloat("uGIIntensity", screenProbeIntensity_);
    }
    if (uniforms) shader.setInt("uHasGI", probeGi ? 1 : 0);
    if (uniforms) shader.setInt("uGIFull", probeGi ? 1 : 0);
    // The probes yield to the full gather.
    const bool bakedProbes = probeOn_ && !probeGi;
    if (uniforms) shader.setInt("uProbeOn", bakedProbes ? 1 : 0);
    if (bakedProbes) {
        // The sampler names its own unit (15) in scene_light.glsl.
        glActiveTexture(GL_TEXTURE15);
        glBindTexture(GL_TEXTURE_3D, probeTexture_);
        glActiveTexture(GL_TEXTURE0);
        if (uniforms) shader.setInt("uProbeSlabs", probeSlabs_);
        if (uniforms) shader.setVec4("uProbeSkyOpen", probeSkyOpen_);
        if (uniforms) shader.setVec3("uProbeMin", probeMin_);
        if (uniforms) shader.setVec3("uProbeInvSpan", probeInvSpan_);
        if (uniforms) shader.setVec3("uProbeCount", probeCount_);
        if (uniforms) shader.setFloat("uProbeNormalOffset", probeNormalOffset_);
        if (uniforms) shader.setFloat("uProbeSkyRef", probeSkyRef_);
        if (uniforms) shader.setVec4("uProbeReachInfo", probeReachInfo_);
        if (probeReachInfo_.z > 0.5f) {
            glActiveTexture(GL_TEXTURE24);
            glBindTexture(GL_TEXTURE_2D, probeReachTexture_);
            glActiveTexture(GL_TEXTURE0);
        }
    }
    // Reflections of what is on the screen: the last frame's picture (unit 26) and this frame's
    // depth (unit 27), with how the world is seen now and was seen then.
    const bool mirrorScreen = screenReflections_ && historyValid_ && historyTexture_ != 0 && gbuffer_ && gbuffer_->IsInitialized() && Lit();
    if (uniforms) shader.setInt("uSsrOn", mirrorScreen ? 1 : 0);
    if (uniforms) shader.setFloat("uSsrSharp", reflectionBlur_ ? 0.0f : 1.0f);
    // The depth alone serves the shadows of what touches (contact_shadow.glsl), mirror or not.
    const bool depthThere = gbuffer_ && gbuffer_->IsInitialized() && Lit();
    static const bool shadeTurns = [] {
        const char* v = std::getenv("SE_SHADE_TURNS");  // 0: every sample in every frame, as without a resolve over time
        return !(v && v[0] == '0');
    }();
    if (uniforms) shader.setFloat("uShadeTurn", shadeTurns && taaOn_ && Lit() ? 1.0f + static_cast<float>(taaFrame_ % 8u) : 0.0f);
    if (uniforms) shader.setFloat("uContactShadow", depthThere ? contactShadow_ : 0.0f);
    if (depthThere) {
        glActiveTexture(GL_TEXTURE27);
        glBindTexture(GL_TEXTURE_2D, gbuffer_->GetDepthTexture());
        glActiveTexture(GL_TEXTURE0);
        if (uniforms) shader.setMat4("uSsrViewProj", sceneData_.ProjectionMatrix * sceneData_.ViewMatrix);
        if (uniforms) shader.setVec4("uSsrProj", Vector4(sceneData_.ProjectionMatrix[2][2], sceneData_.ProjectionMatrix[3][2], sceneData_.ProjectionMatrix[1][1], 0.0f));
    }
    if (mirrorScreen) {
        glActiveTexture(GL_TEXTURE26);
        glBindTexture(GL_TEXTURE_2D, historyTexture_);
        // ... and its normals and colours (units 28, 29): where the ray meets a mirror, what is
        // seen there is followed one bounce further, not taken from the screen.
        glActiveTexture(GL_TEXTURE28);
        glBindTexture(GL_TEXTURE_2D, gbuffer_->GetNormalTexture());
        glActiveTexture(GL_TEXTURE29);
        glBindTexture(GL_TEXTURE_2D, gbuffer_->GetAlbedoTexture());
        glActiveTexture(GL_TEXTURE0);
        if (uniforms) shader.setMat4("uSsrPrevViewProj", historyViewProj_);
    }
    // The shade the clouds cast (CloudPass: the map it made in the last frame).
    {
        const bool on = cloudShade_.Texture != 0 && clouds_.Enabled && clouds_.Shadows && Lit();
        CloudPass::BindShade(cloudShade_, shader, on);
    }
    // Marks on the scenery.
    const int marks = decalBuffer_ ? static_cast<int>(decals_.size()) : 0;
    if (uniforms) shader.setInt("uDecalCount", marks);
    if (uniforms) shader.setInt("uDecalCells", marks > 0 && decalCells_ ? 1 : 0);
    if (uniforms) shader.setVec2("uDecalScreen", glm::vec2(static_cast<float>(screenWidth_), static_cast<float>(screenHeight_)));
    if (marks > 0) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, decalBuffer_);
        if (decalCells_) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, decalCellBuffer_);
        if (decalPictures_) {
            glActiveTexture(GL_TEXTURE0 + 45);
            glBindTexture(GL_TEXTURE_2D_ARRAY, decalPictures_);
            glActiveTexture(GL_TEXTURE0);
        }
    }
    if (uniforms) shader.setInt("uDecalPictures", marks > 0 ? decalPictureCount_ : 0);
    if (uniforms) shader.setVec3("uGroundBounce", !probeGi && Lit() ? groundBounce_ : Vector3(0.0f));
    if (uniforms) shader.setVec4("uBakedScale", bakedScale_);
    // Light bounced off what is not baked (unit 30).
    const bool bounced = bounceReady_ && bouncePass_ && Lit();
    if (uniforms) shader.setVec2("uBounceTexel", bounced ? glm::vec2(1.0f / static_cast<float>(screenWidth_), 1.0f / static_cast<float>(screenHeight_)) : glm::vec2(0.0f));
    if (bounced) {
        glActiveTexture(GL_TEXTURE30);
        glBindTexture(GL_TEXTURE_2D, bouncePass_->Texture());
        glActiveTexture(GL_TEXTURE0);
    }
    // Local reflections: every room's cubemap in one array (unit 19, named in scene_light.glsl).
    const int rooms = reflectionArray_ != 0 ? static_cast<int>(reflectionProbes_.size()) : 0;
    if (uniforms) shader.setInt("uReflCount", rooms);
    if (rooms > 0) {
        Vector4 lo[kMaxReflectionProbes], hi[kMaxReflectionProbes], at[kMaxReflectionProbes];
        for (int i = 0; i < rooms; ++i) {
            const ReflectionProbe& r = reflectionProbes_[static_cast<size_t>(i)];
            lo[i] = Vector4(r.Min, static_cast<float>(std::max(r.MipLevels - 1, 0)));
            hi[i] = Vector4(r.Max, r.Fade);
            at[i] = Vector4(r.Position, r.Ambient);
        }
        glActiveTexture(GL_TEXTURE19);
        glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, reflectionArray_);
        glActiveTexture(GL_TEXTURE0);
        if (uniforms) shader.setVec4Array("uReflMin", lo, rooms);
        if (uniforms) shader.setVec4Array("uReflMax", hi, rooms);
        if (uniforms) shader.setVec4Array("uReflPos", at, rooms);
    }
    // What stands still, for the lamps' rays and the screen's reflections (traced_shadow.glsl):
    // set with no lamp too, the reflections follow it.
    if (localGi_) localGi_->Bind(shader, localGiOn_ && Lit());
    else if (uniforms) shader.setInt("uGiOn", 0), shader.setVec2("uGiFirstTexel", glm::vec2(0.0f));
    if (uniforms) shader.setInt("uOccluderCount", occluderCount_);
    if (occluderCount_ > 0) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, occluderNodes_);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, occluderShapes_);
    }
    if (uniforms) shader.setVec4("uClusterInfo", clusterReady_ ? clusterInfo_ : Vector4(0.0f));
    if (uniforms) shader.setVec2("uClusterScreen", glm::vec2(static_cast<float>(screenWidth_), static_cast<float>(screenHeight_)));
    if (clusterReady_) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, clusterBuffer_);
    if (count == 0) return;
    // The lamps' block (point_lights.glsl: four arrays of kMaxPointLights vec4, std140), written
    // when they or their shadow maps changed (lampBlockAge_), not at every draw.
    if (lampBlockWritten_ != lampBlockAge_) {
        static thread_local std::vector<Vector4> block;
        block.assign(4 * kMaxPointLights, Vector4(0.0f));
        Vector4* posRange = block.data();
        Vector4* color    = posRange + kMaxPointLights;
        Vector4* dirCone  = color + kMaxPointLights;
        Vector4* extra    = dirCone + kMaxPointLights;
        lampCubes_        = false;
        for (int i = 0; i < count; ++i) {
            const PointLightData& l = pointLights_[static_cast<size_t>(i)];
            posRange[i]             = Vector4(l.Position, l.Range);
            color[i]                = Vector4(l.Color, l.Intensity);
            // w: 0 shines all round, else 2 + the cosine of the cone's half angle (point_lights.glsl).
            const float len = glm::length(l.Direction);
            dirCone[i]      = l.ConeCos <= -1.0f || len < 1e-5f ? Vector4(0.0f) : Vector4(l.Direction / len, 2.0f + std::min(l.ConeCos, 0.9999f));
            // The spots' shadow maps: which layer of the array each light reads (0: none).
            extra[i]   = Vector4(ShadowLayerCode(spotShadowCount_ > 0 && spotShadowOf_[i] < spotShadowCount_ ? spotShadowOf_[i] : -1, lampShadowFade_[i]),
                                 ShadowLayerCode(omniShadowArray_ != 0 ? omniShadowOf_[i] : -1, lampShadowFade_[i]), BeamKind(l), BeamCore(l));
            lampCubes_ = lampCubes_ || extra[i].y > 0.5f;
            // With no map of either kind: how far it sees past what stands still, if that is known.
            if (const int reach = lampReach_ ? lampReach_->LayerOf(static_cast<size_t>(i)) : -1; reach >= 0 && extra[i].x < 0.5f && extra[i].y < 0.5f) extra[i].y = -static_cast<float>(reach + 1);
        }
        const GLsizeiptr bytes = static_cast<GLsizeiptr>(block.size() * sizeof(Vector4));
        if (!lampBlock_) {
            glGenBuffers(1, &lampBlock_);
            glBindBuffer(GL_UNIFORM_BUFFER, lampBlock_);
            glBufferData(GL_UNIFORM_BUFFER, bytes, block.data(), GL_DYNAMIC_DRAW);
        } else {
            glBindBuffer(GL_UNIFORM_BUFFER, lampBlock_);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, bytes, block.data());
        }
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
        lampBlockWritten_ = lampBlockAge_;
    }
    glBindBufferBase(GL_UNIFORM_BUFFER, 2, lampBlock_);
    if (lampCubes_) {  // the cubes of the lamps that shine all round (unit 25, named in point_lights.glsl)
        glActiveTexture(GL_TEXTURE25);
        glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, omniShadowArray_);
        glActiveTexture(GL_TEXTURE0);
    }
    if (lampReach_ && lampReach_->Texture()) {  // (unit 41, named in point_lights.glsl)
        glActiveTexture(GL_TEXTURE0 + 41);
        glBindTexture(GL_TEXTURE_2D_ARRAY, lampReach_->Texture());
        glActiveTexture(GL_TEXTURE0);
    }
    // The matrices that take a point of the world into each layer of the spots' maps.
    if (uniforms) shader.setInt("uSpotShadowCount", spotShadowCount_);
    if (spotShadowCount_ > 0) {
        glActiveTexture(GL_TEXTURE18);
        glBindTexture(GL_TEXTURE_2D_ARRAY, spotShadowArray_);
        glActiveTexture(GL_TEXTURE0);
        static_assert(kMaxSpotShadows <= 8, "a name for each spot's matrix");
        if (uniforms)
            for (int i = 0; i < spotShadowCount_; ++i) shader.setMat4(kSpotShadowMatrixNames[i], spotShadowMatrix_[i]);
    }
}

void SceneRenderer::SetLocalGi(const std::vector<LocalGiPatch>& patches, const Vector3& center, float dt) {
    localGiPatches_ = patches;
    for (LocalGiPatch& p : localGiPatches_) p.Intensity *= preExposure_;
    localGiCenter_  = center;
    localGiDt_      = dt;
    localGiSet_     = true;
}

// A tree of boxes round boxes over the shapes, laid out for traced_shadow.glsl: each node's first
// child is the node after it, its second at `next`, and count = -1 - the axis it is cut along; a
// leaf (count > 0) holds the shapes from `next` on.
void SceneRenderer::SetStaticOccluders(const std::vector<Occluder>& shapes) {
    ++occluderStamp_;
    occluderGlows_.clear();
    for (const Occluder& s : shapes)
        if (glm::dot(s.Glow, s.Glow) > 0.0f) occluderGlows_.push_back({glm::translate(glm::mat4(1.0f), s.Center) * glm::mat4_cast(s.Rotation) * glm::scale(glm::mat4(1.0f), glm::max(s.Kind == 0 ? s.Half : s.Kind == 1 ? Vector3(s.Half.x) : Vector3(s.Half.x, s.Half.y, s.Half.x), Vector3(1e-3f))), s.Glow});
    occluderLo_ = Vector3(1e30f), occluderHi_ = Vector3(-1e30f);
    for (const Occluder& s : shapes) {
        const float r = glm::length(s.Kind == 1 ? Vector3(s.Half.x) : s.Kind == 2 ? Vector3(s.Half.x, s.Half.y, s.Half.x) : s.Half);
        Vector3     e(s.Kind == 1 ? s.Half.x : r);
        if (s.Kind == 0) {  // (a box: its own extent along each axis)
            const glm::mat3 m = glm::mat3_cast(s.Rotation);
            e = glm::abs(m[0]) * s.Half.x + glm::abs(m[1]) * s.Half.y + glm::abs(m[2]) * s.Half.z;
        }
        occluderLo_ = glm::min(occluderLo_, s.Center - e), occluderHi_ = glm::max(occluderHi_, s.Center + e);
    }
    struct Node {
        float   lo[3];
        int32_t next;
        float   hi[3];
        int32_t count;
    };
    struct Shape {
        float centerKind[4], half[4], rotation[4], color[4], glow[4];
    };
    static_assert(sizeof(Node) == 32 && sizeof(Shape) == 80, "laid out as std430 reads them");
    occluderCount_ = 0;
    for (OmniSlot& s : omniSlots_) s.ready = false;  // the cubes of what stands still are drawn anew (or left empty)
    if (shapes.empty()) {
        if (occluderNodes_) glDeleteBuffers(1, &occluderNodes_);
        if (occluderShapes_) glDeleteBuffers(1, &occluderShapes_);
        occluderNodes_ = occluderShapes_ = 0;
        return;
    }
    struct Item {
        Vector3 lo, hi, mid;
        int     shape;
    };
    std::vector<Item> items;
    items.reserve(shapes.size());
    for (size_t i = 0; i < shapes.size(); ++i) {
        const Occluder& s = shapes[i];
        Vector3         ext(s.Half.x);
        if (s.Kind != 1) {
            const glm::mat3 r = glm::mat3_cast(s.Rotation);
            const Vector3   h = s.Kind == 2 ? Vector3(s.Half.x, s.Half.y, s.Half.x) : s.Half;
            ext = glm::abs(r[0]) * h.x + glm::abs(r[1]) * h.y + glm::abs(r[2]) * h.z;
        }
        items.push_back({s.Center - ext, s.Center + ext, s.Center, static_cast<int>(i)});
    }
    std::vector<Node>  nodes;
    std::vector<Shape> out;
    nodes.reserve(items.size() * 2);
    out.reserve(items.size());
    auto build = [&](auto&& self, int first, int last) -> void {
        const int at = static_cast<int>(nodes.size());
        nodes.push_back({});
        Vector3 lo(1e30f), hi(-1e30f), mlo(1e30f), mhi(-1e30f);
        for (int k = first; k < last; ++k) {
            lo  = glm::min(lo, items[static_cast<size_t>(k)].lo);
            hi  = glm::max(hi, items[static_cast<size_t>(k)].hi);
            mlo = glm::min(mlo, items[static_cast<size_t>(k)].mid);
            mhi = glm::max(mhi, items[static_cast<size_t>(k)].mid);
        }
        for (int a = 0; a < 3; ++a) {
            nodes[static_cast<size_t>(at)].lo[a] = lo[a];
            nodes[static_cast<size_t>(at)].hi[a] = hi[a];
        }
        // Where to cut: of 16 cuts along each axis of the centres' spread, the one whose two sides
        // cost a ray least (each side's surface times the shapes in it). Not cut where that costs
        // more than testing the shapes themselves (four at most to a leaf).
        auto area = [](const Vector3& a, const Vector3& b) {
            const Vector3 e = glm::max(b - a, Vector3(0.0f));
            return e.x * e.y + e.y * e.z + e.z * e.x;
        };
        const int     n      = last - first;
        const Vector3 spread = mhi - mlo;
        constexpr int kBins  = 16;
        float         best   = 1e30f;
        int           bestAxis = -1, bestCut = 0;
        for (int axis = 0; axis < 3 && n > 1; ++axis) {
            if (spread[axis] < 1e-5f) continue;
            int     count[kBins] = {};
            Vector3 blo[kBins], bhi[kBins];
            for (int b = 0; b < kBins; ++b) blo[b] = Vector3(1e30f), bhi[b] = Vector3(-1e30f);
            for (int k = first; k < last; ++k) {
                const Item& it = items[static_cast<size_t>(k)];
                const int   b  = std::min(kBins - 1, static_cast<int>(kBins * (it.mid[axis] - mlo[axis]) / spread[axis]));
                ++count[b];
                blo[b] = glm::min(blo[b], it.lo);
                bhi[b] = glm::max(bhi[b], it.hi);
            }
            float   rightArea[kBins];
            int     rightCount[kBins];
            Vector3 rlo(1e30f), rhi(-1e30f);
            int     rc = 0;
            for (int b = kBins - 1; b > 0; --b) {
                rc += count[b];
                rlo = glm::min(rlo, blo[b]), rhi = glm::max(rhi, bhi[b]);
                rightArea[b] = rc > 0 ? area(rlo, rhi) : 0.0f, rightCount[b] = rc;
            }
            Vector3 llo(1e30f), lhi(-1e30f);
            int     lc = 0;
            for (int b = 0; b < kBins - 1; ++b) {
                lc += count[b];
                llo = glm::min(llo, blo[b]), lhi = glm::max(lhi, bhi[b]);
                if (lc == 0 || rightCount[b + 1] == 0) continue;
                const float cost = area(llo, lhi) * static_cast<float>(lc) + rightArea[b + 1] * static_cast<float>(rightCount[b + 1]);
                if (cost < best) best = cost, bestAxis = axis, bestCut = b;
            }
        }
        const float whole = std::max(area(lo, hi), 1e-12f);
        if (n == 1 || (n <= 4 && (bestAxis < 0 || 1.0f + best / whole >= static_cast<float>(n)))) {
            nodes[static_cast<size_t>(at)].next  = static_cast<int32_t>(out.size());
            nodes[static_cast<size_t>(at)].count = n;
            for (int k = first; k < last; ++k) {
                const Occluder& s = shapes[static_cast<size_t>(items[static_cast<size_t>(k)].shape)];
                out.push_back({{s.Center.x, s.Center.y, s.Center.z, static_cast<float>(s.Kind)}, {s.Half.x, s.Half.y, s.Half.z, glm::length(s.Glow) > 0.0f ? 1.0f : 0.0f},
                               {s.Rotation.x, s.Rotation.y, s.Rotation.z, s.Rotation.w}, {s.Color.x, s.Color.y, s.Color.z, s.ColorDrawn ? 1.0f : 0.0f}, {s.Glow.x, s.Glow.y, s.Glow.z, 0.0f}});
            }
            return;
        }
        int axis = bestAxis, mid = first + n / 2;
        if (bestAxis >= 0) {
            auto cut = std::partition(items.begin() + first, items.begin() + last, [&](const Item& it) {
                return std::min(kBins - 1, static_cast<int>(kBins * (it.mid[axis] - mlo[axis]) / spread[axis])) <= bestCut;
            });
            mid = static_cast<int>(cut - items.begin());
        }
        if (bestAxis < 0 || mid == first || mid == last) {  // centres all alike: halves
            axis = spread.x >= spread.y && spread.x >= spread.z ? 0 : spread.y >= spread.z ? 1 : 2;
            mid  = first + n / 2;
            std::nth_element(items.begin() + first, items.begin() + mid, items.begin() + last, [axis](const Item& a, const Item& b) { return a.mid[axis] < b.mid[axis]; });
        }
        self(self, first, mid);
        nodes[static_cast<size_t>(at)].next  = static_cast<int32_t>(nodes.size());
        nodes[static_cast<size_t>(at)].count = -1 - axis;  // the axis it is cut along: the ray takes the nearer side first
        self(self, mid, last);
    };
    build(build, 0, static_cast<int>(items.size()));
    if (!occluderNodes_) glGenBuffers(1, &occluderNodes_);
    if (!occluderShapes_) glGenBuffers(1, &occluderShapes_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, occluderNodes_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(nodes.size() * sizeof(Node)), nodes.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, occluderShapes_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(out.size() * sizeof(Shape)), out.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    occluderCount_ = static_cast<int>(out.size());
    SE_LOG_INFO("SceneRenderer: {} shapes standing still traced for the lamps' shadows ({} nodes)", occluderCount_, nodes.size());
}

void SceneRenderer::SetReflectionProbes(const std::vector<ReflectionProbe>& probes) {
    reflectionProbes_.clear();
    if (reflectionArray_ != 0) {
        glDeleteTextures(1, &reflectionArray_);
        reflectionArray_ = 0;
    }
    // Those of the first one's size (they are made alike), into one array of cubemaps.
    GLint size = 0, format = GL_RGB16F;
    int   mips = 0;
    for (const ReflectionProbe& p : probes) {
        if (p.Cubemap == 0 || static_cast<int>(reflectionProbes_.size()) >= kMaxReflectionProbes) continue;
        GLint w = 0, f = 0;
        glBindTexture(GL_TEXTURE_CUBE_MAP, p.Cubemap);
        glGetTexLevelParameteriv(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_TEXTURE_INTERNAL_FORMAT, &f);
        if (reflectionProbes_.empty()) {
            size   = w;
            format = f;
            mips   = std::max(p.MipLevels, 1);
        }
        if (w != size || f != format || w <= 0) continue;
        mips = std::min(mips, std::max(p.MipLevels, 1));
        reflectionProbes_.push_back(p);
    }
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    if (reflectionProbes_.empty()) return;
    glGenTextures(1, &reflectionArray_);
    glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, reflectionArray_);
    glTexStorage3D(GL_TEXTURE_CUBE_MAP_ARRAY, mips, static_cast<GLenum>(format), size, size, 6 * static_cast<GLsizei>(reflectionProbes_.size()));
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, 0);
    for (size_t i = 0; i < reflectionProbes_.size(); ++i) {
        reflectionProbes_[i].MipLevels = mips;
        for (int mip = 0; mip < mips; ++mip) {
            const GLsizei side = std::max(size >> mip, 1);
            glCopyImageSubData(reflectionProbes_[i].Cubemap, GL_TEXTURE_CUBE_MAP, mip, 0, 0, 0, reflectionArray_, GL_TEXTURE_CUBE_MAP_ARRAY, mip, 0, 0, static_cast<GLint>(6 * i), side, side, 6);
        }
    }
}

void SceneRenderer::SendCascades(const Shader& shader) const {
    if (sunReach_) sunReach_->Bind(shader);
    static const char* const kAcross[CASCADE_COUNT] = {"uCascadeAcross[0]", "uCascadeAcross[1]", "uCascadeAcross[2]", "uCascadeAcross[3]", "uCascadeAcross[4]", "uCascadeAcross[5]"};
    static const char* const kUp[CASCADE_COUNT]     = {"uCascadeUp[0]", "uCascadeUp[1]", "uCascadeUp[2]", "uCascadeUp[3]", "uCascadeUp[4]", "uCascadeUp[5]"};
    static const char* const kInto[CASCADE_COUNT]   = {"uCascadeInto[0]", "uCascadeInto[1]", "uCascadeInto[2]", "uCascadeInto[3]", "uCascadeInto[4]", "uCascadeInto[5]"};
    shader.setInt("uSunCascades", csm_->Count());
    for (int i = 0; i < csm_->Count(); i++) {
        const glm::mat4& m = csm_->GetCascadeMatrix(i);
        shader.setMat4(kCascadeMatrixNames[i], m);
        shader.setFloat(kCascadeSplitNames[i], csm_->GetCascadeSplit(i));
        const glm::vec3 u(m[0][0], m[1][0], m[2][0]), v(m[0][1], m[1][1], m[2][1]), z(m[0][2], m[1][2], m[2][2]);
        shader.setVec4(kAcross[i], glm::vec4(glm::normalize(u), 2.0f / (glm::length(u) * static_cast<float>(csm_->GetResolution()))));
        shader.setVec4(kUp[i], glm::vec4(glm::normalize(v), 0.0f));
        shader.setVec4(kInto[i], glm::vec4(glm::normalize(z), 0.5f * glm::length(z)));
    }
}

void SceneRenderer::BindSunShadow(const Shader& shader) const {
    if (csmEnabled_ && csm_ && csm_->IsInitialized()) {
        shader.setInt("uUseCSM", 1);
        glActiveTexture(GL_TEXTURE12);
        glBindTexture(GL_TEXTURE_2D_ARRAY, csm_->GetTextureArray());
        glActiveTexture(GL_TEXTURE0);
        SendCascades(shader);
    } else {
        shader.setInt("uUseCSM", 0);
    }
    BindGlassShadow(shader);
}

void SceneRenderer::BindGlassShadow(const Shader& shader) const {
    shader.setInt("uGlassShadowOn", glassShadowsOn_ ? 1 : 0);
    glActiveTexture(GL_TEXTURE0 + 38);
    glBindTexture(GL_TEXTURE_2D_ARRAY, glassShadowsOn_ ? glassShadowColour_ : glassShadowNoneColour_);
    glActiveTexture(GL_TEXTURE0 + 39);
    glBindTexture(GL_TEXTURE_2D_ARRAY, glassShadowsOn_ ? glassShadowDepth_ : glassShadowNoneDepth_);
    glActiveTexture(GL_TEXTURE0);
}

bool SceneRenderer::PassesSun(const Submission& s) const {
    return glassShadows_ && csm_ && s.vertex_array && s.Cluster < 0 && s.textureMaterial && s.textureMaterial->Glass > 0.0f && !IsWater(s);
}

// One texel of nothing, for the samplers when there is no glass (a sampler of the wrong type
// left on a unit makes the draw invalid).
void SceneRenderer::CreateGlassShadowNone() {
    if (glassShadowNoneColour_ == 0) {
        const uint8_t white[4] = {255, 255, 255, 255};
        const float   farthest = 1.0f;
        glGenTextures(1, &glassShadowNoneColour_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, glassShadowNoneColour_);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 1, 1, 1);
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, white);
        glGenTextures(1, &glassShadowNoneDepth_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, glassShadowNoneDepth_);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_R32F, 1, 1, 1);
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RED, GL_FLOAT, &farthest);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    }
}

void SceneRenderer::RenderGlassShadows() {
    CreateGlassShadowNone();
    glassShadowsOn_ = false;
    if (!glassShadows_ || !csm_ || !csm_->IsInitialized()) return;
    std::vector<const Submission*> glass;
    for (const Submission& s : sceneData_.Submissions)
        if (PassesSun(s)) glass.push_back(&s);
    if (glass.empty()) return;
    glassShadowSpan_.Begin(stats_.GlassShadowGpuMs);
    // Half the cascades' size (a pane's coloured light has soft edges anyway): colour and depth.
    const int res = std::max(256, csm_->GetResolution() / 2);
    if (glassShadowRes_ != res) {
        if (glassShadowColour_ != 0) glDeleteTextures(1, &glassShadowColour_);
        if (glassShadowDepth_ != 0) glDeleteTextures(1, &glassShadowDepth_);
        for (uint32_t& f : glassShadowFbo_)
            if (f != 0) glDeleteFramebuffers(1, &f), f = 0;
        glGenTextures(1, &glassShadowColour_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, glassShadowColour_);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, res, res, NEAR_CASCADES);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenTextures(1, &glassShadowDepth_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, glassShadowDepth_);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_DEPTH_COMPONENT32F, res, res, NEAR_CASCADES);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        for (int c = 0; c < NEAR_CASCADES; ++c) {
            glGenFramebuffers(1, &glassShadowFbo_[c]);
            glBindFramebuffer(GL_FRAMEBUFFER, glassShadowFbo_[c]);
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, glassShadowColour_, 0, c);
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, glassShadowDepth_, 0, c);
        }
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        glassShadowRes_ = res;
    }
    if (!glassShadowShader_) glassShadowShader_ = Shader::CreateFromFiles("assets/shaders/core/glass_shadow.vert", "assets/shaders/core/glass_shadow.frag");
    // The farthest from the sun first: each nearer pane passes the depth test, and its share
    // multiplies what the ones behind it let through; the depth kept is the nearest pane's.
    const glm::vec3 toLight = -glm::normalize(sceneData_.directional_light.Direction);
    std::sort(glass.begin(), glass.end(), [&](const Submission* a, const Submission* b) { return glm::dot(a->Center, toLight) < glm::dot(b->Center, toLight); });
    GLfloat clear[4];
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);  // (a pane's one face towards the sun: its share holds both faces)
    glCullFace(GL_BACK);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ZERO, GL_SRC_COLOR);
    glViewport(0, 0, res, res);
    Shader& shader = *glassShadowShader_;
    shader.bind();
    shader.setVec3("uToLight", Vector3(toLight.x, toLight.y, toLight.z));
    for (int c = 0; c < NEAR_CASCADES; ++c) {
        glBindFramebuffer(GL_FRAMEBUFFER, glassShadowFbo_[c]);
        glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        shader.setMat4("uLightSpaceMatrix", csm_->GetCascadeMatrix(c));
        for (const Submission* s : glass) {
            const TextureMaterial& m = *s->textureMaterial;
            shader.setFloat("uGlass", m.Glass);
            shader.setVec3("uGlassTint", Vector3(m.GlassTint.x, m.GlassTint.y, m.GlassTint.z));
            shader.setFloat("uGlassDirt", m.GlassDirt);
            DrawGeometry(shader, *s, nullptr);
        }
    }
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glassShadowsOn_ = true;
    glassShadowSpan_.End();
}

void SceneRenderer::SetLightProbes(const LightProbeVolume& v) {
    const size_t probes = static_cast<size_t>(std::max(v.CountX, 0)) * static_cast<size_t>(std::max(v.CountY, 0)) * static_cast<size_t>(std::max(v.CountZ, 0));
    if (probes == 0 || v.Red.size() != probes * 4 || v.Green.size() != probes * 4 || v.Blue.size() != probes * 4) {
        SE_LOG_WARN("[LightProbes] volume of {}x{}x{} probes with the wrong amount of data: not set", v.CountX, v.CountY, v.CountZ);
        ClearLightProbes();
        return;
    }
    // One texture, the channels one after the other along z (red's CountZ layers, then green's,
    // blue's, and a world volume's sky): the shaders read the eight probes round a point one by
    // one, so nothing is read across two channels. (One unit, where three were taken.)
    const bool                world    = v.Sky.size() == probes * 4;
    const std::vector<float>* channels[4] = {&v.Red, &v.Green, &v.Blue, &v.Sky};
    probeSlabs_                        = world ? 4 : 3;
    std::vector<float> all;
    all.reserve(probes * 4 * static_cast<size_t>(probeSlabs_));
    for (int i = 0; i < probeSlabs_; ++i) all.insert(all.end(), channels[i]->begin(), channels[i]->end());
    if (probeTexture_ == 0) glGenTextures(1, &probeTexture_);
    glBindTexture(GL_TEXTURE_3D, probeTexture_);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA16F, v.CountX, v.CountY, v.CountZ * probeSlabs_, 0, GL_RGBA, GL_FLOAT, all.data());
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_3D, 0);
    probeSkyOpen_ = world ? v.SkyOpen : Vector4(0.0f);
    const Vector3 span = v.Max - v.Min;
    probeMin_          = v.Min;
    probeInvSpan_      = Vector3(span.x > 1e-5f ? 1.0f / span.x : 0.0f, span.y > 1e-5f ? 1.0f / span.y : 0.0f, span.z > 1e-5f ? 1.0f / span.z : 0.0f);
    probeCount_        = Vector3(static_cast<float>(v.CountX), static_cast<float>(v.CountY), static_cast<float>(v.CountZ));
    probeNormalOffset_ = v.NormalOffset;
    probeSkyRef_       = v.SkyRef;
    probeOn_           = true;
    probeReachInfo_    = Vector4(0.0f);
    if (v.ReachWidth > 0 && v.ReachHeight > 0 && v.ReachTile > 0 && v.ReachPerRow > 0 && v.Reach.size() == static_cast<size_t>(v.ReachWidth) * static_cast<size_t>(v.ReachHeight) * 2) {
        if (probeReachTexture_ == 0) glGenTextures(1, &probeReachTexture_);
        glBindTexture(GL_TEXTURE_2D, probeReachTexture_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16F, v.ReachWidth, v.ReachHeight, 0, GL_RG, GL_FLOAT, v.Reach.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        probeReachInfo_ = Vector4(static_cast<float>(v.ReachPerRow), static_cast<float>(v.ReachTile), 1.0f, v.ReachMax);
    }
}

uint32_t SceneRenderer::CreateShadingMap(int width, int height) {
    if (width <= 0 || height <= 0) return 0;
    uint32_t texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

void SceneRenderer::UpdateShadingMap(uint32_t texture, const float* rgba, int width, int height) {
    if (texture == 0 || !rgba || width <= 0 || height <= 0) return;
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_FLOAT, rgba);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void SceneRenderer::DeleteTexture(uint32_t texture) {
    if (texture != 0) glDeleteTextures(1, &texture);
}

void SceneRenderer::ClearLightProbes() { probeOn_ = false; }

// A shadow shader that also draws cluster geometry (ClusterRenderer): cluster_fetch.glsl in place
// of its //SE_CLUSTER_FETCH line. Without that file the shader is built without it.
static std::string WithClusterFetch(const char* source) {
    std::string       s(source);
    const std::string mark = "//SE_CLUSTER_FETCH";
    const size_t      at   = s.find(mark);
    if (at == std::string::npos) return s;
    std::string fetch = ShaderPreprocessor::Process("#include \"../include/cluster_fetch.glsl\"\n", "assets/shaders/core");
    if (fetch.find("seClusterFetch") == std::string::npos) fetch.clear();
    return s.replace(at, mark.size(), "#ifdef SE_CLUSTERS\n#define SE_CLUSTER_VIEW_PROJ uLightSpaceMatrix\n" + fetch + "\n#endif\n");
}

std::shared_ptr<Shader> SceneRenderer::ClusterVariant(const Shader& shader) const {
    std::shared_ptr<Shader> clusters = shader.Variant("SE_CLUSTERS");
    if (clusters && clusters_ && clusters_->SkinnedCopies() > 0)
        if (std::shared_ptr<Shader> bones = clusters->Variant("SE_CLUSTER_BONES")) clusters = bones;
    return clusters;
}

Shader& SceneRenderer::ShaderFor(Shader& shader, const Submission& s) const {
    if (s.Cluster < 0) return shader;
    const std::shared_ptr<Shader> clusters = ClusterVariant(shader);
    return clusters ? *clusters : shader;
}

int SceneRenderer::CullShadowClusters(const Vector4 planes[6], const Matrix4& lightSpace, int size) {
    return clusters_ ? clusters_->CullView(planes, lightSpace, size) : -1;
}

void SceneRenderer::DrawShadowClusters(int view, const Matrix4& lightSpace) {
    if (view < 0 || !sceneData_.ShadowShader) return;
    const std::shared_ptr<Shader> shader = ClusterVariant(*sceneData_.ShadowShader);
    if (!shader) return;
    shader->bind();
    shader->setMat4("uLightSpaceMatrix", lightSpace);
    clusters_->DrawView(*shader, view);
}

void SceneRenderer::InitializeShadowResources() {
    SE_LOG_INFO("Creating shadow resources ({}x{})", sceneData_.ShadowMapSize.x,
                sceneData_.ShadowMapSize.y);

    sceneData_.ShadowShader = std::make_shared<Shader>(WithClusterFetch(kShadowVertexSource), kShadowFragmentSource);
    if (!sceneData_.ShadowShader || sceneData_.ShadowShader->getID() == 0) {
        SE_LOG_ERROR("Failed to create shadow shader");
        return;
    }
    sceneData_.ShadowShader->SetLabel("shadow");
    try {
        sceneData_.CutoutShadowShader = std::make_shared<Shader>(WithClusterFetch(kCutoutShadowVertexSource), kCutoutShadowFragmentSource);
        if (sceneData_.CutoutShadowShader->getID() == 0) sceneData_.CutoutShadowShader.reset();
        else sceneData_.CutoutShadowShader->SetLabel("shadow cutout");
    } catch (const std::exception& e) {
        SE_LOG_ERROR("Cut-out shadow shader: {}", e.what());
        sceneData_.CutoutShadowShader.reset();
    }

    // Create instanced shadow shader (uses same fragment, different vertex for instance buffer)
    sceneData_.InstancedShadowShader =
        std::make_shared<Shader>(kInstancedShadowVertexSource, kShadowFragmentSource);
    if (!sceneData_.InstancedShadowShader || sceneData_.InstancedShadowShader->getID() == 0) {
        SE_LOG_ERROR("Failed to create instanced shadow shader");
        return;
    }
    SE_LOG_INFO("Created instanced shadow shader successfully");
    sceneData_.InstancedShadowShader->SetLabel("shadow instanced");

    // Create skinned shadow shader (includes bone matrix transforms)
    sceneData_.SkinnedShadowShader =
        std::make_shared<Shader>(kSkinnedShadowVertexSource, kShadowFragmentSource);
    if (!sceneData_.SkinnedShadowShader || sceneData_.SkinnedShadowShader->getID() == 0) {
        SE_LOG_ERROR("Failed to create skinned shadow shader");
        return;
    }
    SE_LOG_INFO("Created skinned shadow shader successfully");

    glGenFramebuffers(1, &sceneData_.ShadowFramebuffer);
    if (sceneData_.ShadowFramebuffer == 0) {
        SE_LOG_ERROR("Failed to generate shadow framebuffer");
        return;
    }

    glGenTextures(1, &sceneData_.ShadowDepthTexture);
    if (sceneData_.ShadowDepthTexture == 0) {
        SE_LOG_ERROR("Failed to generate shadow depth texture");
        glDeleteFramebuffers(1, &sceneData_.ShadowFramebuffer);
        sceneData_.ShadowFramebuffer = 0;
        return;
    }

    glBindTexture(GL_TEXTURE_2D, sceneData_.ShadowDepthTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, sceneData_.ShadowMapSize.x,
                 sceneData_.ShadowMapSize.y, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);

    GLenum texError = glGetError();
    if (texError != GL_NO_ERROR) {
        SE_LOG_ERROR("GL error creating shadow depth texture: 0x{:X}", texError);
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    const float borderColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, borderColor);

    glBindFramebuffer(GL_FRAMEBUFFER, sceneData_.ShadowFramebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
                           sceneData_.ShadowDepthTexture, 0);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        SE_LOG_ERROR("Shadow framebuffer incomplete, status: 0x{:X}", status);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        DestroyShadowResources();
        return;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    SE_LOG_INFO("Shadow resources created successfully");
}

void SceneRenderer::DestroyShadowResources() {
    if (sceneData_.ShadowDepthTexture) {
        glDeleteTextures(1, &sceneData_.ShadowDepthTexture);
        sceneData_.ShadowDepthTexture = 0;
    }
    if (sceneData_.ShadowFramebuffer) {
        glDeleteFramebuffers(1, &sceneData_.ShadowFramebuffer);
        sceneData_.ShadowFramebuffer = 0;
    }
    sceneData_.ShadowShader.reset();
    sceneData_.InstancedShadowShader.reset();
}

void SceneRenderer::RenderShadowPass() {
    if (sceneData_.Submissions.empty() && instancedSubmissions_.empty()) return;
    if (!sceneData_.ShadowShader || !sceneData_.ShadowFramebuffer) return;

    // Save current framebuffer and viewport
    GLint previousFramebuffer = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    GLint previousViewport[4];
    glGetIntegerv(GL_VIEWPORT, previousViewport);

    glViewport(0, 0, sceneData_.ShadowMapSize.x, sceneData_.ShadowMapSize.y);
    glBindFramebuffer(GL_FRAMEBUFFER, sceneData_.ShadowFramebuffer);
    glClear(GL_DEPTH_BUFFER_BIT);

    GLboolean wasCullEnabled       = glIsEnabled(GL_CULL_FACE);
    GLint     previousCullFaceMode = GL_BACK;
    if (wasCullEnabled) glGetIntegerv(GL_CULL_FACE_MODE, &previousCullFaceMode);

    // Both sides of everything, pushed back a little: what casts a shadow is then the side the
    // light falls on. (Drawn from its far side alone, a wall's shadow began at the wall's inner
    // face: where it met another wall, or a ball the floor, a line of light came through.)
    glDisable(GL_CULL_FACE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1.5f, 2.0f);

    Shader* bound = nullptr;
    for (const auto& submission : sceneData_.Submissions) {
        if (!submission.CastsShadows) continue;
        if (!submission.vertex_array) continue;
        if (IsCutout(submission) && sceneData_.CutoutShadowShader) continue;  // (below)

        Shader& shader = ShaderFor(*sceneData_.ShadowShader, submission);
        if (&shader != bound) {
            shader.bind();
            shader.setMat4("uLightSpaceMatrix", sceneData_.LightSpaceMatrix);
            bound = &shader;
        }
        DrawGeometry(shader, submission);
    }
    if (sceneData_.CutoutShadowShader) {
        for (const auto& submission : sceneData_.Submissions) {
            if (!submission.CastsShadows || !submission.vertex_array || !IsCutout(submission)) continue;
            Shader& cut = ShaderFor(*sceneData_.CutoutShadowShader, submission);
            if (&cut != bound) {
                cut.bind();
                cut.setMat4("uLightSpaceMatrix", sceneData_.LightSpaceMatrix);
                cut.setVec3("uToLight", -glm::normalize(sceneData_.directional_light.Direction));
                bound = &cut;
            }
            BindCutout(cut, submission, true);
            DrawGeometry(cut, submission);
        }
    }

    // Render shadows for instanced submissions using instanced shadow shader
    if (!instancedSubmissions_.empty() && sceneData_.InstancedShadowShader) {
        sceneData_.InstancedShadowShader->bind();
        sceneData_.InstancedShadowShader->setMat4("uLightSpaceMatrix", sceneData_.LightSpaceMatrix);

        for (const auto& instanced : instancedSubmissions_) {
            if (!instanced.castsShadows) continue;
            if (!instanced.instancedMesh) continue;

            auto va = instanced.instancedMesh->GetVertexArray();
            if (!va) continue;

            uint32_t instanceCount = instanced.instancedMesh->GetInstanceCount();
            if (instanceCount == 0) continue;

            // Draw all instances in a single call - shader reads transform from instance buffer
            RenderCommand::DrawIndexedInstanced(va.get(), instanceCount);
        }
    }

    glDisable(GL_POLYGON_OFFSET_FILL);
    if (wasCullEnabled) glEnable(GL_CULL_FACE);
    glCullFace(previousCullFaceMode);

    // Restore previous framebuffer and viewport (not just 0!)
    glBindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
}

void SceneRenderer::RenderGBufferPass() {
    if (!gbuffer_ || !gbuffer_->IsInitialized()) return;
    if (!gbufferShader_ || !gbufferInstancedShader_) return;
    
    // Save previous state
    GLint previousFramebuffer;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    GLint previousViewport[4];
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    
    // Bind G-Buffer and clear. Its position and emissive targets only for what reads them: the
    // radiance cascades and the voxels taken from the G-buffer (with neither, a lean G-buffer).
    gbuffer_->SetLean(leanGBuffer_ && !(radianceCascades_ && radianceCascades_->IsEnabled()) && !(sparseRC_ && sparseRC_->IsEnabled()));
    gbuffer_->Bind();
    gbuffer_->Clear();
    
    // G-Buffer targets carry packed data (e.g. skinned normal alpha is -speed <= 0, baked albedo
    // alpha can be 0); blending left on by 2D UI or HUD at the end of the previous frame discarded
    // character normals and let background wall normals bleed through into AO and GI.
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    
    // Render regular submissions with per-object emissive values; what is cut out or fading
    // after, with the shader's SE_CUTOUT variant (the plain one has no discard in it).
    std::shared_ptr<Shader> cutoutShader = gbufferShader_->Variant("SE_CUTOUT");
    // Where each submission was last frame (not the batches' and the clusters': the batches' copies
    // are taken to stand still, the clusters' tell for themselves).
    submissionMotion_.Begin();
    for (const Submission& s : sceneData_.Submissions) {
        static const Matrix4 identity(1.0f);
        const bool           own = s.Batch < 0 && s.Cluster < 0;
        submissionMotion_.Add(own ? reinterpret_cast<uint64_t>(s.vertex_array.get()) : 0u, own ? s.Transform : identity);
    }
    submissionMotion_.Match();
    auto drawInto = [&](Shader& shader, const Submission& submission) {
        const size_t index = static_cast<size_t>(&submission - sceneData_.Submissions.data());
        const bool   moved = submissionMotion_.Moved(index);
        shader.setInt("uMoved", moved ? 1 : 0);
        if (moved) shader.setMat4("uWasModel", submissionMotion_.LastWorld(submissionMotion_.Was(index)));
        // An impostor's card is placed by the vertex shader (gbuffer.vert, as model.vert).
        const bool impostor = submission.textureMaterial && submission.textureMaterial->Shading == TextureMaterial::kShadingImpostor;
        const bool foliage  = submission.textureMaterial && submission.textureMaterial->Shading == TextureMaterial::kShadingFoliage;
        shader.setInt("uShading", impostor ? TextureMaterial::kShadingImpostor : foliage ? TextureMaterial::kShadingFoliage : 0);
        if (impostor) {
            shader.setVec4("uShadingParams[0]", submission.textureMaterial->ShadingParams[0]);
            shader.setVec4("uShadingParams[1]", submission.textureMaterial->ShadingParams[1]);
        }
        shader.setVec3("uEmissiveColor", submission.EmissiveColor);
        shader.setFloat("uEmissiveFactor", submission.EmissiveFactor * preExposure_);
        // The surface's colour, and how much of a mirror it is, as the scene pass will take them
        // (the same order: the override for all, the object's own, its material's).
        Vector4 base(1.0f);
        float   metallic = 0.0f, roughness = 1.0f;
        if (globalMaterialOverride_) {
            base = globalMaterialOverride_->BaseColor, metallic = globalMaterialOverride_->Metallic, roughness = globalMaterialOverride_->Roughness;
        } else if (submission.UseCustomPBR) {
            base = submission.BaseColor, metallic = submission.Metallic, roughness = submission.Roughness;
        } else if (submission.textureMaterial) {
            const auto& m = *submission.textureMaterial;
            base          = m.HasAlbedo() ? Vector4(1.0f) : m.BaseColor;
            metallic      = m.HasMetallic() || m.Packed ? 0.0f : m.MetallicFactor;  // a map's own values are not known here
            roughness     = m.HasRoughness() || m.Packed ? 1.0f : m.RoughnessFactor;
        }
        const float smooth = 1.0f - glm::smoothstep(0.1f, 0.5f, roughness);
        shader.setVec3("uBaseColor", Vector3(base));
        shader.setFloat("uBaked", submission.textureMaterial && submission.textureMaterial->Baked ? 1.0f : 0.0f);
        shader.setFloat("uMirror", std::clamp(metallic, 0.0f, 1.0f) * smooth);
        shader.setFloat("uRoughness", roughness);
        DrawGeometry(shader, submission, &CameraBatches());
    };
    // The pass's own uniforms, set as each program comes to be bound (the clusters' variants too).
    Shader* bound = nullptr;
    auto    use   = [&](Shader& shader) {
        if (&shader == bound) return;
        shader.bind();
        shader.setMat4("uView", sceneData_.ViewMatrix);
        shader.setMat4("uProj", sceneData_.ProjectionMatrix);
        shader.setFloat("uShadingTime", shadingTime_);  // (the wind in the foliage)
        shader.setFloat("uWasShadingTime", lastShadingTime_);
        OceanSurface::Off(shader);
        bound = &shader;
    };
    // (What is off the screen is left out here as in the scene pass: SetFrustumCullingEnabled.)
    Frustum view;
    view.ExtractPlanes(sceneData_.view_projection_matrix);
    const bool cull = frustumCullingEnabled_;
    keepSurfaces_   = CanKeepSurfaces();
    // The clusters hidden last frame wait until the rest has left its depth (OccludeFirst).
    if (clusters_) clusters_->SetMarks(&giMarks_);
    const bool occlusion = clusters_ && clusters_->OccludeFirst(sceneData_.ProjectionMatrix * sceneData_.ViewMatrix, screenWidth_, screenHeight_);
    giMarks_.Mark("hidden clusters");
    // The plain cluster lists in one draw (ClusterRenderer::DrawMerged): no map is read here, and what
    // tells their materials apart is in a table. (The override for all is the uniforms' way alone.)
    const bool merging = occlusion && !globalMaterialOverride_;
    if (merging) clusters_->Surfaces();
    auto drawSubmissions = [&](bool clustersOnly) {
    bool anyCutout = false;
    if (merging) {
        if (const std::shared_ptr<Shader> shader = ClusterVariant(*gbufferShader_)) {
            use(*shader);
            shader->setInt("uMoved", 0);
            shader->setInt("uShading", 0);
            shader->setFloat("uEmissiveFactor", preExposure_);
            clusters_->DrawMerged(*shader);
            giMarks_.Mark("gbuffer: merged clusters");
        }
    }
    for (const auto& submission : sceneData_.Submissions) {
        if (clustersOnly && submission.Cluster < 0) continue;
        if (merging && submission.Cluster >= 0 && clusters_->Merges(submission.Cluster)) continue;
        if (!submission.vertex_array || !submission.Seen || IsGlass(submission)) continue;  // (glass is not in the depth: what is behind it is)
        if (cull && OffScreen(submission, view)) continue;
        if (KeepsSurface(submission)) continue;
        if (IsCutout(submission) && cutoutShader) {
            anyCutout = true;
            continue;
        }
        Shader& shader = ShaderFor(*gbufferShader_, submission);
        use(shader);
        drawInto(shader, submission);
    }
    if (anyCutout) {
        for (const auto& submission : sceneData_.Submissions) {
            if (clustersOnly && submission.Cluster < 0) continue;
            if (!submission.vertex_array || !submission.Seen || IsGlass(submission) || !IsCutout(submission)) continue;
            if (KeepsSurface(submission)) continue;
            if (cull && OffScreen(submission, view)) continue;
            Shader& shader = ShaderFor(*cutoutShader, submission);
            use(shader);
            BindCutout(shader, submission, true);
            const bool twoSided = submission.textureMaterial && submission.textureMaterial->TwoSided;
            const GLboolean culled = glIsEnabled(GL_CULL_FACE);
            if (twoSided && culled) glDisable(GL_CULL_FACE);
            drawInto(shader, submission);
            if (twoSided && culled) glEnable(GL_CULL_FACE);
        }
    }
    };
    drawSubmissions(false);
    giMarks_.Mark("gbuffer");
    if (keepSurfaces_) DrawKeptSurfaces(cull ? &view : nullptr), bound = nullptr, giMarks_.Mark("gbuffer: kept surfaces");
    
    // Render instanced submissions with per-batch emissive
    gbufferInstancedShader_->bind();
    gbufferInstancedShader_->setMat4("uView", sceneData_.ViewMatrix);
    gbufferInstancedShader_->setMat4("uProj", sceneData_.ProjectionMatrix);
    
    for (const auto& instanced : instancedSubmissions_) {
        if (!instanced.instancedMesh || !instanced.material || !instanced.material->GetShader()) continue;  // (as the scene pass)
        if (instanced.instancedMesh->GetInstanceCount() == 0) continue;
        
        // Use per-submission emissive values
        gbufferInstancedShader_->setVec3("uEmissiveColor", instanced.EmissiveColor);
        gbufferInstancedShader_->setFloat("uEmissiveFactor", instanced.EmissiveFactor * preExposure_);
        instanced.instancedMesh->DrawWithoutMaterial();
    }

    if (occlusion) {
        giMarks_.Mark("gbuffer");
        clusters_->OccludeSecond(gbuffer_->GetDepthTexture(), screenWidth_, screenHeight_);
        giMarks_.Mark("hidden clusters");
        TestFigures();
        bound = nullptr;
        drawSubmissions(true);
        if (keepSurfaces_) DrawKeptSurfaces(cull ? &view : nullptr, true), bound = nullptr, giMarks_.Mark("gbuffer: kept surfaces");
        giMarks_.Mark("gbuffer");
    }

    // Characters: without them the ambient occlusion and the air know nothing of where they stand.
    if (gbufferSkinnedShader_ && gbufferSkinnedShader_->getID() != 0 && !skinnedSubmissions_.empty()) {
        gbufferSkinnedShader_->bind();
        gbufferSkinnedShader_->setMat4("uView", sceneData_.ViewMatrix);
        gbufferSkinnedShader_->setMat4("uProj", sceneData_.ProjectionMatrix);
        // Where each was last frame (told by its first bone's place: MotionTracker), with its bones then.
        skinnedMotion_.Begin();
        for (const auto& skinned : skinnedSubmissions_) {
            if (skinned.vaoId == 0 || skinned.indexCount == 0) continue;
            skinnedMotion_.Add(skinned.vaoId, skinned.hasBones && !skinned.bones->empty() ? skinned.transform * (*skinned.bones)[0] : skinned.transform);
        }
        skinnedMotion_.Match();
        if (!lastBoneBuffer_) glGenBuffers(1, &lastBoneBuffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lastBoneBuffer_);
        static const Matrix4 identity(1.0f);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(std::max<size_t>(lastBones_.size(), 1) * sizeof(Matrix4)), lastBones_.empty() ? &identity : lastBones_.data(), GL_STREAM_DRAW);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, lastBoneBuffer_);
        std::vector<SkinnedPose> poses;
        std::vector<Matrix4>     bones;
        size_t                   index = 0;
        for (const auto& skinned : skinnedSubmissions_) {
            if (skinned.vaoId == 0 || skinned.indexCount == 0) continue;
            SkinnedPose pose{skinned.transform, static_cast<uint32_t>(bones.size()), skinned.hasBones ? static_cast<uint32_t>(skinned.bones->size()) : 0u};
            const int   before = skinnedMotion_.Was(index);
            const bool  known  = before >= 0 && static_cast<size_t>(before) < lastPoses_.size() && lastPoses_[static_cast<size_t>(before)].count == pose.count;
            gbufferSkinnedShader_->setInt("uMoved", known ? 1 : 0);
            if (known) {
                gbufferSkinnedShader_->setMat4("uWasModel", lastPoses_[static_cast<size_t>(before)].transform);
                gbufferSkinnedShader_->setInt("uWasBones", static_cast<int>(lastPoses_[static_cast<size_t>(before)].first));
            }
            if (pose.count > 0) bones.insert(bones.end(), skinned.bones->begin(), skinned.bones->end());
            poses.push_back(pose);
            // (How far its first bone went: kept in the normal's alpha, which tells the passes that only
            // ask whether a surface is a body's.)
            const Matrix4 placed = skinned.hasBones && !skinned.bones->empty() ? skinned.transform * (*skinned.bones)[0] : skinned.transform;
            gbufferSkinnedShader_->setFloat("uSpeed", before < 0 ? 0.0f : glm::length(Vector3(placed[3]) - Vector3(skinnedMotion_.LastWorld(before)[3])));
            ++index;
            if (!SkinnedInView(skinned.transform)) continue;  // (after its place is kept: it may come into view next frame)
            gbufferSkinnedShader_->setMat4("uModel", skinned.transform);
            gbufferSkinnedShader_->setInt("uHasBones", skinned.hasBones ? 1 : 0);
            if (skinned.hasBones && !skinned.bones->empty()) {
                gbufferSkinnedShader_->setMat4Array("uBoneMatrices", skinned.bones->data(), static_cast<int>(std::min<size_t>(skinned.bones->size(), 128)));
            }
            DrawFigure(skinned.vaoId, skinned.indexCount, skinned.command);
        }
        lastPoses_.swap(poses), lastBones_.swap(bones);
        glBindVertexArray(0);
    } else {
        skinnedMotion_.Begin();
        lastPoses_.clear(), lastBones_.clear();
    }
    if (occlusion) {
        giMarks_.Mark("gbuffer");
        std::vector<int> kept;
        for (const Submission& s : sceneData_.Submissions)
            if (s.Cluster >= 0 && !IsGlass(s) && KeepsSurface(s)) kept.push_back(s.Cluster);
        clusters_->OccludeScene(gbuffer_->GetDepthTexture(), screenWidth_, screenHeight_, kept);
        giMarks_.Mark("hidden clusters");
    }
    lastShadingTime_ = shadingTime_;
    
    // Unbind FBO and restore previous state
    gbuffer_->Unbind();
    glBindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
}

bool SceneRenderer::IsGlass(const Submission& s) { return s.textureMaterial && (s.textureMaterial->Glass > 0.0f || s.textureMaterial->Shading == TextureMaterial::kShadingWater); }
bool SceneRenderer::IsWater(const Submission& s) { return s.textureMaterial && s.textureMaterial->Shading == TextureMaterial::kShadingWater; }
bool SceneRenderer::IsCutout(const Submission& s) { return s.LodFade != 0.0f || (s.textureMaterial && s.textureMaterial->Cutout()); }
bool SceneRenderer::IsImpostor(const Submission& s) { return s.textureMaterial && s.textureMaterial->Shading == TextureMaterial::kShadingImpostor; }
bool SceneRenderer::Prepassed(const Submission& s) {
    return s.vertex_array && s.material && s.Seen && !IsGlass(s) && IsCutout(s) && !(s.textureMaterial && s.textureMaterial->Shading == TextureMaterial::kShadingFoliage);
}

void SceneRenderer::BindCutout(Shader& shader, const Submission& s, bool colourMap) {
    const TextureMaterial* m      = s.textureMaterial.get();
    const float            cutoff = m && m->HasAlbedo() ? m->AlphaCutoff : 0.0f;
    // (The shadows' and the G-buffer's shaders place an impostor's card themselves.)
    if (colourMap) {
        const bool impostor = IsImpostor(s);
        shader.setInt("uShading", impostor ? TextureMaterial::kShadingImpostor : 0);
        if (impostor) shader.setVec4("uShadingParams[0]", m->ShadingParams[0]), shader.setVec4("uShadingParams[1]", m->ShadingParams[1]);
    }
    shader.setFloat("uAlphaCutoff", cutoff);
    shader.setFloat("uLodFade", s.LodFade);
    shader.setInt("uTwoSided", m && m->TwoSided ? 1 : 0);
    shader.setFloat("uTranslucency", m ? m->Translucency : 0.0f);
    if (colourMap && cutoff > 0.0f) {
        m->Albedo->Bind(1);
        shader.setInt("uAlbedoMap", 1);
    }
}

// The water's surface into the G-buffer's depth, once it is drawn: until now the depth held the
// floor under it (what the water shows through itself, by how deep it is). The passes after this
// (the air's scattering, the occlusion, the lens) are of the surface: seen over deep water, the
// floor tens of metres down was fogged as if it were that far away.
void SceneRenderer::WriteWaterDepth() {
    if (!gbuffer_ || !gbuffer_->IsInitialized() || !gbufferShader_) return;
    bool any = false;
    for (const Submission* s : glassQueue_) any = any || IsWater(*s);
    if (!any) return;
    GLint previousFramebuffer, previousViewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    gbuffer_->Bind();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    gbufferShader_->bind();
    gbufferShader_->setMat4("uView", sceneData_.ViewMatrix);
    gbufferShader_->setMat4("uProj", sceneData_.ProjectionMatrix);
    gbufferShader_->setFloat("uShadingTime", shadingTime_);
    gbufferShader_->setInt("uShading", 0);  // (not an impostor's card: RenderGBufferPass may have left it so)
    for (const Submission* s : glassQueue_) {
        if (!IsWater(*s) || !s->vertex_array) continue;
        // (The surface as its swells have moved it, as it was drawn.)
        if (s->textureMaterial->Ocean) s->textureMaterial->Ocean->Apply(*gbufferShader_);
        else OceanSurface::Off(*gbufferShader_);
        gbufferShader_->setMat4("uModel", s->Transform);
        RenderCommand::DrawIndexed(s->vertex_array.get());
    }
    OceanSurface::Off(*gbufferShader_);  // (the scene's own draws into the G-buffer are not moved)
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gbuffer_->Unbind();
    glBindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
}

// One object of the scene, drawn with its material (the scene pass, and the glass after it).
void SceneRenderer::DrawSubmission(const Submission& submission) {
    if (!submission.material) return;

    // A layered material is drawn with its shader's SE_LAYERED variant (layered.glsl): the
    // layers' code in the shader every other draw uses made every pixel of the scene slower.
    const bool wantsLayers = submission.textureMaterial && submission.textureMaterial->Shading == TextureMaterial::kShadingLayered && submission.textureMaterial->Layers;
    std::shared_ptr<Shader> shader = submission.material->GetShader();
    if (!shader) return;
    std::shared_ptr<Shader> layeredShader = wantsLayers ? shader->Variant("SE_LAYERED") : nullptr;
    // Cut out, two-sided, lit through or fading: the SE_CUTOUT variant (its discards would slow
    // every other draw down).
    std::shared_ptr<Shader> cutoutShader = !wantsLayers && IsCutout(submission) ? shader->Variant("SE_CUTOUT") : nullptr;
    // SE_SHADER_PROBE="A,B": each shader drawn with gets its variants with these defines, made once and
    // never drawn, for vkgl's SE_VK_SHADER_STATS to measure (what a part of the shader costs in registers).
    {
        static const std::vector<std::string> probes = [] {
            std::vector<std::string> out;
            if (const char* v = std::getenv("SE_SHADER_PROBE"))
                for (std::string rest = v; !rest.empty();) {
                    const size_t comma = rest.find(',');
                    if (comma != 0) out.push_back(rest.substr(0, comma));
                    rest = comma == std::string::npos ? "" : rest.substr(comma + 1);
                }
            return out;
        }();
        static std::unordered_set<const Shader*> probed;
        if (!probes.empty() && probed.insert(shader.get()).second)
            for (const std::string& define : probes) shader->Variant(define);
    }
    // The material's rarer parts, each in a variant of its own (model.frag): water, open ground,
    // foliage, a clear coat; picked by what model.frag would test (uShading, uClearCoat > 0).
    std::shared_ptr<Shader> chosen = layeredShader ? layeredShader : cutoutShader ? cutoutShader : shader;
    {
        const TextureMaterial* look  = submission.textureMaterial.get();
        const int              kind  = look ? look->Shading : 0;
        const float            coat  = globalMaterialOverride_ ? globalMaterialOverride_->ClearCoat : submission.UseCustomPBR ? 0.0f : look ? look->ClearCoat : 0.0f;
        auto                   with  = [&](bool on, const char* define) {
            if (!on) return;
            if (std::shared_ptr<Shader> v = chosen->Variant(define)) chosen = v;
        };
        with(kind == TextureMaterial::kShadingWater, "SE_WATER");
        with(kind == TextureMaterial::kShadingTerrain, "SE_TERRAIN");
        with(kind == TextureMaterial::kShadingFoliage, "SE_FOLIAGE");
        with(coat > 0.0f && !unlit_, "SE_COAT");
        with(look && look->Baked && !unlit_, "SE_BAKED");
        with(unlit_, "SE_UNLIT");
        with(lightingKept_, "SE_RESOLVE");
        with(glassPass_ >= 5, "SE_GLASS_FACTS");
    }
    // A cluster list: the same program's SE_CLUSTERS variant (ShaderFor).
    if (submission.Cluster >= 0)
        if (std::shared_ptr<Shader> clusters = ClusterVariant(*chosen)) chosen = clusters;
    const std::shared_ptr<Shader> variantShader = chosen != (layeredShader ? layeredShader : cutoutShader ? cutoutShader : shader) ? chosen : nullptr;
    if (variantShader) {
        submission.material->BindOn(*variantShader);
        shader = variantShader;
    } else if (layeredShader) {
        submission.material->BindOn(*layeredShader);
        shader = layeredShader;
    } else if (cutoutShader) {
        submission.material->BindOn(*cutoutShader);
        shader = cutoutShader;
    } else {
        submission.material->Bind();
    }
    if (cutoutShader) BindCutout(*shader, submission, false);
    // The uniforms every draw of this pass shares (the view, the lights, the shadows, the sky, the
    // GI): set at the shader's first draw of the pass, kept by its program after. Their maps and
    // buffers are bound at every draw (the material's draws bind other units in between).
    const bool pass = shader->PassStamp() != passStamp_;
    if (pass) shader->SetPassStamp(passStamp_);
    shader->setFloat("uGlass", submission.textureMaterial ? submission.textureMaterial->Glass : 0.0f);
    shader->setFloat("uGlassDirt", submission.textureMaterial ? submission.textureMaterial->GlassDirt : 0.0f);
    shader->setInt("uGlassBehindOn", glassBehindOn_ ? 1 : 0);
    shader->setVec3("uGlassTint", submission.textureMaterial ? submission.textureMaterial->GlassTint : glm::vec3(1.0f));
    shader->setInt("uGlassPass", glassPass_);
    shader->setInt("uGlassSolid", submission.textureMaterial && submission.textureMaterial->GlassSolid ? 1 : 0);
    {
        const int shading = submission.textureMaterial ? submission.textureMaterial->Shading : 0;
        shader->setInt("uShading", shading);
        if (shading != 0) {
            for (int i = 0; i < 6; ++i) shader->setVec4(kShadingParamNames[i], submission.textureMaterial->ShadingParams[i]);
            shader->setFloat("uShadingTime", shadingTime_);
        }
        // Water's swells (or none).
        if (shading == TextureMaterial::kShadingWater && submission.textureMaterial->Ocean) submission.textureMaterial->Ocean->Apply(*shader);
        else if (shading == TextureMaterial::kShadingWater) OceanSurface::Off(*shader);
        // The shading's own map over the ground plan (unit 21) and its tiling detail (unit 22).
        const uint32_t map    = shading != 0 ? submission.textureMaterial->ShadingMap : 0;
        const uint32_t detail = shading != 0 ? submission.textureMaterial->ShadingDetail : 0;
        shader->setInt("uHasShadingMap", map != 0 ? 1 : 0);
        shader->setInt("uHasShadingDetail", detail != 0 ? 1 : 0);
        if (map != 0) {
            shader->setVec4("uShadingMapRect", submission.textureMaterial->ShadingMapRect);
            glActiveTexture(GL_TEXTURE21);
            glBindTexture(GL_TEXTURE_2D, map);
        }
        if (detail != 0) {
            shader->setFloat("uShadingDetailScale", submission.textureMaterial->ShadingDetailScale);
            glActiveTexture(GL_TEXTURE22);
            glBindTexture(GL_TEXTURE_2D, detail);
        }
        // A layered material's textures, in two arrays, and its rules.
        const bool layered = layeredShader != nullptr;
        shader->setInt("uHasLayers", layered ? 1 : 0);
        if (layered) submission.textureMaterial->Layers->Apply(*shader, submission.textureMaterial->LayersDebug);
        if (map != 0 || detail != 0 || layered) glActiveTexture(GL_TEXTURE0);
    }

    shader->setMat4("uModel", submission.Transform);
    shader->setFloat("uReceiveShadows", submission.ReceiveShadows ? 1.0f : 0.0f);
    BindLightingExtras(*shader, pass);
    if (pass) {
        shader->setMat4("uView", sceneData_.ViewMatrix);
        shader->setMat4("uProj", sceneData_.ProjectionMatrix);
        shader->setVec3("uLightDirection", -sceneData_.directional_light.Direction);
        shader->setVec3("uLightColor", sceneData_.directional_light.Color);
        shader->setFloat("uLightIntensity", sceneData_.directional_light.Active
                                                ? sceneData_.directional_light.Intensity
                                                : 0.0f);
        shader->setFloat("uAmbientStrength", sceneData_.AmbientStrength);
        shader->setMat4("uLightSpaceMatrix", sceneData_.LightSpaceMatrix);
        shader->setInt("uShadowMap", 0);
        shader->setInt("uWaveFloor", 32);  // (the swells' floor: read by the vertex shader, OceanSurface)
        // Every sampler keeps a unit of its own whether or not its feature is on. Samplers of
        // different types left on the same unit (they all start on 0) make the draw call
        // invalid, and the object is silently not drawn: with cascades off, or with no IBL
        // cubemaps, the whole scene disappeared.
        shader->setInt("uIrradianceMap", 9);
        shader->setInt("uPrefilteredMap", 10);
        shader->setInt("uDfgLut", 11);
        shader->setInt("uShadowCascades", 12);
        shader->setFloat(
            "uShadowsEnabled",
            sceneData_.ShadowsEnabled && sceneData_.directional_light.Active ? 1.0f : 0.0f);
        shader->setFloat("uAOStrength", sceneData_.AOStrength);
        shader->setFloat("uAORadius", sceneData_.AORadius);
        shader->setInt("uDebugMode", debugMode_);
    }

    // Bind SSAO texture if available
    // (Where the screen probes make their short range AO, it stands in for the SSAO, as Lumen's does.)
    const bool probeAo = screenProbeReady_ && screenProbes_ && screenProbes_->Config().ShortRangeAO;
    if (ssaoTexture_ != 0 && !probeAo) {
        // Unit 13: 11 belongs to the DFG lookup table, which is bound later and would
        // be read as if it were the ambient occlusion.
        glActiveTexture(GL_TEXTURE13);
        glBindTexture(GL_TEXTURE_2D, ssaoTexture_);
        if (pass) {
            shader->setInt("uSSAOTexture", 13);
            shader->setInt("uHasSSAO", 1);
            shader->setVec2("uScreenSize", glm::vec2(screenWidth_, screenHeight_));
        }
    } else if (pass) {
        shader->setInt("uHasSSAO", 0);
    }

    // Bind PBR texture uniforms if TextureMaterial is present
    auto texMat = submission.textureMaterial;
    shader->setVec3("uTintCut", texMat ? glm::vec3(1.0f) - texMat->Tint : glm::vec3(0.0f));
    if (texMat) {
        BindSurfaceMaps(*shader, *texMat);

        // PBR material parameters from TextureMaterial
        shader->setVec4("uBaseColor", texMat->BaseColor);
        shader->setFloat("uReflectance", 0.5f);
        shader->setVec3("uEmissiveColor", texMat->EmissiveColor);
        shader->setFloat("uEmissiveFactor", preExposure_);
        shader->setFloat("uShininess", texMat->Shininess);
    } else {
        // Default values when no TextureMaterial
        shader->setInt("uHasAlbedo", 0);
        shader->setInt("uHasNormal", 0);
        shader->setInt("uHasSpecular", 0);
        shader->setInt("uHasAO", 0);
        shader->setInt("uHasMetallic", 0);
        shader->setInt("uHasRoughness", 0);
        shader->setInt("uHasEmissive", 0);
        shader->setInt("uHasMetallicRoughness", 0);
        shader->setVec4("uBaseColor", glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
        shader->setFloat("uMetallicFactor", 0.0f);
        shader->setFloat("uRoughnessFactor", 0.5f);
        shader->setFloat("uReflectance", 0.5f);
        shader->setFloat("uAOFactor", 1.0f);
        shader->setVec3("uEmissiveColor", glm::vec3(0.0f));
        shader->setFloat("uEmissiveFactor", 0.0f);
        shader->setFloat("uNormalScale", 1.0f);
        shader->setFloat("uShininess", 32.0f);
    }

    // The baked light of the mesh's place, where its material has one (units 46 and 47, baked_light.glsl).
    if (texMat && texMat->Baked) {
        const BakedLight& baked = *texMat->Baked;
        glActiveTexture(GL_TEXTURE0 + 46);
        glBindTexture(GL_TEXTURE_2D, baked.Map);
        glActiveTexture(GL_TEXTURE0 + 47);
        glBindTexture(GL_TEXTURE_2D_ARRAY, baked.Lean);
        glActiveTexture(GL_TEXTURE0);
        shader->setInt("uBakedKind", static_cast<int>(baked.Kind));
        shader->setInt("uBakedCubic", baked.Cubic ? 1 : 0);
        shader->setInt("uBakedHoldsAll", baked.HoldsSunAndLamps ? 1 : 0);
        shader->setInt("uBakedReflections", baked.Reflections ? 1 : 0);
        shader->setFloat("uBakedScaleUp", preExposure_);
    }

    // Apply global material override if set (for PBR testing)
    if (globalMaterialOverride_) {
        // Reset texture flags to force shader to use uniform values
        shader->setInt("uHasAlbedo", 0);
        shader->setInt("uHasNormal", 0);
        shader->setInt("uHasMetallic", 0);
        shader->setInt("uHasRoughness", 0);
        shader->setInt("uHasAO", 0);
        shader->setInt("uHasEmissive", 0);
        shader->setInt("uHasMetallicRoughness", 0);

        // Apply override values
        shader->setVec4("uBaseColor", globalMaterialOverride_->BaseColor);
        shader->setFloat("uMetallicFactor", globalMaterialOverride_->Metallic);
        shader->setFloat("uRoughnessFactor", globalMaterialOverride_->Roughness);
        shader->setFloat("uReflectance", globalMaterialOverride_->Reflectance);
        shader->setFloat("uAOFactor", globalMaterialOverride_->AO);
        shader->setVec3("uEmissiveColor", globalMaterialOverride_->EmissiveColor);
        shader->setFloat("uEmissiveFactor", globalMaterialOverride_->EmissiveFactor * preExposure_);
        shader->setFloat("uNormalScale", globalMaterialOverride_->NormalScale);
        // Advanced PBR
        shader->setFloat("uClearCoat", globalMaterialOverride_->ClearCoat);
        shader->setFloat("uClearCoatRoughness", globalMaterialOverride_->ClearCoatRoughness);
        shader->setFloat("uAnisotropy", globalMaterialOverride_->Anisotropy);
        shader->setVec3("uAnisotropyDirection", globalMaterialOverride_->AnisotropyDirection);
        shader->setVec3("uSheenColor", globalMaterialOverride_->SheenColor);
        shader->setFloat("uSheenRoughness", globalMaterialOverride_->SheenRoughness);
        shader->setVec3("uSubsurfaceColor", globalMaterialOverride_->SubsurfaceColor);
        shader->setFloat("uSubsurfacePower", globalMaterialOverride_->SubsurfacePower);
        shader->setFloat("uThickness", globalMaterialOverride_->Thickness);
        shader->setFloat("uTransmission", globalMaterialOverride_->Transmission);
        shader->setFloat("uIOR", globalMaterialOverride_->IOR);
    } else if (submission.UseCustomPBR) {
        // Per-object PBR override from Material Editor assignment
        shader->setInt("uHasAlbedo", 0);
        shader->setInt("uHasNormal", 0);
        shader->setInt("uHasMetallic", 0);
        shader->setInt("uHasRoughness", 0);
        shader->setInt("uHasAO", 0);
        shader->setInt("uHasEmissive", 0);
        shader->setInt("uHasMetallicRoughness", 0);

        shader->setVec4("uBaseColor", submission.BaseColor);
        shader->setFloat("uMetallicFactor", submission.Metallic);
        shader->setFloat("uRoughnessFactor", submission.Roughness);
        shader->setFloat("uReflectance", submission.Reflectance);
        shader->setFloat("uAOFactor", submission.AO);
        shader->setVec3("uEmissiveColor", submission.EmissiveColor);
        shader->setFloat("uEmissiveFactor", submission.EmissiveFactor * preExposure_);
        shader->setFloat("uNormalScale", 1.0f);

        // Default advanced PBR for per-object
        shader->setFloat("uClearCoat", 0.0f);
        shader->setFloat("uClearCoatRoughness", 0.0f);
        shader->setFloat("uAnisotropy", 0.0f);
        shader->setVec3("uAnisotropyDirection", glm::vec3(1.0f, 0.0f, 0.0f));
        shader->setVec3("uSheenColor", glm::vec3(0.0f));
        shader->setFloat("uSheenRoughness", 0.0f);
        shader->setVec3("uSubsurfaceColor", glm::vec3(0.0f));
        shader->setFloat("uSubsurfacePower", 0.0f);
        shader->setFloat("uThickness", 0.0f);
        shader->setFloat("uTransmission", 0.0f);
        shader->setFloat("uIOR", 1.5f);
    } else {
        // The material's own, or none of it
        shader->setFloat("uReflectance", texMat ? texMat->Reflectance : 0.5f);
        shader->setFloat("uClearCoat", texMat ? texMat->ClearCoat : 0.0f);
        shader->setFloat("uClearCoatRoughness", texMat ? texMat->ClearCoatRoughness : 0.0f);
        shader->setFloat("uAnisotropy", texMat ? texMat->Anisotropy : 0.0f);
        shader->setVec3("uAnisotropyDirection", glm::vec3(1.0f, 0.0f, 0.0f));
        shader->setVec3("uSheenColor", texMat ? texMat->SheenColor : glm::vec3(0.0f));
        shader->setFloat("uSheenRoughness", texMat ? texMat->SheenRoughness : 0.0f);
        shader->setVec3("uSubsurfaceColor", glm::vec3(0.0f));
        shader->setFloat("uSubsurfacePower", 0.0f);
        shader->setFloat("uThickness", 0.0f);
        shader->setFloat("uTransmission", 0.0f);
        shader->setFloat("uIOR", 1.5f);
    }

    // Bind IBL/environment lighting data
    if (pass) {
        shader->setVec3Array("uSH", iblData_.SphericalHarmonics, 9);
        shader->setFloat("uIBLIntensity", iblData_.Intensity);
        shader->setVec3("uSkyColor", iblData_.SkyColor);
        shader->setVec3("uGroundColor", iblData_.GroundColor);
    }

    // Bind HDR IBL cubemaps if available
    if (iblData_.HasCubemaps()) {
        if (pass) {
            shader->setInt("uHasIBLCubemaps", 1);
            shader->setFloat("uMaxPrefilteredLod", static_cast<float>(iblData_.PrefilteredMipLevels - 1));
        }

        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_CUBE_MAP, iblData_.IrradianceCubemap);

        glActiveTexture(GL_TEXTURE10);
        glBindTexture(GL_TEXTURE_CUBE_MAP, iblData_.PrefilteredCubemap);

        glActiveTexture(GL_TEXTURE11);
        glBindTexture(GL_TEXTURE_2D, iblData_.DfgLut);
    } else if (pass) {
        shader->setInt("uHasIBLCubemaps", 0);
    }

    // Bind Radiance Cascades GI texture if available
    int hasGI = 0, giFull = 0;
    float giIntensity = 1.0f;
    if (screenProbeReady_ && screenProbes_) {
        glActiveTexture(GL_TEXTURE8);
        glBindTexture(GL_TEXTURE_2D, probeGiTexture_);
        glActiveTexture(GL_TEXTURE0 + 37);
        glBindTexture(GL_TEXTURE_2D, probeGiSpecTexture_);
        glActiveTexture(GL_TEXTURE8);
        if (pass) shader->setInt("uGIMap", 8);
        if (pass) shader->setInt("uGISpecMap", 37);
        hasGI = 1, giFull = 1;
            giIntensity = screenProbeIntensity_;
    } else if (radianceCascades_ && radianceCascades_->IsEnabled()) {
        uint32_t giTex = radianceCascades_->GetRadianceTexture();
        if (giTex != 0) {
            glActiveTexture(GL_TEXTURE8);
            glBindTexture(GL_TEXTURE_2D, giTex);
            if (pass) shader->setInt("uGIMap", 8);
            hasGI = 1;
        }
    } else if (sparseRC_ && sparseRC_->IsEnabled()) {
        uint32_t giTex = sparseRC_->GetRadianceTexture();
        if (giTex != 0) {
            glActiveTexture(GL_TEXTURE8);
            glBindTexture(GL_TEXTURE_2D, giTex);
            if (pass) shader->setInt("uGIMap", 8);
            hasGI = 1;
            giIntensity = sparseRC_->GetConfig().GIIntensity;
        }
    } else if (ssgiReady_ && ssgiPass_) {
        uint32_t giTex = ssgiPass_->GetRadianceTexture();
        if (giTex != 0) {
            glActiveTexture(GL_TEXTURE8);
            glBindTexture(GL_TEXTURE_2D, giTex);
            if (pass) shader->setInt("uGIMap", 8);
            hasGI = 1;
            giIntensity = 1.0f;  // (the pass's Intensity is in the texture already)
        }
    }
    if (pass) shader->setInt("uHasGI", hasGI);
    if (pass) shader->setInt("uGIFull", giFull);
    if (pass) shader->setFloat("uGIIntensity", giIntensity);

    // Bind Cascaded Shadow Maps if available
    static int csmBindLogCount = 0;
    if (csmEnabled_ && csm_ && csm_->IsInitialized()) {
        glActiveTexture(GL_TEXTURE12);
        glBindTexture(GL_TEXTURE_2D_ARRAY, csm_->GetTextureArray());
        if (pass) {
            shader->setInt("uUseCSM", 1);
            shader->setInt("uCascadeCount", CASCADE_COUNT);
            shader->setInt("uShadowCascades", 12);
            // Cascade matrices and split depths (using pre-computed names)
            SendCascades(*shader);
            shader->setInt("uVisualizeCascades", visualizeCascades_ ? 1 : 0);
        }
    } else if (pass) {
        shader->setInt("uUseCSM", 0);
        shader->setInt("uVisualizeCascades", 0);
    }
    BindGlassShadow(*shader);

    // HDR exposure control
    if (pass) shader->setFloat("uExposure", sceneData_.Exposure);

    if (lightingKept_) DrawKeptLight(*shader);
    if (!submission.vertex_array) return;
    const bool      twoSided = cutoutShader && submission.textureMaterial && submission.textureMaterial->TwoSided;
    const GLboolean culled   = twoSided && glIsEnabled(GL_CULL_FACE);
    if (culled) glDisable(GL_CULL_FACE);
    // Laid into the depth already: shaded where it is the nearest, the depth left as it is. (From
    // the G-buffer: everything seen that is not glass, as RenderGBufferPass draws it.)
    const bool prepassed = (cutoutPrepassDone_ && Prepassed(submission)) || (depthReused_ && submission.Seen && !IsGlass(submission));
    GLint      depthFunc = GL_LESS;
    if (prepassed) glGetIntegerv(GL_DEPTH_FUNC, &depthFunc), glDepthFunc(GL_LEQUAL), glDepthMask(GL_FALSE);
    DrawGeometry(*shader, submission, &CameraBatches());
    if (prepassed) glDepthFunc(static_cast<GLenum>(depthFunc)), glDepthMask(GL_TRUE);
    if (culled) glEnable(GL_CULL_FACE);

    const uint32_t copies = submission.Batch < 0 ? 1u : CameraBatches().runs[static_cast<size_t>(submission.Batch)].count;
    stats_.VisibleObjects += copies;
    stats_.DrawCalls++;
    stats_.TriangleCount += submission.vertex_array->GetIndexBuffer()->GetCount() / 3 * copies;
}

// The G-buffer's depth into the bound target's, the nearer kept (SetDepthFromGBuffer). Only when
// the G-buffer holds exactly what the scene pass will draw, at its size: drawn this frame, its
// cut-outs with their holes.
bool SceneRenderer::CopyGBufferDepth() {
    if (!depthFromGBuffer_ || !gbufferDrawn_ || !gbuffer_ || !gbuffer_->IsInitialized()) return false;
    if (!gbufferShader_ || !gbufferShader_->Variant("SE_CUTOUT")) return false;
    GLint view[4];
    glGetIntegerv(GL_VIEWPORT, view);
    if (view[0] != 0 || view[1] != 0 || view[2] != gbuffer_->GetWidth() || view[3] != gbuffer_->GetHeight()) return false;
    if (!depthCopyShader_) {
        depthCopyShader_ = std::make_shared<Shader>(kDepthCopyVertexSource, kDepthCopyFragmentSource);
        depthCopyShader_->SetLabel("depth copy");
        glGenVertexArrays(1, &depthCopyVao_);
    }
    GLboolean colour[4];
    glGetBooleanv(GL_COLOR_WRITEMASK, colour);
    GLint depthFunc = GL_LESS;
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    const GLboolean culled = glIsEnabled(GL_CULL_FACE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    if (culled) glDisable(GL_CULL_FACE);
    depthCopyShader_->bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, gbuffer_->GetDepthTexture());
    depthCopyShader_->setInt("uDepth", 0);
    glBindVertexArray(depthCopyVao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    if (culled) glEnable(GL_CULL_FACE);
    glDepthFunc(static_cast<GLenum>(depthFunc));
    glColorMask(colour[0], colour[1], colour[2], colour[3]);
    return true;
}

void SceneRenderer::RenderScenePass() {
    ++passStamp_;

    glActiveTexture(GL_TEXTURE0);
    if (sceneData_.ShadowsEnabled && sceneData_.ShadowDepthTexture) {
        glBindTexture(GL_TEXTURE_2D, sceneData_.ShadowDepthTexture);
    } else {
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    occlusionCuller_.SetViewProjection(sceneData_.view_projection_matrix);
    occlusionCuller_.BeginFrame();
    occlusionCuller_.ResetStats();

    // Separate into occluders (large) and occludees (small)
    std::vector<const Submission*> occluders;
    std::vector<const Submission*> occludees;
    const float                    kOccluderThreshold = 5.0f;

    glassQueue_.clear();
    // The whole depth from the G-buffer, if it was drawn this frame (SetDepthFromGBuffer).
    const bool        depthReused = CopyGBufferDepth();
    const Submission* kept        = nullptr;
    if (!depthReused && clusters_) clusters_->SceneNeedsAll();
    Frustum frustumView;
    frustumView.ExtractPlanes(sceneData_.view_projection_matrix);
    for (const auto& submission : sceneData_.Submissions) {
        if (!submission.vertex_array || !submission.material || !submission.Seen) continue;
        if (IsGlass(submission)) {  // drawn last, over everything (RenderGlassPass)
            glassQueue_.push_back(&submission);
            continue;
        }

        stats_.TotalObjects++;

        // Frustum culling first (OffScreen: only what knows its own box).
        if (frustumCullingEnabled_ && OffScreen(submission, frustumView)) {
            stats_.FrustumCulled++;
            continue;
        }

        if (depthReused && KeepsSurface(submission)) {  // (lit once a pixel, LightKeptSurfaces)
            if (!kept) kept = &submission;
            continue;
        }

        if (submission.BoundingRadius > kOccluderThreshold) {
            occluders.push_back(&submission);
        } else {
            occludees.push_back(&submission);
        }
    }

    // What is cut out, into the depth alone first (the G-buffer's cut-out shader: the same place,
    // the same holes, the same hand-overs), then shaded where it is the nearest (DrawSubmission).
    // Not needed where the G-buffer's depth was taken.
    cutoutPrepassDone_ = false;
    depthReused_       = depthReused;
    giMarks_.Mark("scene: depth");
    stats_.DepthReused = depthReused_ ? 1 : 0;
    std::shared_ptr<Shader> pre = cutoutPrepass_ && !unlit_ && !depthReused_ && gbufferShader_ ? gbufferShader_->Variant("SE_CUTOUT") : nullptr;
    if (pre && std::any_of(sceneData_.Submissions.begin(), sceneData_.Submissions.end(), [](const Submission& s) { return Prepassed(s); })) {
        SE_PROFILE_GPU_COLOR("CutoutDepth", ProfilerColors::Carrot);
        prepassSpan_.Begin(stats_.PrepassGpuMs);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        const GLboolean culled = glIsEnabled(GL_CULL_FACE);
        Shader*         bound  = nullptr;
        for (const auto& submission : sceneData_.Submissions) {
            if (!Prepassed(submission)) continue;
            Shader& shader = ShaderFor(*pre, submission);
            if (&shader != bound) {
                shader.bind();
                shader.setMat4("uView", sceneData_.ViewMatrix);
                shader.setMat4("uProj", sceneData_.ProjectionMatrix);
                OceanSurface::Off(shader);
                bound = &shader;
            }
            BindCutout(shader, submission, true);
            const bool twoSided = submission.textureMaterial && submission.textureMaterial->TwoSided;
            if (twoSided && culled) glDisable(GL_CULL_FACE);
            DrawGeometry(shader, submission, &CameraBatches());
            if (twoSided && culled) glEnable(GL_CULL_FACE);
        }
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        prepassSpan_.End();
        cutoutPrepassDone_ = true;
    }

    // Lambda to render a single object
    auto renderObject = [this](const Submission& submission) { DrawSubmission(submission); };

    // PHASE 1: Render all OCCLUDERS first to fill depth buffer
    for (const auto* submission : occluders) { renderObject(*submission); }

    giMarks_.Mark("scene: large");
    if (kept) LightKeptSurfaces(*kept), giMarks_.Mark("scene: kept");

    // PHASE 2: Test occludee bounding boxes against depth buffer filled by occluders
    // (With the eye inside its box a thing is taken as seen: the box's faces are turned away from there.)
    const Vector3 eye(glm::inverse(sceneData_.ViewMatrix)[3]);
    const auto    within = [&](const Submission& s) { return glm::all(glm::lessThan(glm::abs(eye - s.Center), Vector3(s.BoundingRadius + 0.2f))); };
    if (occlusionCullingEnabled_ && occlusionCuller_.IsEnabled()) {
        for (const auto* submission : occludees) {
            if (within(*submission)) continue;
            occlusionCuller_.BeginQuery(submission->ObjectId);
            occlusionCuller_.RenderBoundingBox(submission->Center,
                                               Vector3(submission->BoundingRadius));
            occlusionCuller_.EndQuery();
        }

        // Collect results immediately (blocking) to use this frame
        occlusionCuller_.CollectResults();
    }

    // PHASE 3: Render occludees that passed the visibility test
    for (const auto* submission : occludees) {
        if (occlusionCullingEnabled_ && occlusionCuller_.IsEnabled()) {
            if (!within(*submission) && !occlusionCuller_.WasVisibleLastFrame(submission->ObjectId)) {
                stats_.OcclusionCulled++;
                continue;  // Skip - occluded by occluders
            }
        }
        renderObject(*submission);
    }

    // PHASE 4: Render instanced batches (no culling - already handled by RenderSystem)
    for (const auto& instanced : instancedSubmissions_) {
        if (!instanced.instancedMesh || !instanced.material) continue;

        uint32_t instanceCount = instanced.instancedMesh->GetInstanceCount();
        if (instanceCount == 0) continue;

        const std::shared_ptr<Shader> shader = UnlitOr(instanced.material->GetShader());
        if (!shader) continue;
        instanced.material->BindOn(*shader);

        // Set uniforms (same as normal rendering, but no uModel - that comes from instance buffer)
        shader->setMat4("uView", sceneData_.ViewMatrix);
        shader->setMat4("uProj", sceneData_.ProjectionMatrix);
        BindLightingExtras(*shader);
        shader->setVec3("uLightDirection", -sceneData_.directional_light.Direction);
        shader->setVec3("uLightColor", sceneData_.directional_light.Color);
        shader->setFloat("uLightIntensity", sceneData_.directional_light.Active
                                                ? sceneData_.directional_light.Intensity
                                                : 0.0f);
        shader->setFloat("uAmbientStrength", sceneData_.AmbientStrength);
        shader->setMat4("uLightSpaceMatrix", sceneData_.LightSpaceMatrix);
        shader->setInt("uShadowMap", 0);
        // Every sampler keeps a unit of its own whether or not its feature is on. Samplers of
        // different types left on the same unit (they all start on 0) make the draw call
        // invalid, and the object is silently not drawn: with cascades off, or with no IBL
        // cubemaps, the whole scene disappeared.
        shader->setInt("uIrradianceMap", 9);
        shader->setInt("uPrefilteredMap", 10);
        shader->setInt("uDfgLut", 11);
        shader->setInt("uShadowCascades", 12);
        shader->setFloat("uReceiveShadows", instanced.receiveShadows ? 1.0f : 0.0f);
        shader->setVec3("uInstanceEmission", instanced.EmissiveColor * instanced.EmissiveFactor * preExposure_);
        shader->setFloat(
            "uShadowsEnabled",
            sceneData_.ShadowsEnabled && sceneData_.directional_light.Active ? 1.0f : 0.0f);
        shader->setFloat("uAOStrength", sceneData_.AOStrength);
        shader->setFloat("uAORadius", sceneData_.AORadius);
        shader->setInt("uDebugMode", debugMode_);
        
        // Bind SSAO texture if available
        const bool probeAo = screenProbeReady_ && screenProbes_ && screenProbes_->Config().ShortRangeAO;
        if (ssaoTexture_ != 0 && !probeAo) {
            // Unit 13: 11 belongs to the DFG lookup table, which is bound later and would
            // be read as if it were the ambient occlusion.
            glActiveTexture(GL_TEXTURE13);
            glBindTexture(GL_TEXTURE_2D, ssaoTexture_);
            shader->setInt("uSSAOTexture", 13);
            shader->setInt("uHasSSAO", 1);
            shader->setVec2("uScreenSize", glm::vec2(screenWidth_, screenHeight_));
        } else {
            shader->setInt("uHasSSAO", 0);
        }
        
        // Apply global material override if set (for PBR testing)
        if (globalMaterialOverride_) {
            shader->setInt("uUseBaseColorOverride", 1);
            shader->setVec4("uBaseColor", globalMaterialOverride_->BaseColor);
            shader->setFloat("uMetallicFactor", globalMaterialOverride_->Metallic);
            shader->setFloat("uRoughnessFactor", globalMaterialOverride_->Roughness);
            shader->setFloat("uReflectance", globalMaterialOverride_->Reflectance);
            shader->setFloat("uClearCoat", globalMaterialOverride_->ClearCoat);
            shader->setFloat("uClearCoatRoughness", globalMaterialOverride_->ClearCoatRoughness);
            shader->setFloat("uAnisotropy", globalMaterialOverride_->Anisotropy);
            shader->setVec3("uSheenColor", globalMaterialOverride_->SheenColor);
            shader->setFloat("uSheenRoughness", globalMaterialOverride_->SheenRoughness);
        } else {
            // Set default PBR values when no global override
            shader->setInt("uUseBaseColorOverride", 0);
            shader->setVec4("uBaseColor", glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
            shader->setFloat("uMetallicFactor", 0.0f);
            shader->setFloat("uRoughnessFactor", 0.9f);  // Nearly matte surfaces by default
            shader->setFloat("uReflectance", 0.5f);
            shader->setFloat("uClearCoat", 0.0f);
            shader->setFloat("uClearCoatRoughness", 0.0f);
            shader->setFloat("uAnisotropy", 0.0f);
            shader->setVec3("uSheenColor", glm::vec3(0.0f));
            shader->setFloat("uSheenRoughness", 0.0f);
        }
        
        // IBL for instanced
        shader->setVec3Array("uSH", iblData_.SphericalHarmonics, 9);
        shader->setFloat("uIBLIntensity", iblData_.Intensity);
        shader->setVec3("uSkyColor", iblData_.SkyColor);
        shader->setVec3("uGroundColor", iblData_.GroundColor);
        shader->setFloat("uExposure", sceneData_.Exposure);
        
        // Bind HDR IBL cubemaps if available
        if (iblData_.HasCubemaps()) {
            shader->setInt("uHasIBLCubemaps", 1);
            shader->setFloat("uMaxPrefilteredLod", static_cast<float>(iblData_.PrefilteredMipLevels - 1));
            
            glActiveTexture(GL_TEXTURE9);
            glBindTexture(GL_TEXTURE_CUBE_MAP, iblData_.IrradianceCubemap);
            shader->setInt("uIrradianceMap", 9);
            
            glActiveTexture(GL_TEXTURE10);
            glBindTexture(GL_TEXTURE_CUBE_MAP, iblData_.PrefilteredCubemap);
            shader->setInt("uPrefilteredMap", 10);
            
            glActiveTexture(GL_TEXTURE11);
            glBindTexture(GL_TEXTURE_2D, iblData_.DfgLut);
            shader->setInt("uDfgLut", 11);
        } else {
            shader->setInt("uHasIBLCubemaps", 0);
        }
        
        // Bind Cascaded Shadow Maps if available (instanced)
        if (csmEnabled_ && csm_ && csm_->IsInitialized()) {
            shader->setInt("uUseCSM", 1);
            shader->setInt("uCascadeCount", CASCADE_COUNT);
            
            glActiveTexture(GL_TEXTURE12);
            glBindTexture(GL_TEXTURE_2D_ARRAY, csm_->GetTextureArray());
            shader->setInt("uShadowCascades", 12);
            
            SendCascades(*shader);
        } else {
            shader->setInt("uUseCSM", 0);
        }
        BindGlassShadow(*shader);
        
        // Bind Radiance Cascades GI texture if available
        int hasGI = 0, giFull = 0;
        float giIntensity = 1.0f;
        if (screenProbeReady_ && screenProbes_) {
            glActiveTexture(GL_TEXTURE8);
            glBindTexture(GL_TEXTURE_2D, probeGiTexture_);
            glActiveTexture(GL_TEXTURE0 + 37);
            glBindTexture(GL_TEXTURE_2D, probeGiSpecTexture_);
            glActiveTexture(GL_TEXTURE8);
            shader->setInt("uGIMap", 8);
            shader->setInt("uGISpecMap", 37);
            hasGI = 1, giFull = 1;
            giIntensity = screenProbeIntensity_;
        } else if (radianceCascades_ && radianceCascades_->IsEnabled()) {
            uint32_t giTex = radianceCascades_->GetRadianceTexture();
            if (giTex != 0) {
                glActiveTexture(GL_TEXTURE8);
                glBindTexture(GL_TEXTURE_2D, giTex);
                shader->setInt("uGIMap", 8);
                hasGI = 1;
            }
        } else if (sparseRC_ && sparseRC_->IsEnabled()) {
            uint32_t giTex = sparseRC_->GetRadianceTexture();
            if (giTex != 0) {
                glActiveTexture(GL_TEXTURE8);
                glBindTexture(GL_TEXTURE_2D, giTex);
                shader->setInt("uGIMap", 8);
                hasGI = 1;
                giIntensity = sparseRC_->GetConfig().GIIntensity;
            }
        } else if (ssgiReady_ && ssgiPass_) {
            uint32_t giTex = ssgiPass_->GetRadianceTexture();
            if (giTex != 0) {
                glActiveTexture(GL_TEXTURE8);
                glBindTexture(GL_TEXTURE_2D, giTex);
                shader->setInt("uGIMap", 8);
                hasGI = 1;
                giIntensity = 1.0f;  // (the pass's Intensity is in the texture already)
            }
        }
        shader->setInt("uHasGI", hasGI);
        shader->setInt("uGIFull", giFull);
        shader->setFloat("uGIIntensity", giIntensity);

        // Single draw call for all instances in this batch
        GLint depthFunc = GL_LESS;
        if (depthReused_) glGetIntegerv(GL_DEPTH_FUNC, &depthFunc), glDepthFunc(GL_LEQUAL), glDepthMask(GL_FALSE);
        instanced.instancedMesh->DrawWithoutMaterial();
        if (depthReused_) glDepthFunc(static_cast<GLenum>(depthFunc)), glDepthMask(GL_TRUE);

        stats_.InstancedBatches++;
        stats_.InstancedObjects += instanceCount;
        stats_.DrawCalls++;

        const auto& indexBuffer = instanced.instancedMesh->GetVertexArray()->GetIndexBuffer();
        if (indexBuffer) { stats_.TriangleCount += (indexBuffer->GetCount() / 3) * instanceCount; }
    }

    glBindTexture(GL_TEXTURE_2D, 0);
}

void SceneRenderer::SetRadianceCascadesEnabled(bool enabled) {
    if (radianceCascades_) {
        radianceCascades_->SetEnabled(enabled);
    }
}

bool SceneRenderer::IsRadianceCascadesEnabled() const {
    return radianceCascades_ && radianceCascades_->IsEnabled();
}

RadianceCascadeConfig& SceneRenderer::GetRadianceCascadeConfig() {
    static RadianceCascadeConfig fallback;
    if (radianceCascades_) {
        return const_cast<RadianceCascadeConfig&>(radianceCascades_->GetConfig());
    }
    return fallback;
}

const RadianceCascadeConfig& SceneRenderer::GetRadianceCascadeConfig() const {
    static RadianceCascadeConfig fallback;
    if (radianceCascades_) {
        return radianceCascades_->GetConfig();
    }
    return fallback;
}

void SceneRenderer::SetScreenSize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (screenWidth_ == width && screenHeight_ == height) return;
    
    SE_LOG_INFO("SceneRenderer: SetScreenSize({}x{})", width, height);
    
    screenWidth_ = width;
    screenHeight_ = height;
    
    // Initialize or resize G-Buffer
    if (gbuffer_) {
        if (!gbuffer_->IsInitialized()) {
            gbuffer_->Init(width, height);
        } else {
            gbuffer_->Resize(width, height);
        }
    }
    
    // TODO(GI): Re-enable Radiance Cascades initialization when feature is ready
    // if (radianceCascades_) {
    //     if (!radianceCascades_->IsEnabled() || radianceCascades_->GetRadianceTexture() == 0) {
    //         radianceCascades_->Init(width, height);
    //     } else {
    //         radianceCascades_->Resize(width, height);
    //     }
    // }
    
    // TODO(GI): Re-enable Sparse Radiance Cascades (3D) initialization when feature is ready
    // if (!voxelizer_) {
    //     voxelizer_ = std::make_shared<SceneVoxelizer>();
    //     VoxelGridConfig voxelConfig;
    //     voxelConfig.Resolution = 128;
    //     voxelConfig.WorldSize = 50.0f;
    //     voxelConfig.Center = glm::vec3(0.0f);
    //     voxelizer_->Init(voxelConfig);
    // }
    // 
    // if (!sparseRC_) {
    //     sparseRC_ = std::make_unique<SparseRadianceCascades>();
    //     sparseRC_->Init(width, height, voxelizer_);
    //     sparseRC_->SetEnabled(false);
    // } else {
    //     sparseRC_->Resize(width, height);
    // }
}

void SceneRenderer::SetSparseRCEnabled(bool enabled) {
    // Auto-initialize Sparse RC if trying to enable but not yet created
    if (enabled && !sparseRC_ && screenWidth_ > 0 && screenHeight_ > 0) {
        SE_LOG_INFO("Auto-initializing Sparse RC on enable");
        
        if (!voxelizer_) {
            voxelizer_ = std::make_shared<SceneVoxelizer>();
            VoxelGridConfig voxelConfig;
            voxelConfig.Resolution = 128;
            voxelConfig.WorldSize = 50.0f;
            voxelConfig.Center = glm::vec3(0.0f);
            voxelizer_->Init(voxelConfig);
        }
        
        sparseRC_ = std::make_unique<SparseRadianceCascades>();
        sparseRC_->Init(screenWidth_, screenHeight_, voxelizer_);
    }
    
    if (sparseRC_) {
        sparseRC_->SetEnabled(enabled);
        // When enabling Sparse RC, disable old 2D RC
        if (enabled && radianceCascades_) {
            radianceCascades_->SetEnabled(false);
        }
    }
}


bool SceneRenderer::IsSparseRCEnabled() const {
    return sparseRC_ && sparseRC_->IsEnabled();
}

SparseRCConfig& SceneRenderer::GetSparseRCConfig() {
    static SparseRCConfig fallback;
    if (sparseRC_) {
        return const_cast<SparseRCConfig&>(sparseRC_->GetConfig());
    }
    return fallback;
}

// SSGI (Screen Space Global Illumination) - HBIL
void SceneRenderer::SetSSGIEnabled(bool enabled) {
    if (ssgiPass_) {
        ssgiPass_->SetEnabled(enabled);
        // When enabling SSGI, disable old RC systems
        if (enabled) {
            if (radianceCascades_) radianceCascades_->SetEnabled(false);
            if (sparseRC_) sparseRC_->SetEnabled(false);
        }
        SE_LOG_INFO("SSGI {}", enabled ? "enabled" : "disabled");
    }
}

bool SceneRenderer::IsSSGIEnabled() const {
    return ssgiPass_ && ssgiPass_->IsEnabled();
}

SSGIConfig& SceneRenderer::GetSSGIConfig() {
    static SSGIConfig fallback;
    if (ssgiPass_) {
        return ssgiPass_->GetConfig();
    }
    return fallback;
}

const SSGIConfig& SceneRenderer::GetSSGIConfig() const {
    static SSGIConfig fallback;
    if (ssgiPass_) {
        return ssgiPass_->GetConfig();
    }
    return fallback;
}

void SceneRenderer::InitSkybox() {
    if (skyboxInitialized_) return;
    
    namespace fs = std::filesystem;
    fs::path vertPath = ResolveAsset("assets/shaders/environment/skybox.vert");
    fs::path fragPath = ResolveAsset("assets/shaders/environment/skybox.frag");
    
    if (!fs::exists(vertPath) || !fs::exists(fragPath)) {
        SE_LOG_WARN("[Skybox] Shaders not found, skybox disabled");
        return;
    }
    
    skyboxShader_ = Shader::CreateFromFiles(vertPath, fragPath);
    if (!skyboxShader_) {
        SE_LOG_ERROR("[Skybox] Failed to create shader");
        return;
    }
    
    // Unit cube vertices
    float vertices[] = {
        -1.0f,  1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f, -1.0f, -1.0f,
         1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,  1.0f, -1.0f,
        -1.0f, -1.0f,  1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f, -1.0f,
        -1.0f,  1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,  1.0f,
         1.0f, -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,  1.0f,  1.0f,
         1.0f,  1.0f,  1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f,
        -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,
         1.0f,  1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f,  1.0f,
        -1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f,  1.0f,
         1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f,
        -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,
         1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f
    };
    
    glGenVertexArrays(1, &skyboxVAO_);
    glGenBuffers(1, &skyboxVBO_);
    glBindVertexArray(skyboxVAO_);
    glBindBuffer(GL_ARRAY_BUFFER, skyboxVBO_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
    glBindVertexArray(0);
    
    skyboxInitialized_ = true;
    SE_LOG_INFO("[Skybox] Initialized successfully");
}

// The air's tables for this frame, from where the eye is and where the sun is; and its pass over
// the picture on or off with them. Without the post-process chain there is nothing to draw with.
void SceneRenderer::UpdateAtmosphere() {
    AtmospherePass* air = postProcessPipeline_ ? postProcessPipeline_->GetPass<AtmospherePass>() : nullptr;
    if (!air) return;
    const bool depthThere = gbuffer_ && gbuffer_->IsInitialized() && Lit();
    air->Settings()       = atmosphere_;
    air->SetLightScale(preExposure_);
    if (!atmosphere_.Enabled) {
        air->Settings().Enabled = false;
        air->Update();  // (marks it not ready)
        air->SetEnabled(false);
        return;
    }
    AtmospherePass::Frame& f = air->FrameData();
    f.CameraPos              = sceneData_.CameraPosition;
    f.InvViewProj            = glm::inverse(sceneData_.ProjectionMatrix * sceneData_.ViewMatrix);
    f.InvViewRot             = glm::inverse(sceneData_.ProjectionMatrix * glm::mat4(glm::mat3(sceneData_.ViewMatrix)));
    f.DepthTexture           = depthThere ? gbuffer_->GetDepthTexture() : 0;
    air->Update();
    air->SetEnabled(depthThere && air->Ready());
}

void SceneRenderer::RenderSkybox() {
    if (!skyboxInitialized_ || !iblData_.HasCubemaps()) return;
    
    // Render skybox last with depth test but no depth write
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    
    skyboxShader_->bind();
    skyboxShader_->setMat4("uProjection", sceneData_.ProjectionMatrix);
    skyboxShader_->setMat4("uView", sceneData_.ViewMatrix);
    skyboxShader_->setFloat("uExposure", sceneData_.Exposure);
    // In the shader each of these is "as the panorama was taken" at 0 (what a uniform nobody
    // set holds).
    skyboxShader_->setFloat("uSkyDim", 1.0f - iblData_.SkyIntensity);
    skyboxShader_->setFloat("uSkyOpen", iblData_.SkyOpen);
    skyboxShader_->setVec3("uSkyZenith", iblData_.SkyZenith);
    skyboxShader_->setVec3("uSkyHorizon", iblData_.SkyHorizon);
    skyboxShader_->setVec3("uSkyBelow", iblData_.SkyBelow);
    // With the post-process chain the sky is written as light, like everything else, and exposed
    // and tone mapped once, by that chain (it used to be tone mapped here and again there).
    skyboxShader_->setFloat("uSkyLinear", postProcessEnabled_ && hdrFBO_ != 0 ? 1.0f : 0.0f);
    skyboxShader_->setVec3("uSunToward", -sceneData_.directional_light.Direction);
    skyboxShader_->setVec3("uSunLight", sceneData_.directional_light.Active ? sceneData_.directional_light.Color * sceneData_.directional_light.Intensity : Vector3(0.0f));
    skyboxShader_->setFloat("uStars", iblData_.SkyOpen > 0.0f ? stars_ * preExposure_ : 0.0f);
    // The air's own sky, when it was made this frame (texture units 1..3).
    const AtmospherePass* air = postProcessPipeline_ ? postProcessPipeline_->GetPass<AtmospherePass>() : nullptr;
    const bool            atm = air && atmosphere_.Enabled && air->Ready();
    if (atm) {
        air->BindSky(*skyboxShader_, 1);
        skyboxShader_->setFloat("uStars", stars_ * preExposure_);
    } else {
        skyboxShader_->setInt("uAtmOn", 0);
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP, iblData_.EnvironmentCubemap);  // Use original HDR env for skybox
    skyboxShader_->setInt("uSkybox", 0);
    
    glBindVertexArray(skyboxVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 36);
    glBindVertexArray(0);
    if (atm) {
        for (int u = 1; u <= 3; ++u) {
            glActiveTexture(GL_TEXTURE0 + u);
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        glActiveTexture(GL_TEXTURE0);
    }
    
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
}

void SceneRenderer::PrepareSunCache() {
    sunItemsWere_.swap(sunItems_);
    sunItems_.clear();
    sunChanged_.clear();
    sunUnbounded_ = false;
    auto add = [](uint64_t h, const void* p, size_t bytes) {
        const auto* w = static_cast<const uint32_t*>(p);
        for (size_t k = 0; k < bytes / 4; ++k) {
            h ^= w[k];
            h *= 0x100000001B3ull;
            h ^= h >> 29;
        }
        return h;
    };
    for (const auto& s : sceneData_.Submissions) {
        if (!s.CastsShadows || !s.vertex_array || !StaysPut(s) || PassesSun(s)) continue;
        const void* what[3] = {s.vertex_array.get(), s.material.get(), s.textureMaterial.get()};
        const float cut     = s.textureMaterial ? s.textureMaterial->AlphaCutoff : 0.0f;
        uint64_t    base    = add(0xCBF29CE484222325ull, what, sizeof what);
        base                = add(base, &cut, sizeof cut);
        if (s.Batch < 0) {
            uint64_t key = add(base, &s.Transform, sizeof s.Transform);
            key          = add(key, &s.LodFade, sizeof s.LodFade);
            sunItems_.push_back({key, s.BoundsKnown ? glm::vec4(s.Center, s.BoundingRadius) : glm::vec4(0.0f, 0.0f, 0.0f, -1.0f)});
            continue;
        }
        const BatchRun& run = batches_[static_cast<size_t>(s.Batch)];
        if (!run.casts) continue;
        for (uint32_t k = run.first; k < run.first + run.count; ++k) {
            // (An impostor's picture for the eye, [1][3] and [2][3], changes as the eye sways; the
            // shadows' shaders read only the fade, [0][3]: the forest's cascades were drawn again
            // every frame for it.)
            glm::mat4 m = batchTransforms_[k];
            m[1][3] = m[2][3] = 0.0f;
            sunItems_.push_back({add(base, &m, sizeof m), batchSpheres_[k]});
        }
    }
    if (clusters_ && clusters_->KeepsStill()) {
        static thread_local std::vector<ClusterRenderer::StillCopy> still;
        clusters_->StillCopies(still);
        for (const ClusterRenderer::StillCopy& c : still) {
            const uint64_t key = add(add(0xCBF29CE484222325ull, &c.mesh, sizeof c.mesh), &c.cascades, sizeof c.cascades);
            sunItems_.push_back({add(key, &c.world, sizeof c.world), c.sphere});
        }
    }
    std::sort(sunItems_.begin(), sunItems_.end(), [](const SunCacheItem& a, const SunCacheItem& b) { return a.key < b.key; });
    // What is in one list and not the other (each key as often as it is in each).
    size_t a = 0, b = 0;
    auto   changed = [&](const SunCacheItem& it) {
        sunChanged_.push_back(it.sphere);
        sunUnbounded_ = sunUnbounded_ || it.sphere.w < 0.0f;
    };
    while (a < sunItems_.size() || b < sunItemsWere_.size()) {
        if (b == sunItemsWere_.size() || (a < sunItems_.size() && sunItems_[a].key < sunItemsWere_[b].key)) changed(sunItems_[a++]);
        else if (a == sunItems_.size() || sunItemsWere_[b].key < sunItems_[a].key) changed(sunItemsWere_[b++]);
        else ++a, ++b;
    }
}

// The clusters of one of the sun's cascades, or of a part of it (`region`: that part's projection x view), drawn but for
// the lists the submissions draw. The view they are in (CullShadowClusters).
int SceneRenderer::DrawSunClusters(SunCasters which, int cascade, const Matrix4& lightSpace, const Matrix4& region) {
    if (!clusters_) return -1;
    const bool apart = clusters_->KeepsStill();
    if (which == SunCasters::Still && !apart) return -1;
    using Casters         = ClusterRenderer::Casters;
    const Casters casters = which == SunCasters::Still ? Casters::Still : which == SunCasters::Moving && apart ? Casters::Moving : Casters::All;
    // The sides and the far end alone. (Not withinReach's band: a point reads the finest cascade that covers it across the
    // sun, wherever it is along it (sun_shadow.glsl), so one well past the slice still needs its caster here.)
    glm::vec4 planes[6];
    ClusterRenderer::ViewPlanes(region, planes);
    planes[4] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);  // (towards the sun: no end, as InLightView)
    sunClusters_ = clusters_->ChooseForSun(cascade, planes, SunTexel(cascade), casters);
    if (!sunClusters_) return -1;
    // (What the cache keeps is read later too, from places nobody looks at now.)
    const bool      told  = sunTilesTold_ && which != SunCasters::Still && cascade < NEAR_CASCADES;
    const SunReach* reach = which != SunCasters::Still ? sunReach_.get() : nullptr;
    if (told) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, sunTiles_);
    const int       view  = clusters_->CullView(planes, lightSpace, csm_->GetResolution(), reach, told ? cascade : -1);
    clusters_->CullLists(planes, lightSpace, reach, told ? cascade : -1, view < 0);
    DrawShadowClusters(view, lightSpace);
    return view;
}

float SceneRenderer::SunTexel(int cascade) const { return 2.0f * csm_->GetCascade(cascade).Radius / static_cast<float>(csm_->GetResolution()); }

// How far the sun's shadows go, past the near cascades (m). SE_SUN_FAR: another; 0: no further than those.
float SceneRenderer::SunFar() const {
    static const char* const asked = std::getenv("SE_SUN_FAR");
    static const float       far0  = asked && asked[0] ? static_cast<float>(std::atof(asked)) : -1.0f;
    return far0 >= 0.0f ? far0 : sunFar_;
}

// Whether a far cascade, drawn every fourth frame, may be read as it was drawn: a sun that turned by less than a
// quarter of a degree since moves the tip of a 30 m tree's shadow 0.13 m, under a texel of the first of them.
bool SceneRenderer::KeepFarCascade(int cascade, const SunTurn& was, const glm::vec3& lightDir) const {
    constexpr uint64_t kPeriod = 4;
    constexpr float    kTurned = 0.99999048f;  // cos(0.25 degrees)
    const CascadeData& now     = csm_->GetCascade(cascade);
    return was.drawn != 0 && sunTurn_ - was.drawn < kPeriod && (sunTurn_ + 2u * static_cast<uint64_t>(cascade)) % kPeriod != 0 && was.res == csm_->GetResolution() &&
           was.data.Radius == now.Radius && glm::dot(was.dir, lightDir) > kTurned && glm::length(was.data.Center - now.Center) < 0.05f * now.Radius;
}

bool SceneRenderer::CountSun() {
    static const bool on = [] {
        const char* v = std::getenv("SE_SUN_CENSUS");  // 0: all of each cascade is drawn
        return !(v && v[0] == '0');
    }();
    if (!on || !sunDepthThere_ || !sunReach_ || !sunReach_->Ready() || !cascadeCulling_) return false;
    if (!sunCensusTried_) {
        sunCensusTried_ = true;
        sunCensus_      = std::make_shared<ComputeShader>(ShaderPreprocessor::ProcessFile("assets/shaders/core/sun_census.comp"));
        sunCensus_->SetLabel("sun_census.comp");
        if (!sunCensus_->IsValid()) SE_LOG_ERROR("[SceneRenderer] sun_census.comp did not build: the sun's cascades are drawn whole");
        glGenBuffers(1, &sunTiles_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, sunTiles_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, 4 * 32 * sizeof(uint32_t), nullptr, GL_DYNAMIC_COPY);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    if (!sunCensus_->IsValid()) return false;
    sunCensus_->Bind();
    sunReach_->Bind(*sunCensus_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, sunTiles_);
    sunCensus_->SetInt("uDepth", 0);
    sunCensus_->SetInt("uEmpty", 1);
    sunCensus_->Dispatch(2, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    sunCensus_->SetInt("uEmpty", 0);
    sunCensus_->SetMat4("uFromClip", glm::inverse(sceneData_.ProjectionMatrix * sceneData_.ViewMatrix));
    static const char* const names[4] = {"uCascades[0]", "uCascades[1]", "uCascades[2]", "uCascades[3]"};
    for (int c = 0; c < 4; ++c) sunCensus_->SetMat4(names[c], csm_->GetCascadeMatrix(c));
    sunCensus_->SetVec4("uSplits", Vector4(csm_->GetCascadeSplit(0), csm_->GetCascadeSplit(1), csm_->GetCascadeSplit(2), csm_->GetCascadeSplit(3)));
    const glm::mat4 eye = glm::inverse(sceneData_.ViewMatrix);
    sunCensus_->SetVec4("uEye", Vector4(Vector3(eye[3]), 2.0f * cascadeFar_));
    sunCensus_->SetVec3("uAhead", -Vector3(eye[2]));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, gbuffer_->GetDepthTexture());
    sunCensus_->Dispatch(static_cast<uint32_t>((screenWidth_ + 7) / 8), static_cast<uint32_t>((screenHeight_ + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    giMarks_.Mark("sun: what is read");
    ++sunCounted_;
    return true;
}

bool SceneRenderer::RenderCSMPass() {
    static int csmLogCount = 0;
    
    if (!csm_ || !csm_->IsInitialized()) {
        if (csmLogCount++ < 5) printf("[CSM] Skipped: CSM not initialized\n");
        return false;
    }
    if (!csmEnabled_) {
        if (csmLogCount++ < 5) printf("[CSM] Skipped: CSM disabled\n");
        return false;
    }
    if (sceneData_.Submissions.empty() && instancedSubmissions_.empty() && skinnedSubmissions_.empty()) {
        if (csmLogCount++ < 5) printf("[CSM] Skipped: No submissions\n");
        return false;
    }
    
    // Debug log for skinned submissions
    static int skinnedShadowLogCount = 0;
    if (!skinnedSubmissions_.empty() && skinnedShadowLogCount++ < 10) {
        printf("[CSM] Skinned submissions: %zu\n", skinnedSubmissions_.size());
    }
    if (!sceneData_.directional_light.Active || !sceneData_.directional_light.CastShadows) {
        if (csmLogCount++ < 5) printf("[CSM] Skipped: Light inactive or no shadows (active=%d, castShadows=%d)\n", 
            sceneData_.directional_light.Active, sceneData_.directional_light.CastShadows);
        return false;
    }
    if (!sceneData_.CurrentCamera) {
        if (csmLogCount++ < 5) printf("[CSM] Skipped: No camera\n");
        return false;  // Need camera for cascade calculation
    }
    
    // Calculate cascade splits and matrices
    // Light direction should be normalized and pointing FROM the light
    float aspectRatio = (float)screenWidth_ / (float)screenHeight_;
    glm::vec3 lightDir = glm::normalize(sceneData_.directional_light.Direction);
    csm_->CalculateCascades(*sceneData_.CurrentCamera, lightDir, aspectRatio, cascadeFar_, SunFar());

    static const bool reachOn = [] {
        const char* v = std::getenv("SE_SUN_REACH");
        return !(v && v[0] == '0');
    }();
    if (reachOn && (occluderCount_ > 0 || sunReach_)) {
        if (!sunReach_) sunReach_ = std::make_unique<SunReach>();
        sunReach_->Update(lightDir, sceneData_.CameraPosition, occluderLo_, occluderHi_, occluderNodes_, occluderShapes_, occluderCount_, occluderStamp_);
    }

    sunTilesTold_ = CountSun();

    // The two far cascades, drawn every other frame in turn, and read in the other with the place
    // they were drawn from. Both at once where the old map would not do: the view went past a
    // twentieth of the cascade (a fast turn, a cut), the sun or the cascade's size changed.
    // SE_SUN_TURNS=0: all four in every frame.
    static const bool sunTurns = [] {
        const char* v = std::getenv("SE_SUN_TURNS");
        return !(v && v[0] == '0');
    }();
    bool keptCascade[CASCADE_COUNT] = {};
    ++sunTurn_;
    for (int c = 2; c < csm_->Count(); ++c) {
        SunTurn&           was = sunTurns_[c];
        const CascadeData& now = csm_->GetCascade(c);
        // (Not one with a sun cache, cheap in every frame, unless trees sway in it. Nor with the
        // tiles read told: an old map lacks what shades a tile read only now.)
        const bool cheap = sunCache_[c].worth && !(clusters_ && clusters_->SwaysIn(c));
        keptCascade[c] = sunTurns && !sunTilesTold_ && was.drawn != 0 && was.drawn + 1 == sunTurn_ && ((sunTurn_ + static_cast<uint64_t>(c)) & 1u) && !cheap &&
                         was.res == csm_->GetResolution() && was.data.Radius == now.Radius && glm::dot(was.dir, lightDir) > 0.999999f &&
                         glm::length(was.data.Center - now.Center) < 0.05f * now.Radius;
        if (c >= NEAR_CASCADES) keptCascade[c] = sunTurns && !cheap && KeepFarCascade(c, was, lightDir);
        if (keptCascade[c]) csm_->KeepCascade(c, was.data), ++sunKept_;
        else was.data = now, was.dir = lightDir, was.drawn = sunTurn_, was.res = csm_->GetResolution();
    }

    // How far up the sun's rays a caster can stand and still shade what a cascade holds. A point
    // the cascade holds is no lower than its sphere's bottom, and the ray from it to the sun has
    // risen past the tallest caster's top after (top - bottom) / sin(elevation). The light's box
    // reaches 600 m towards the sun and every caster in that column was drawn (the forest's
    // 2,900, 12 ms): only those within reach can throw a shadow into the cascade.
    float casterTop = -std::numeric_limits<float>::max();
    if (casterReachCull_) {
        for (const auto& s : sceneData_.Submissions)
            if (s.CastsShadows && s.BoundsKnown && s.Batch < 0) casterTop = std::max(casterTop, s.Center.y + s.BoundingRadius);
        for (const BatchRun& b : batches_)
            if (b.casts)
                for (uint32_t i = b.first; i < b.first + b.count; ++i) casterTop = std::max(casterTop, batchSpheres_[i].y + batchSpheres_[i].w);
    }
    const float sunUp = std::max(-lightDir.y, 0.05f);  // sin of the sun's elevation (a low sun: reach capped near 20 x height)
    // True if a caster's sphere can shade the cascade's slice (towards the sun from its centre,
    // no further than its radius and the reach; nor wholly beyond the slice, away from the sun).
    auto withinReach = [&](const CascadeData& c, const glm::vec3& centre, float radius) {
        if (!casterReachCull_ || casterTop == -std::numeric_limits<float>::max()) return true;
        const float reach = std::max(casterTop - (c.Center.y - c.Radius), 0.0f) / sunUp;
        const float along = glm::dot(centre - c.Center, -lightDir);
        return along - radius <= c.Radius + reach && along + radius >= -c.Radius;
    };

    // Save current state
    GLint previousFramebuffer = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    GLint previousViewport[4];
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    
    GLboolean wasCullEnabled = glIsEnabled(GL_CULL_FACE);
    GLint previousCullFaceMode = GL_BACK;
    if (wasCullEnabled) glGetIntegerv(GL_CULL_FACE_MODE, &previousCullFaceMode);
    
    // Both sides of everything, pushed back a little: what casts a shadow is then the side the
    // light falls on. (Drawn from its far side alone, a wall's shadow began at the wall's inner
    // face: where it met another wall, or a ball the floor, a line of light came through.)
    glDisable(GL_CULL_FACE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1.5f, 2.0f);
    
    // Ensure depth testing and writing are enabled for shadow pass
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    
    csm_->BeginShadowPass();
    
    // Render each cascade
    static const char sunCacheAsked = [] {
        const char* v = std::getenv("SE_SUN_CACHE");
        return v && v[0] ? v[0] : '1';
    }();
    const bool sunCache = sunCacheAsked != '0' && cascadeCulling_ && csm_->GetCacheArray() != 0;
    if (sunCacheAsked == '2')
        for (SunCacheSlot& slot : sunCache_) slot.valid = false;
    constexpr uint32_t kClusterTriangles = 100;  // (what a cluster holds, more or less)
    // (A sun that moves changes all of every map: nothing is kept, and the far cascades take turns again.)
    const bool sunStill = lightDir == sunDirWas_;
    sunDirWas_          = lightDir;
    if (sunCache) {
        PrepareSunCache();
        for (SunCacheSlot& slot : sunCache_) slot.Owe(sunChanged_, sunUnbounded_);
    }
    else
        for (SunCacheSlot& slot : sunCache_) slot.valid = false;
    for (int cascade = 0; cascade < csm_->Count(); cascade++) {
        if (keptCascade[cascade]) continue;
        glm::mat4 lightSpaceMatrix = csm_->GetCascadeMatrix(cascade);
        const CascadeData& slice   = csm_->GetCascade(cascade);
        auto casts = [&](const glm::vec3& centre, float radius) {
            if (!cascadeCulling_) return true;
            if (!InLightView(lightSpaceMatrix, centre, radius) || !withinReach(slice, centre, radius)) return false;
            if (!sunReach_ || !sunReach_->Dark(centre, radius)) return true;
            ++sunDark_;
            return false;
        };
        auto copies = [&](const Submission& s) { return s.Batch < 0 ? 1u : batchCascade_.runs[static_cast<size_t>(s.Batch)].count; };
        uint64_t stays = 0;  // what stays put drawn into this cascade this frame, in triangles
        auto     count = [&](const Submission& s) {
            if (StaysPut(s) && s.vertex_array->GetIndexBuffer()) stays += static_cast<uint64_t>(s.vertex_array->GetIndexBuffer()->GetCount() / 3) * copies(s);
        };
        // The submissions kept by `keep`: all of them, those that stay put (StaysPut), or the rest; and of the clusters, those in `region`.
        const auto among = [](const Submission& s, SunCasters which) { return which == SunCasters::All || s.Cluster >= 0 || StaysPut(s) == (which == SunCasters::Still); };
        auto drawSubmissions = [&](SunCasters which, const std::function<bool(const glm::vec3&, float)>& keep, const Matrix4& region) {
            if (!sceneData_.ShadowShader) return;
            Shader* bound     = nullptr;
            bool    anyCutout = false;
            sunClusters_ = true;
            const int clusterView = cascadeCulling_ ? DrawSunClusters(which, cascade, lightSpaceMatrix, region) : -1;
            if (which == SunCasters::Still && clusters_ && !clusters_->KeepsStill()) sunClusters_ = false;
            for (const auto& submission : sceneData_.Submissions) {
                if (!submission.CastsShadows) continue;
                if (!submission.vertex_array) continue;
                if (!among(submission, which) || (submission.Cluster >= 0 && !sunClusters_)) continue;
                if (PassesSun(submission)) continue;  // (RenderGlassShadows)
                // (Only what can shadow what this cascade holds: drawn into all four, every
                // caster was drawn four times over.)
                if (submission.BoundsKnown && !keep(submission.Center, submission.BoundingRadius)) {
                    ++stats_.CascadeCulled;
                    continue;
                }
                if (IsCutout(submission) && sceneData_.CutoutShadowShader) {
                    anyCutout = true;
                    continue;
                }
                stats_.CascadeCasters += copies(submission);
                count(submission);
                if (submission.Merged && clusterView >= 0) continue;  // (drawn above, all at once)
                Shader& shader = ShaderFor(*sceneData_.ShadowShader, submission);
                if (&shader != bound) {
                    shader.bind();
                    shader.setMat4("uLightSpaceMatrix", lightSpaceMatrix);
                    bound = &shader;
                }
                DrawGeometry(shader, submission, &batchCascade_);
            }
            // What is cut out or fading: its shadow with the same holes.
            if (anyCutout) {
                for (const auto& submission : sceneData_.Submissions) {
                    if (!submission.CastsShadows || !submission.vertex_array || !IsCutout(submission)) continue;
                    if (!among(submission, which) || (submission.Cluster >= 0 && !sunClusters_)) continue;
                    if (PassesSun(submission)) continue;
                    if (submission.BoundsKnown && !keep(submission.Center, submission.BoundingRadius)) continue;
                    stats_.CascadeCasters += copies(submission);
                    count(submission);
                    Shader& cut = ShaderFor(*sceneData_.CutoutShadowShader, submission);
                    if (&cut != bound) {
                        cut.bind();
                        cut.setMat4("uLightSpaceMatrix", lightSpaceMatrix);
                        cut.setVec3("uToLight", -glm::normalize(sceneData_.directional_light.Direction));
                        bound = &cut;
                    }
                    BindCutout(cut, submission, true);
                    DrawGeometry(cut, submission, &batchCascade_);
                }
            }
            if (clusters_) clusters_->EndLists(), clusters_->EndSun();
        };
        auto cullBatches = [&](const std::function<bool(const glm::vec3&, float)>& keep) {
            if (!batches_.empty()) CullBatches(batchCascade_, [&](const glm::vec4& c) { return keep(glm::vec3(c), c.w); }, true);
        };
        // What moves: the instanced meshes and the characters.
        auto drawMoving = [&]() {
        // Render instanced submissions
        if (!instancedSubmissions_.empty() && sceneData_.InstancedShadowShader) {
            sceneData_.InstancedShadowShader->bind();
            sceneData_.InstancedShadowShader->setMat4("uLightSpaceMatrix", lightSpaceMatrix);

            for (const auto& instanced : instancedSubmissions_) {
                if (!instanced.castsShadows) continue;
                if (!instanced.instancedMesh) continue;

                auto va = instanced.instancedMesh->GetVertexArray();
                if (!va) continue;

                uint32_t instanceCount = instanced.instancedMesh->GetInstanceCount();
                if (instanceCount == 0) continue;

            RenderCommand::DrawIndexedInstanced(va.get(), instanceCount);
            }
        }

        // Render skinned model submissions
        if (!skinnedSubmissions_.empty() && sceneData_.SkinnedShadowShader) {
            sceneData_.SkinnedShadowShader->bind();
            sceneData_.SkinnedShadowShader->setMat4("uLightSpaceMatrix", lightSpaceMatrix);

            for (const auto& skinned : skinnedSubmissions_) {
                if (skinned.vaoId == 0 || skinned.indexCount == 0) continue;
                const Vector4 sphere = SkinnedSphere(skinned.transform);
                if (cascadeCulling_ && !InLightView(lightSpaceMatrix, Vector3(sphere), sphere.w)) continue;
                if (cascadeCulling_ && sunReach_ && sunReach_->Dark(Vector3(sphere), sphere.w)) { ++sunDark_; continue; }

                static int skinnedDrawLog = 0;
                if (skinnedDrawLog++ < 20) {
                    printf("[CSM] Drawing skinned mesh: vao=%u, indices=%u, bones=%zu\n",
                        skinned.vaoId, skinned.indexCount, skinned.bones->size());
                }

                sceneData_.SkinnedShadowShader->setMat4("uModel", skinned.transform);
                sceneData_.SkinnedShadowShader->setInt("uHasBones", skinned.hasBones ? 1 : 0);

                if (skinned.hasBones && !skinned.bones->empty()) {
                    sceneData_.SkinnedShadowShader->setMat4Array("uBoneMatrices", skinned.bones->data(), static_cast<int>(std::min<size_t>(skinned.bones->size(), 128)));
                }

                // Draw using raw GL since SkinnedMesh doesn't use VertexArray wrapper
                glBindVertexArray(skinned.vaoId);
                glDrawElements(GL_TRIANGLES, skinned.indexCount, GL_UNSIGNED_INT, nullptr);
            }
            glBindVertexArray(0);
        }
        };

        static const uint64_t keepFrom = [] {
            const char* v = std::getenv("SE_SUN_CACHE_MIN");
            return v && v[0] ? static_cast<uint64_t>(std::atoll(v)) : uint64_t(1500000);
        }();
        SunCacheSlot& slot = sunCache_[cascade];
        // The clusters that stand still: up to so many (they count towards what is worth keeping).
        uint32_t stillClusters = 0;
        if (sunCache && clusters_ && clusters_->KeepsStill()) {
            glm::vec4 planes[6];
            ClusterRenderer::ViewPlanes(lightSpaceMatrix, planes);
            planes[4]     = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            stillClusters = clusters_->StillIn(cascade, planes, SunTexel(cascade));
            stays += static_cast<uint64_t>(stillClusters) * kClusterTriangles;
        }
        if (!sunCache || !slot.worth || !sunStill || (stillClusters > 0 && !clusters_->RoomForStill(stillClusters))) {
            csm_->BeginCascade(cascade);
            // The batches' copies this cascade holds, each by its own sphere.
            cullBatches(casts);
            drawSubmissions(SunCasters::All, casts, lightSpaceMatrix);
            drawMoving();
            slot.valid = false, slot.triangles = stays, slot.worth = sunCache && sunStill && stays >= keepFrom;
            if (sunCache) ++sunCacheCounts_[4];
        } else {
            SunCacheSlot&   cache = slot;
            const int       res   = csm_->GetResolution();
            const glm::vec3 up    = -lightDir;
            // The band along the sun this frame's casters are kept from (withinReach's).
            float needLo = -1e30f, needHi = 1e30f;
            if (casterReachCull_ && casterTop != -std::numeric_limits<float>::max()) {
                const float along = glm::dot(slice.Center, up);
                needLo            = along - slice.Radius;
                needHi            = along + slice.Radius + std::max(casterTop - (slice.Center.y - slice.Radius), 0.0f) / sunUp;
            }
            // Why it is drawn again whole (sunCacheWhy_): 0 not drawn yet, 1 the sun or the
            // cascade's size changed, 2 the casters' reach left its band, 3 something with no
            // bounds came or went, 4 not on the same grid, 5 moved past a quarter of its map, 6 more
            // than half its tiles changed, 7 too many rectangles, 8 its depths moved (a step along
            // the sun, or SE_SUN_STEP=0).
            int why = !cache.valid ? 0
                    : cache.dir != lightDir || cache.radius != slice.Radius || cache.res != res ? 1
                    : needLo < cache.lo || needHi > cache.hi ? 2
                    : cache.owedUnbounded ? 3 : -1;
            bool        again = why >= 0;
            glm::ivec2  shift(0);
            float       dz = 0.0f;
            if (!again) {
                // Where the cache's texels are now: whole texels over (both maps put the world's
                // origin on a texel corner), and nearer or further along the sun.
                const glm::vec2 was = glm::vec2(cache.matrix * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
                const glm::vec2 now = glm::vec2(lightSpaceMatrix * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
                const glm::vec2 t   = (now - was) * (0.5f * static_cast<float>(res));
                shift               = glm::ivec2(glm::round(t));
                const float kept    = CascadedShadowMap::KeptShare(t, res);
                why                 = glm::length(t - glm::vec2(shift)) > 0.01f ? 4 : kept < 0.75f ? 5 : -1;  // (Unreal's r.Shadow.CSMScrollingOverlapAreaThrottle)
                again               = why >= 0;
                const glm::vec4 at  = glm::vec4(slice.Center, 1.0f);
                dz                  = 0.5f * ((lightSpaceMatrix * at).z - (cache.matrix * at).z);
                if (!again && std::abs(dz) > 1e-6f) why = 8, again = true;  // (a step along the sun: CascadedShadowMap)
            }
            // Tiles of 64 texels (at 2,048): those to draw again, and of them those the copy leaves empty.
            constexpr int        kTiles = 32;
            const int            tile   = std::max(res / kTiles, 1);
            uint8_t              draw[kTiles][kTiles] = {}, empty[kTiles][kTiles] = {};
            if (!again) {
                for (int ty = 0; ty < kTiles; ++ty)
                    for (int tx = 0; tx < kTiles; ++tx) {
                        const int x0 = tx * tile, y0 = ty * tile, x1 = x0 + tile, y1 = y0 + tile;
                        draw[ty][tx] = (shift.x > 0 && x0 < shift.x) || (shift.x < 0 && x1 > res + shift.x) || (shift.y > 0 && y0 < shift.y) || (shift.y < 0 && y1 > res + shift.y);
                    }
                const float sx = glm::length(glm::vec3(lightSpaceMatrix[0][0], lightSpaceMatrix[1][0], lightSpaceMatrix[2][0]));
                const float sy = glm::length(glm::vec3(lightSpaceMatrix[0][1], lightSpaceMatrix[1][1], lightSpaceMatrix[2][1]));
                const float sz = glm::length(glm::vec3(lightSpaceMatrix[0][2], lightSpaceMatrix[1][2], lightSpaceMatrix[2][2]));
                int emptied = 0;
                for (const glm::vec4& c : cache.owed) {
                    const glm::vec4 q     = lightSpaceMatrix * glm::vec4(glm::vec3(c), 1.0f);
                    const float     along = glm::dot(glm::vec3(c), up);
                    if (q.z > 1.0f + c.w * sz || along + c.w < cache.lo || along - c.w > cache.hi) continue;
                    const int x0 = std::max(static_cast<int>(std::floor((q.x - c.w * sx + 1.0f) * 0.5f * res)), 0);
                    const int x1 = std::min(static_cast<int>(std::ceil((q.x + c.w * sx + 1.0f) * 0.5f * res)), res);
                    const int y0 = std::max(static_cast<int>(std::floor((q.y - c.w * sy + 1.0f) * 0.5f * res)), 0);
                    const int y1 = std::min(static_cast<int>(std::ceil((q.y + c.w * sy + 1.0f) * 0.5f * res)), res);
                    for (int ty = y0 / tile; x0 < x1 && y0 < y1 && ty <= (y1 - 1) / tile; ++ty)
                        for (int tx = x0 / tile; tx <= (x1 - 1) / tile; ++tx) {
                            emptied += empty[ty][tx] == 0;
                            empty[ty][tx] = draw[ty][tx] = 1;
                        }
                }
                if (emptied * 2 > kTiles * kTiles) why = 6, again = true;
            }
            // The tiles as rectangles: a row's runs, each run kept on while the rows below have it too.
            auto rects = [&](uint8_t (&mask)[kTiles][kTiles]) {
                std::vector<glm::ivec4> out;  // x0 y0 x1 y1 in tiles
                std::vector<size_t>     open;
                for (int ty = 0; ty <= kTiles; ++ty) {
                    std::vector<size_t> still;
                    for (int tx = 0; ty < kTiles && tx < kTiles;) {
                        if (!mask[ty][tx]) { ++tx; continue; }
                        int run = tx;
                        while (run < kTiles && mask[ty][run]) ++run;
                        size_t hit = out.size();
                        for (size_t o : open)
                            if (out[o].x == tx && out[o].z == run) hit = o;
                        if (hit == out.size()) out.push_back({tx, ty, run, ty + 1});
                        else out[hit].w = ty + 1;
                        still.push_back(hit);
                        tx = run;
                    }
                    open.swap(still);
                }
                return out;
            };
            std::vector<glm::ivec4> drawRects, emptyRects;
            if (!again) {
                drawRects  = rects(draw);
                emptyRects = rects(empty);
                if (emptyRects.size() > 64) why = 7, again = true;
            }
            csm_->BeginCascade(cascade);
            if (again) {
                // All of it drawn again, with a band along the sun wider than this frame's by the
                // cascade's radius (at least 10 m) each way: kept while the casters' reach stays in it.
                const float margin = std::max(slice.Radius, 10.0f);
                cache = SunCacheSlot{true, lightSpaceMatrix, lightDir, slice.Radius, needLo - margin, needHi + margin, res};
                auto keep = [&](const glm::vec3& centre, float radius) {
                    const float along = glm::dot(centre, up);
                    return InLightView(lightSpaceMatrix, centre, radius) && along + radius >= cache.lo && along - radius <= cache.hi;
                };
                cullBatches(keep);
                drawSubmissions(SunCasters::Still, keep, lightSpaceMatrix);
                cache.triangles = stays;
                cache.worth     = stays * 3 >= keepFrom * 2;
                ++sunCacheCounts_[2];
                ++sunCacheWhy_[std::max(why, 0)];
            } else {
                // The cache's texels where they are now: whole texels over, their depths as they
                // were (the cascade kept its place along the sun). A copy of the image, not a pass
                // that writes each texel's depth (0.19 ms a cascade); the strip it leaves, cleared.
                const int w = res - std::abs(shift.x), h = res - std::abs(shift.y);
                glCopyImageSubData(csm_->GetCacheArray(), GL_TEXTURE_2D_ARRAY, 0, std::max(-shift.x, 0), std::max(-shift.y, 0), cascade, csm_->GetTextureArray(),
                                   GL_TEXTURE_2D_ARRAY, 0, std::max(shift.x, 0), std::max(shift.y, 0), cascade, w, h, 1);
                // The tiles where something came or went: emptied, to be drawn again.
                if (!emptyRects.empty()) {
                    glEnable(GL_SCISSOR_TEST);
                    for (const glm::ivec4& r : emptyRects) {
                        glScissor(r.x * tile, r.y * tile, (r.z - r.x) * tile, (r.w - r.y) * tile);
                        glClear(GL_DEPTH_BUFFER_BIT);
                    }
                    glDisable(GL_SCISSOR_TEST);
                }
                // The strip scrolled in and the tiles emptied, each rectangle with what reaches it.
                if (!drawRects.empty()) glEnable(GL_SCISSOR_TEST);
                for (const glm::ivec4& r : drawRects) {
                    glScissor(r.x * tile, r.y * tile, (r.z - r.x) * tile, (r.w - r.y) * tile);
                    const glm::vec2 lo = glm::vec2(r.x, r.y) * (2.0f * tile / res) - 1.0f, hi = glm::vec2(r.z, r.w) * (2.0f * tile / res) - 1.0f;
                    auto keep = [&](const glm::vec3& centre, float radius) {
                        const glm::vec4 q  = lightSpaceMatrix * glm::vec4(centre, 1.0f);
                        const float     rx = radius * glm::length(glm::vec3(lightSpaceMatrix[0][0], lightSpaceMatrix[1][0], lightSpaceMatrix[2][0]));
                        const float     ry = radius * glm::length(glm::vec3(lightSpaceMatrix[0][1], lightSpaceMatrix[1][1], lightSpaceMatrix[2][1]));
                        const float     rz = radius * glm::length(glm::vec3(lightSpaceMatrix[0][2], lightSpaceMatrix[1][2], lightSpaceMatrix[2][2]));
                        const float     along = glm::dot(centre, up);
                        return q.x + rx >= lo.x && q.x - rx <= hi.x && q.y + ry >= lo.y && q.y - ry <= hi.y && q.z <= 1.0f + rz && along + radius >= cache.lo && along - radius <= cache.hi;
                    };
                    cullBatches(keep);
                    const Matrix4 part = glm::scale(Matrix4(1.0f), glm::vec3(2.0f / (hi - lo), 1.0f)) * glm::translate(Matrix4(1.0f), glm::vec3(-0.5f * (lo + hi), 0.0f));
                    drawSubmissions(SunCasters::Still, keep, part * lightSpaceMatrix);
                    ++sunCacheCounts_[3];
                }
                if (!drawRects.empty()) glDisable(GL_SCISSOR_TEST);
                ++sunCacheCounts_[drawRects.empty() && shift == glm::ivec2(0) ? 0 : 1];
            }
            cache.owed.clear(), cache.owedUnbounded = false;
            // What stands still is the cache from here (unless it is the cache's as it was).
            if (again || !drawRects.empty() || shift != glm::ivec2(0) || !emptyRects.empty()) {
                glCopyImageSubData(csm_->GetTextureArray(), GL_TEXTURE_2D_ARRAY, 0, 0, 0, cascade, csm_->GetCacheArray(), GL_TEXTURE_2D_ARRAY, 0, 0, 0, cascade, res, res, 1);
                cache.matrix = lightSpaceMatrix;
            }
            // And what moves, over it: the cluster lists, the meshes with transforms of their own,
            // the instanced meshes, the characters.
            drawSubmissions(SunCasters::Moving, casts, lightSpaceMatrix);
            drawMoving();
        }
        sunCacheTriangles_[cascade] += slot.triangles;
        static constexpr const char* kCascadeMarks[CASCADE_COUNT] = {"sun: cascade 0", "sun: cascade 1", "sun: cascade 2", "sun: cascade 3", "sun: far cascade 4", "sun: far cascade 5"};
        giMarks_.Mark(kCascadeMarks[cascade]);
    }
    ++sunCacheFrames_;
    
    csm_->EndShadowPass();
    RenderGlassShadows();
    giMarks_.Mark("sun: through glass");
    
    // Restore state
    glDisable(GL_POLYGON_OFFSET_FILL);
    if (wasCullEnabled) glEnable(GL_CULL_FACE);
    glCullFace(previousCullFaceMode);
    
    // Restore depth state
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    glBindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);
    return true;
}

// A shadow map for each of the first spots that ask for one (the list comes nearest first): the
// scene drawn into one layer of a depth array from each lamp, every frame.
void SceneRenderer::UpdateLampReach() {
    static const bool on = [] {
        const char* e = std::getenv("SE_LAMP_REACH");
        return !e || std::atoi(e) != 0;
    }();
    if (!on || (occluderCount_ <= 0 && !lampReach_)) return;
    if (!lampReach_) lampReach_ = std::make_unique<LampReach>();
    static thread_local std::vector<LampReach::Lamp> lamps;
    lamps.clear();
    for (const PointLightData& l : pointLights_) lamps.push_back({l.Position, l.Range, !l.Bounce});
    lampReach_->Update(lamps, occluderNodes_, occluderShapes_, occluderCount_, occluderStamp_);
}

void SceneRenderer::ForgetKeptShadows(bool bounded, const Vector3& centre, float radius) {
    for (OmniSlot& slot : omniSlots_)
        if (slot.ready && (!bounded || glm::length(slot.position - centre) < slot.range + radius)) slot.ready = false;
    for (SpotSlot& slot : spotSlots_)
        if (slot.ready && (!bounded || glm::length(slot.position - centre) < slot.range + radius)) slot.ready = false;
}

void SceneRenderer::TrackInstanced() {
    ++instancedFrame_;
    for (const InstancedSubmission& s : instancedSubmissions_) {
        if (!s.instancedMesh) continue;
        InstancedTrack& t     = instancedTrack_[s.instancedMesh.get()];
        const bool      fresh = t.seen == 0 || t.mesh.lock() != s.instancedMesh;  // (a new batch at a freed one's address)
        if (fresh) t = InstancedTrack{}, t.mesh = s.instancedMesh, t.version = s.instancedMesh->Version();
        if (t.seen == instancedFrame_) continue;  // (submitted twice this frame)
        const uint64_t version = s.instancedMesh->Version();
        t.stillFrames          = version == t.version && !fresh ? t.stillFrames + 1 : 0;
        t.version              = version;
        t.seen                 = instancedFrame_;
        Vector3    centre;
        float      radius  = 0.0f;
        const bool bounded = s.instancedMesh->WorldBounds(centre, radius);
        const bool still   = t.stillFrames >= kInstancedSettle;
        // Into the kept maps (settled) or out of them (started moving): those it reaches, where
        // it was and where it is, drawn again.
        if (still != t.still) {
            if (t.still) ForgetKeptShadows(t.bounded, t.centre, t.radius);
            ForgetKeptShadows(bounded, centre, radius);
            t.still = still;
        }
        t.bounded = bounded, t.centre = centre, t.radius = radius;
    }
    // Gone (no longer submitted): out of the kept maps it was in.
    for (auto it = instancedTrack_.begin(); it != instancedTrack_.end();) {
        if (it->second.seen == instancedFrame_) {
            ++it;
            continue;
        }
        if (it->second.still) ForgetKeptShadows(it->second.bounded, it->second.centre, it->second.radius);
        it = instancedTrack_.erase(it);
    }
}

// The batches of copies into a lamp's map: those that stand still into the layer kept, the rest
// (within the lamp's reach) into the one drawn over it; each only where the map's view holds it.
void SceneRenderer::DrawInstancedShadows(const Matrix4& lightSpace, const Frustum& inView, const PointLightData& l, bool moves) {
    if (instancedSubmissions_.empty() || !sceneData_.InstancedShadowShader) return;
    bool bound = false;
    for (const auto& instanced : instancedSubmissions_) {
        if (!instanced.castsShadows || !instanced.instancedMesh || InstancedStill(instanced) == moves) continue;
        if (moves && !InstancedReaches(instanced, l.Position, l.Range)) continue;
        Vector3 centre;
        float   radius = 0.0f;
        if (instanced.instancedMesh->WorldBounds(centre, radius) && !inView.IsSphereInside(centre, radius)) continue;
        auto           va     = instanced.instancedMesh->GetVertexArray();
        const uint32_t number = instanced.instancedMesh->GetInstanceCount();
        if (!va || number == 0) continue;
        if (!bound) {
            sceneData_.InstancedShadowShader->bind();
            sceneData_.InstancedShadowShader->setMat4("uLightSpaceMatrix", lightSpace);
            bound = true;
        }
        RenderCommand::DrawIndexedInstanced(va.get(), number);
    }
}

bool SceneRenderer::InstancedStill(const InstancedSubmission& s) const {
    const auto it = instancedTrack_.find(s.instancedMesh.get());
    return it != instancedTrack_.end() && it->second.still;
}

bool SceneRenderer::InstancedReaches(const InstancedSubmission& s, const Vector3& at, float range) const {
    const auto it = instancedTrack_.find(s.instancedMesh.get());
    return it == instancedTrack_.end() || !it->second.bounded || glm::length(it->second.centre - at) < range + it->second.radius;
}

namespace {
// How wide a spot's map looks: its cone, a little over. A perspective cannot go much past 150 degrees
// (what of a wider cone falls outside is not in the map: point_lights.glsl follows rays there).
float SpotMapFov(float coneCos) {
    return std::min(2.0f * std::acos(std::clamp(coneCos, -1.0f, 1.0f)) + 0.12f, glm::radians(150.0f));
}

// The level a character's mesh casts a lamp's shadow at: the coarsest that strays less than half a
// texel of the map where it stands. Null: the picture's own. SE_LAMP_LOD=0: always that.
const SkinnedMeshLevel* LampCaster(const SceneRenderer::SkinnedSubmission& s, const Vector3& lamp, float fov, int size) {
    static const bool on = [] {
        const char* v = std::getenv("SE_LAMP_LOD");
        return !v || v[0] != '0';
    }();
    if (!on || !s.mesh) return nullptr;
    constexpr float kTexels = 0.5f, kBody = 1.0f, kNearest = 0.25f;  // of the map; m round its middle; m
    const Vector3   middle  = Vector3(s.transform[3]) + Vector3(0.0f, kBody, 0.0f);
    const float     away    = std::max(glm::length(middle - lamp) - kBody, kNearest);
    const float     texel   = 2.0f * std::tan(0.5f * fov) * away / static_cast<float>(size);
    return s.mesh->Caster(kTexels * texel / s.unit);
}
}  // namespace

// Those within the lamp's reach and this view, 2 m round where each stands (one lying down is within
// that of its root). The meshes of one character follow each other and share its bones, set once.
void SceneRenderer::DrawLampFigures(const Matrix4& lightSpace, const Frustum& inView, const PointLightData& l, float fov, int size) {
    constexpr float kReach = 2.0f;  // m
    if (skinnedSubmissions_.empty() || !sceneData_.SkinnedShadowShader) return;
    Shader&                  shader = *sceneData_.SkinnedShadowShader;
    const SkinnedSubmission* posed  = nullptr;
    for (const SkinnedSubmission& s : skinnedSubmissions_) {
        if (glm::length(Vector3(s.transform[3]) - l.Position) > l.Range + kReach) continue;
        if (!inView.IsSphereInside(Vector3(s.transform[3]), kReach)) continue;
        if (!posed) {
            shader.bind();
            shader.setMat4("uLightSpaceMatrix", lightSpace);
        }
        if (!posed || s.bones != posed->bones || s.transform != posed->transform) {
            shader.setMat4("uModel", s.transform);
            shader.setInt("uHasBones", s.hasBones ? 1 : 0);
            if (s.hasBones && !s.bones->empty()) shader.setMat4Array("uBoneMatrices", s.bones->data(), static_cast<int>(std::min<size_t>(s.bones->size(), 128)));
            posed = &s;
        }
        const SkinnedMeshLevel* caster = LampCaster(s, l.Position, fov, size);
        const uint32_t          count  = caster ? caster->count : s.indexCount;
        glBindVertexArray(caster ? caster->vao : s.vaoId);
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(count), GL_UNSIGNED_INT, nullptr);
    }
    glBindVertexArray(0);
}

void SceneRenderer::RenderOmniShadowPass() {
    for (int i = 0; i < kMaxPointLights; ++i) omniShadowOf_[i] = -1;
    ++omniFrame_;
    if (!spotShadowsEnabled_ || pointLights_.empty() || !sceneData_.ShadowShader) return;
    if (sceneData_.Submissions.empty() && instancedSubmissions_.empty() && skinnedSubmissions_.empty()) return;

    // Which lamps: those that shine all round and whose light fills the most of the view
    // (ChooseLampShadows). Each keeps the cube it had (told by where it is), so that a cube drawn
    // frames ago still serves.
    LampShadowPick picks[kMaxOmniShadows];
    const int      count = ChooseLampShadows(pointLights_, sceneData_.ViewMatrix, sceneData_.ProjectionMatrix, screenWidth_, screenHeight_, false, kMaxOmniShadows, picks);
    int            wanted[kMaxOmniShadows], slotOf[kMaxOmniShadows];
    bool           taken[kMaxOmniShadows] = {};
    for (int w = 0; w < count; ++w) wanted[w] = picks[w].light, lampShadowFade_[picks[w].light] = picks[w].fade;
    if (count == 0) return;
    for (int w = 0; w < count; ++w) {
        const PointLightData& l = pointLights_[static_cast<size_t>(wanted[w])];
        slotOf[w]               = -1;
        for (int s = 0; s < kMaxOmniShadows; ++s) {
            if (!taken[s] && omniSlots_[s].ready && glm::length(omniSlots_[s].position - l.Position) < 1e-3f && std::abs(omniSlots_[s].range - l.Range) < 1e-3f) {
                slotOf[w] = s;
                taken[s]  = true;
                break;
            }
        }
    }
    for (int w = 0; w < count; ++w) {
        if (slotOf[w] >= 0) continue;
        for (int s = 0; s < kMaxOmniShadows; ++s) {
            if (taken[s]) continue;
            const PointLightData& l = pointLights_[static_cast<size_t>(wanted[w])];
            omniSlots_[s]           = OmniSlot{l.Position, l.Range, false, false, 0};
            slotOf[w]               = s;
            taken[s]                = true;
            break;
        }
    }
    // Each lamp has two cubes: one of what stands still (the level: drawn once, when the lamp
    // comes into the list) and the one that is read, which is that one with what moves drawn
    // over it (the characters, the props, the doors within the lamp's reach). Only the second is
    // redone, and only for lamps with something moving in reach: two of them a frame at most,
    // those redone longest ago. A lamp in an empty room costs nothing.
    if (omniShadowArray_ == 0) {
        glGenTextures(1, &omniShadowArray_);
        glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, omniShadowArray_);
        glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_DEPTH_COMPONENT24, kOmniShadowSize, kOmniShadowSize, 6 * 2 * kMaxOmniShadows, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, 0);
        glGenFramebuffers(1, &omniShadowFBO_);
    }
    // What stands still is drawn where it is (no transform of its own); the rest moves.
    auto still = [](const Matrix4& m) { return std::abs(m[3][0]) + std::abs(m[3][1]) + std::abs(m[3][2]) < 1e-6f; };
    auto movesNear = [&](const PointLightData& l) {
        for (const auto& submission : sceneData_.Submissions) {
            if (submission.CastsShadows && submission.vertex_array && !still(submission.Transform) && glm::length(Vector3(submission.Transform[3]) - l.Position) < l.Range + 2.0f) return true;
        }
        for (const auto& skinned : skinnedSubmissions_) {
            if (skinned.vaoId != 0 && skinned.indexCount != 0 && glm::length(Vector3(skinned.transform[3]) - l.Position) < l.Range + 2.0f) return true;
        }
        for (const auto& instanced : instancedSubmissions_) {
            if (instanced.castsShadows && instanced.instancedMesh && !InstancedStill(instanced) && InstancedReaches(instanced, l.Position, l.Range)) return true;
        }
        return false;
    };
    bool redo[kMaxOmniShadows] = {}, moving[kMaxOmniShadows] = {};
    for (int pick = 0; pick < 2; ++pick) {
        int oldest = -1;
        for (int w = 0; w < count; ++w) {
            const int s = slotOf[w];
            if (s < 0 || !omniSlots_[s].ready || redo[w]) continue;
            moving[w] = movesNear(pointLights_[static_cast<size_t>(wanted[w])]);
            if (!moving[w] && !omniSlots_[s].stale) continue;
            if (oldest < 0 || omniSlots_[s].drawn < omniSlots_[slotOf[oldest]].drawn) oldest = w;
        }
        if (oldest >= 0) redo[oldest] = true;
    }

    GLint previousFramebuffer = 0, previousViewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    GLboolean wasCullEnabled = glIsEnabled(GL_CULL_FACE);
    GLint     previousCullFaceMode = GL_BACK;
    if (wasCullEnabled) glGetIntegerv(GL_CULL_FACE_MODE, &previousCullFaceMode);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glBindFramebuffer(GL_FRAMEBUFFER, omniShadowFBO_);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    glViewport(0, 0, kOmniShadowSize, kOmniShadowSize);

    // The six ways a cube looks, as a cubemap is read: +x, -x, +y, -y, +z, -z.
    const Vector3 look[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const Vector3 up[6]   = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
    // One face: what stands still, or what moves within the lamp's reach.
    int  clusterView = -1;  // the face's clusters (CullShadowClusters)
    auto drawOnce = [&](const Matrix4& lightSpace, const PointLightData& l, bool moves) {
        Shader* bound = nullptr;
        Frustum inView;  // only what is in this face's view
        inView.ExtractPlanes(lightSpace);
        if (!moves) DrawShadowClusters(clusterView, lightSpace);
        for (const auto& submission : sceneData_.Submissions) {
            if (!submission.CastsShadows || !submission.vertex_array || IsImpostor(submission) || still(submission.Transform) == moves) continue;
            if (submission.Merged && clusterView >= 0) continue;
            if (moves && glm::length(Vector3(submission.Transform[3]) - l.Position) > l.Range + 2.0f) continue;
            if (submission.BoundsKnown && !inView.IsSphereInside(submission.Center, submission.BoundingRadius)) continue;
            Shader& shader = ShaderFor(*sceneData_.ShadowShader, submission);
            if (&shader != bound) {
                shader.bind();
                shader.setMat4("uLightSpaceMatrix", lightSpace);
                bound = &shader;
            }
            DrawGeometry(shader, submission);
        }
        DrawInstancedShadows(lightSpace, inView, l, moves);
        if (!moves) return;
        DrawLampFigures(lightSpace, inView, l, glm::radians(90.0f), kOmniShadowSize);
    };
    // Each thing twice: the sides that face the lamp pushed back by their slope (seen edge-on, a
    // wall's depth changes by centimetres across one texel: unpushed, the floor where it meets
    // the wall took a line of the wall's shadow), then the far sides as they are. The far side of
    // a wall then bounds how far its near side can be pushed: however thin the wall, what stands
    // behind it is behind its far side, and stays in its shadow where the two meet.
    auto draw = [&](const Matrix4& lightSpace, const PointLightData& l, bool moves) {
        if (!moves) {
            Vector4 planes[6];
            ClusterRenderer::ViewPlanes(lightSpace, planes);
            clusterView = CullShadowClusters(planes, lightSpace, kOmniShadowSize);
        }
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(1.5f, 2.0f);
        drawOnce(lightSpace, l, moves);
        glCullFace(GL_FRONT);
        glDisable(GL_POLYGON_OFFSET_FILL);
        drawOnce(lightSpace, l, moves);
    };
    for (int w = 0; w < count; ++w) {
        const int s = slotOf[w];
        if (s < 0) continue;
        omniShadowOf_[wanted[w]] = s;
        const bool fresh = !omniSlots_[s].ready;
        if (!fresh && !redo[w]) continue;
        const PointLightData& l = pointLights_[static_cast<size_t>(wanted[w])];
        const Matrix4 projection = glm::perspective(glm::radians(90.0f), 1.0f, 0.05f, std::max(l.Range, 0.5f));
        const int     kept = (kMaxOmniShadows + s) * 6, read = s * 6;  // its two cubes' first faces
        if (fresh) {
            for (int face = 0; face < 6; ++face) {
                glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, omniShadowArray_, 0, kept + face);
                glClear(GL_DEPTH_BUFFER_BIT);
                draw(projection * glm::lookAt(l.Position, l.Position + look[face], up[face]), l, false);
            }
            giMarks_.Mark("lamps: cube still");
            moving[w] = movesNear(l);
        }
        glCopyImageSubData(omniShadowArray_, GL_TEXTURE_CUBE_MAP_ARRAY, 0, 0, 0, kept, omniShadowArray_, GL_TEXTURE_CUBE_MAP_ARRAY, 0, 0, 0, read, kOmniShadowSize, kOmniShadowSize, 6);
        giMarks_.Mark("lamps: cube copied");
        if (moving[w]) {
            for (int face = 0; face < 6; ++face) {
                glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, omniShadowArray_, 0, read + face);
                draw(projection * glm::lookAt(l.Position, l.Position + look[face], up[face]), l, true);
            }
            giMarks_.Mark("lamps: cube moving");
        }
        omniSlots_[s].ready = true;
        omniSlots_[s].stale = moving[w];  // what moved is in the cube: it is redone once more when that has gone
        omniSlots_[s].drawn = omniFrame_;
    }

    glDisable(GL_POLYGON_OFFSET_FILL);
    if (wasCullEnabled) glEnable(GL_CULL_FACE);
    else glDisable(GL_CULL_FACE);
    glCullFace(previousCullFaceMode);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    glBindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);
}
void SceneRenderer::RenderSpotShadowPass() {
    spotShadowCount_ = 0;
    for (int i = 0; i < kMaxPointLights; ++i) spotShadowOf_[i] = -1, lampShadowFade_[i] = 1.0f;
    if (!spotShadowsEnabled_ || pointLights_.empty() || !sceneData_.ShadowShader) return;
    if (sceneData_.Submissions.empty() && instancedSubmissions_.empty() && skinnedSubmissions_.empty()) return;

    // Each spot has two layers, as the lamps' cubes: one of what stands still (drawn once, when
    // the spot comes into the list), and the one that is read: that one with what moves within
    // the spot's reach drawn over it, made again only while something moves there.
    if (spotShadowArray_ == 0) {
        glGenTextures(1, &spotShadowArray_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, spotShadowArray_);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT24, kSpotShadowSize, kSpotShadowSize, 2 * kMaxSpotShadows, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        // Read through a shadow sampler: the hardware compares and filters four texels at once.
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        glGenFramebuffers(1, &spotShadowFBO_);
    }

    // Which spots: those whose light fills the most of the view (ChooseLampShadows); each keeps
    // the slot it had. (It was the first of the list that asked: officers' torches by their
    // number took the maps from the lamps by the camera.)
    LampShadowPick picks[kMaxSpotShadows];
    const int      count = ChooseLampShadows(pointLights_, sceneData_.ViewMatrix, sceneData_.ProjectionMatrix, screenWidth_, screenHeight_, true, kMaxSpotShadows, picks);
    int            wanted[kMaxSpotShadows], slotOf[kMaxSpotShadows];
    bool           taken[kMaxSpotShadows] = {};
    for (int w = 0; w < count; ++w) wanted[w] = picks[w].light, lampShadowFade_[picks[w].light] = picks[w].fade;
    if (count == 0) return;
    auto same = [](const SpotSlot& s, const PointLightData& l) {
        return glm::length(s.position - l.Position) < 1e-3f && glm::length(s.direction - glm::normalize(l.Direction)) < 1e-4f && std::abs(s.range - l.Range) < 1e-3f &&
               std::abs(s.cone - l.ConeCos) < 1e-5f;
    };
    for (int w = 0; w < count; ++w) {
        slotOf[w] = -1;
        for (int s = 0; s < kMaxSpotShadows; ++s) {
            if (!taken[s] && spotSlots_[s].ready && same(spotSlots_[s], pointLights_[static_cast<size_t>(wanted[w])])) {
                slotOf[w] = s;
                taken[s]  = true;
                break;
            }
        }
    }
    for (int w = 0; w < count; ++w) {
        if (slotOf[w] >= 0) continue;
        for (int s = 0; s < kMaxSpotShadows; ++s) {
            if (taken[s]) continue;
            const PointLightData& l = pointLights_[static_cast<size_t>(wanted[w])];
            spotSlots_[s]           = SpotSlot{l.Position, glm::normalize(l.Direction), l.Range, l.ConeCos, false, false};
            slotOf[w]               = s;
            taken[s]                = true;
            break;
        }
    }

    GLint previousFramebuffer = 0, previousViewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    GLboolean wasCullEnabled = glIsEnabled(GL_CULL_FACE);
    GLint     previousCullFaceMode = GL_BACK;
    if (wasCullEnabled) glGetIntegerv(GL_CULL_FACE_MODE, &previousCullFaceMode);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glBindFramebuffer(GL_FRAMEBUFFER, spotShadowFBO_);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    glViewport(0, 0, kSpotShadowSize, kSpotShadowSize);
    glPolygonOffset(1.5f, 2.0f);

    auto still = [](const Matrix4& m) { return std::abs(m[3][0]) + std::abs(m[3][1]) + std::abs(m[3][2]) < 1e-6f; };
    // What stands still, or what moves within the spot's reach. Meshes twice: the sides facing
    // the spot pushed back by their slope, then the far sides as they are (so a thin wall is
    // never pushed past its own far side; point_lights.glsl reads the map twice and follows a
    // ray where the two readings disagree). Characters both sides at once, pushed back.
    auto draw = [&](const Matrix4& lightSpace, const PointLightData& l, bool moves) {
        Shader* bound = nullptr;
        // Only what is in the spot's own view (a torch that moves draws all it sees, every frame:
        // the whole level it was, the cone's share of it now).
        Frustum inView;
        inView.ExtractPlanes(lightSpace);
        int clusterView = -1;
        if (!moves) {
            Vector4 planes[6];
            ClusterRenderer::ViewPlanes(lightSpace, planes);
            clusterView = CullShadowClusters(planes, lightSpace, kSpotShadowSize);
        }
        for (int side = 0; side < 2; ++side) {
            glEnable(GL_CULL_FACE);
            glCullFace(side == 0 ? GL_BACK : GL_FRONT);
            if (side == 0) glEnable(GL_POLYGON_OFFSET_FILL);
            else glDisable(GL_POLYGON_OFFSET_FILL);
            if (clusterView >= 0) DrawShadowClusters(clusterView, lightSpace), bound = nullptr;
            for (const auto& submission : sceneData_.Submissions) {
                if (!submission.CastsShadows || !submission.vertex_array || IsImpostor(submission) || still(submission.Transform) == moves) continue;
                if (submission.Merged && clusterView >= 0) continue;
                if (moves && glm::length(Vector3(submission.Transform[3]) - l.Position) > l.Range + 2.0f) continue;
                if (submission.BoundsKnown && !inView.IsSphereInside(submission.Center, submission.BoundingRadius)) continue;
                Shader& shader = ShaderFor(*sceneData_.ShadowShader, submission);
                if (&shader != bound) {
                    shader.bind();
                    shader.setMat4("uLightSpaceMatrix", lightSpace);
                    bound = &shader;
                }
                DrawGeometry(shader, submission);
            }
        }
        glDisable(GL_CULL_FACE);
        glEnable(GL_POLYGON_OFFSET_FILL);
        DrawInstancedShadows(lightSpace, inView, l, moves);
        if (!moves) return;
        DrawLampFigures(lightSpace, inView, l, SpotMapFov(l.ConeCos), kSpotShadowSize);
    };

    for (int w = 0; w < count; ++w) {
        const int s = slotOf[w];
        if (s < 0) continue;
        const PointLightData& l   = pointLights_[static_cast<size_t>(wanted[w])];
        const Vector3         dir = glm::normalize(l.Direction);
        const Vector3         up  = std::abs(dir.y) > 0.98f ? Vector3(0.0f, 0.0f, 1.0f) : Vector3(0.0f, 1.0f, 0.0f);
        const float   fov        = SpotMapFov(l.ConeCos);
        const Matrix4 lightSpace = glm::perspective(fov, 1.0f, 0.06f, std::max(l.Range, 0.5f)) * glm::lookAt(l.Position, l.Position + dir, up);
        spotShadowMatrix_[s]     = lightSpace;
        spotShadowOf_[wanted[w]] = s;
        spotShadowCount_         = std::max(spotShadowCount_, s + 1);
        const int kept           = kMaxSpotShadows + s;
        if (!spotSlots_[s].ready) {
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, spotShadowArray_, 0, kept);
            glClear(GL_DEPTH_BUFFER_BIT);
            draw(lightSpace, l, false);
            giMarks_.Mark("lamps: spot still");
            spotSlots_[s].ready = true;
            spotSlots_[s].stale = true;
        }
        // The layer that is read: what stands still, and what moves drawn over it. Left as it is
        // while nothing moves within reach and nothing did when it was last made.
        bool moving = false;
        for (const auto& instanced : instancedSubmissions_) {
            if (moving) break;
            moving = instanced.castsShadows && instanced.instancedMesh && !InstancedStill(instanced) && InstancedReaches(instanced, l.Position, l.Range);
        }
        for (const auto& submission : sceneData_.Submissions) {
            if (moving) break;
            moving = submission.CastsShadows && submission.vertex_array && !still(submission.Transform) && glm::length(Vector3(submission.Transform[3]) - l.Position) < l.Range + 2.0f;
        }
        for (const auto& skinned : skinnedSubmissions_) {
            if (moving) break;
            moving = skinned.vaoId != 0 && skinned.indexCount != 0 && glm::length(Vector3(skinned.transform[3]) - l.Position) < l.Range + 2.0f;
        }
        if (!moving && !spotSlots_[s].stale) continue;
        glCopyImageSubData(spotShadowArray_, GL_TEXTURE_2D_ARRAY, 0, 0, 0, kept, spotShadowArray_, GL_TEXTURE_2D_ARRAY, 0, 0, 0, s, kSpotShadowSize, kSpotShadowSize, 1);
        giMarks_.Mark("lamps: spot copied");
        if (moving) {
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, spotShadowArray_, 0, s);
            draw(lightSpace, l, true);
            giMarks_.Mark("lamps: spot moving");
        }
        spotSlots_[s].stale = moving;
    }

    glDisable(GL_POLYGON_OFFSET_FILL);
    if (wasCullEnabled) glEnable(GL_CULL_FACE);
    else glDisable(GL_CULL_FACE);
    glCullFace(previousCullFaceMode);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    glBindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);  // (which buffers are drawn to is each framebuffer's own state)
}

void SceneRenderer::SetCSMSplitLambda(float lambda) {
    if (csm_) {
        csm_->SetSplitLambda(lambda);
    }
}

SceneRenderer::PointReading SceneRenderer::ReadPoint(const glm::vec3& world, int r) const {
    PointReading out;
    if (hdrFBO_ == 0 || screenWidth_ == 0 || screenHeight_ == 0) return out;
    const glm::vec4 clip = sceneData_.view_projection_matrix * glm::vec4(world, 1.0f);
    if (clip.w <= 1e-4f) return out;
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    if (std::abs(ndc.x) > 1.0f || std::abs(ndc.y) > 1.0f || std::abs(ndc.z) > 1.0f) return out;
    const int w = static_cast<int>(screenWidth_), h = static_cast<int>(screenHeight_);
    out.onScreen = true;
    out.pixel    = (glm::vec2(ndc) * 0.5f + 0.5f) * glm::vec2(w, h);
    r            = std::clamp(r, 0, 16);
    const int n  = 2 * r + 1;
    const int cx = std::clamp(static_cast<int>(out.pixel.x), 0, w - 1);
    const int cy = std::clamp(static_cast<int>(out.pixel.y), 0, h - 1);
    const int x  = std::clamp(cx - r, 0, std::max(0, w - n));
    const int y  = std::clamp(cy - r, 0, std::max(0, h - n));

    GLint readFb = 0, pack = 4;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFb);
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, hdrFBO_);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    std::vector<float> px(static_cast<size_t>(n) * n * 4, 0.0f);
    glReadPixels(x, y, n, n, GL_RGBA, GL_FLOAT, px.data());
    glm::vec3 sum(0.0f);
    for (int i = 0; i < n * n; ++i) sum += glm::vec3(px[i * 4], px[i * 4 + 1], px[i * 4 + 2]);
    out.radiance = sum / static_cast<float>(n * n);

    // The depth there against the point's own: short of it, something nearer covers the point.
    float depth = 1.0f;
    glReadPixels(cx, cy, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
    const glm::vec4 seen  = glm::inverse(sceneData_.ProjectionMatrix) * glm::vec4(ndc.x, ndc.y, depth * 2.0f - 1.0f, 1.0f);
    const float     there = -seen.z / seen.w;
    const float     own   = -(sceneData_.ViewMatrix * glm::vec4(world, 1.0f)).z;
    out.depthGap = own - there;
    out.hidden   = out.depthGap > 0.02f + 0.01f * own;
    const glm::vec2 mid((static_cast<float>(x + r) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f, (static_cast<float>(y + r) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f);
    const glm::vec4 back = glm::inverse(sceneData_.view_projection_matrix) * glm::vec4(mid, depth * 2.0f - 1.0f, 1.0f);
    out.sampled          = glm::vec3(back) / back.w;

    if (ssaoPass_ && ssaoTexture_ != 0 && ssaoPass_->GetAOFramebuffer() != 0) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, ssaoPass_->GetAOFramebuffer());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        std::vector<float> ao(static_cast<size_t>(n) * n, 1.0f);
        glReadPixels(x, y, n, n, GL_RED, GL_FLOAT, ao.data());
        // The mean, and what is left about the plane a + b x + c y through the square (on a grid
        // round its centre, b and c are each a sum on its own) as the grain.
        float a = 0.0f, bx = 0.0f, cy = 0.0f, xx = 0.0f;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                const float v = ao[static_cast<size_t>(j * n + i)];
                a += v, bx += v * static_cast<float>(i - r), cy += v * static_cast<float>(j - r);
                xx += static_cast<float>((i - r) * (i - r));
            }
        }
        out.ao = a / static_cast<float>(n * n);
        const float b = xx > 0.0f ? bx / xx : 0.0f, c = xx > 0.0f ? cy / xx : 0.0f;
        float       left = 0.0f;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                const float d = ao[static_cast<size_t>(j * n + i)] - (out.ao + b * static_cast<float>(i - r) + c * static_cast<float>(j - r));
                left += d * d;
            }
        }
        out.aoNoise = std::sqrt(left / static_cast<float>(n * n));
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(readFb));
    glPixelStorei(GL_PACK_ALIGNMENT, pack);
    return out;
}

void SceneRenderer::InitHDRFramebuffer() {
    if (hdrFBO_ != 0) return;  // Already initialized
    
    SE_LOG_INFO("[SceneRenderer] Creating HDR framebuffer {}x{}", screenWidth_, screenHeight_);
    
    glGenFramebuffers(1, &hdrFBO_);
    glBindFramebuffer(GL_FRAMEBUFFER, hdrFBO_);
    
    // Color attachment (HDR)
    hdrWidth_ = static_cast<int>(screenWidth_), hdrHeight_ = static_cast<int>(screenHeight_);
    glGenTextures(1, &hdrColorTexture_);
    glBindTexture(GL_TEXTURE_2D, hdrColorTexture_);
    glTexImage2D(GL_TEXTURE_2D, 0, kHdrFormat, screenWidth_, screenHeight_, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hdrColorTexture_, 0);
    
    // Depth attachment (renderbuffer)
    glGenRenderbuffers(1, &hdrDepthRBO_);
    glBindRenderbuffer(GL_RENDERBUFFER, hdrDepthRBO_);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, screenWidth_, screenHeight_);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, hdrDepthRBO_);
    
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        SE_LOG_ERROR("[SceneRenderer] HDR framebuffer incomplete!");
    }
    
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void SceneRenderer::DestroyHDRFramebuffer() {
    if (hdrColorTexture_) {
        glDeleteTextures(1, &hdrColorTexture_);
        hdrColorTexture_ = 0;
    }
    if (hdrDepthRBO_) {
        glDeleteRenderbuffers(1, &hdrDepthRBO_);
        hdrDepthRBO_ = 0;
    }
    if (hdrFBO_) {
        glDeleteFramebuffers(1, &hdrFBO_);
        hdrFBO_ = 0;
    }
}

}  // namespace se
