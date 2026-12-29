#include "engine/renderer/CloudPass.h"
#include "engine/renderer/AtmospherePass.h"
#include "engine/renderer/CloudySky.h"
#include "engine/renderer/VolumetricPass.h"
#include "engine/Shader.h"
#include "engine/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace se {

void CloudPass::Init(uint32_t width, uint32_t height) {
    width_  = width;
    height_ = height;
    shader_          = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/cloud.frag");
    compositeShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/cloud_composite.frag");
    noiseShader_     = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/cloud_noise.frag");
    shadeShader_     = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/cloud_shadow.frag");
    if (!shader_ || shader_->getID() == 0 || !compositeShader_ || compositeShader_->getID() == 0 || !noiseShader_ || noiseShader_->getID() == 0) {
        SE_LOG_ERROR("[CloudPass] Failed to load shaders: no clouds");
        shader_.reset();
        return;
    }
    if (!shadeShader_ || shadeShader_->getID() == 0) {
        SE_LOG_ERROR("[CloudPass] Failed to load the shade shader: the clouds cast no shade");
        shadeShader_.reset();
    }
    float quadVertices[] = {-1.0f, 1.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    glGenVertexArrays(1, &quadVAO_);
    glGenBuffers(1, &quadVBO_);
    glBindVertexArray(quadVAO_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVBO_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
    glBindVertexArray(0);
    SE_LOG_INFO("[CloudPass] Initialized {}x{}", width, height);
}

void CloudPass::Shutdown() {
    if (quadVAO_ != 0) glDeleteVertexArrays(1, &quadVAO_);
    if (quadVBO_ != 0) glDeleteBuffers(1, &quadVBO_);
    if (fbo_ != 0) glDeleteFramebuffers(1, &fbo_);
    if (texture_ != 0) glDeleteTextures(1, &texture_);
    if (shapeNoise_ != 0) glDeleteTextures(1, &shapeNoise_);
    if (detailNoise_ != 0) glDeleteTextures(1, &detailNoise_);
    if (shadeFbo_ != 0) glDeleteFramebuffers(1, &shadeFbo_);
    if (shadeTexture_ != 0) glDeleteTextures(1, &shadeTexture_);
    quadVAO_ = quadVBO_ = fbo_ = texture_ = shapeNoise_ = detailNoise_ = shadeFbo_ = shadeTexture_ = 0;
    shade_ = Shade{};
    shader_.reset();
    compositeShader_.reset();
    noiseShader_.reset();
    shadeShader_.reset();
}

void CloudPass::Resize(uint32_t width, uint32_t height) {
    width_  = width;
    height_ = height;
}

void CloudPass::RenderQuad() {
    glBindVertexArray(quadVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void CloudPass::EnsureTarget() {
    const uint32_t w = std::max(width_ / 2, 1u), h = std::max(height_ / 2, 1u);
    if (fbo_ != 0 && w == targetW_ && h == targetH_) return;
    if (fbo_ == 0) glGenFramebuffers(1, &fbo_);
    if (texture_ != 0) glDeleteTextures(1, &texture_);
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture_, 0);
    targetW_ = w;
    targetH_ = h;
}

// The two noise volumes, drawn a slice at a time (cloud_noise.frag), once.
void CloudPass::MakeNoise() {
    if (shapeNoise_ != 0 || !noiseShader_) return;
    GLint viewport[4], fboWas = 0;
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fboWas);
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    noiseShader_->bind();
    const auto make = [&](GLuint& tex, int size, int kind) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_3D, tex);
        glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, size, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
        glViewport(0, 0, size, size);
        noiseShader_->setInt("uKind", kind);
        for (int z = 0; z < size; ++z) {
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0, z);
            noiseShader_->setFloat("uSlice", (static_cast<float>(z) + 0.5f) / static_cast<float>(size));
            RenderQuad();
        }
        glGenerateMipmap(GL_TEXTURE_3D);
    };
    make(shapeNoise_, 128, 0);
    make(detailNoise_, 64, 1);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fboWas));
    glDeleteFramebuffers(1, &fbo);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    SE_LOG_INFO("[CloudPass] Noise volumes made (128 and 64 cubed)");
}

