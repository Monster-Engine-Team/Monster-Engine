#pragma once
// A film-like curve with its toe and shoulder set by hand: John Hable, "Filmic tonemapping with piecewise power
// curves" (2017, CC0). Here the controls are solved into the numbers include/display_curves.glsl reads.

#include <algorithm>
#include <cmath>
#include <glm.hpp>

namespace se {

struct ToeShoulderCurve {
    // The controls, in the display's perceptual scale (a power of 2.2). Chosen here: contrast 1.09 at middle grey,
    // white 4.5 stops over it.
    float toeStrength      = 0.35f;  // 0 to 1: how far the toe pulls under the straight line
    float toeLength        = 0.9f;   // 0 to 1: the share of the lower half the toe takes
    float shoulderStrength = 3.5f;   // stops of light over the straight line's white brought back
    float shoulderLength   = 0.8f;   // 0 to 1: the share of what is over the toe the shoulder takes
    float shoulderAngle    = 0.3f;   // 0 to 1: how steeply it still climbs at white

    struct Solved {
        glm::vec4 toe;       // ln of the scale, power, where it ends, what it is there
        glm::vec4 shoulder;  // ln of the scale, power, where it starts, where it would end
        glm::vec4 ends;      // the shoulder's far height, the straight line's slope, exposure, white
    };

    static float Eval(const Solved& c, float light) {
        const float x = std::min(std::max(light, 0.0f) * c.ends.z, c.ends.w);
        if (x < c.toe.z) return std::exp(c.toe.x + c.toe.y * std::log(std::max(x, 1e-10f)));
        if (x <= c.shoulder.z) return c.toe.w + c.ends.y * (x - c.toe.z);
        return c.ends.x - std::exp(c.shoulder.x + c.shoulder.y * std::log(c.shoulder.w - x));
    }

    Solved Solve() const {
        constexpr float kPerceptual = 2.2f, kGrey = 0.18f;
        const float     toeEnd = 0.5f * std::clamp(toeLength, 0.02f, 1.0f), toeHeight = (1.0f - std::clamp(toeStrength, 0.0f, 0.98f)) * toeEnd;
        const float     rest = 1.0f - toeHeight, straight = (1.0f - std::clamp(shoulderLength, 0.02f, 0.98f)) * rest;
        const float     strength = std::clamp(shoulderStrength, 0.01f, 12.0f), angle = std::clamp(shoulderAngle, 0.01f, 1.0f);
        const float     white = toeEnd + rest + std::exp2(strength) - 1.0f;
        const float     x0 = std::pow(toeEnd, kPerceptual), y0 = std::pow(toeHeight, kPerceptual);
        const float     x1 = std::pow(toeEnd + straight, kPerceptual), y1 = std::pow(toeHeight + straight, kPerceptual);
        const float     slope = (y1 - y0) / (x1 - x0);
        const float     farX = white + 2.0f * white * angle * strength, farY = 1.0f + 0.5f * angle * strength;

        // A power through a corner with the straight line's slope there: k x^p, p = slope x / y.
        const auto power = [&](float x, float y) { return slope * x / y; };
        const auto scale = [&](float x, float y) { return std::log(y) - power(x, y) * std::log(x); };
        Solved     out;
        out.toe      = {scale(x0, y0), power(x0, y0), x0, y0};
        out.shoulder = {scale(farX - x1, farY - y1), power(farX - x1, farY - y1), x1, farX};
        out.ends     = {farY, slope, 1.0f, white};
        const float top = Eval(out, white);  // brought to 1
        out.toe.x -= std::log(top), out.toe.w /= top, out.shoulder.x -= std::log(top), out.ends.x /= top, out.ends.y /= top;
        // The exposure that shows grey as grey.
        float low = 0.0f, high = white / kGrey;
        for (int i = 0; i < 40; ++i) {
            out.ends.z = 0.5f * (low + high);
            (Eval(out, kGrey) < kGrey ? low : high) = out.ends.z;
        }
        return out;
    }
};

}  // namespace se
