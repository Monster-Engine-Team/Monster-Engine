#pragma once
/**
 * VolumetricPass.h - Light scattered by the air (post-process, before bloom)
 *
 * The sun in steps along each view ray, shadowed by the cascades (shafts of light, the shade of
 * a wall in mist); point and spot lights summed along the ray in closed form. Off (and free)
 * until SceneRenderer::SetVolumetric gives the air a density.
 */

#include "engine/renderer/CloudPass.h"
#include "engine/renderer/PostProcessPass.h"
#include "engine/renderer/gi/AirLight.h"
#include <glm.hpp>
#include <memory>

namespace se {

class Shader;

class VolumetricPass : public PostProcessPass {
public:
    static constexpr int kMaxLights = 32;

    // What the renderer knows of the frame: set before Execute.
    struct Frame {
        GLuint  DepthTexture = 0;
        glm::mat4 InvViewProj{1.0f};
        glm::mat4 View{1.0f};
        glm::vec3 CameraPos{0.0f};
        glm::vec3 ToSun{0.0f, 1.0f, 0.0f};
        glm::vec3 SunColor{1.0f};
        float   SunIntensity = 0.0f;
        bool    UseCSM = false;
        CloudPass::Shade CloudShade;      // the clouds' shade (cloud_shade.glsl): the sun comes down between them in shafts
        bool    CloudShadeOn = false;
        GLuint  CascadeArray = 0;
        const class SunReach* Sun = nullptr;  // where the sun surely does not come (null: not known)
        glm::mat4 CascadeMatrices[4]{glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)};
        float   CascadeSplits[4]{0.0f, 0.0f, 0.0f, 0.0f};
        int     CascadeCount = 0;
        int     LightCount = 0;
        glm::vec4 LightPosRange[kMaxLights];
        glm::vec4 LightColor[kMaxLights];    // w: intensity times the light's share in the air
        glm::vec4 LightDirCone[kMaxLights];
        glm::vec4 LightExtra[kMaxLights];  // x: 0 no shadow map, else 1 + its layer; z, w: a beam's core (point_lights.glsl)
        GLuint    SpotShadowArray = 0;
        int       SpotShadowCount = 0;
        glm::mat4 SpotShadowMatrices[8];
        // The shapes that stand still, as a tree of boxes (traced_shadow.glsl): the lamps without a
        // shadow map are hidden from a speck of dust by them.
        GLuint    OccluderNodes = 0, OccluderShapes = 0;
        int       OccluderCount = 0;
        glm::vec2 Screen{1.0f};
        // The light from round about where the air is (gi::FogGiVolume): its texture (0: one ambient
        // colour everywhere), the matrix its cells were laid out with, and how near and far they go.
        GLuint    FogGi = 0, FogGiDirectional = 0;  // its ambient band, and its directional one
        glm::mat4 FogGiViewProj{1.0f};
        glm::vec2 FogGiRange{0.5f, 80.0f};
        // The same from gi::AirLight, in its place, and the scattering of volumetric_scatter.frag with it. ToEye 0: one
        // ambient colour everywhere.
        bool               NewAir = false;
        gi::AirLight::Volume Air;
    };

    VolumetricPass() { enabled_ = false; }
    ~VolumetricPass() override = default;

    void Init(uint32_t width, uint32_t height) override;
    void Shutdown() override;
    void Resize(uint32_t width, uint32_t height) override;
    void Execute(GLuint inputTexture, GLuint outputFBO) override;
    void RenderUI() override;
    const char* GetName() const override { return "Volumetric Light"; }

    Frame&   FrameData() { return frame_; }
    float&   Density() { return density_; }          // scattering per metre (a misty night: 0.03)
    float&   Anisotropy() { return anisotropy_; }
    float&   MaxDistance() { return maxDistance_; }
    int&     Steps() { return steps_; }
    glm::vec3& Ambient() { return ambient_; }          // light from all round that the air scatters
    // Fog that thins with height: its density at `FogBase` (per metre), and how fast it thins.
    float&   FogDensity() { return fogDensity_; }
    float&   FogFalloff() { return fogFalloff_; }
    float&   FogBase() { return fogBase_; }
    float&   FarDistance() { return farDistance_; }
    // Over the sky only the stepped air near the eye (MaxDistance), not the far haze: for a sky
    // that already holds the air out to space (AtmospherePass).
    bool&    SkyNear() { return skyNear_; }
    // The air laid over the picture this frame (rgb: what it scatters to the eye, a: what comes
    // through it), at half resolution; 0 when the pass did not run.
    GLuint   AirSeen() const { return airSeen_; }
    // Specks of dust that catch the light, drawn at full resolution over the picture (0: none; a
    // lived-in room 1). They run without haze or fog: the air pass is then skipped.
    float&   Dust() { return dust_; }
    // The share of the air kept from the frames before (volumetric_resolve.frag): a frame's air
    // alone is grainy and its grain crawls; 0.9 averages some ten frames. 0: each frame alone.
    float&   Keep() { return keep_; }

private:
    void RenderQuad();
    void SetAirUniforms(Shader& shader, bool csm, int lights, int spots);

    std::shared_ptr<Shader> shader_, scatterShader_;
    Shader& AirShader();
    void    SetScatterUniforms(Shader& shader) const;
    void    CheckScatter(bool csm, int lights, int spots);  // (VolumetricCheck.cpp)
    GLuint  quadVAO_ = 0;
    GLuint  dustVAO_ = 0;  // (of no attributes)
    void    DrawDust(const glm::vec2& screen);
    GLuint  quadVBO_ = 0;
    Frame   frame_;
    float   density_ = 0.0f;
    float   anisotropy_ = 0.55f;
    float   maxDistance_ = 70.0f;
    int     steps_ = 16;
    glm::vec3 ambient_{0.0f};
    float   fogDensity_ = 0.0f, fogFalloff_ = 0.2f, fogBase_ = 0.0f, farDistance_ = 600.0f;
    bool    skyNear_ = false;
    GLuint  airSeen_ = 0;
    // Worked out at half the resolution, then laid over the picture.
    std::shared_ptr<Shader> compositeShader_;
    GLuint  airFBO_ = 0, airTexture_ = 0;
    uint32_t airWidth_ = 0, airHeight_ = 0;
    float   time_ = 0.0f;
    void    EnsureTarget();
    // The air kept over the frames: two targets in turn (one read as last frame's, one written),
    // and last frame's view to find each point in it again.
    std::shared_ptr<Shader> resolveShader_;
    GLuint    keptFBO_[2] = {0, 0}, keptTexture_[2] = {0, 0};
    int       kept_       = 0;      // the one written last frame
    bool      keptValid_  = false;  // false: nothing kept yet (first frame, new size, air off)
    glm::mat4 prevViewProj_{1.0f};
    float     keep_ = 0.9f;
    std::shared_ptr<Shader> dustShader_;
    float   dust_ = 0.0f;
};

} // namespace se
