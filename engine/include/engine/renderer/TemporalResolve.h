#pragma once
// A picture mixed with what it was a frame ago: a temporal anti-aliasing resolve without the
// sub-pixel jitter (it steadies what changes from frame to frame, it does not smooth edges). The
// renderer runs it on the screen probes' light before the surfaces' colours are on it. Lumen counts
// on TSR, after it, for this: where the probes cut their own history short (what moves) and where
// each pixel takes one probe at random, the noise left is a pixel wide, and here it is averaged away.
// Each pixel: where its surface was last frame (from its depth, the nearest of the nine round it;
// what moves by itself is not followed, the clamp below lets go of it), the history there (read by a
// Catmull-Rom curve), held within the nine pixels round it now (their mean and 1.25 deviations each
// way, in YCoCg, and no further than their least and greatest), and CurrentWeight of the new
// picture, both weighed by 1 / (1 + luminance) so a spark does not stay. Alpha is passed through.
#include <cstdint>
#include <memory>

#include <glm.hpp>

namespace se {
class ComputeShader;

class TemporalResolve {
   public:
    TemporalResolve();
    ~TemporalResolve();
    TemporalResolve(const TemporalResolve&)            = delete;
    TemporalResolve& operator=(const TemporalResolve&) = delete;

    // color: this frame's picture (rgba16f, pre-exposed); depth: its depth buffer; preExposure: what
    // the picture is multiplied by. False: nothing was made (GetTexture is not this frame's).
    bool     Execute(int width, int height, uint32_t color, uint32_t depth, const glm::mat4& viewProj, float preExposure);
    uint32_t GetTexture() const { return texture_[cur_]; }
    void     Reset() { valid_ = false; }
    void     Shutdown();
    float&   CurrentWeight() { return currentWeight_; }
    // The new picture's share where a pixel moves 40 px a frame or more (0: CurrentWeight everywhere).
    float&   MovingWeight() { return movingWeight_; }

   private:
    std::shared_ptr<ComputeShader> shader_;
    uint32_t  texture_[2] = {0, 0};
    int       width_ = 0, height_ = 0, cur_ = 0;
    bool      valid_ = false, failed_ = false;
    float     currentWeight_ = 0.1f, movingWeight_ = 0.0f, wasPreExposure_ = 1.0f;
    glm::mat4 wasViewProj_{1.0f};
};

}  // namespace se
