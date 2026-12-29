#pragma once
// How much of each pixel's sky the surfaces near it on the screen hide: what stands between the screen probes, too small for them.
#include <cstdint>
#include <memory>
#include <string>

#include <glm.hpp>

namespace se {
class ComputeShader;
namespace gi {

class ShortRangeAo {
   public:
    struct Inputs {
        uint32_t  Depth = 0, Normal = 0, Frame = 0;
        glm::mat4 View{1.0f}, Projection{1.0f};
        float     Reach = 32.0f;   // pixels
        float     Reject = 0.3f;   // of the depth: a sample nearer the eye or further than this is let go
        bool      On = true;       // false: 1 everywhere
    };
    ShortRangeAo() = default;
    ~ShortRangeAo() { Release(); }
    ShortRangeAo(const ShortRangeAo&) = delete;
    ShortRangeAo& operator=(const ShortRangeAo&) = delete;

    bool Init(const std::string& common);  // ScreenProbeGather's GLSL
    void Resize(int width, int height);
    void Release();
    void Trace(const Inputs& in);
    uint32_t Texture() const { return texture_; }  // r: this frame's, with its noise

   private:
    std::shared_ptr<ComputeShader> shader_;
    uint32_t                       texture_ = 0;
    int                            width_ = 0, height_ = 0;
};

}  // namespace gi
}  // namespace se
