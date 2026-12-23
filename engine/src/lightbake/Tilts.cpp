#include "engine/lightbake/Tilts.h"

#include <cmath>

namespace se::bake {
namespace {

template <size_t N>
std::array<glm::vec3, N> Spread(float turn) {
    std::array<glm::vec3, N> all;
    for (size_t i = 0; i < N; ++i) {
        const float tilt   = glm::radians(TiltOf((static_cast<float>(i) + 0.5f) / N));
        const float around = turn + 2.39996323f * static_cast<float>(i);  // the golden angle
        all[i]             = {std::sin(tilt) * std::cos(around), std::sin(tilt) * std::sin(around), std::cos(tilt)};
    }
    return all;
}

}  // namespace

float TiltOf(float share) {
    constexpr float kShare[] = {0.0f, 0.10f, 0.25f, 0.50f, 0.75f, 0.90f, 0.95f, 0.99f, 1.0f};
    constexpr float kTilt[]  = {0.0f, 4.3f, 7.9f, 14.0f, 24.0f, 35.2f, 42.9f, 57.3f, 65.0f};
    int             i        = 0;
    while (i < 7 && share > kShare[i + 1]) ++i;
    return glm::mix(kTilt[i], kTilt[i + 1], (share - kShare[i]) / (kShare[i + 1] - kShare[i]));
}

const Tilts& FitTilts() {
    static const Tilts all = Spread<kFitTilts>(1.0f);
    return all;
}

const std::array<glm::vec3, kTestTilts>& TestTilts() {
    static const std::array<glm::vec3, kTestTilts> all = Spread<kTestTilts>(0.0f);
    return all;
}

glm::mat3 FrameOf(const glm::vec3& n) {
    // Duff and others, 2017: no direction where it breaks.
    const float sign = std::copysign(1.0f, n.z), a = -1.0f / (sign + n.z), b = n.x * n.y * a;
    return {{1.0f + sign * n.x * n.x * a, sign * b, -sign * n.x}, {b, sign + n.y * n.y * a, -n.y}, n};
}

}  // namespace se::bake
