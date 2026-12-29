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
    struct Small {  // a small picture and a second one to work in
        uint32_t textures[2] = {}, frames[2] = {};
        uint32_t width = 0, height = 0;
    };
    static Small MakeSmall(uint32_t width, uint32_t height);
    static void  Draw(uint32_t source, const Small& small, int target);
    void         Step(int step, uint32_t source, const Small& small, int target, float share);


    std::shared_ptr<Shader> shader_;
    uint32_t                vao_ = 0;
    Small                   texture_, region_;  // of the detail in a surface, and of the regions
    uint32_t                width_ = 0, height_ = 0;
};

}  // namespace se