// What says where there is cloud (cloud_density.glsl), for whichever shader marches it.
void CloudPass::SetDensity(Shader& shader) {
    const CloudSettings& s = settings_;
    shader.setInt("uLayer", s.Layer ? 1 : 0);
    shader.setVec2("uLayerY", glm::vec2(s.LayerBase, s.LayerTop));
    const int n = static_cast<int>(drawn_.size());
    shader.setInt("uVolCount", n);
    if (n > 0) {
        glm::vec4 lo[CloudSettings::kMaxVolumes], hi[CloudSettings::kMaxVolumes], shape[CloudSettings::kMaxVolumes], color[CloudSettings::kMaxVolumes], drift[CloudSettings::kMaxVolumes];
        for (int i = 0; i < n; ++i) {
            const CloudVolume& v = drawn_[static_cast<size_t>(i)];
            lo[i]    = glm::vec4(v.Min, v.Density);
            hi[i]    = glm::vec4(v.Max, v.Fill);
            shape[i] = glm::vec4(1.0f / std::max(v.Billow, 0.01f), v.Detail, v.Smoke ? 1.0f : 0.0f, v.Seed);
            color[i] = glm::vec4(v.Color, std::clamp(v.Age, 0.0f, 1.0f));
            drift[i] = glm::vec4(v.Drift, 0.0f);
        }
        shader.setVec4Array("uVolMin", lo, n);
        shader.setVec4Array("uVolMax", hi, n);
        shader.setVec4Array("uVolShape", shape, n);
        shader.setVec4Array("uVolColor", color, n);
        shader.setVec4Array("uVolDrift", drift, n);
    }
    shader.setFloat("uCoverage", s.Coverage);
    shader.setFloat("uDensity", s.Density);
    shader.setFloat("uScale", s.Scale);
    shader.setFloat("uDetailScale", s.DetailScale);
    shader.setVec3("uWind", s.Wind * s.Time);
}

// The shade the clouds cast, for the frames that follow.
void CloudPass::BindShade(const Shade& shade, const Shader& shader, bool on) {
    // SE_CLOUD_SHADE_NEAR=0: without the volumes' map (the checks measure what it adds to the layer's).
    static const bool nearOff = [] {
        const char* v = std::getenv("SE_CLOUD_SHADE_NEAR");
        return v && v[0] == '0';
    }();
    const bool far_ = on && shade.Texture != 0 && shade.Far.On, near_ = on && shade.Texture != 0 && shade.Near.On && !nearOff;
    shader.setVec4("uCloudShade", glm::vec4(far_ ? 1.0f : 0.0f, near_ ? 1.0f : 0.0f, 0.0f, 0.0f));
    shader.setVec4("uCloudShadeSun", glm::vec4(shade.ToSun, 0.0f));
    shader.setVec4("uCloudShadeFar", glm::vec4(shade.Far.BaseHeight, shade.Far.Middle.x, shade.Far.Middle.y, 1.0f / std::max(shade.Far.Side, 1.0f)));
    shader.setVec4("uCloudShadeNear", glm::vec4(shade.Near.BaseHeight, shade.Near.Middle.x, shade.Near.Middle.y, 1.0f / std::max(shade.Near.Side, 1.0f)));
    glActiveTexture(GL_TEXTURE20);
    glBindTexture(GL_TEXTURE_2D_ARRAY, far_ || near_ ? shade.Texture : 0);
    glActiveTexture(GL_TEXTURE0);
}

