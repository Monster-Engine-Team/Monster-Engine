#pragma once
/**
 * BouncePass.h - Light bounced off what is not baked (what moves), from the picture itself
 *
 * At half the resolution, before the scene is drawn: a few rays from each point through this
 * frame's depth, bringing back the light the surfaces they meet sent out in the last frame, where
 * those surfaces are not in the baked light (the G-buffer's albedo alpha). Smoothed, then read by
 * the scene's shaders as more light falling on the surface (scene_light.glsl, uBounce).
 */

#include <cstdint>
#include <glm.hpp>
#include <memory>

namespace se {

class Shader;
class LocalGiPass;

class BouncePass {
public:
    ~BouncePass() { Shutdown(); }
    void Shutdown();
    // Works the bounce out for this frame; false if it could not (no shaders).
    bool Execute(uint32_t width, uint32_t height, uint32_t depth, uint32_t normal, uint32_t albedo, uint32_t history, const glm::mat4& viewProj,
                 const glm::mat4& prevViewProj, const glm::vec4& proj, float reach, bool skipGround, const glm::vec4& giLightPos = glm::vec4(0.0f),
                 const glm::vec4& giLightDir = glm::vec4(0.0f), uint32_t occluderNodes = 0, uint32_t occluderShapes = 0, int occluderCount = 0,
                 const LocalGiPass* probes = nullptr);
    uint32_t Texture() const { return texture_[0]; }

private:
    bool Ensure(uint32_t width, uint32_t height);
    std::shared_ptr<Shader> trace_, blur_;
    bool     tried_ = false;
    uint32_t fbo_[2] = {0, 0}, texture_[2] = {0, 0};
    uint32_t vao_ = 0, vbo_ = 0, width_ = 0, height_ = 0;
};

}  // namespace se
