#pragma once

#include <emmintrin.h>

#include <glm.hpp>

namespace se {

// a * b, four numbers at a time. In the order glm adds them up: the same to the bit.
inline glm::mat4 Product(const glm::mat4& a, const glm::mat4& b) {
    const __m128 a0 = _mm_loadu_ps(&a[0][0]), a1 = _mm_loadu_ps(&a[1][0]), a2 = _mm_loadu_ps(&a[2][0]), a3 = _mm_loadu_ps(&a[3][0]);
    glm::mat4    out;
    for (int c = 0; c < 4; ++c) {
        const float* f   = &b[c][0];
        __m128       sum = _mm_add_ps(_mm_mul_ps(a0, _mm_set1_ps(f[0])), _mm_mul_ps(a1, _mm_set1_ps(f[1])));
        sum              = _mm_add_ps(sum, _mm_mul_ps(a2, _mm_set1_ps(f[2])));
        _mm_storeu_ps(&out[c][0], _mm_add_ps(sum, _mm_mul_ps(a3, _mm_set1_ps(f[3]))));
    }
    return out;
}

}  // namespace se
