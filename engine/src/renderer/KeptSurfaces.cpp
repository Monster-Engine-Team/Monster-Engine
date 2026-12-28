// Surfaces lit once a pixel (SceneRenderer.h, KeepsSurface): drawn whole into the G-buffer, lit after.
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <utility>
#include <vector>

#include <glad/glad.h>
#include <gtc/matrix_transform.hpp>

#include "engine/renderer/Buffer.h"
#include "engine/renderer/ClusterRenderer.h"
#include "engine/renderer/Frustum.h"
#include "engine/renderer/GBufferPass.h"
#include "engine/renderer/Material.h"
#include "engine/renderer/OceanSurface.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/Texture.h"
#include "engine/renderer/TextureMaterial.h"
#include "engine/renderer/VertexArray.h"

namespace se {

namespace {

// The units model.frag's SE_RESOLVE reads the kept surfaces from: the layered and the baked materials', which it has none of.
constexpr GLenum kDepthUnit = GL_TEXTURE14, kSurfaceUnit = GL_TEXTURE0 + 46, kNormalUnit = GL_TEXTURE0 + 47;

// Lit by nothing but what packed_surface.glsl holds: a colour map, and none of the rarer parts of the model.
bool Plain(const TextureMaterial& m) {
    const bool shading = m.Shading == 0 || m.Shading == TextureMaterial::kShadingImpostor;
    const bool glows   = m.HasEmissive() || m.EmissiveColor != glm::vec3(0.0f);
    return shading && m.HasAlbedo() && !glows && !m.Baked && m.Glass <= 0.0f && m.ClearCoat <= 0.0f && m.Anisotropy == 0.0f;
}

// The same of what is drawn whole: its colour may be one for all of it, and what is one for a whole material goes in RareSurface's table.
bool PlainSolid(const TextureMaterial& m) {
    return m.Shading == 0 && !m.HasEmissive() && !m.Baked && m.Glass <= 0.0f && m.Anisotropy == 0.0f;
}

// Position, normal and texture coordinate alone: gbuffer.vert hands no tangents on.
bool WithoutTangents(const VertexArray& mesh) {
    const auto& buffers = mesh.GetVertexBuffers();
    return buffers.size() == 1 && buffers[0]->GetLayout().GetElements().size() <= 3;
}

}  // namespace

bool SceneRenderer::CanKeepSurfaces() const {
    static const bool on = [] {
        const char* v = std::getenv("SE_KEEP_SURFACES");
        return !(v && v[0] == '0');
    }();
    if (!on || !Lit() || !depthFromGBuffer_ || globalMaterialOverride_ || !gbufferShader_) return false;
    return KeptShader(false, false) && KeptShader(true, false) && KeptShader(false, true) && KeptShader(true, true);
}

std::shared_ptr<Shader> SceneRenderer::KeptShader(bool cutout, bool card) const {
    std::shared_ptr<Shader> shader = cutout ? gbufferShader_->Variant("SE_CUTOUT") : gbufferShader_;
    if (shader) shader = shader->Variant("SE_MATERIAL");
    return shader && card ? shader->Variant("SE_CARD") : shader;
}

bool SceneRenderer::KeepsSurface(const Submission& s) const {
    if (!keepSurfaces_ || s.Batch < 0 || !s.vertex_array || !s.material || !s.Seen || !s.ReceiveShadows || s.UseCustomPBR) return false;
    if (!s.textureMaterial || !Plain(*s.textureMaterial) || !WithoutTangents(*s.vertex_array)) return false;
    const std::shared_ptr<Shader> shader = s.material->GetShader();
    return shader && shader->Variant("SE_RESOLVE");  // (without it there is nothing to light them with)
}

int SceneRenderer::RareSurface(const TextureMaterial& m) {
    constexpr size_t kMost = 64;  // (model.frag's uRareSurfaces)
    const RareParts  parts{glm::vec4(m.ClearCoat, m.ClearCoatRoughness, m.Reflectance > 0.0f ? m.Reflectance : 0.5f, m.SheenRoughness), glm::vec4(m.SheenColor, 0.0f),
                          glm::vec4(m.EmissiveColor * preExposure_, 0.0f)};
    if (rareSurfaces_.empty()) rareSurfaces_.push_back(RareParts{});
    const auto same = std::find(rareSurfaces_.begin(), rareSurfaces_.end(), parts);
    if (same == rareSurfaces_.end() && rareSurfaces_.size() == kMost) return -1;
    if (same == rareSurfaces_.end()) return rareSurfaces_.push_back(parts), static_cast<int>(rareSurfaces_.size()) - 1;
    return static_cast<int>(same - rareSurfaces_.begin());
}

bool SceneRenderer::KeepsSolid(const Submission& s, const Submission* others) const {
    static const bool on = [] {
        const char* v = std::getenv("SE_KEEP_SOLIDS");
        return !(v && v[0] == '0');
    }();
    if (!on || !keepSurfaces_ || s.Batch >= 0 || !s.ReceiveShadows || s.UseCustomPBR || IsCutout(s)) return false;
    if (!s.textureMaterial || !PlainSolid(*s.textureMaterial)) return false;
    if (s.Cluster >= 0 && clusters_ && clusters_->View() != 0) return false;  // (the debug view's colours are model.frag's)
    const std::shared_ptr<Shader> shader = s.material->GetShader();
    return shader && (others ? shader == others->material->GetShader() : shader->Variant("SE_RESOLVE") != nullptr);
}

void SceneRenderer::BindSurfaceMaps(const Shader& shader, const TextureMaterial& look) {
    int hasAlbedo = 0, hasNormal = 0, hasSpecular = 0, hasAO = 0;
    int hasMetallic = 0, hasRoughness = 0, hasEmissive = 0;
    int hasMetallicRoughness = 0;

    if (look.HasAlbedo()) {
        look.Albedo->Bind(1);
        hasAlbedo = 1;
    }
    if (look.HasNormal()) {
        look.Normal->Bind(2);
        hasNormal = 1;
    }
    if (look.HasSpecular()) {
        look.Specular->Bind(3);
        hasSpecular = 1;
    }
    if (look.HasAO()) {
        look.AO->Bind(4);
        hasAO = 1;
    }
    if (look.HasMetallic()) {
        look.Metallic->Bind(5);
        hasMetallic = 1;
    }
    if (look.HasRoughness()) {
        look.Roughness->Bind(6);
        hasRoughness = 1;
    }
    if (look.HasEmissive()) {
        look.Emissive->Bind(7);
        hasEmissive = 1;
    }
    // glTF's packed map: occlusion red, roughness green, metalness blue.
    if (look.Packed) {
        look.Packed->Bind(6);
        hasMetallicRoughness = 1, hasRoughness = 0, hasMetallic = 0;
        if (!hasAO) look.Packed->Bind(4), hasAO = 1;
    }
    shader.setInt("uMetallicRoughnessMap", 6);

    // Texture sampler bindings
    shader.setInt("uAlbedoMap", 1);
    shader.setInt("uNormalMap", 2);
    shader.setInt("uSpecularMap", 3);
    shader.setInt("uAOMap", 4);
    shader.setInt("uMetallicMap", 5);
    shader.setInt("uRoughnessMap", 6);
    shader.setInt("uEmissiveMap", 7);

    // Texture presence flags
    shader.setInt("uHasAlbedo", hasAlbedo);
    shader.setInt("uHasNormal", hasNormal);
    shader.setInt("uNormalFormat", hasNormal ? look.NormalFormat : 0);
    shader.setInt("uHasSpecular", hasSpecular);
    shader.setInt("uHasAO", hasAO);
    shader.setInt("uHasMetallic", hasMetallic);
    shader.setInt("uHasRoughness", hasRoughness);
    shader.setInt("uHasEmissive", hasEmissive);
    shader.setInt("uHasMetallicRoughness", hasMetallicRoughness);

    shader.setFloat("uMetallicFactor", look.MetallicFactor);
    shader.setFloat("uRoughnessFactor", look.RoughnessFactor);
    shader.setFloat("uAOFactor", 1.0f);
    shader.setFloat("uNormalScale", 1.0f);
}

void SceneRenderer::BeginSurfaces(Shader& shader) const {
    shader.bind();
    shader.setMat4("uView", sceneData_.ViewMatrix);
    shader.setMat4("uProj", sceneData_.ProjectionMatrix);
    OceanSurface::Off(shader);
    shader.setInt("uMoved", 0);
    shader.setInt("uShading", 0);
    shader.setVec3("uBaseColor", glm::vec3(1.0f));
    shader.setVec3("uEmissiveColor", glm::vec3(0.0f));
    shader.setFloat("uEmissiveFactor", 0.0f);
    shader.setFloat("uBaked", 0.0f);
    shader.setFloat("uAOStrength", sceneData_.AOStrength);
    shader.setFloat("uRareSurface", 0.0f);
}

void SceneRenderer::LaySolidSurfaces() {
    const std::shared_ptr<Shader> kept  = KeptShader(false, false);
    const std::shared_ptr<Shader> whole = kept ? kept->Variant("SE_SOLID") : nullptr;
    if (solids_.empty() || !whole) return;
    GLint scene = 0, depthFunc = GL_LESS;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &scene);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    const GLboolean blended = glIsEnabled(GL_BLEND);
    gbuffer_->Bind();
    gbuffer_->SetKeepSurface(GBufferPass::Surface::Alone);
    glDisable(GL_BLEND);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    const Shader* bound = nullptr;
    for (const auto& [s, rare] : solids_) {
        const TextureMaterial& look   = *s->textureMaterial;
        Shader&                shader = ShaderFor(*whole, *s);
        if (&shader != bound) BeginSurfaces(shader), bound = &shader;
        BindSurfaceMaps(shader, look);
        shader.setVec3("uBaseColor", glm::vec3(look.BaseColor));
        shader.setVec3("uTintCut", glm::vec3(1.0f) - look.Tint);
        shader.setFloat("uRareSurface", static_cast<float>(rare));
        DrawGeometry(shader, *s, &CameraBatches());
    }
    glActiveTexture(GL_TEXTURE0);
    glDepthMask(GL_TRUE);
    glDepthFunc(static_cast<GLenum>(depthFunc));
    if (blended) glEnable(GL_BLEND);
    gbuffer_->SetKeepSurface(GBufferPass::Surface::Off);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(scene));  // (of the G-buffer's size: CopyGBufferDepth)
}

