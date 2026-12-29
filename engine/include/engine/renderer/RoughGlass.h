#pragma once
// What is seen through glass: bent by a solid piece's shape or a sheet's waves, spread by rough faces (SE_GLASS=1).
// Filtered from the picture behind it, never traced. The shaders are in assets/shaders/glass.

#include <cstdint>
#include <glm.hpp>
#include <memory>

namespace se {

class Shader;

class RoughGlass {
public:
    static bool Wanted();  // SE_GLASS, read once
    static constexpr float kClearAlpha = 1e-4f;  // a face under this (roughness 0.01) is polished; see_through.frag has it too

    ~RoughGlass();

    // The targets the renderer draws the panes into before Execute, of the picture's size (glass_facts.glsl says what is
    // in them). Bound, cleared and set up here, within `pixels` (x, y, width, height: a rectangle round the panes, the same
    // as Execute's); false: they could not be made.
    //   Front: uGlassPass 5, every pane, both sides, nearest first, those behind the scene too.
    //   Back:  uGlassPass 6, the solid pieces only, their back faces, nearest first; not begun when there are none.
    enum class Facts { Front, Back };
    bool BeginFacts(Facts which, glm::ivec2 size, const glm::ivec4& pixels);

    struct Inputs {
        uint32_t   picture    = 0;  // RGBA16F, of the panes' targets' size: read, and written over where glass is
        uint32_t   depth      = 0;  // the scene's, without the glass
        glm::mat4  projection{1.0f};
        glm::ivec4 pixels{0};       // x, y, width, height: a rectangle round the panes, within the picture
        float      alpha = 0.0f;    // the roughest pane's, its roughness squared: 0: they only bend
    };
    // Leaves depth test, scissor and blending off, and a frame buffer of its own bound.
    bool Execute(const Inputs& in);

    uint32_t FrontTexture() const { return front_; }
    uint32_t BackTexture() const { return hasBack_ ? back_ : noBack_; }

private:
    static constexpr int kMostSizes = 6;

    bool MakeTargets(uint32_t width, uint32_t height);
    void Release();
    void FindPanes(const glm::ivec4& pixels);
    void BuildPyramid(const Inputs& in);
    void SeeThrough(const Inputs& in, bool half);
    void SetView(const Shader& shader, const Inputs& in) const;
    int  Margin(const Inputs& in) const;

    std::shared_ptr<Shader> tiles_, pyramid_, through_;
    uint32_t                width_ = 0, height_ = 0;
    int                     sizes_ = 0;
    uint32_t                vao_ = 0, front_ = 0, back_ = 0, factsDepth_ = 0, factsFrame_[2] = {};
    uint32_t                seen_ = 0, wide_ = 0, seenFrame_[2] = {};  // [1]: at half the size
    uint32_t                tile_[2] = {}, tileFrame_[2] = {};  // the nearest pane by tiles, and with the tiles about
    uint32_t                noBack_  = 0;
    bool                    hasBack_ = false;
    uint32_t                behind_ = 0, nearness_ = 0, sizeFrame_[kMostSizes] = {};
};

}  // namespace se
