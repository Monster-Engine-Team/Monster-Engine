#pragma once
/**
 * LensPass.h - What a camera's lens and shutter do to the picture (post-process, before bloom)
 *
 * MotionBlurPass: the smear of the camera's own movement while the shutter is open.
 * DepthOfFieldPass: one distance in focus, the rest a blur.
 * Both are off (and free) until SceneRenderer::SetMotionBlur / SetDepthOfField turn them on: they
 * are for filmed scenes, not for play.
 *
 * UnderwaterPass: the camera under water (SceneRenderer::SetUnderwater). Every ray loses its light
 * colour by colour as it goes through the water (red first, then green, blue last) and gains the
 * water's own glow; what is deep down is lit only by what sunlight got that far; the sun throws
 * moving shafts through it from the waves above.
 */

#include "engine/renderer/PostProcessPass.h"
#include <glm.hpp>
#include <memory>

namespace se {

class Shader;

// One shader over the whole picture, with this frame's depth beside it.
class LensPassBase : public PostProcessPass {
public:
    LensPassBase() { enabled_ = false; }
    void Shutdown() override;
    void Resize(uint32_t width, uint32_t height) override { width_ = width, height_ = height; }
    GLuint&    Depth() { return depth_; }
    glm::mat4& InvViewProj() { return invViewProj_; }
    glm::mat4& PrevViewProj() { return prevViewProj_; }
    glm::vec4& Proj() { return proj_; }

protected:
    void Load(uint32_t width, uint32_t height, const char* fragment);
    bool Begin(GLuint inputTexture, GLuint outputFBO);  // binds the shader, the picture (unit 0) and the depth (unit 1)
    void End();
    std::shared_ptr<Shader> shader_;
    GLuint    vao_ = 0, vbo_ = 0, depth_ = 0;
    glm::mat4 invViewProj_{1.0f}, prevViewProj_{1.0f};
    glm::vec4 proj_{0.0f};
};

class MotionBlurPass : public LensPassBase {
public:
    void Init(uint32_t width, uint32_t height) override { Load(width, height, "assets/shaders/postprocess/motion_blur.frag"); }
    void Execute(GLuint inputTexture, GLuint outputFBO) override;
    void RenderUI() override;
    const char* GetName() const override { return "Motion Blur"; }
    float& Shutter() { return shutter_; }  // the share of the frame the shutter is open
    float& KeepCentre() { return keepCentre_; }  // 0: the whole picture smears; 1: only towards its edges

private:
    float shutter_ = 0.5f;
    float keepCentre_ = 0.0f;
};

class DepthOfFieldPass : public LensPassBase {
public:
    void Init(uint32_t width, uint32_t height) override { Load(width, height, "assets/shaders/postprocess/depth_of_field.frag"); }
    void Execute(GLuint inputTexture, GLuint outputFBO) override;
    void RenderUI() override;
    const char* GetName() const override { return "Depth of Field"; }
    float& Focus() { return focus_; }      // m to what is sharp
    float& Range() { return range_; }      // m either side of it that are sharp too
    float& MaxBlur() { return maxBlur_; }  // the widest disc, as a share of the picture's height
    float& NearShare() { return nearShare_; }  // of that disc, for what is nearer than the focus (1: as a lens does)

private:
    float focus_ = 4.0f, range_ = 1.0f, maxBlur_ = 0.012f, nearShare_ = 1.0f;
};

// The water the camera is in (all per metre: what a ray loses going through a metre of it).
struct UnderwaterSettings {
    bool      Enabled    = false;
    float     Surface    = 0.0f;                      // the surface's height over the camera
    glm::vec3 Extinction = glm::vec3(0.50f, 0.13f, 0.11f);  // 1/m along a ray: absorbed and scattered
    glm::vec3 Down       = glm::vec3(0.45f, 0.07f, 0.04f);  // 1/m: sunlight lost going down
    glm::vec3 Glow       = glm::vec3(0.02f, 0.14f, 0.16f);  // the light it scatters toward the eye just under the surface (seen far off)
    float     Shafts     = 1.0f;                      // the sun's shafts' strength (0: none)
    // How much of the light on what is seen came down from the sun (1) or from lamps and torches
    // down there (0): the sun's is dimmed by how deep the thing lit is, a lamp's by the way from it,
    // taken as the way from the eye (a torch in the hand).
    float     SunShare   = 1.0f;
};

class UnderwaterPass : public LensPassBase {
public:
    void Init(uint32_t width, uint32_t height) override { Load(width, height, "assets/shaders/postprocess/underwater.frag"); }
    void Execute(GLuint inputTexture, GLuint outputFBO) override;
    void RenderUI() override;
    const char* GetName() const override { return "Underwater"; }
    UnderwaterSettings& Settings() { return settings_; }
    glm::vec3& CameraPos() { return cameraPos_; }
    glm::vec3& ToSun() { return toSun_; }
    glm::vec3& SunLight() { return sunLight_; }  // colour times intensity
    float&     Time() { return time_; }

private:
    UnderwaterSettings settings_;
    glm::vec3 cameraPos_{0.0f}, toSun_{0.0f, 1.0f, 0.0f}, sunLight_{1.0f};
    float     time_ = 0.0f;
};

}  // namespace se
