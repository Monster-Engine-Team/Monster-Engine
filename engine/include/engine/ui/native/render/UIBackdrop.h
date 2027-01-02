#pragma once

#include <cstdint>
#include <glm.hpp>

namespace se::ui {

/**
 * @class UIBackdrop
 * @brief What is on the screen so far, blurred: for a panel of frosted glass
 *
 * Only the part that is asked for is copied. It is made smaller first, by powers of two, so that a
 * wide blur costs no more than a narrow one.
 */
class UIBackdrop {
   public:
    // Of the framebuffer in use, which is `viewport` pixels large. `region`: left, top, right and
    // bottom, in pixels from its top left corner. Returns a texture with the region's pixels in
    // the places that they have on the screen; `scale` turns a pixel, counted from the bottom left
    // corner, into its coordinates. 0 when there is nothing to blur.
    // Changes the program, the vertex array and the texture of unit 0; turns off the scissor and
    // blending.
    uint32_t Blur(const glm::vec4& region, float sigma, const glm::vec2& viewport,
                  glm::vec2& scale);

    void Release();

   private:
    static constexpr int kLevels = 6;  // the last is 32 times smaller

    struct Level {
        uint32_t   texture = 0, other = 0;  // the blur goes from one to the other and back
        glm::ivec2 size{0};
    };

    bool Prepare(const glm::ivec2& size);
    void Pass(uint32_t from, const glm::ivec2& fromSize, uint32_t to, const glm::ivec2& toSize,
              const glm::vec4& area, const glm::ivec2& valid, const glm::vec2& step, int reach,
              float sigma);

    Level      levels_[kLevels];
    glm::ivec2 size_{0};
    uint32_t   program_ = 0, vao_ = 0, frame_ = 0;
};

}  // namespace se::ui
