// SceneRenderer's part of RoughGlass (SE_GLASS=1): the panes' facts drawn from the glass queue, and its result laid into the
// picture before the panes themselves are drawn over it.
#include <glad/glad.h>

#include <algorithm>

#include "engine/renderer/GBufferPass.h"
#include "engine/renderer/RoughGlass.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/renderer/TextureMaterial.h"

namespace se {

void SceneRenderer::RenderGlass() {
    if (!RoughGlass::Wanted()) return RenderGlassPass();
    const bool bends = glassRefraction_;
    if (bends) RenderSeenThroughGlass();
    glassRefraction_ = false;
    RenderGlassPass();
    glassRefraction_ = bends;
}

void SceneRenderer::DrawGlassFacts(bool solidsOnly) {
    glassPass_ = solidsOnly ? 6 : 5;
    for (const Submission* s : glassQueue_)
        if (Spreads(*s) && (!solidsOnly || s->textureMaterial->GlassSolid)) DrawSubmission(*s);
    glassPass_ = 0;
}

namespace {

float PaneAlpha(const TextureMaterial& look, bool ownRoughness, float roughness) {
    const float rough = look.HasRoughness() ? 1.0f : ownRoughness ? roughness : look.RoughnessFactor;
    return rough * rough > RoughGlass::kClearAlpha ? rough * rough : 0.0f;
}

}  // namespace

// A pane that changes what is seen through it: a flat clear sheet does not, nor may it hide a rough one behind it.
bool SceneRenderer::Spreads(const Submission& s) {
    if (IsWater(s) || !s.textureMaterial || s.textureMaterial->Glass <= 0.0f) return false;
    return PaneAlpha(*s.textureMaterial, s.UseCustomPBR, s.Roughness) > 0.0f || s.textureMaterial->GlassSolid || s.textureMaterial->HasNormal();
}

// The pixels a pane's ball covers at most, first corner and last; all of them for what lies across the eye.
glm::ivec4 SceneRenderer::PixelsOf(const Submission& s, glm::ivec2 size) const {
    const glm::ivec4 all(0, 0, size);
    if (!s.BoundsKnown) return all;
    const glm::vec3 centre(sceneData_.ViewMatrix * glm::vec4(s.Center, 1.0f));
    glm::vec2       lo(1e9f), hi(-1e9f);
    for (int i = 0; i < 8; ++i) {
        const glm::vec3 corner(i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f);
        const glm::vec4 clip = sceneData_.ProjectionMatrix * glm::vec4(centre + corner * s.BoundingRadius, 1.0f);
        if (clip.w < 0.01f) return all;
        const glm::vec2 at = (glm::vec2(clip) / clip.w * 0.5f + 0.5f) * glm::vec2(size);
        lo = glm::min(lo, at), hi = glm::max(hi, at);
    }
    return {glm::clamp(glm::ivec2(glm::floor(lo)), glm::ivec2(0), size), glm::clamp(glm::ivec2(glm::ceil(hi)), glm::ivec2(0), size)};
}

void SceneRenderer::RenderSeenThroughGlass() {
    if (!gbuffer_ || hdrColorTexture_ == 0) return;
    const glm::ivec2 size(gbuffer_->GetWidth(), gbuffer_->GetHeight());
    glm::ivec4       around(size, 0, 0);
    float            alpha = 0.0f;
    bool             bends = false, solid = false;
    for (const Submission* s : glassQueue_) {
        if (!Spreads(*s)) continue;
        const glm::ivec4 pixels = PixelsOf(*s, size);
        if (pixels.z <= pixels.x || pixels.w <= pixels.y) continue;
        around = {glm::min(glm::ivec2(around), glm::ivec2(pixels)), glm::max(glm::ivec2(around.z, around.w), glm::ivec2(pixels.z, pixels.w))};
        alpha  = std::max(alpha, PaneAlpha(*s->textureMaterial, s->UseCustomPBR, s->Roughness));
        bends = true, solid = solid || s->textureMaterial->GlassSolid;
    }
    if (!bends || around.z <= around.x || around.w <= around.y) return;
    GLint frame = 0, viewport[4] = {};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &frame);
    glGetIntegerv(GL_VIEWPORT, viewport);
    const GLboolean culled = glIsEnabled(GL_CULL_FACE), tested = glIsEnabled(GL_DEPTH_TEST), blended = glIsEnabled(GL_BLEND);
    GLint           cullFace = GL_BACK, depthTest = GL_LESS;
    GLboolean       depthWritten = GL_TRUE;
    glGetIntegerv(GL_CULL_FACE_MODE, &cullFace);
    glGetIntegerv(GL_DEPTH_FUNC, &depthTest);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWritten);

    if (!roughGlass_) roughGlass_ = std::make_shared<RoughGlass>();
    const uint32_t   depth = gbuffer_->GetDepthTexture();
    const glm::ivec4 pixels(around.x, around.y, around.z - around.x, around.w - around.y);
    if (roughGlass_->BeginFacts(RoughGlass::Facts::Front, size, pixels)) {
        DrawGlassFacts(false);
        if (solid && roughGlass_->BeginFacts(RoughGlass::Facts::Back, size, pixels)) DrawGlassFacts(true);
        giMarks_.Mark("after: glass, its facts");
        roughGlass_->Execute({.picture = hdrColorTexture_, .depth = depth, .projection = sceneData_.ProjectionMatrix, .pixels = pixels, .alpha = alpha});
        giMarks_.Mark("after: glass, seen through");
    }

    (culled ? glEnable : glDisable)(GL_CULL_FACE);
    (tested ? glEnable : glDisable)(GL_DEPTH_TEST);
    (blended ? glEnable : glDisable)(GL_BLEND);
    glCullFace(static_cast<GLenum>(cullFace));
    glDepthFunc(static_cast<GLenum>(depthTest));
    glDepthMask(depthWritten);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(frame));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
}

}  // namespace se
