#pragma once
// A picture mixed with what it was a frame ago: a temporal anti-aliasing resolve without the
// sub-pixel jitter (it steadies what changes from frame to frame, it does not smooth edges). The
// renderer runs it on the screen probes' light before the surfaces' colours are on it. Lumen counts
// on TSR, after it, for this: where the probes cut their own history short (what moves) and where
// each pixel takes one probe at random, the noise left is a pixel wide, and here it is averaged away.
// Each pixel: where its surface was last frame (from its depth, and
// how far it moved by itself: the G-buffer's movement), the history there, with Surfaces only if
// that was the same surface (as far ahead as it should have been; else something stood in front of it and the history
// begins again, with an even share of each frame until CurrentWeight is less) (read by a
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
    // the picture is multiplied by; moved: how far each pixel's surface went since the last frame
    // (GBufferPass::GetMovedTexture). False: nothing was made (GetTexture is not this frame's).
    bool     Execute(int width, int height, uint32_t color, uint32_t depth, uint32_t moved, const glm::mat4& viewProj, float preExposure,
                     uint32_t color2 = 0);  // color2: another picture of the same surfaces (GetSecond)
    uint32_t GetTexture() const { return texture_[cur_]; }
    uint32_t GetSecond() const { return second_[cur_]; }
    // With Surfaces. Red: how far ahead each surface is (m); green: for how many frames it has been in sight (to 64).
    uint32_t GetMemory() const { return memory_[cur_]; }
    void     Reset() { valid_ = false; }
    void     Shutdown();
    float&   CurrentWeight() { return currentWeight_; }
    // The new picture's share where a pixel moves 40 px a frame or more (0: CurrentWeight everywhere).
    float&   MovingWeight() { return movingWeight_; }
    // The picture is light gathered by chance, not a finished one: only pixels of the same surface are
    // read from the history, and one that lost its own begins from its neighbours' mean.
    bool&    Surfaces() { return surfaces_; }
    // Room for smaller copies of GetTexture, which who wants them makes (PictureHistory); it is left alone until the next Execute but one.
    int&     Levels() { return levels_; }

   private:
    std::shared_ptr<ComputeShader> shader_;
    uint32_t  texture_[2] = {0, 0}, second_[2] = {0, 0}, memory_[2] = {0, 0};
    int       width_ = 0, height_ = 0, cur_ = 0, levels_ = 1, madeLevels_ = 0;
    bool      valid_ = false, failed_ = false, surfaces_ = false, pair_ = false, picture_ = false;
    float     currentWeight_ = 0.1f, movingWeight_ = 0.0f, wasPreExposure_ = 1.0f;
    glm::mat4 wasViewProj_{1.0f};
};

}  // namespace se
