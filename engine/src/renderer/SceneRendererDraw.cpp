// One object of the scene drawn with its material: which variant of its shader, what every draw of a pass shares, what is
// the object's own (the scene pass, and the glass after it).
#include <glad/glad.h>

#include <cstdlib>
#include <string>
#include <unordered_set>
#include <vector>

#include "engine/renderer/BakedLight.h"
#include "engine/renderer/Buffer.h"
#include "engine/renderer/InstancedMesh.h"
#include "engine/renderer/LayeredMaterial.h"
#include "engine/renderer/LocalGiPass.h"
#include "engine/renderer/OceanSurface.h"
#include "engine/renderer/RadianceCascadesPass.h"
#include "engine/renderer/SSGIPass.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/TextureMaterial.h"

namespace se {

namespace {

constexpr const char* kShadingParamNames[6] = {"uShadingParams[0]", "uShadingParams[1]", "uShadingParams[2]",
                                               "uShadingParams[3]", "uShadingParams[4]", "uShadingParams[5]"};

// SE_SHADER_PROBE="A,B": each shader drawn with gets its variants with these defines, made once and
// never drawn, for vkgl's SE_VK_SHADER_STATS to measure (what a part of the shader costs in registers).
void ProbeVariants(const std::shared_ptr<Shader>& shader) {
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

// The flags of the material's maps off: the shader then reads the plain values.
void ForgetMaps(Shader& shader) {
    shader.setFloat("uSpecularLoss", 0.0f);
    for (const char* map : {"uHasAlbedo", "uHasNormal", "uHasMetallic", "uHasRoughness", "uHasAO", "uHasEmissive", "uHasMetallicRoughness"}) shader.setInt(map, 0);
}

void SendNoLook(Shader& shader) {
    // Default values when no TextureMaterial
    shader.setInt("uHasAlbedo", 0);
    shader.setInt("uHasNormal", 0);
    shader.setInt("uHasSpecular", 0);
    shader.setInt("uHasAO", 0);
    shader.setInt("uHasMetallic", 0);
    shader.setInt("uHasRoughness", 0);
    shader.setInt("uHasEmissive", 0);
    shader.setInt("uHasMetallicRoughness", 0);
    shader.setVec4("uBaseColor", glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
    shader.setFloat("uSpecularLoss", 0.0f);
    shader.setFloat("uMetallicFactor", 0.0f);
    shader.setFloat("uRoughnessFactor", 0.5f);
    shader.setFloat("uReflectance", 0.5f);
    shader.setFloat("uAOFactor", 1.0f);
    shader.setVec3("uEmissiveColor", glm::vec3(0.0f));
    shader.setFloat("uEmissiveFactor", 0.0f);
    shader.setFloat("uNormalScale", 1.0f);
    shader.setFloat("uShininess", 32.0f);
}

// The baked light of the mesh's place (units 46 and 47, baked_light.glsl).
void BindBaked(Shader& shader, const BakedLight& baked, float preExposure) {
    glActiveTexture(GL_TEXTURE0 + 46);
    glBindTexture(GL_TEXTURE_2D, baked.Map);
    glActiveTexture(GL_TEXTURE0 + 47);
    glBindTexture(GL_TEXTURE_2D_ARRAY, baked.Lean);
    glActiveTexture(GL_TEXTURE0);
    shader.setInt("uBakedKind", static_cast<int>(baked.Kind));
    shader.setInt("uBakedCubic", baked.Cubic ? 1 : 0);
    shader.setInt("uBakedHoldsAll", baked.HoldsSunAndLamps ? 1 : 0);
    shader.setInt("uBakedReflections", baked.Reflections ? 1 : 0);
    shader.setFloat("uBakedScaleUp", preExposure);
}

// The material's own lobes, or none of them.
void SendLobes(Shader& shader, const TextureMaterial* texMat) {
    shader.setFloat("uReflectance", texMat ? texMat->Reflectance : 0.5f);
    shader.setFloat("uClearCoat", texMat ? texMat->ClearCoat : 0.0f);
    shader.setFloat("uClearCoatRoughness", texMat ? texMat->ClearCoatRoughness : 0.0f);
    shader.setFloat("uAnisotropy", texMat ? texMat->Anisotropy : 0.0f);
    shader.setVec3("uAnisotropyDirection", glm::vec3(1.0f, 0.0f, 0.0f));
    shader.setVec3("uSheenColor", texMat ? texMat->SheenColor : glm::vec3(0.0f));
    shader.setFloat("uSheenRoughness", texMat ? texMat->SheenRoughness : 0.0f);
    shader.setVec3("uSubsurfaceColor", glm::vec3(0.0f));
    shader.setFloat("uSubsurfacePower", 0.0f);
    shader.setFloat("uThickness", 0.0f);
    shader.setFloat("uTransmission", 0.0f);
    shader.setFloat("uIOR", 1.5f);
}

}  // namespace

// The shader a submission is drawn with: its material's, or the variant of it with what this draw needs and no more. What is
// rare is kept out of the shader the others use: its mere presence made every pixel of the scene slower.
SceneRenderer::Program SceneRenderer::PickProgram(const Submission& submission) const {
    const std::shared_ptr<Shader> shader = submission.material->GetShader();
    if (!shader) return {};
    ProbeVariants(shader);
    const TextureMaterial* look = submission.textureMaterial.get();
    const int              kind = look ? look->Shading : 0;
    const float            coat = globalMaterialOverride_ ? globalMaterialOverride_->ClearCoat : submission.UseCustomPBR ? 0.0f : look ? look->ClearCoat : 0.0f;
    Program                picked{shader};
    const auto             with = [&](bool on, const char* define) {
        std::shared_ptr<Shader> v = on ? picked.Use->Variant(define) : nullptr;
        if (v) picked.Use = v;
        return v != nullptr;
    };
    const bool wantsLayers = kind == TextureMaterial::kShadingLayered && look->Layers;
    picked.Layered         = with(wantsLayers, "SE_LAYERED");
    // Cut out, two-sided, lit through or fading.
    picked.Cutout = with(!wantsLayers && IsCutout(submission), "SE_CUTOUT");
    // Picked by what model.frag would test (uShading, uClearCoat > 0).
    with(kind == TextureMaterial::kShadingWater, "SE_WATER");
    with(kind == TextureMaterial::kShadingTerrain, "SE_TERRAIN");
    with(kind == TextureMaterial::kShadingFoliage, "SE_FOLIAGE");
    with(coat > 0.0f && !unlit_, "SE_COAT");
    with(look && look->Baked && !unlit_, "SE_BAKED");
    with(unlit_, "SE_UNLIT");
    with(lightingKept_, "SE_RESOLVE");
    with(glassPass_ >= 5, "SE_GLASS_FACTS");
    if (passIsUsual_ && !IsGlass(submission) && !(look && look->Anisotropy != 0.0f)) {
        // (Both made at the first draw: the torch's first light would else wait for the compiler.)
        with(true, "SE_FIXED_PASS");
        picked.Use->Variant("SE_NO_LOCAL_GI");
        with(!(localGi_ && localGiOn_ && localGi_->Active()), "SE_NO_LOCAL_GI");
    }
    // A cluster list: the same program's SE_CLUSTERS variant (ShaderFor).
    if (submission.Cluster >= 0)
        if (std::shared_ptr<Shader> clusters = ClusterVariant(*picked.Use)) picked.Use = clusters;
    picked.Own = picked.Use != shader;
    return picked;
}

// How the material is shaded, where it is not a plain surface (uShading): glass, water, ground, layers.
void SceneRenderer::SendShading(Shader& shader, const Submission& submission, bool layered) const {
    shader.setFloat("uGlass", submission.textureMaterial ? submission.textureMaterial->Glass : 0.0f);
    if (submission.textureMaterial && submission.textureMaterial->Glass > 0.f) {
        const auto* air = postProcessPipeline_ ? postProcessPipeline_->GetPass<AtmospherePass>() : nullptr;
        shader.setFloat("uGlassSkyBlocked", air ? air->BlockedSky(sceneData_.CameraPosition) : 0.f);
    }
    shader.setFloat("uGlassDirt", submission.textureMaterial ? submission.textureMaterial->GlassDirt : 0.0f);
    shader.setInt("uGlassBehindOn", glassBehindOn_ ? 1 : 0);
    shader.setVec3("uGlassTint", submission.textureMaterial ? submission.textureMaterial->GlassTint : glm::vec3(1.0f));
    shader.setInt("uGlassPass", glassPass_);
    shader.setInt("uGlassSolid", submission.textureMaterial && submission.textureMaterial->GlassSolid ? 1 : 0);
    const int shading = submission.textureMaterial ? submission.textureMaterial->Shading : 0;
    shader.setInt("uShading", shading);
    if (shading != 0) {
        for (int i = 0; i < 6; ++i) shader.setVec4(kShadingParamNames[i], submission.textureMaterial->ShadingParams[i]);
        shader.setFloat("uShadingTime", shadingTime_);
    }
    // Water's swells (or none).
    if (shading == TextureMaterial::kShadingWater && submission.textureMaterial->Ocean) submission.textureMaterial->Ocean->Apply(shader);
    else if (shading == TextureMaterial::kShadingWater) OceanSurface::Off(shader);
    // The shading's own map over the ground plan (unit 21) and its tiling detail (unit 22).
    const uint32_t map    = shading != 0 ? submission.textureMaterial->ShadingMap : 0;
    const uint32_t detail = shading != 0 ? submission.textureMaterial->ShadingDetail : 0;
    shader.setInt("uHasShadingMap", map != 0 ? 1 : 0);
    shader.setInt("uHasShadingDetail", detail != 0 ? 1 : 0);
    if (map != 0) {
        shader.setVec4("uShadingMapRect", submission.textureMaterial->ShadingMapRect);
        glActiveTexture(GL_TEXTURE21);
        glBindTexture(GL_TEXTURE_2D, map);
    }
    if (detail != 0) {
        shader.setFloat("uShadingDetailScale", submission.textureMaterial->ShadingDetailScale);
        glActiveTexture(GL_TEXTURE22);
        glBindTexture(GL_TEXTURE_2D, detail);
    }
    // A layered material's textures, in two arrays, and its rules.
    shader.setInt("uHasLayers", layered ? 1 : 0);
    if (layered) submission.textureMaterial->Layers->Apply(shader, submission.textureMaterial->LayersDebug);
    if (map != 0 || detail != 0 || layered) glActiveTexture(GL_TEXTURE0);
}

// What every draw of a pass shares.
void SceneRenderer::SendPass(Shader& shader) const {
    shader.setMat4("uView", sceneData_.ViewMatrix);
    shader.setMat4("uProj", sceneData_.ProjectionMatrix);
    shader.setVec3("uLightDirection", -sceneData_.directional_light.Direction);
    shader.setVec3("uLightColor", sceneData_.directional_light.Color);
    shader.setFloat("uLightIntensity", sceneData_.directional_light.Active
                                            ? sceneData_.directional_light.Intensity
                                            : 0.0f);
    shader.setFloat("uAmbientStrength", sceneData_.AmbientStrength);
    shader.setMat4("uLightSpaceMatrix", sceneData_.LightSpaceMatrix);
    shader.setInt("uShadowMap", 0);
    shader.setInt("uWaveFloor", 32);  // (the swells' floor: read by the vertex shader, OceanSurface)
    // Every sampler keeps a unit of its own whether or not its feature is on. Samplers of
    // different types left on the same unit (they all start on 0) make the draw call
    // invalid, and the object is silently not drawn: with cascades off, or with no IBL
    // cubemaps, the whole scene disappeared.
    shader.setInt("uIrradianceMap", 9);
    shader.setInt("uPrefilteredMap", 10);
    shader.setInt("uDfgLut", 11);
    shader.setInt("uShadowCascades", 12);
    shader.setFloat(
        "uShadowsEnabled",
        sceneData_.ShadowsEnabled && sceneData_.directional_light.Active ? 1.0f : 0.0f);
    shader.setFloat("uAOStrength", sceneData_.AOStrength);
    shader.setFloat("uAORadius", sceneData_.AORadius);
    shader.setInt("uDebugMode", debugMode_);
    shader.setVec3Array("uSH", iblData_.SphericalHarmonics, 9);
    shader.setFloat("uIBLIntensity", iblData_.Intensity);
    shader.setVec3("uSkyColor", iblData_.SkyColor);
    shader.setVec3("uGroundColor", iblData_.GroundColor);
    shader.setFloat("uExposure", sceneData_.Exposure);
}

void SceneRenderer::BindOcclusion(Shader& shader, bool pass) const {
    // Bind SSAO texture if available
    // (Where the screen probes make their short range AO, it stands in for the SSAO, as Lumen's does.)
    const bool probeAo = screenProbeReady_ && screenProbes_ && screenProbes_->Config().ShortRangeAO;
    if (ssaoTexture_ != 0 && !probeAo) {
        // Unit 13: 11 belongs to the DFG lookup table, which is bound later and would
        // be read as if it were the ambient occlusion.
        glActiveTexture(GL_TEXTURE13);
        glBindTexture(GL_TEXTURE_2D, ssaoTexture_);
        if (pass) {
            shader.setInt("uSSAOTexture", 13);
            shader.setInt("uHasSSAO", 1);
            shader.setVec2("uScreenSize", glm::vec2(screenWidth_, screenHeight_));
        }
    } else if (pass) {
        shader.setInt("uHasSSAO", 0);
    }
}

// The material's numbers, or those set over it.
void SceneRenderer::SendLook(Shader& shader, const Submission& submission) const {
    const TextureMaterial* texMat = submission.textureMaterial.get();
    shader.setVec3("uTintCut", texMat ? glm::vec3(1.0f) - texMat->Tint : glm::vec3(0.0f));
    if (texMat) {
        BindSurfaceMaps(shader, *texMat);

        // PBR material parameters from TextureMaterial
        shader.setVec4("uBaseColor", texMat->BaseColor);
        shader.setFloat("uReflectance", 0.5f);
        shader.setVec3("uEmissiveColor", texMat->EmissiveColor);
        shader.setFloat("uEmissiveFactor", preExposure_);
        shader.setFloat("uShininess", texMat->Shininess);
    } else {
        SendNoLook(shader);
    }
    if (texMat && texMat->Baked) BindBaked(shader, *texMat->Baked, preExposure_);
    if (globalMaterialOverride_) SendOverride(shader);
    else if (submission.UseCustomPBR) SendCustomLook(shader, submission);
    else SendLobes(shader, texMat);
}

// One material for the whole scene (for PBR testing).
void SceneRenderer::SendOverride(Shader& shader) const {
    const auto& look = *globalMaterialOverride_;
    // Reset texture flags to force shader to use uniform values
    ForgetMaps(shader);

    // Apply override values
    shader.setVec4("uBaseColor", look.BaseColor);
    shader.setFloat("uMetallicFactor", look.Metallic);
    shader.setFloat("uRoughnessFactor", look.Roughness);
    shader.setFloat("uReflectance", look.Reflectance);
    shader.setFloat("uAOFactor", look.AO);
    shader.setVec3("uEmissiveColor", look.EmissiveColor);
    shader.setFloat("uEmissiveFactor", look.EmissiveFactor * preExposure_);
    shader.setFloat("uNormalScale", look.NormalScale);
    // Advanced PBR
    shader.setFloat("uClearCoat", look.ClearCoat);
    shader.setFloat("uClearCoatRoughness", look.ClearCoatRoughness);
    shader.setFloat("uAnisotropy", look.Anisotropy);
    shader.setVec3("uAnisotropyDirection", look.AnisotropyDirection);
    shader.setVec3("uSheenColor", look.SheenColor);
    shader.setFloat("uSheenRoughness", look.SheenRoughness);
    shader.setVec3("uSubsurfaceColor", look.SubsurfaceColor);
    shader.setFloat("uSubsurfacePower", look.SubsurfacePower);
    shader.setFloat("uThickness", look.Thickness);
    shader.setFloat("uTransmission", look.Transmission);
    shader.setFloat("uIOR", look.IOR);
}

// An object's own numbers, from the material editor.
void SceneRenderer::SendCustomLook(Shader& shader, const Submission& submission) const {
    ForgetMaps(shader);

    shader.setVec4("uBaseColor", submission.BaseColor);
    shader.setFloat("uMetallicFactor", submission.Metallic);
    shader.setFloat("uRoughnessFactor", submission.Roughness);
    shader.setFloat("uReflectance", submission.Reflectance);
    shader.setFloat("uAOFactor", submission.AO);
    shader.setVec3("uEmissiveColor", submission.EmissiveColor);
    shader.setFloat("uEmissiveFactor", submission.EmissiveFactor * preExposure_);
    shader.setFloat("uNormalScale", 1.0f);

    // Default advanced PBR for per-object
    shader.setFloat("uClearCoat", 0.0f);
    shader.setFloat("uClearCoatRoughness", 0.0f);
    shader.setFloat("uAnisotropy", 0.0f);
    shader.setVec3("uAnisotropyDirection", glm::vec3(1.0f, 0.0f, 0.0f));
    shader.setVec3("uSheenColor", glm::vec3(0.0f));
    shader.setFloat("uSheenRoughness", 0.0f);
    shader.setVec3("uSubsurfaceColor", glm::vec3(0.0f));
    shader.setFloat("uSubsurfacePower", 0.0f);
    shader.setFloat("uThickness", 0.0f);
    shader.setFloat("uTransmission", 0.0f);
    shader.setFloat("uIOR", 1.5f);
}

void SceneRenderer::BindSky(Shader& shader, bool pass) const {
    // Bind HDR IBL cubemaps if available
    if (iblData_.HasCubemaps()) {
        if (pass) {
            shader.setInt("uHasIBLCubemaps", 1);
            shader.setFloat("uMaxPrefilteredLod", static_cast<float>(iblData_.PrefilteredMipLevels - 1));
        }

        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_CUBE_MAP, iblData_.IrradianceCubemap);

        glActiveTexture(GL_TEXTURE10);
        glBindTexture(GL_TEXTURE_CUBE_MAP, iblData_.PrefilteredCubemap);

        glActiveTexture(GL_TEXTURE11);
        glBindTexture(GL_TEXTURE_2D, iblData_.DfgLut);
    } else if (pass) {
        shader.setInt("uHasIBLCubemaps", 0);
    }
}

// The indirect light of the pass, by whichever GI made one.
void SceneRenderer::BindIndirect(Shader& shader, bool pass) const {
    uint32_t   map       = 0;
    float      intensity = 1.0f;
    const bool probes    = screenProbeReady_ && screenProbes_;
    if (probes) {
        glActiveTexture(GL_TEXTURE0 + 37);
        glBindTexture(GL_TEXTURE_2D, probeGiSpecTexture_);
        if (pass) shader.setInt("uGISpecMap", 37);
        map = probeGiTexture_, intensity = screenProbeIntensity_;
    } else if (radianceCascades_ && radianceCascades_->IsEnabled()) {
        map = radianceCascades_->GetRadianceTexture();
    } else if (sparseRC_ && sparseRC_->IsEnabled()) {
        map = sparseRC_->GetRadianceTexture();
        if (map != 0) intensity = sparseRC_->GetConfig().GIIntensity;
    } else if (ssgiReady_ && ssgiPass_) {
        map = ssgiPass_->GetRadianceTexture();  // (the pass's Intensity is in the texture already)
    }
    const bool any = probes || map != 0;
    if (any) {
        glActiveTexture(GL_TEXTURE8);
        glBindTexture(GL_TEXTURE_2D, map);
    }
    if (!pass) return;
    if (any) shader.setInt("uGIMap", 8);
    shader.setInt("uHasGI", any ? 1 : 0);
    shader.setInt("uGIFull", probes ? 1 : 0);
    shader.setFloat("uGIIntensity", intensity);
}

void SceneRenderer::BindCascades(Shader& shader, bool pass) const {
    if (csmEnabled_ && csm_ && csm_->IsInitialized()) {
        glActiveTexture(GL_TEXTURE12);
        glBindTexture(GL_TEXTURE_2D_ARRAY, csm_->GetTextureArray());
        if (pass) {
            shader.setInt("uUseCSM", 1);
            shader.setInt("uCascadeCount", CASCADE_COUNT);
            shader.setInt("uShadowCascades", 12);
            // Cascade matrices and split depths (using pre-computed names)
            SendCascades(shader);
            shader.setInt("uVisualizeCascades", visualizeCascades_ ? 1 : 0);
        }
    } else if (pass) {
        shader.setInt("uUseCSM", 0);
        shader.setInt("uVisualizeCascades", 0);
    }
}

void SceneRenderer::DrawSubmission(const Submission& submission) {
    if (!submission.material) return;
    const Program program = PickProgram(submission);
    if (!program.Use) return;
    Shader& shader = *program.Use;
    if (program.Own) submission.material->BindOn(shader);
    else submission.material->Bind();
    if (program.Cutout) BindCutout(shader, submission, false);
    // The uniforms every draw of this pass shares: set at the shader's first draw of the pass, kept by its program after.
    // Their maps and buffers are bound at every draw (the material's draws bind other units in between).
    const bool pass = shader.PassStamp() != passStamp_;
    if (pass) shader.SetPassStamp(passStamp_);
    SendShading(shader, submission, program.Layered);
    shader.setMat4("uModel", submission.Transform);
    shader.setFloat("uReceiveShadows", submission.ReceiveShadows ? 1.0f : 0.0f);
    BindLightingExtras(shader, pass);
    if (pass) SendPass(shader);
    BindOcclusion(shader, pass);
    SendLook(shader, submission);
    BindSky(shader, pass);
    BindIndirect(shader, pass);
    BindCascades(shader, pass);
    BindGlassShadow(shader);
    if (lightingKept_) DrawKeptLight(shader);
    if (submission.vertex_array) DrawShaded(shader, submission, program.Cutout);
}

void SceneRenderer::DrawShaded(Shader& shader, const Submission& submission, bool cutout) {
    const bool      twoSided = cutout && submission.textureMaterial && submission.textureMaterial->TwoSided;
    const GLboolean culled   = twoSided && glIsEnabled(GL_CULL_FACE);
    if (culled) glDisable(GL_CULL_FACE);
    // Laid into the depth already: shaded where it is the nearest, the depth left as it is. (From
    // the G-buffer: everything seen that is not glass, as RenderGBufferPass draws it.)
    const bool prepassed = (cutoutPrepassDone_ && Prepassed(submission)) || (depthReused_ && submission.Seen && !IsGlass(submission));
    GLint      depthFunc = GL_LESS;
    if (prepassed) glGetIntegerv(GL_DEPTH_FUNC, &depthFunc), glDepthFunc(GL_LEQUAL), glDepthMask(GL_FALSE);
    DrawGeometry(shader, submission, &CameraBatches());
    if (prepassed) glDepthFunc(static_cast<GLenum>(depthFunc)), glDepthMask(GL_TRUE);
    if (culled) glEnable(GL_CULL_FACE);

    const uint32_t copies = submission.Batch < 0 ? 1u : CameraBatches().runs[static_cast<size_t>(submission.Batch)].count;
    stats_.VisibleObjects += copies;
    stats_.DrawCalls++;
    stats_.TriangleCount += submission.vertex_array->GetIndexBuffer()->GetCount() / 3 * copies;
}

}  // namespace se
