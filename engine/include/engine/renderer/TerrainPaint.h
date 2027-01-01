#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

#include "engine/renderer/LayeredMaterial.h"

namespace se {

/** Converts interleaved terrain weights at grid vertices to ordered layer coverage at texel centres.
 *  The first layer covers the ground. Higher layers use their index as the paint channel.
 *  Call during asset preparation, before LayeredMaterial::Create. Invalid input leaves the descriptor intact.
 */
inline bool SetTerrainPaint(LayeredMaterialDesc& desc, std::span<const uint8_t> weights, int columns, int rows, int channels, glm::vec4 rect) {
    if (channels < 2 || channels > LayeredMaterial::kMax || columns < 2 || rows < 2 || desc.size < 16 || desc.size > 4096) return false;
    if (rect.z <= 0 || rect.w <= 0 || !std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.z) || !std::isfinite(rect.w)) return false;
    const size_t stride = static_cast<size_t>(columns) * channels;
    if (weights.size() / stride != static_cast<size_t>(rows) || weights.size() % stride != 0) return false;

    const int size = desc.size;
    const size_t bytes = static_cast<size_t>(size) * size * 4;
    std::vector<uint8_t> first(bytes), second(channels > 4 ? bytes : 0);
    const double dx = double(columns - 1) / size, dz = double(rows - 1) / size;
    for (int z = 0; z < size; ++z) {
        const double fz = (z + 0.5) * dz;
        const int row = static_cast<int>(fz);
        const float v = static_cast<float>(fz - row);
        for (int x = 0; x < size; ++x) {
            const double fx = (x + 0.5) * dx;
            const int col = static_cast<int>(fx);
            const float u = static_cast<float>(fx - col);
            const auto* a = weights.data() + row * stride + static_cast<size_t>(col) * channels;
            const auto* b = a + stride;
            const size_t texel = (static_cast<size_t>(z) * size + x) * 4;
            float sum = 0;
            for (int k = 0; k < channels; ++k) {
                const float top = a[k] + (a[k + channels] - a[k]) * u;
                const float bottom = b[k] + (b[k + channels] - b[k]) * u;
                const float w = top + (bottom - top) * v;
                sum += w;
                // Normalization cancels in w[k] / sum(w[0..k]). An empty sample retains the base.
                const float alpha = k == 0 ? 1.f : sum > 0 ? w / sum : 0.f;
                (k < 4 ? first : second)[texel + (k & 3)] = static_cast<uint8_t>(std::lround(alpha * 255.f));
            }
        }
    }
    desc.paint.swap(first);
    desc.paint2.swap(second);
    desc.paintRect = rect;
    return true;
}

}  // namespace se
