#pragma once
/**
 * OceanWaves - swells on open water as a sum of Gerstner (trochoidal) waves: the one description
 * of the surface that the renderer draws (ocean_waves.glsl moves the water's mesh by it,
 * OceanSurface) and that whatever floats on it feels (the same sums here, on the CPU).
 *
 * Each wave is a deep-water wave: its speed follows from its length (omega^2 = g k). The water at
 * rest at x0 goes round as the wave passes: up and down by `height`, to and fro along the wave's
 * way by `chop` times that. chop 1 is the trochoid of a real swell (the water turns in circles);
 * more sharpens the crests and flattens the troughs past that (a choppy wind sea).
 *
 * Where the surface is squeezed together along its face (Fold, the Jacobian of the water's
 * sideways motion, below 1) a crest is steepening; where it would fold over (Fold near 0) it
 * spills: whitecaps, from `foamFold` down.
 *
 * Over shallow ground (floor) a wave cannot stand higher than the water is deep: past about 0.4 of
 * the depth (H/d ~ 0.78) it breaks, and what is left runs on as surf (Shoal: how much of the
 * waves' height the depth lets through; below 1 they are breaking).
 */
#include <cstdint>
#include <memory>
#include <vector>

#include <glm.hpp>

namespace se {

struct OceanWave {
    glm::vec2 dir{1.0f, 0.0f};  // its way (need not be of length 1)
    float     length = 30.0f;   // m crest to crest
    float     height = 0.3f;    // m from the middle to a crest
    float     phase  = 0.0f;    // rad
};

// The ground under the water: heights (m) on a grid over the ground plan.
struct OceanFloor {
    glm::vec2 corner{0.0f};
    float     spacing = 1.0f;
    int       columns = 0, rows = 0;
    std::shared_ptr<const std::vector<float>> heights;
    bool  Empty() const { return !heights || columns < 2 || rows < 2; }
    float At(float x, float z) const;  // bilinear; off the grid, as at its nearest edge (-1e9: no grid)
};

class OceanWaves {
   public:
    static constexpr int kMaxWaves = 8;  // (the shader's arrays)

    std::vector<OceanWave> waves;
    float     level    = 0.0f;  // m: the surface at rest
    float     chop     = 1.0f;  // the water's sideways reach over its rise (1: a real swell's circles)
    float     gravity  = 9.81f;
    float     foamFold = -1e9f; // whitecaps where Fold goes below this (-1e9: none)
    glm::vec2 min{-1e6f}, max{1e6f};  // where there is water, x and z
    OceanFloor floor;           // (empty: deep everywhere)

    // The waves a steady wind raises over open water (Pierson-Moskowitz: a fully grown sea), `speed`
    // m/s at 10 m up, blowing towards `way`; its whitecaps from a moderate breeze up. `seed` spreads
    // the waves' ways and phases.
    static OceanWaves FromWind(float speed, glm::vec2 way, uint32_t seed = 1);

    // Where the water at rest at `rest` (x, z) is now (m, y with the level).
    glm::vec3 Point(glm::vec2 rest, float t) const;
    // The surface's height over a point of the ground plan; `rest`: the water's rest place there.
    float Height(glm::vec2 at, float t, glm::vec2* rest = nullptr) const;
    // The surface's normal at the water from `rest`, and its Fold (1 flat .. 0 folding over).
    void Surface(glm::vec2 rest, float t, glm::vec3* normal, float* fold) const;
    // The water's own velocity from the waves (m/s) at `rest`, `depth` m under the surface.
    glm::vec3 Velocity(glm::vec2 rest, float t, float depth) const;
    // How much of the waves' height the depth at `rest` lets through (1 deep water .. 0 dry).
    float Shoal(glm::vec2 rest) const;
    // m the surface can be from its level at most.
    float Reach() const;
    // The share of the surface white with whitecaps at a time, over a square `size` m across
    // round `at` (sampled; what the foam's tuning and the tests read).
    float WhitecapShare(glm::vec2 at, float size, float t, int samples = 64) const;

    // Each wave's numbers as the shader takes them: k (2 pi / length), omega, way (unit).
    struct Derived {
        glm::vec2 dir;
        float     k, omega, amp, phase;
    };
    void Derive(Derived* out, int& count) const;
};

}  // namespace se
