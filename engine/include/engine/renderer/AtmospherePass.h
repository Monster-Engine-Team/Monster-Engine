#pragma once
/**
 * AtmospherePass.h - A planet's air: the sky, the sun's disc and the air between the eye and the world
 *
 * Worked out from what is in the air (Hillaire 2020, with Bruneton's table layouts), on the GPU:
 *   - transmittance (256 x 64): from any height, along any way over the horizon, the share of the
 *     light that gets out of the air. Made when the air changes.
 *   - multiple scattering (32 x 32): the light scattered twice and more, summed as a series.
 *     Made when the air changes.
 *   - the sky (192 x 108): as the eye sees it from its height, sun and moon where they are.
 *     Every frame, before the sky is drawn (Update).
 *   - the aerial table (32 x 32 x 32): over the screen and out to AerialKm, the light the air
 *     scatters towards the eye and how much of what is behind it lets through. Every frame.
 * The sky is drawn from the sky table (skybox.frag), the sun's disc as its light over its
 * half-degree, dimmed and reddened by the air; the world is laid over with the aerial table
 * (Execute, after the scene, before the rest of the air); the clouds read it at their distance.
 * Off (and free) until SceneRenderer::SetAtmosphere turns it on.
 */

#include "engine/renderer/PostProcessPass.h"
#include <glm.hpp>
#include <memory>
#include <vector>

namespace se {

class Shader;

struct AtmosphereSettings {
    bool      Enabled = false;
    // The planet (km) and what is in its air (per km at the ground; the Earth's, clear day).
    float     BottomKm = 6360.0f, TopKm = 6460.0f;
    glm::vec3 Rayleigh{5.802e-3f, 13.558e-3f, 33.1e-3f};
    float     RayleighHeightKm = 8.0f;
    glm::vec3 MieScatter{3.996e-3f};
    glm::vec3 MieExtinct{4.440e-3f};
    float     MieHeightKm = 1.2f;
    float     MieG = 0.8f;
    glm::vec3 Ozone{0.650e-3f, 1.881e-3f, 0.085e-3f};
    glm::vec3 GroundAlbedo{0.3f};
    // The light: the sun's and the moon's above the air, in the renderer's units, and the ways to them.
    glm::vec3 ToSun{0.0f, 1.0f, 0.0f};
    glm::vec3 SunLight{0.0f};
    glm::vec3 ToMoon{0.0f, -1.0f, 0.0f};
    glm::vec3 MoonLight{0.0f};
    float     SunRadius = 0.004675f;  // rad: half the sun's width
    float     SeaLevel = 0.0f;        // world y of the planet's ground (m)
    float     AerialKm = 100.0f;      // how far the aerial table reaches
    // The sky's light matched to another's (0: as the air makes it). Under the sun at MatchToSun,
    // the light the sky gives level ground (irradiance, luma) is made MatchSkyLight by scaling all
    // the light the air scatters: the sky, and the air over the world and the clouds. The sun's
    // own light, its disc and what the air takes out of a beam stay as they are.
    float     MatchSkyLight = 0.0f;
    glm::vec3 MatchToSun{0.0f, 1.0f, 0.0f};
};

// The share of the light that comes through the air from `altitudeKm` along `dir` (world, y up)
// out to space, and 0 where the planet stands in the way: the same air as the GPU's tables.
glm::vec3 AtmosphereTransmittance(const AtmosphereSettings& air, float altitudeKm, const glm::vec3& dir);

class AtmospherePass : public PostProcessPass {
public:
    struct Frame {
        GLuint    DepthTexture = 0;
        GLuint    FogVolume = 0;  // Borrowed for this frame. Alpha holds local sky occlusion.
        glm::vec2 FogRange{};
        glm::mat4 InvViewProj{1.0f};
        glm::mat4 InvViewRot{1.0f};  // clip space to world directions: the projection and the view's rotation only
        glm::vec3 CameraPos{0.0f};
    };

    AtmospherePass() { enabled_ = false; }
    ~AtmospherePass() override = default;

    void        Init(uint32_t width, uint32_t height) override;
    void        Shutdown() override;
    void        Resize(uint32_t width, uint32_t height) override;
    void        Execute(GLuint inputTexture, GLuint outputFBO) override;
    const char* GetName() const override { return "Atmosphere"; }

    // Refilled with the active scene each frame, including in the editor.
    // The reflected hemisphere of a thin pane faces the observer. Let local
    // reflections take over from the far sky as the eye moves under cover.
    float BlockedSky(glm::vec3 eye) const {
        float blocked = 0.f;
        for (const auto& m : shelters_) {
            const glm::vec3 p = glm::abs(glm::vec3(m * glm::vec4(eye, 1.f)));
            const float edge = glm::max(glm::max(p.x, p.y), p.z);
            blocked = glm::max(blocked, m[3].w * (1.f - glm::smoothstep(.92f, 1.06f, edge)));
        }
        return blocked;
    }
    void BindShelters(const Shader& shader, const glm::vec3& eye) const;
    void ClearShelters() { shelters_.clear(); }
    void AddShelter(glm::mat4 worldToBox, float skyShare) {
        worldToBox[3].w = 1.f - glm::clamp(skyShare, 0.f, 1.f);
        shelters_.push_back(worldToBox);
    }

    AtmosphereSettings& Settings() { return settings_; }
    Frame&              FrameData() { return frame_; }

    // The tables for this frame: before the sky is drawn. False: nothing to draw with.
    bool Update();
    bool Ready() const { return ready_; }
    // The air's own numbers and its tables to a shader that includes atmosphere.glsl (ATM_TABLES):
    // the transmittance, multiple scattering and sky tables on units `unit`, +1, +2.
    void BindSky(const Shader& shader, int unit) const;
    // The aerial table on `unit`, and how far it reaches.
    void   BindAerial(const Shader& shader, int unit) const;
    // Only the sky table on `unit`, with what atmSkyViewUv needs (the air, the eye's height, the sun).
    void   BindSkyView(const Shader& shader, int unit) const;
    GLuint AerialTexture() const { return aerial_; }
    float  CameraR() const;
    // What the scattered light is scaled by (MatchSkyLight), and the sky's own light it measured.
    float SkyGain() const { return skyGain_; }
    // The renderer's pre-exposure: the sun's and the moon's light scaled by it where the sky and
    // the air are drawn (never where the sky's light is measured to match MatchSkyLight).
    void SetLightScale(float s) { lightScale_ = s; }
    float MeasuredSkyLight() const { return measured_; }

private:
    std::vector<glm::mat4> shelters_;  // world to unit box, with the blocked share in [3].w
    void SetAir(const Shader& shader) const;
    void SetLights(const Shader& shader, float gain, const glm::vec3* toSun = nullptr, bool moon = true) const;
    float MeasureSkyLight();
    void MakeStillTables();
    void RenderQuad();
    bool SameAir(const AtmosphereSettings& a, const AtmosphereSettings& b) const;

    std::shared_ptr<Shader> transmittanceShader_, multiShader_, skyShader_, aerialShader_, applyShader_;
    GLuint             quadVAO_ = 0, quadVBO_ = 0, fbo_ = 0;
    GLuint             transmittance_ = 0, multi_ = 0, sky_ = 0, aerial_ = 0;
    bool               ready_ = false, stillMade_ = false;
    int                updates_ = 0;
    float              skyGain_ = 1.0f, measured_ = 0.0f, lightScale_ = 1.0f;
    bool               matched_ = false;
    AtmosphereSettings matchedFor_;
    AtmosphereSettings settings_, madeFor_;
    Frame              frame_;
};

}  // namespace se
