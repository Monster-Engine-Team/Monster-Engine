#include "engine/renderer/VolumetricPass.h"
#include "engine/renderer/SunReach.h"
#include "engine/Shader.h"
#include "engine/Log.h"

#include <algorithm>
#include <imgui.h>
#include <string>

namespace se {

void VolumetricPass::Init(uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;

    shader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/volumetric.frag"
    );
    compositeShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/volumetric_composite.frag"
    );
    dustShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/dust.vert",
        "assets/shaders/postprocess/dust.frag"
    );
    if (!shader_ || shader_->getID() == 0 || !compositeShader_ || compositeShader_->getID() == 0) {
        SE_LOG_ERROR("[VolumetricPass] Failed to load shaders");
        return;
    }
    if (!dustShader_ || dustShader_->getID() == 0) {
        SE_LOG_ERROR("[VolumetricPass] Failed to load the dust shader: no dust");
        dustShader_.reset();
    }
    resolveShader_ = Shader::CreateFromFiles(
        "assets/shaders/postprocess/fullscreen_quad.vert",
        "assets/shaders/postprocess/volumetric_resolve.frag"
    );
    if (!resolveShader_ || resolveShader_->getID() == 0) {
        SE_LOG_ERROR("[VolumetricPass] Failed to load the resolve shader: each frame's air alone");
        resolveShader_.reset();
    }

    float quadVertices[] = {
        -1.0f,  1.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 0.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
        -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 1.0f
    };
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

    SE_LOG_INFO("[VolumetricPass] Initialized {}x{}", width, height);
}

void VolumetricPass::Shutdown() {
    if (quadVAO_ != 0) {
        glDeleteVertexArrays(1, &quadVAO_);
        quadVAO_ = 0;
    }
    if (dustVAO_ != 0) glDeleteVertexArrays(1, &dustVAO_);
    dustVAO_ = 0;
    if (quadVBO_ != 0) {
        glDeleteBuffers(1, &quadVBO_);
        quadVBO_ = 0;
    }
    if (airFBO_ != 0) glDeleteFramebuffers(1, &airFBO_);
    if (airTexture_ != 0) glDeleteTextures(1, &airTexture_);
    airFBO_ = airTexture_ = 0;
    for (int i = 0; i < 2; ++i) {
        if (keptFBO_[i] != 0) glDeleteFramebuffers(1, &keptFBO_[i]);
        if (keptTexture_[i] != 0) glDeleteTextures(1, &keptTexture_[i]);
        keptFBO_[i] = keptTexture_[i] = 0;
    }
    keptValid_ = false;
    shader_.reset();
    scatterShader_.reset();
    compositeShader_.reset();
    dustShader_.reset();
    resolveShader_.reset();
}

void VolumetricPass::Resize(uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;
}

// The half-resolution targets (this frame's air, and the two kept in turn), made (again) when
// the picture's size changes.
void VolumetricPass::EnsureTarget() {
    const uint32_t w = width_ / 2 > 0 ? width_ / 2 : 1, h = height_ / 2 > 0 ? height_ / 2 : 1;
    if (airFBO_ != 0 && w == airWidth_ && h == airHeight_) return;
    auto make = [&](GLuint& fbo, GLuint& texture) {
        if (fbo == 0) glGenFramebuffers(1, &fbo);
        if (texture != 0) glDeleteTextures(1, &texture);
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    };
    make(airFBO_, airTexture_);
    make(keptFBO_[0], keptTexture_[0]);
    make(keptFBO_[1], keptTexture_[1]);
    keptValid_ = false;
    airWidth_  = w;
    airHeight_ = h;
}

// The pass that works out the air: volumetric.frag, or with gi::AirLight volumetric_scatter.frag, made when first asked for.
Shader& VolumetricPass::AirShader() {
    if (!frame_.NewAir) return *shader_;
    if (!scatterShader_) scatterShader_ = Shader::CreateFromFiles("assets/shaders/postprocess/fullscreen_quad.vert", "assets/shaders/postprocess/volumetric_scatter.frag");
    return scatterShader_ && scatterShader_->getID() != 0 ? *scatterShader_ : *shader_;
}

void VolumetricPass::SetScatterUniforms(Shader& shader) const {
    constexpr int kUnit = 6, kLampSteps = 8;
    shader.setInt("uAirToEye", kUnit);
    shader.setInt("uAirLightOn", frame_.Air.ToEye ? 1 : 0);
    shader.setVec3("uAirSlices", frame_.Air.Slices);
    shader.setVec3("uAirAxis", -glm::vec3(glm::transpose(frame_.View)[2]));
    shader.setInt("uLampSteps", kLampSteps);
    glActiveTexture(GL_TEXTURE0 + kUnit);
    glBindTexture(GL_TEXTURE_3D, frame_.Air.ToEye);
    glActiveTexture(GL_TEXTURE0);
}

