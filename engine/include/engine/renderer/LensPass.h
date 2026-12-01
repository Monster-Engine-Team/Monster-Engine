#pragma once
/**
 * LensPass.h - What a camera's lens and shutter do to the picture (post-process, before bloom)
 *
 * MotionBlurPass: the smear of the camera's own movement while the shutter is open.
 * DepthOfFieldPass: one distance in focus, the rest a blur.
 * Both are off (and free) until SceneRenderer::SetMotionBlur / SetDepthOfField turn them on: they
 * are for filmed scenes, not for play.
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

private:
    float focus_ = 4.0f, range_ = 1.0f, maxBlur_ = 0.012f;
};

}  // namespace se