std::vector<std::pair<float, const SceneRenderer::Submission*>> SceneRenderer::KeptNearFirst(const Frustum* view) {
    static const bool sorted = [] {
        const char* v = std::getenv("SE_KEPT_NEAR_FIRST");
        return !(v && v[0] == '0');
    }();
    std::vector<std::pair<float, const Submission*>> list;
    const BatchView&                                 seen = CameraBatches();
    for (const Submission& s : sceneData_.Submissions) {
        if (!KeepsSurface(s) || (view && s.BoundsKnown && !view->IsSphereInside(s.Center, s.BoundingRadius + 0.25f))) continue;  // (OffScreen's test)
        const BatchRun& run = seen.runs[static_cast<size_t>(s.Batch)];
        if (run.count == 0) continue;
        float nearest = std::numeric_limits<float>::max();
        for (uint32_t i = run.first; i < run.first + run.count; ++i) nearest = std::min(nearest, glm::distance(glm::vec3(seen.kept[i][3]), sceneData_.CameraPosition));
        list.emplace_back(nearest, &s);
    }
    if (sorted) std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return list;
}

void SceneRenderer::DrawKeptSurfaces(const Frustum* view) {
    const Shader*   bound  = nullptr;
    const GLboolean culled = glIsEnabled(GL_CULL_FACE);
    for (const auto& [distance, submission] : KeptNearFirst(view)) {
        const Submission&      s      = *submission;
        const TextureMaterial& look   = *s.textureMaterial;
        Shader&                shader = *KeptShader(IsCutout(s), IsImpostor(s));
        if (!bound) gbuffer_->SetKeepSurface(GBufferPass::Surface::WithTheRest);
        if (&shader != bound) {
            bound = &shader;
            BeginSurfaces(shader);
        }
        BindSurfaceMaps(shader, look);
        BindCutout(shader, s, true);
        shader.setVec3("uTintCut", glm::vec3(1.0f) - look.Tint);
        // (As the rest of the G-buffer has them: a map's own values are not known here.)
        const float metallic  = look.HasMetallic() || look.Packed ? 0.0f : std::clamp(look.MetallicFactor, 0.0f, 1.0f);
        const float roughness = look.HasRoughness() || look.Packed ? 1.0f : look.RoughnessFactor;
        shader.setFloat("uMirror", metallic * (1.0f - glm::smoothstep(0.1f, 0.5f, roughness)));
        shader.setFloat("uRoughness", roughness);
        const bool bothFaces = look.TwoSided && culled;
        if (bothFaces) glDisable(GL_CULL_FACE);
        DrawGeometry(shader, s, &CameraBatches());
        if (bothFaces) glEnable(GL_CULL_FACE);
    }
    glActiveTexture(GL_TEXTURE0);
    if (bound) gbuffer_->SetKeepSurface(GBufferPass::Surface::Off);
}