// What the air pass and the dust share: the frame's matrices, the sun and its cascades, the lamps.
void VolumetricPass::SetAirUniforms(Shader& shader, bool csm, int lights, int spots) {
    shader.bind();
    shader.setInt("uSkyNear", skyNear_ ? 1 : 0);
    shader.setInt("uDepthTexture", 1);
    shader.setInt("uShadowCascades", 2);
    shader.setMat4("uInvViewProj", frame_.InvViewProj);
    shader.setMat4("uView", frame_.View);
    shader.setVec3("uCameraPos", frame_.CameraPos);
    shader.setVec3("uToSun", frame_.ToSun);
    shader.setVec3("uSunColor", frame_.SunColor);
    shader.setFloat("uSunIntensity", frame_.SunIntensity);
    shader.setInt("uUseCSM", csm ? 1 : 0);
    CloudPass::BindShade(frame_.CloudShade, shader, frame_.CloudShadeOn);
    shader.setInt("uCascadeCount", frame_.CascadeCount);
    if (frame_.Sun) frame_.Sun->Bind(shader);
    else shader.setInt("uSunReachOn", 0);
    for (int i = 0; i < 4; ++i) {
        const std::string index = "[" + std::to_string(i) + "]";
        shader.setMat4(("uCascadeMatrices" + index).c_str(), frame_.CascadeMatrices[i]);
        shader.setFloat(("uCascadeSplits" + index).c_str(), frame_.CascadeSplits[i]);
    }
    shader.setFloat("uDensity", density_);
    shader.setFloat("uFogDensity", fogDensity_);
    shader.setFloat("uFogFalloff", fogFalloff_);
    shader.setFloat("uFogBase", fogBase_);
    shader.setFloat("uAnisotropy", anisotropy_);
    shader.setFloat("uMaxDistance", maxDistance_);
    shader.setFloat("uFarDistance", farDistance_ > maxDistance_ ? farDistance_ : maxDistance_);
    shader.setInt("uSteps", steps_);
    shader.setVec3("uAmbient", ambient_);
    shader.setInt("uFogGiOn", frame_.FogGi ? 1 : 0);
    shader.setMat4("uFogGiViewProj", frame_.FogGiViewProj);
    shader.setVec2("uFogGiRange", frame_.FogGiRange);
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_3D, frame_.FogGi);
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_3D, frame_.FogGiDirectional);
    glActiveTexture(GL_TEXTURE0);
    shader.setFloat("uTime", time_);
    shader.setInt("uLightCount", lights);
    if (lights > 0) {
        shader.setVec4Array("uLightPosRange", frame_.LightPosRange, lights);
        shader.setVec4Array("uLightColor", frame_.LightColor, lights);
        shader.setVec4Array("uLightDirCone", frame_.LightDirCone, lights);
        shader.setVec4Array("uLightExtra", frame_.LightExtra, lights);
    }
    shader.setInt("uSpotShadowCount", spots);
    for (int i = 0; i < spots && i < 8; ++i) {
        const std::string name = "uSpotShadowMatrix[" + std::to_string(i) + "]";
        shader.setMat4(name.c_str(), frame_.SpotShadowMatrices[i]);
    }
}

void VolumetricPass::Execute(GLuint inputTexture, GLuint outputFBO) {
    airSeen_ = 0;
    if (!shader_ || !compositeShader_ || !enabled_) return;
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    EnsureTarget();
    time_ = time_ > 1000.0f ? 0.0f : time_ + 1.0f / 60.0f;
    const bool csm    = frame_.UseCSM && frame_.CascadeArray != 0 && frame_.CascadeCount > 0;
    const int  lights = frame_.LightCount < kMaxLights ? frame_.LightCount : kMaxLights;
    const int  spots  = frame_.SpotShadowArray != 0 ? frame_.SpotShadowCount : 0;
    const bool air    = density_ > 0.0f || fogDensity_ > 0.0f;

    // 1. The air, at half resolution (none: the target is cleared and the picture goes through).
    glBindFramebuffer(GL_FRAMEBUFFER, airFBO_);
    glViewport(0, 0, static_cast<GLsizei>(airWidth_), static_cast<GLsizei>(airHeight_));
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, frame_.DepthTexture);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY, csm ? frame_.CascadeArray : 0);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D_ARRAY, spots > 0 ? frame_.SpotShadowArray : 0);
    if (air) {
        CheckScatter(csm, lights, spots);
        Shader& shader = AirShader();
        SetAirUniforms(shader, csm, lights, spots);
        if (frame_.NewAir) SetScatterUniforms(shader);
        RenderQuad();
    } else {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    // 1b. Laid over the air kept from the frames before (volumetric_resolve.frag): this frame's
    // grain averaged out. The first frame, or after a frame without air, keeps nothing.
    GLuint airSeen = airTexture_;
    if (air && resolveShader_) {
        const int next = 1 - kept_;
        glBindFramebuffer(GL_FRAMEBUFFER, keptFBO_[next]);
        resolveShader_->bind();
        resolveShader_->setInt("uAirTexture", 0);
        resolveShader_->setInt("uHistory", 2);
        resolveShader_->setInt("uDepthTexture", 1);
        resolveShader_->setMat4("uInvViewProj", frame_.InvViewProj);
        resolveShader_->setMat4("uPrevViewProj", prevViewProj_);
        resolveShader_->setVec2("uAirTexel", glm::vec2(1.0f / static_cast<float>(airWidth_), 1.0f / static_cast<float>(airHeight_)));
        resolveShader_->setFloat("uKeep", keptValid_ ? keep_ : 0.0f);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        glBindTexture(GL_TEXTURE_2D, keptTexture_[kept_]);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, airTexture_);
        RenderQuad();
        kept_         = next;
        keptValid_    = true;
        prevViewProj_ = glm::inverse(frame_.InvViewProj);
        airSeen       = keptTexture_[next];
    } else {
        keptValid_ = false;
    }

    airSeen_ = airSeen;

    // 2. Over the picture.
    glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glClear(GL_COLOR_BUFFER_BIT);
    compositeShader_->bind();
    compositeShader_->setInt("uSceneTexture", 0);
    compositeShader_->setInt("uAirTexture", 2);
    compositeShader_->setInt("uDepthTexture", 1);
    compositeShader_->setVec2("uAirTexel", glm::vec2(1.0f / static_cast<float>(airWidth_), 1.0f / static_cast<float>(airHeight_)));
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glBindTexture(GL_TEXTURE_2D, airSeen);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTexture);
    RenderQuad();

    // 3. The dust, added at full resolution: a speck is about a pixel wide.
    if (dust_ > 0.0f && dustShader_) {
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, csm ? frame_.CascadeArray : 0);
        SetAirUniforms(*dustShader_, csm, lights, spots);
        DrawDust(glm::vec2(static_cast<float>(viewport[2] > 0 ? viewport[2] : 1), static_cast<float>(viewport[3] > 0 ? viewport[3] : 1)));
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    }

    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_DEPTH_TEST);
}

