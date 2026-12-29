#pragma once
/**
 * CloudPass.h - Clouds as volumes (post-process, after the air: the lens comes after)
 *
 * A layer of cloud over the whole sky, and volumes in boxes of their own (banks of cloud lying
 * on the ground, bodies of smoke), marched along each view ray at half resolution (cloud.frag)
 * and laid over the picture by depth (cloud_composite.frag). Smoke is the same thing as cloud
 * with most of the light kept instead of scattered: one march, one set of rules for both.
 * The eye can be under it, beside it or in it. Nothing is kept from one frame to the next: a
 * camera that turns or jumps sees the same cloud at once, with nothing smeared behind it.
 *
 * The clouds shade the world: a map of how much sun comes down through them (cloud_shadow.frag),
 * which every lit surface reads along the sun's rays (scene_light.glsl, cloudShade). The map is
 * of the world, not of the view: made in one frame and read in the next, it is still right.
 * Off (and free) until SceneRenderer::SetClouds turns it on.
 */

#include "engine/renderer/PostProcessPass.h"
#include <glm.hpp>
#include <memory>
#include <vector>

namespace se {

class Shader;
class AtmospherePass;
class VolumetricPass;
class CloudySky;

// A body of cloud or of smoke in a box of its own.
struct CloudVolume {
    glm::vec3 Min{0.0f}, Max{1.0f};
    float     Density = 0.1f;             // extinction per metre where it is thickest
    float     Fill    = 0.9f;             // how much of the box it fills, 0..1
    float     Billow  = 90.0f;            // m: the size its shapes repeat at
    float     Detail  = 7.0f;             // the finer noise that eats its edge, as many times finer
    bool      Smoke   = false;            // a rounded body that thins with Age; false: a bank of cloud, domed, lying on its base
    float     Seed    = 0.0f;             // its own cut of the noise
    glm::vec3 Color{1.0f};                // the share of the light it scatters (cloud 1, soot 0.08)
    float     Age     = 0.0f;             // smoke: 0 new .. 1 gone
    glm::vec3 Drift{0.0f};                // m its noise has drifted (smoke boils upwards: y falling)
};

struct CloudSettings {
    bool      Enabled = false;
    static constexpr int kMaxVolumes = 12;
    std::vector<CloudVolume> Volumes;     // the nearest kMaxVolumes to the eye are drawn
    bool      Layer = false;              // a layer over the whole sky, between LayerBase and LayerTop
    float     LayerBase = 900.0f, LayerTop = 1900.0f;
    float     Coverage = 0.5f;            // 0 a clear sky .. 1 overcast
    float     Density  = 0.045f;          // extinction per metre where it is thickest
    float     Scale    = 1.0f / 5200.0f;  // the shape noise repeats every 1 / Scale metres
    float     DetailScale = 9.0f;         // the detail noise, as many times finer
    glm::vec3 Wind{6.0f, 0.0f, 2.5f};     // m/s it drifts
    float     Time = 0.0f;                // s (the game's clock: clouds stand still while it does)
    float     MaxDistance = 15000.0f;     // m marched at most
    float     Fade = 9000.0f;             // m over which a far cloud takes the sky's colour (0: never)
    float     SunGain = 4.0f;
    int       Steps = 96, LightSteps = 5;
    float     FirstStep  = 0.014f;        // the first step, as a share of the layer's thickness
    float     StepGrowth = 0.022f;        // a layer: each step this much longer per metre from the eye
    bool      Shadows = true;             // they shade the world
    float     ShadowSide = 7000.0f;       // m: the side of the square of ground a layer's shade is worked out for
    glm::vec3 Ambient{0.35f, 0.45f, 0.6f};  // the sky's light, where there is no sky map
};

class CloudPass : public PostProcessPass {
public:
    struct Frame {
        GLuint    DepthTexture = 0;
        glm::mat4 InvViewProj{1.0f};
        glm::vec3 CameraPos{0.0f};
        glm::vec3 ToSun{0.0f, 1.0f, 0.0f};
        glm::vec3 SunLight{1.0f};
        GLuint    SkyCubemap = 0;
        float     SkyLod = 0.0f;
        float     SkyGain = 1.0f;  // the sky's light now as a share of what the map holds (a night drawn darker)
        // The air worked out (AtmospherePass, ready this frame): its aerial table over the clouds,
        // and its sky for the far ones to fade to. Null: they fade to the sky map's colour.
        const AtmospherePass* Atmosphere = nullptr;
        // The near air (VolumetricPass, run before this): laid over the clouds as over the sky
        // around them. Null: none (its far haze then covers the sky, and would hide them).
        const VolumetricPass* LocalAir = nullptr;
        // The sky's light with the layer in it, kept up to date here. Null: a cloud's shade then keeps some of the sun's light,
        // for what the cloud scatters.
        CloudySky* LitSky = nullptr;
    };
    // The shade maps as they were last made: what a lit surface needs to read them
    // (cloud_shade.glsl). Two squares of level planes, layers 0 and 1 of one texture: the sky's
    // layer over kilometres, and the volumes near the eye (banks, bodies of smoke) over a few
    // hundred metres.
    struct ShadeSquare {
        bool      On = false;
        float     BaseHeight = 0.0f; // the plane the sun's rays are followed to
        glm::vec2 Middle{0.0f};      // world x, z of the map's middle
        float     Side = 1.0f;       // m across
    };
    struct Shade {
        GLuint    Texture = 0;       // 0: none
        ShadeSquare Far, Near;
        glm::vec3 ToSun{0.0f, 1.0f, 0.0f};
    };
    static constexpr int kShadeSize = 512;
    static constexpr float kNearSide = 640.0f;  // m: the volumes' map is no wider than this
    // Gives a shader the maps (texture unit 20) and what it needs to read them. `on` false: no shade.
    static void BindShade(const Shade& shade, const Shader& shader, bool on);

    CloudPass() { enabled_ = false; }
    ~CloudPass() override = default;

    void Init(uint32_t width, uint32_t height) override;
    void Shutdown() override;
    void Resize(uint32_t width, uint32_t height) override;
    void Execute(GLuint inputTexture, GLuint outputFBO) override;
    const char* GetName() const override { return "Clouds"; }

    // The layer over the sky map as `invViewProj` sees it, into the target bound, in the sky map's units (`sunUnit`: the
    // light of the picture over that of the map). Within Execute alone.
    void DrawSky(const glm::mat4& invViewProj, float sunUnit);

    Frame&         FrameData() { return frame_; }
    CloudSettings& Settings() { return settings_; }
    const Shade&   ShadeMap() const { return shade_; }
    void           ClearShade() { shade_.Far.On = shade_.Near.On = false; }

private:
    void RenderQuad();
    void EnsureTarget();
    void MakeNoise();
    void SetDensity(Shader& shader);
    void SetMarch();
    std::vector<CloudVolume> drawn_;  // this frame's volumes, the nearest first
    void RenderShade();

    std::shared_ptr<Shader> shader_, compositeShader_, noiseShader_, shadeShader_;
    GLuint   quadVAO_ = 0, quadVBO_ = 0;
    GLuint   fbo_ = 0, texture_ = 0;
    uint32_t targetW_ = 0, targetH_ = 0;
    GLuint   shapeNoise_ = 0, detailNoise_ = 0;
    GLuint   shadeFbo_ = 0, shadeTexture_ = 0;
    Frame         frame_;
    CloudSettings settings_;
    Shade         shade_;
};

}  // namespace se
