#include "engine/renderer/AtmospherePass.h"
#include "DrawStateKeep.h"
#include "engine/Log.h"
#include "engine/Shader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace se {

namespace {
constexpr int kTransW = 256, kTransH = 64, kMulti = 32, kSkyW = 192, kSkyH = 108, kAerial = 32;

GLuint NewTable2D(int w, int h) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

// A table as a float picture (PFM: rows bottom up, RGB), for checks to read the air's own numbers.
void DumpTable(GLuint tex, int w, int h, const std::string& path) {
    std::vector<float> rgba(static_cast<size_t>(w) * h * 4);
    glBindTexture(GL_TEXTURE_2D, tex);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, rgba.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return;
    std::fprintf(f, "PF\n%d %d\n-1.0\n", w, h);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) std::fwrite(&rgba[i * 4], sizeof(float), 3, f);
    std::fclose(f);
}

// The ground's shadow over a ray from height r (km) at cosine mu to the zenith: the planet's
// edge softened over the sun's half-degree (atmosphere.glsl, atmSunAt).
float PlanetLets(float r, float mu, float bottom) {
    const float sinH = bottom / r;
    const float cosH = -std::sqrt(std::max(1.0f - sinH * sinH, 0.0f));
    const float t    = std::clamp((mu - (cosH - 0.0045f)) / 0.009f, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
}  // namespace

glm::vec3 AtmosphereTransmittance(const AtmosphereSettings& air, float altitudeKm, const glm::vec3& dirIn) {
    const glm::vec3 dir = glm::normalize(dirIn);
    const float     r0  = air.BottomKm + std::max(altitudeKm, 0.001f);
    const float     lets = PlanetLets(r0, dir.y, air.BottomKm);
    if (lets <= 0.0f) return glm::vec3(0.0f);
    // Out to the top of the air (as the table does: along the ray, whatever lies under it).
    const glm::vec3 ro(0.0f, r0, 0.0f);
    const float     b = glm::dot(ro, dir), c = glm::dot(ro, ro) - air.TopKm * air.TopKm;
    const float     t = -b + std::sqrt(std::max(b * b - c, 0.0f));
    constexpr int   kSteps = 64;
    const float     dt = t / static_cast<float>(kSteps);
    glm::vec3       depth(0.0f);
    for (int i = 0; i < kSteps; ++i) {
        const float h  = std::max(glm::length(ro + dir * ((static_cast<float>(i) + 0.5f) * dt)) - air.BottomKm, 0.0f);
        const float dm = std::exp(-h / air.MieHeightKm);
        depth += (air.Rayleigh * std::exp(-h / air.RayleighHeightKm) + air.MieExtinct * dm + air.Ozone * std::max(0.0f, 1.0f - std::abs(h - 25.0f) / 15.0f)) * dt;
    }
    return glm::exp(-depth) * lets;
}

void AtmospherePass::Init(uint32_t width, uint32_t height) {
    width_  = width;
    height_ = height;
    const char* quad    = "assets/shaders/postprocess/fullscreen_quad.vert";
    transmittanceShader_ = Shader::CreateFromFiles(quad, "assets/shaders/environment/atmosphere_transmittance.frag");
    multiShader_         = Shader::CreateFromFiles(quad, "assets/shaders/environment/atmosphere_multiscatter.frag");
    skyShader_           = Shader::CreateFromFiles(quad, "assets/shaders/environment/atmosphere_skyview.frag");
    aerialShader_        = Shader::CreateFromFiles(quad, "assets/shaders/environment/atmosphere_aerial.frag");
    applyShader_         = Shader::CreateFromFiles(quad, "assets/shaders/postprocess/aerial_perspective.frag");
    for (const auto* s : {&transmittanceShader_, &multiShader_, &skyShader_, &aerialShader_, &applyShader_}) {
        if (!*s || (*s)->getID() == 0) {
            SE_LOG_ERROR("[Atmosphere] Failed to load its shaders: no air");
            transmittanceShader_.reset();
            return;
        }
    }
    const float quadVertices[] = {-1.0f, 1.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f};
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
    glGenFramebuffers(1, &fbo_);
    transmittance_ = NewTable2D(kTransW, kTransH);
    multi_         = NewTable2D(kMulti, kMulti);
    sky_           = NewTable2D(kSkyW, kSkyH);
    glGenTextures(1, &aerial_);
    glBindTexture(GL_TEXTURE_3D, aerial_);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA16F, kAerial, kAerial, kAerial, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_3D, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    SE_LOG_INFO("[Atmosphere] Initialized");
}

void AtmospherePass::Shutdown() {
    if (quadVAO_ != 0) glDeleteVertexArrays(1, &quadVAO_);
    if (quadVBO_ != 0) glDeleteBuffers(1, &quadVBO_);
    if (fbo_ != 0) glDeleteFramebuffers(1, &fbo_);
    for (GLuint* t : {&transmittance_, &multi_, &sky_, &aerial_}) {
        if (*t != 0) glDeleteTextures(1, t);
        *t = 0;
    }
    quadVAO_ = quadVBO_ = fbo_ = 0;
    ready_ = stillMade_ = false;
    transmittanceShader_.reset();
    multiShader_.reset();
    skyShader_.reset();
    aerialShader_.reset();
    applyShader_.reset();
}

void AtmospherePass::Resize(uint32_t width, uint32_t height) {
    width_  = width;
    height_ = height;
}

void AtmospherePass::RenderQuad() {
    glBindVertexArray(quadVAO_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

float AtmospherePass::CameraR() const { return settings_.BottomKm + std::max((frame_.CameraPos.y - settings_.SeaLevel) * 0.001f, 0.0015f); }

bool AtmospherePass::SameAir(const AtmosphereSettings& a, const AtmosphereSettings& b) const {
    return a.BottomKm == b.BottomKm && a.TopKm == b.TopKm && a.Rayleigh == b.Rayleigh && a.RayleighHeightKm == b.RayleighHeightKm && a.MieScatter == b.MieScatter &&
           a.MieExtinct == b.MieExtinct && a.MieHeightKm == b.MieHeightKm && a.MieG == b.MieG && a.Ozone == b.Ozone && a.GroundAlbedo == b.GroundAlbedo;
}

void AtmospherePass::SetAir(const Shader& s) const {
    const AtmosphereSettings& a = settings_;
    s.setFloat("uAtmBottom", a.BottomKm);
    s.setFloat("uAtmTop", a.TopKm);
    s.setVec3("uAtmRayleigh", a.Rayleigh);
    s.setFloat("uAtmRayleighHeight", a.RayleighHeightKm);
    s.setVec3("uAtmMieScatter", a.MieScatter);
    s.setVec3("uAtmMieExtinct", a.MieExtinct);
    s.setFloat("uAtmMieHeight", a.MieHeightKm);
    s.setFloat("uAtmMieG", a.MieG);
    s.setVec3("uAtmOzone", a.Ozone);
    s.setVec3("uAtmGround", a.GroundAlbedo);
}

void AtmospherePass::SetLights(const Shader& s, float gain, const glm::vec3* toSunOr, bool moon) const {
    const AtmosphereSettings& a = settings_;
    const glm::vec3 sun    = toSunOr ? *toSunOr : a.ToSun;
    const glm::vec3 toSun  = glm::length(sun) > 1e-6f ? glm::normalize(sun) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 toMoon = glm::length(a.ToMoon) > 1e-6f ? glm::normalize(a.ToMoon) : glm::vec3(0.0f, -1.0f, 0.0f);
    s.setVec3("uAtmToSun", toSun);
    s.setVec3("uAtmSunLight", a.SunLight * gain);
    s.setVec3("uAtmToMoon", toMoon);
    s.setVec3("uAtmMoonLight", moon ? a.MoonLight * gain : glm::vec3(0.0f));
    s.setFloat("uAtmCameraR", CameraR());
}

// The sky's light on level ground under the sun at MatchToSun (irradiance, luma): its table made
// for that sun and read back once, summed over the half of the sky above, each way by its cosine.
// (Into the sky table itself: this frame's is made over it straight after.)
float AtmospherePass::MeasureSkyLight() {
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sky_, 0);
    glViewport(0, 0, kSkyW, kSkyH);
    skyShader_->bind();
    SetAir(*skyShader_);
    SetLights(*skyShader_, 1.0f, &settings_.MatchToSun, false);
    skyShader_->setInt("uAtmTransmittance", 0);
    skyShader_->setInt("uAtmMultiScatter", 1);
    RenderQuad();
    std::vector<float> px(static_cast<size_t>(kSkyW) * kSkyH * 4);
    glBindTexture(GL_TEXTURE_2D, sky_);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, px.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    auto luma = [&](int x, int y) {
        const float* p = &px[(static_cast<size_t>(std::clamp(y, 0, kSkyH - 1)) * kSkyW + std::clamp(x, 0, kSkyW - 1)) * 4];
        return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
    };
    auto at = [&](float u, float v) {  // bilinear, u and v as atmSkyViewUv gives them
        const float x = u * kSkyW - 0.5f, y = v * kSkyH - 0.5f;
        const int   x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
        const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
        return (luma(x0, y0) * (1.0f - fx) + luma(x0 + 1, y0) * fx) * (1.0f - fy) + (luma(x0, y0 + 1) * (1.0f - fx) + luma(x0 + 1, y0 + 1) * fx) * fy;
    };
    auto sub = [](float u, int n) { return (u * static_cast<float>(n - 1) + 0.5f) / static_cast<float>(n); };
    const float r = CameraR(), rb = settings_.BottomKm;
    const float zha = 3.14159265f - std::acos(std::clamp(std::sqrt(std::max(r * r - rb * rb, 0.0f)) / r, -1.0f, 1.0f));
    constexpr int kA = 64, kP = 64;
    double        sum = 0.0;
    for (int i = 0; i < kA; ++i) {
        const float a = (static_cast<float>(i) + 0.5f) / kA * 1.5707963f;
        const float v = (1.0f - std::sqrt(std::max(1.0f - a / zha, 0.0f))) * 0.5f;
        for (int j = 0; j < kP; ++j) {
            const float c = std::cos((static_cast<float>(j) + 0.5f) / kP * 3.14159265f);
            const float u = std::sqrt(std::clamp(-c * 0.5f + 0.5f, 0.0f, 1.0f));
            sum += static_cast<double>(at(sub(u, kSkyW), sub(v, kSkyH))) * std::cos(a) * std::sin(a);
        }
    }
    // (Both halves of the sky round the sun's bearing, which the table holds one of.)
    return static_cast<float>(sum * (1.5707963 / kA) * (3.14159265 / kP) * 2.0);
}

void AtmospherePass::MakeStillTables() {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, transmittance_, 0);
    glViewport(0, 0, kTransW, kTransH);
    transmittanceShader_->bind();
    SetAir(*transmittanceShader_);
    RenderQuad();
    // (Read by the next table: drawn into one, read from the other.)
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, multi_, 0);
    glViewport(0, 0, kMulti, kMulti);
    multiShader_->bind();
    SetAir(*multiShader_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, transmittance_);
    multiShader_->setInt("uAtmTransmittance", 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    multiShader_->setInt("uAtmMultiScatter", 1);
    RenderQuad();
    madeFor_   = settings_;
    stillMade_ = true;
}

bool AtmospherePass::Update() {
    ready_ = false;
    if (!settings_.Enabled || !transmittanceShader_) return false;
    const DrawStateKeep keep;
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    if (!stillMade_ || !SameAir(settings_, madeFor_)) MakeStillTables();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, transmittance_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, multi_);
    // The scattered light's scale, measured again only when what it is matched to changed.
    if (settings_.MatchSkyLight > 0.0f) {
        const AtmosphereSettings& m = matchedFor_;
        if (!matched_ || !SameAir(settings_, m) || m.MatchSkyLight != settings_.MatchSkyLight || m.MatchToSun != settings_.MatchToSun || m.SunLight != settings_.SunLight) {
            measured_   = MeasureSkyLight();
            skyGain_    = measured_ > 1e-9f ? settings_.MatchSkyLight / measured_ : 1.0f;
            matched_    = true;
            matchedFor_ = settings_;
            SE_LOG_INFO("[atmosphere] sky light {:.3f} matched to {:.3f}: scattered light x{:.2f}", measured_, settings_.MatchSkyLight, skyGain_);
        }
    } else {
        skyGain_ = 1.0f;
        matched_ = false;
    }
    // The sky from the eye's height.
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sky_, 0);
    glViewport(0, 0, kSkyW, kSkyH);
    skyShader_->bind();
    SetAir(*skyShader_);
    SetLights(*skyShader_, skyGain_ * lightScale_);
    skyShader_->setInt("uAtmTransmittance", 0);
    skyShader_->setInt("uAtmMultiScatter", 1);
    RenderQuad();
    // The air between the eye and the world, a slice at a time.
    glViewport(0, 0, kAerial, kAerial);
    aerialShader_->bind();
    SetAir(*aerialShader_);
    SetLights(*aerialShader_, skyGain_ * lightScale_);
    aerialShader_->setInt("uAtmTransmittance", 0);
    aerialShader_->setInt("uAtmMultiScatter", 1);
    aerialShader_->setMat4("uInvViewRot", frame_.InvViewRot);
    aerialShader_->setFloat("uAtmAerialKm", settings_.AerialKm);
    for (int z = 0; z < kAerial; ++z) {
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, aerial_, 0, z);
        aerialShader_->setInt("uSlice", z);
        RenderQuad();
    }
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    ready_ = true;
    // SE_ATM_DUMP=<folder>: the tables and what they were made for, once, on the 120th frame.
    if (++updates_ == 120) {
        if (const char* dir = std::getenv("SE_ATM_DUMP"); dir && dir[0]) {
            const std::string d(dir);
            DumpTable(transmittance_, kTransW, kTransH, d + "/atm_transmittance.pfm");
            DumpTable(multi_, kMulti, kMulti, d + "/atm_multi.pfm");
            DumpTable(sky_, kSkyW, kSkyH, d + "/atm_skyview.pfm");
            FILE* f = nullptr;
            if (fopen_s(&f, (d + "/atm_inputs.txt").c_str(), "w") == 0 && f) {
                const AtmosphereSettings& a = settings_;
                std::fprintf(f, "toSun %g %g %g\nsunLight %g %g %g\ncameraR %.6f\nmieScatter %g %g %g\nmieExtinct %g %g %g\nmieHeight %g\nmieG %g\n", a.ToSun.x, a.ToSun.y, a.ToSun.z,
                             a.SunLight.x, a.SunLight.y, a.SunLight.z, CameraR(), a.MieScatter.x, a.MieScatter.y, a.MieScatter.z, a.MieExtinct.x, a.MieExtinct.y, a.MieExtinct.z,
                             a.MieHeightKm, a.MieG);
                std::fclose(f);
            }
            SE_LOG_INFO("[atmosphere] tables written to {}", d);
        }
    }
    return true;
}