// A triangle for each cell of air (dust.vert) in the box round what the eye sees of the first metres.
void VolumetricPass::DrawDust(const glm::vec2& screen) {
    constexpr float kCell = 0.12f, kReach = 3.5f;  // (dust.glsl's kDustCell and kDustReach)
    const glm::vec3 ahead = -glm::vec3(glm::transpose(frame_.View)[2]);
    glm::vec3       lo = frame_.CameraPos, hi = lo;
    for (const glm::vec2 corner : {glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(-1.0f, 1.0f), glm::vec2(1.0f, 1.0f)}) {
        const glm::vec4 p   = frame_.InvViewProj * glm::vec4(corner, 1.0f, 1.0f);
        const glm::vec3 way = glm::vec3(p) / p.w - frame_.CameraPos;
        const glm::vec3 at  = frame_.CameraPos + way * (kReach / std::max(glm::dot(way, ahead), 1e-4f));
        lo = glm::min(lo, at), hi = glm::max(hi, at);
    }
    const glm::ivec3 from  = glm::ivec3(glm::floor(lo / kCell));
    const glm::ivec3 cells = glm::min(glm::ivec3(glm::floor(hi / kCell)) - from + 1, glm::ivec3(256));
    dustShader_->setFloat("uDust", dust_);
    dustShader_->setVec2("uScreen", screen);
    dustShader_->setMat4("uViewProj", glm::inverse(frame_.InvViewProj));
    glUniform3i(glGetUniformLocation(dustShader_->getID(), "uCellsFrom"), from.x, from.y, from.z);
    glUniform3i(glGetUniformLocation(dustShader_->getID(), "uCells"), cells.x, cells.y, cells.z);
    const bool traced = frame_.OccluderNodes != 0 && frame_.OccluderShapes != 0;
    dustShader_->setInt("uOccluderCount", traced ? frame_.OccluderCount : 0);
    if (traced) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, frame_.OccluderNodes);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, frame_.OccluderShapes);
    }
    const GLboolean culled = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    if (!dustVAO_) glGenVertexArrays(1, &dustVAO_);
    glBindVertexArray(dustVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 3 * cells.x * cells.y * cells.z);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (culled) glEnable(GL_CULL_FACE);
}

void VolumetricPass::RenderUI() {
    ImGui::SliderFloat("Haze (per m)", &density_, 0.0f, 0.2f, "%.4f");
    ImGui::SliderFloat("Fog at its base (per m)", &fogDensity_, 0.0f, 0.3f, "%.4f");
    ImGui::SliderFloat("Fog falloff (per m)", &fogFalloff_, 0.01f, 2.0f);
    ImGui::SliderFloat("Fog base height", &fogBase_, -20.0f, 50.0f);
    ImGui::SliderFloat("Anisotropy", &anisotropy_, 0.0f, 0.9f);
    ImGui::SliderFloat("Stepped distance", &maxDistance_, 10.0f, 200.0f);
    ImGui::SliderInt("Steps", &steps_, 4, 48);
    ImGui::SliderFloat("Dust", &dust_, 0.0f, 3.0f);
    ImGui::SliderFloat("Kept from frames before", &keep_, 0.0f, 0.97f);
}

void VolumetricPass::RenderQuad() {
    glBindVertexArray(quadVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

} // namespace se