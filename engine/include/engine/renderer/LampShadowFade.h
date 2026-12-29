#pragma once
// How fine a shadow map a lamp deserves for its size on screen, and how much of its shadow is drawn at that size.
// Pure functions of the view: a camera that stands still changes nothing.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <glm.hpp>

namespace se {

// A person's shadow, 0.5 m wide and cast from half way, is a twelfth of a lamp's map with 6 m of reach. At kLeast it
// is one pixel wide, blurred by the map's filter down to what the eye just detects; at kWhole it is five wide and reads.
struct LampShadowFade {
    static constexpr float kLeast = 16.0f;  // texels: at and below, no shadow
    static constexpr float kWhole = 64.0f;  // texels: at and above, all of it

    // SE_SHADOW_FADE=1, read once: this in place of the renderer's own.
    static bool Wanted() {
        static const bool wanted = [] {
            const char* v = std::getenv("SE_SHADOW_FADE");
            return v && std::atof(v) > 0.0;
        }();
        return wanted;
    }

    static float Ease(float t) {
        t = std::clamp(t, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    // 0 to 1, even in the logarithm of the resolution: that is even in how far one walks, as resolution goes with 1 / distance.
    static float Share(float resolution) {
        return Ease(std::log2(std::max(resolution, 1e-6f) / kLeast) / std::log2(kWhole / kLeast));
    }
};

struct LampOnScreen {
    glm::vec3 eye{0.0f};
    glm::vec3 lamp{0.0f};
    float     reach       = 1.0f;       // metres
    float     focalPixels = 935.0f;     // projection[1][1] x half the picture's height in pixels
    float     most        = 1024.0f;    // texels of the finest map there is
    glm::vec3 axis{0.0f, -1.0f, 0.0f};  // a spot's, of length 1
    float     cosHalfAngle = -1.0f;     // a spot's lit cone; -1: a point lamp, all round
};

// Texels across one map of the lamp (a cube's face, or the spot's one picture) for a texel of it at the lamp's reach
// to be no larger than a pixel: the map's width there in metres, times the pixels a metre has at the outline of the
// sphere round what the lamp lights. That outline is never taken nearer than half way to the sphere's middle: so inside it,
// where there is no outline, the lamps of a room still rank by how deep in each one's light the eye is, without a step.
inline float LampShadowTexels(const LampOnScreen& at) {
    float     radius = at.reach, mapWidth = 2.0f * at.reach;
    glm::vec3 centre = at.lamp;
    if (at.cosHalfAngle > 0.0f) {
        const float c = std::max(at.cosHalfAngle, 0.05f), s = std::sqrt(std::max(1.0f - c * c, 0.0f));
        const bool  narrow = c * c > 0.5f;  // (under 45 degrees the sphere passes through the tip as well as the rim)
        const float along  = narrow ? 0.5f * at.reach / c : at.reach * c;
        radius             = narrow ? along : at.reach * s;
        centre             = at.lamp + at.axis * along;
        mapWidth           = 2.0f * at.reach * s / c;
    }
    constexpr float kNearestShare = 0.5f;
    const glm::vec3 apart   = centre - at.eye;
    const float     squared = std::max(glm::dot(apart, apart), 1e-6f);
    const float     outline = std::max(squared - radius * radius, kNearestShare * kNearestShare * squared);
    return std::min(mapWidth * at.focalPixels / std::sqrt(outline), at.most);
}

}  // namespace se