void AtmospherePass::BindSky(const Shader& shader, int unit) const {
    SetAir(shader);
    SetLights(shader, lightScale_);  // (the sun's disc: its own light)
    shader.setFloat("uAtmSunRadius", settings_.SunRadius);
    shader.setInt("uAtmOn", ready_ ? 1 : 0);
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, transmittance_);
    glActiveTexture(GL_TEXTURE0 + unit + 1);
    glBindTexture(GL_TEXTURE_2D, multi_);
    glActiveTexture(GL_TEXTURE0 + unit + 2);
    glBindTexture(GL_TEXTURE_2D, sky_);
    glActiveTexture(GL_TEXTURE0);
    shader.setInt("uAtmTransmittance", unit);
    shader.setInt("uAtmMultiScatter", unit + 1);
    shader.setInt("uAtmSkyView", unit + 2);
}

void AtmospherePass::BindAerial(const Shader& shader, int unit) const {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, aerial_);
    glActiveTexture(GL_TEXTURE0);
    shader.setInt("uAtmAerial", unit);
    shader.setFloat("uAtmAerialKm", settings_.AerialKm);
    shader.setInt("uAtmAerialOn", ready_ ? 1 : 0);
}

void AtmospherePass::BindSkyView(const Shader& shader, int unit) const {
    SetAir(shader);
    shader.setFloat("uAtmCameraR", CameraR());
    shader.setVec3("uAtmToSun", glm::length(settings_.ToSun) > 1e-6f ? glm::normalize(settings_.ToSun) : glm::vec3(0.0f, 1.0f, 0.0f));
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, sky_);
    glActiveTexture(GL_TEXTURE0);
    shader.setInt("uAtmSkyView", unit);
}