void SceneRenderer::LightKeptSurfaces(const Submission& any) {
    glActiveTexture(kDepthUnit);
    glBindTexture(GL_TEXTURE_2D, gbuffer_->GetDepthTexture());
    glActiveTexture(kSurfaceUnit);
    glBindTexture(GL_TEXTURE_2D, gbuffer_->GetSurfaceTexture());
    glActiveTexture(kNormalUnit);
    glBindTexture(GL_TEXTURE_2D, gbuffer_->GetNormalTexture());
    glActiveTexture(GL_TEXTURE0);
    Submission light;  // (no mesh, no maps: DrawSubmission sets the lights and calls DrawKeptLight)
    light.material = any.material;
    lightingKept_  = KeptLight::Plain;
    DrawSubmission(light);
    const bool coated = std::any_of(rareSurfaces_.begin(), rareSurfaces_.end(), [](const RareParts& r) { return r.Coat.x > 0.0f; });
    if (coated) lightingKept_ = KeptLight::Coated, DrawSubmission(light);
    lightingKept_ = KeptLight::None;
}

void SceneRenderer::DrawKeptLight(const Shader& shader) {
    if (rareSurfaces_.empty()) rareSurfaces_.push_back(RareParts{});
    shader.setVec4Array("uRareSurfaces", &rareSurfaces_[0].Coat, static_cast<int>(rareSurfaces_.size() * 3));
    shader.setMat4("uFromScreen", glm::inverse(sceneData_.ProjectionMatrix * sceneData_.ViewMatrix));
    const GLboolean culled = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glBindVertexArray(depthCopyVao_);  // (CopyGBufferDepth's: an empty one)
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    if (culled) glEnable(GL_CULL_FACE);
    stats_.DrawCalls++;
}

}  // namespace se
