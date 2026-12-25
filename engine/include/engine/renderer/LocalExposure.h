#pragma once
// The light of each region of the picture, for an exposure of its own (SE_LOCAL_EXPOSURE=1): bright regions down, dark
// ones up, edges between them kept, the detail in them untouched. Read in the tone mapping by include/local_exposure.glsl.

#include <cstdint>
#include <memory>

namespace se {

class Shader;

class LocalExposure {
public:
    static bool Wanted();  // SE_LOCAL_EXPOSURE, read once

    ~LocalExposure();
    // From an HDR picture of this size (not exposed). Leaves the viewport and the frame buffer bound to its own.
    void Execute(uint32_t picture, uint32_t width, uint32_t height);
    // For the shader that includes local_exposure.glsl, bound: the regions on this texture unit; with `on` false, no change.
    void Bind(const Shader& shader, int unit, bool on) const;

private:
    void MakeTargets(uint32_t width, uint32_t height);
    void Release();
    void Draw(uint32_t source, int target);

    std::shared_ptr<Shader> shader_;
    uint32_t                vao_ = 0;
    uint32_t                textures_[2] = {}, frames_[2] = {};
    uint32_t                width_ = 0, height_ = 0;
};

}  // namespace se