void AtmospherePass::BindShelters(const Shader& shader, const glm::vec3& eye) const {
    // Near the eye, even a short segment of fully sunlit air can veil a dark
    // interior. Keep the two nearest rooms for a doorway shared by both.
    const glm::mat4* rooms[2]{};
    float distances[2]{4.f, 4.f};
    for (const auto& m : shelters_) {
        const glm::vec3 d = glm::max(glm::abs(glm::vec3(m * glm::vec4(eye, 1.f))) - 1.f, glm::vec3(0.f));
        const float r2 = glm::dot(d, d);
        if (r2 >= distances[1]) continue;
        const int i = r2 < distances[0] ? 0 : 1;
        if (!i) rooms[1] = rooms[0], distances[1] = distances[0];
        rooms[i] = &m;
        distances[i] = r2;
    }
    shader.setInt("uShelters", rooms[1] ? 2 : rooms[0] ? 1 : 0);
    if (rooms[0]) shader.setMat4("uRoomA", *rooms[0]);
    if (rooms[1]) shader.setMat4("uRoomB", *rooms[1]);
}

void AtmospherePass::Execute(GLuint inputTexture, GLuint outputFBO) {
    if (!enabled_ || !applyShader_) return;
    glBindFramebuffer(GL_FRAMEBUFFER, outputFBO);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    applyShader_->bind();
    BindShelters(*applyShader_, frame_.CameraPos);
    applyShader_->setInt("uInput", 0);
    applyShader_->setInt("uDepth", 1);
    applyShader_->setInt("uAerial", 2);
    const bool local = frame_.FogVolume && frame_.FogRange.x > 0 && frame_.FogRange.y > frame_.FogRange.x && std::isfinite(frame_.FogRange.y);
    applyShader_->setInt("uLocalAir", 3);
    applyShader_->setVec2("uLocalRange", local ? glm::vec2(frame_.FogRange.y, 1.f / std::log(frame_.FogRange.y / frame_.FogRange.x)) : glm::vec2(0.f));
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_3D, local ? frame_.FogVolume : aerial_);
    applyShader_->setMat4("uInvViewProj", frame_.InvViewProj);
    applyShader_->setVec3("uCameraPos", frame_.CameraPos);
    applyShader_->setFloat("uAtmAerialKm", settings_.AerialKm);
    applyShader_->setInt("uOn", ready_ ? 1 : 0);  // (not made this frame: the picture goes through as it is)
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, aerial_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, frame_.DepthTexture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTexture);
    RenderQuad();
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace se