void CloudPass::RenderShade() {
    const CloudSettings& s = settings_;
    shade_.Far.On = shade_.Near.On = false;
    if (!shadeShader_ || !s.Shadows || frame_.ToSun.y < 0.08f) return;
    if (shadeFbo_ == 0) {
        glGenFramebuffers(1, &shadeFbo_);
        glGenTextures(1, &shadeTexture_);
        glBindTexture(GL_TEXTURE_2D_ARRAY, shadeTexture_);
        // r: the light let through; g, b: how high what stops it is, and how far it spreads (cloud_shade.glsl).
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA16F, kShadeSize, kShadeSize, 2, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    }
    shade_.Texture = shadeTexture_;
    shade_.ToSun   = frame_.ToSun;
    const float texels = static_cast<float>(kShadeSize);
    auto draw = [&](int layer, const ShadeSquare& map, float top) {
        glBindFramebuffer(GL_FRAMEBUFFER, shadeFbo_);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, shadeTexture_, 0, layer);
        glViewport(0, 0, kShadeSize, kShadeSize);
        shadeShader_->bind();
        SetDensity(*shadeShader_);
        shadeShader_->setInt("uWhat", layer);
        shadeShader_->setInt("uSkyHasIt", layer == 0 && frame_.LitSky ? 1 : 0);
        shadeShader_->setVec2("uMapMiddle", map.Middle);
        shadeShader_->setFloat("uMapSide", map.Side);
        shadeShader_->setVec2("uMapY", glm::vec2(map.BaseHeight, top));
        shadeShader_->setVec3("uToSun", frame_.ToSun);
        RenderQuad();
    };
    // The sky's layer: a square of ground round where the eye's own sun ray meets the layer's
    // base, moved a whole texel at a time (no crawl as the eye moves).
    if (s.Layer && s.LayerTop > s.LayerBase) {
        ShadeSquare& m = shade_.Far;
        m.On         = true;
        m.BaseHeight = s.LayerBase;
        m.Side       = s.ShadowSide;
        const float     t     = (m.BaseHeight - frame_.CameraPos.y) / frame_.ToSun.y;
        const glm::vec3 at    = frame_.CameraPos + frame_.ToSun * std::max(t, 0.0f);
        const float     texel = m.Side / texels;
        m.Middle = glm::vec2(std::floor(at.x / texel) * texel, std::floor(at.z / texel) * texel);
        draw(0, m, s.LayerTop);
    }
    // The volumes: a square of the plane they stand on, round where their shadows fall. Taken
    // from the nearest outwards, for as long as the square stays small enough to be fine (a bank
    // a kilometre off would make every texel of it metres wide).
    if (!drawn_.empty()) {
        const float     sunUp = std::max(frame_.ToSun.y, 0.15f);
        const glm::vec2 throwXZ(-frame_.ToSun.x / sunUp, -frame_.ToSun.z / sunUp);  // m of shadow along the ground per m of height
        glm::vec3       lo(1e30f), hi(-1e30f);
        glm::vec2       mid(0.0f);
        float           side = 0.0f;
        int             taken = 0;
        for (const CloudVolume& v : drawn_) {
            const glm::vec3 nlo = glm::min(lo, v.Min), nhi = glm::max(hi, v.Max);
            // (What the boxes cover of the plane, and what their tops throw beyond that.)
            const glm::vec2 reach = throwXZ * (nhi.y - nlo.y);
            const glm::vec2 a = glm::min(glm::vec2(nlo.x, nlo.z), glm::vec2(nlo.x, nlo.z) + reach), b = glm::max(glm::vec2(nhi.x, nhi.z), glm::vec2(nhi.x, nhi.z) + reach);
            const float     need = std::max(b.x - a.x, b.y - a.y) * 1.06f + 6.0f;
            if (taken > 0 && need > kNearSide) break;
            lo = nlo, hi = nhi, side = need, mid = 0.5f * (a + b);
            ++taken;
        }
        if (taken > 0 && hi.y > lo.y) {
            ShadeSquare& m = shade_.Near;
            m.On         = true;
            m.BaseHeight = lo.y;
            // (A side that grows by steps, a middle that moves by whole texels: a body of smoke that
            // rises and spreads does not drag the map's grid along with it at every frame.)
            m.Side = std::ceil(side / 16.0f) * 16.0f;
            const float texel = m.Side / texels;
            m.Middle = glm::vec2(std::round(mid.x / texel) * texel, std::round(mid.y / texel) * texel);
            draw(1, m, hi.y);
        }
    }
}

