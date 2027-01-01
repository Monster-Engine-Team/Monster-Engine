#pragma once
/**
 * ViewGrid - Where the cameras of an octahedral impostor stand: a square grid folded onto a sphere, or onto its upper half, one
 * camera at each of its points. https://shaderbits.com/blog/octahedral-impostors
 */
#include <glm.hpp>

namespace se::impostor {

enum class Dome { Upper, Whole };

// What a camera looks along, in the model's space.
struct ViewFrame {
    glm::vec3 toEye, right, up;
};

// What the number of cameras costs and gives.
struct GridMeasure {
    int   cameras  = 0;
    int   distinct = 0;     // directions that differ: the whole sphere's grid meets itself along its border
    float meanGap  = 0.0f;  // degrees between one camera and the next
    float mostGap  = 0.0f;
};

class ViewGrid {
   public:
    ViewGrid(int side, Dome dome) : side_(side), dome_(dome) {}

    int       Side() const { return side_; }
    int       Count() const { return side_ * side_; }
    Dome      Shape() const { return dome_; }
    glm::vec3 ToEye(int column, int row) const;
    ViewFrame Frame(int column, int row) const;
    // The same anywhere on the grid's square, [-1, 1] on both axes.
    glm::vec3 ToEyeAt(const glm::vec2& place) const;
    ViewFrame FrameAt(const glm::vec2& place) const;
    GridMeasure Measure() const;

   private:
    glm::vec2 PlaceOf(int column, int row) const;

    int  side_;
    Dome dome_;
};

}  // namespace se::impostor
