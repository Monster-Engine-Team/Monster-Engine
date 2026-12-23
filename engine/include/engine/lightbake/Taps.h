#pragma once
// Which texels a read of the map touches, and how much of each. The one place on the processor where
// the filter is written down: the reader, the filling and the seams use it.
#include <cmath>

#include <glm.hpp>

namespace se::bake {

enum class Filter { Bilinear, Bicubic };  // bicubic: the cubic B-spline, what four bilinear reads give

struct Taps {
    int   count = 0;
    int   x[16], y[16];
    float weight[16];  // they add up to 1
};

// Texel (0, 0) has its middle at (0.5 / width, 0.5 / height). Reads past the edge repeat it.
inline Taps TapsAt(const glm::vec2& uv, int width, int height, Filter filter) {
    const float x = uv.x * static_cast<float>(width) - 0.5f, y = uv.y * static_cast<float>(height) - 0.5f;
    const int   x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
    const float fx = x - std::floor(x), fy = y - std::floor(y);
    const int   side = filter == Filter::Bilinear ? 2 : 4, first = filter == Filter::Bilinear ? 0 : -1;
    float       wx[4], wy[4];
    const auto  weights = [&](float f, float* w) {
        if (filter == Filter::Bilinear) {
            w[0] = 1.0f - f, w[1] = f;
            return;
        }
        const float f2 = f * f, f3 = f2 * f;
        w[0] = (1.0f - 3.0f * f + 3.0f * f2 - f3) / 6.0f;
        w[1] = (4.0f - 6.0f * f2 + 3.0f * f3) / 6.0f;
        w[2] = (1.0f + 3.0f * f + 3.0f * f2 - 3.0f * f3) / 6.0f;
        w[3] = f3 / 6.0f;
    };
    weights(fx, wx), weights(fy, wy);
    Taps t;
    for (int j = 0; j < side; ++j)
        for (int i = 0; i < side; ++i) {
            t.x[t.count]        = glm::clamp(x0 + first + i, 0, width - 1);
            t.y[t.count]        = glm::clamp(y0 + first + j, 0, height - 1);
            t.weight[t.count++] = wx[i] * wy[j];
        }
    return t;
}

}  // namespace se::bake