// What the march needs to know for the picture (cloud.frag).
void CloudPass::SetMarch() {
    const CloudSettings& s = settings_;
    shader_->bind();
    SetDensity(*shader_);
    BindShade(shade_, *shader_, true);  // (a bank or smoke under the sky's clouds has their shade)
    shader_->setInt("uOverSky", 0);
    shader_->setInt("uHasSky", frame_.SkyCubemap != 0 ? 1 : 0);
    shader_->setFloat("uSkyLod", frame_.SkyLod);
    shader_->setMat4("uInvViewProj", frame_.InvViewProj);
    shader_->setVec3("uCameraPos", frame_.CameraPos);
    shader_->setVec3("uToSun", frame_.ToSun);
    shader_->setVec3("uSunLight", frame_.SunLight);
    shader_->setVec3("uAmbient", s.Ambient);
    shader_->setFloat("uSkyDim", 1.0f - std::clamp(frame_.SkyGain, 0.0f, 1.0f));
    shader_->setFloat("uMaxDistance", s.MaxDistance);
    shader_->setFloat("uFade", s.Fade);
    if (frame_.Atmosphere) {
        frame_.Atmosphere->BindAerial(*shader_, 5);
        frame_.Atmosphere->BindSkyView(*shader_, 6);
    } else {
        shader_->setInt("uAtmAerialOn", 0);
    }
    const GLuint localAir = frame_.LocalAir ? frame_.LocalAir->AirSeen() : 0;
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_2D, localAir);
    glActiveTexture(GL_TEXTURE0);
    shader_->setInt("uLocalAirOn", localAir != 0 ? 1 : 0);
    shader_->setFloat("uSunGain", s.SunGain);
    shader_->setInt("uSteps", s.Steps);
    shader_->setFloat("uStep", s.FirstStep);
    shader_->setFloat("uGrow", s.StepGrowth);
    shader_->setInt("uLightSteps", s.LightSteps);
}

void CloudPass::DrawSky(const glm::mat4& invViewProj, float sunUnit) {
    // (Seen at 0.7 degrees a texel: a third of the picture's steps tell it as well.)
    constexpr int kSteps = 32;
    SetMarch();
    shader_->setMat4("uInvViewProj", invViewProj);
    shader_->setInt("uVolCount", 0);
    shader_->setInt("uAtmAerialOn", 0);
    shader_->setInt("uLocalAirOn", 0);
    shader_->setInt("uSteps", kSteps);
    shader_->setInt("uOverSky", 1);
    shader_->setFloat("uSunUnit", sunUnit);
    RenderQuad();
}

void CloudPass::Execute(GLuint inputTexture, GLuint outputFBO) {
    if (!shader_ || !enabled_) return;
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    MakeNoise();
    EnsureTarget();
    const CloudSettings& s = settings_;
    // The volumes drawn: the nearest to the eye, the nearest first (they are marched in that order).
    drawn_ = s.Volumes;
    const glm::vec3 eye = frame_.CameraPos;
    const auto      away = [&](const CloudVolume& v) {
        const glm::vec3 nearest = glm::clamp(eye, v.Min, v.Max);
        return glm::dot(nearest - eye, nearest - eye) + 1e-3f * glm::dot(0.5f * (v.Min + v.Max) - eye, 0.5f * (v.Min + v.Max) - eye);
    };
    std::sort(drawn_.begin(), drawn_.end(), [&](const CloudVolume& a, const CloudVolume& b) { return away(a) < away(b); });
    if (drawn_.size() > static_cast<size_t>(CloudSettings::kMaxVolumes)) drawn_.resize(static_cast<size_t>(CloudSettings::kMaxVolumes));

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, frame_.DepthTexture);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, shapeNoise_);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_3D, detailNoise_);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_CUBE_MAP, frame_.SkyCubemap);

    // 0. The shade they cast.
    RenderShade();

    if (frame_.LitSky) frame_.LitSky->Advance(*this);

    // 1. The cloud, at half resolution.
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, static_cast<GLsizei>(targetW_), static_cast<GLsizei>(targetH_));
    SetMarch();
    RenderQuad();

    // 2. Over the picture, by depth.
    glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glClear(GL_COLOR_BUFFER_BIT);
    compositeShader_->bind();
    compositeShader_->setInt("uSceneTexture", 0);
    compositeShader_->setInt("uAirTexture", 2);
    compositeShader_->setInt("uDepthTexture", 1);
    // SE_CLOUD_THROUGH=1: what comes through the clouds, in place of the picture (the checks measure it).
    static const bool through = [] {
        const char* v = std::getenv("SE_CLOUD_THROUGH");
        return v && v[0] != 0 && v[0] != '0';
    }();
    compositeShader_->setInt("uShowThrough", through ? 1 : 0);
    compositeShader_->setVec2("uAirTexel", glm::vec2(1.0f / static_cast<float>(targetW_), 1.0f / static_cast<float>(targetH_)));
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, 0);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTexture);
    RenderQuad();
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace se
