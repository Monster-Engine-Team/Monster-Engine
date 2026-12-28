#pragma once
// How far aside the picture is drawn in a frame, for the temporal resolve to average into an anti-aliased one.
#include <cstdint>

#include <glm.hpp>

namespace se {

// Frames after which the offsets repeat. A resolve that gives a frame 4 % settles as near to a box filter with 16 as with
// 32, and swings a quarter less in a still picture.
constexpr uint32_t kSubPixelCycle = 16;

// In pixels, each way within (-0.5, 0.5); a cycle's sum is zero, so the picture stands where it should. Spread evenly over
// the pixel, whose average is then the box filter's: any narrower spread leaves more of the edges' steps.
// The points are Roberts' R2 sequence (2018), whose every few successive points already lie far apart.
inline glm::vec2 SubPixelOffset(uint32_t frame) {
    constexpr double kPlastic = 1.32471795724474602596;  // the root of x^3 = x + 1
    constexpr double kStepX = 1.0 / kPlastic, kStepY = 1.0 / (kPlastic * kPlastic);
    const auto       point = [](uint32_t i) {
        const double x = (i + 1) * kStepX, y = (i + 1) * kStepY;
        return glm::dvec2(x - static_cast<uint32_t>(x), y - static_cast<uint32_t>(y));
    };
    static const glm::dvec2 middle = [&] {
        glm::dvec2 sum(0.0);
        for (uint32_t i = 0; i < kSubPixelCycle; ++i) sum += point(i);
        return sum / static_cast<double>(kSubPixelCycle);
    }();
    return glm::vec2(point(frame % kSubPixelCycle) - middle);
}

}  // namespace se
