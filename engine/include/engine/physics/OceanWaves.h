#pragma once
/**
 * OceanWaves - swells on open water as a sum of Gerstner (trochoidal) waves: the one description
 * of the surface that the renderer draws (ocean_waves.glsl moves the water's mesh by it,
 * OceanSurface) and that whatever floats on it feels (the same sums here, on the CPU).
 *
 * Each wave has its own period; over deep water its length follows from it (omega^2 = g k). The
 * water at rest at x0 goes round as the wave passes: up and down by `height`, to and fro along the
 * wave's way by `chop` times that. chop 1 is the trochoid of a real swell (the water turns in
 * circles); more sharpens the crests and flattens the troughs past that (a choppy wind sea).
 *
 * Where the surface is squeezed together along its face (Fold, the Jacobian of the water's
 * sideways motion, below 1) a crest is steepening; where it would fold over (Fold near 0) it
 * spills: whitecaps, from `foamFold` down.
 *
 * Over shallow ground (floor, then Shape) each wave keeps its period and slows down to what the
 * depth lets it (omega^2 = g k tanh(k d): sqrt(g d) in the shallows), so it gets shorter, turns
 * towards the shallows (refraction: the phase of each wave over the floor's grid, |grad phase| =
 * k(d), solved from where it comes in) and higher (shoaling: its energy goes on at the group's
 * speed, which drops). Past what the depth holds (the significant height 0.4 to 0.55 of the depth,
 * as measured in surf zones: Raubenheimer et al. 1996) it breaks: the shorter waves are cut first,
 * the crests lean forward and the water there goes to and fro further than it rises (the orbits
 * flatten, 1 / tanh(k d)).
 * At the waterline the broken waves run on up the sand and back (the swash, as high as Stockdon's
 * fit to beaches says for the beach's slope), round a mean level raised over the surf (set-up).
 */
#include <cstdint>
#include <memory>
#include <vector>

#include <glm.hpp>

namespace se {

struct OceanWave {
    glm::vec2 dir{1.0f, 0.0f};  // its way (need not be of length 1)
    float     length = 30.0f;   // m crest to crest over deep water
    float     height = 0.3f;    // m from the middle to a crest over deep water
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

// What the floor does to each wave, over the floor's grid (OceanWaves::Shape). Off the grid, as at
// its nearest edge.
struct OceanShore {
    glm::vec2 corner{0.0f};
    float     spacing = 1.0f;
    int       columns = 0, rows = 0;
    int       waves   = 0;  // layers: one per wave (as Derive gives them), then one for all of them
    // Layer by layer, row by row. A wave's: its phase there less the deep water's (rad), its height
    // over its deep-water height, its wave vector (x, z; 1/m). The last layer's: the mean level's
    // rise over the surf (set-up, m), how much of the waves the depth breaks (0 none .. 1 all), the
    // depth under the level (m), the significant height there (m).
    std::vector<glm::vec4> texels;
    glm::vec4 At(int layer, glm::vec2 p) const;  // bilinear
    float     reach = 0.0f;                      // m the surface can be from the level at most, over the grid
    double    ms    = 0.0;                       // what working it out cost
};

class OceanWaves {
   public:
    static constexpr int kMaxWaves = 32;  // (the shader's arrays)

    std::vector<OceanWave> waves;
    float     level    = 0.0f;  // m: the surface at rest
    float     chop     = 1.0f;  // the water's sideways reach over its rise (1: a real swell's circles)
    float     gravity  = 9.81f;
    float     foamFold = -1e9f; // whitecaps where Fold goes below this (-1e9: none)
    glm::vec2 min{-1e6f}, max{1e6f};  // where there is water, x and z
    OceanFloor floor;           // (empty: deep everywhere)
    std::shared_ptr<const OceanShore> shore;  // what the floor does to the waves (Shape; none: only the
                                              // old cap, a crest at most 0.4 of the depth)

    // The waves a steady wind raises over open water (Pierson-Moskowitz: a fully grown sea), `speed`
    // m/s at 10 m up, blowing towards `way`; spread round the wind as measured (cos^2s of half the
    // angle off it, s 10 at the spectrum's peak and less either side), each at its own period;
    // the highest first. Its whitecaps from a moderate breeze up. `seed` draws the ways and phases.
    static OceanWaves FromWind(float speed, glm::vec2 way, uint32_t seed = 1);

    // Works out what the floor does to the waves (shore). Again after changing the waves or the floor.
    void Shape();
    // The same sea with only its first `count` waves (the highest: what a floating body feels; the
    // rest are short and low, and only drawn).
    OceanWaves Felt(int count) const;

    // Where the water at rest at `rest` (x, z) is now (m, y with the level).
    glm::vec3 Point(glm::vec2 rest, float t) const;
    // The surface's height over a point of the ground plan; `rest`: the water's rest place there.
    float Height(glm::vec2 at, float t, glm::vec2* rest = nullptr) const;
    // The surface's normal at the water from `rest`, and its Fold (1 flat .. 0 folding over).
    void Surface(glm::vec2 rest, float t, glm::vec3* normal, float* fold) const;
    // The water's own velocity from the waves (m/s) at `rest`, `depth` m under the surface.
    glm::vec3 Velocity(glm::vec2 rest, float t, float depth) const;
    // ... at `count` depths at once (the shore read once).
    void Velocities(glm::vec2 rest, float t, const float* depths, int count, glm::vec3* out) const;
    // Height and Velocities together, over a point of the ground plan (the shore read once for both).
    float Sample(glm::vec2 at, float t, const float* depths, int count, glm::vec3* flows, glm::vec2* rest = nullptr) const;
    // How high the waves are at `rest` over their height in deep water (1 deep water .. 0 dry; over
    // 1 where they have grown coming in).
    float Shoal(glm::vec2 rest) const;
    // m the surface can be from its level at most; ... over the water from `rest` (with the set-up).
    float Reach() const;
    float ReachAt(glm::vec2 rest) const;
    // The share of the surface white with whitecaps at a time, over a square `size` m across
    // round `at` (sampled; what the foam's tuning and the tests read).
    float WhitecapShare(glm::vec2 at, float size, float t, int samples = 64) const;

    // Each wave's numbers as the shader takes them: k (2 pi / length), omega, way (unit).
    struct Derived {
        glm::vec2 dir;
        float     k, omega, amp, phase;
    };
    void Derive(Derived* out, int& count) const;

    // A wave over the ground at one place: its phase less the deep water's, its height, its wave
    // vector, how far the water goes to and fro over how far it rises (the orbit), and how far a
    // crest leans forward (both over the height).
    struct Local {
        float     lag = 0.0f, amp = 0.0f;
        glm::vec2 k{0.0f};
        float     orbit = 1.0f, lean = 0.0f;
        glm::vec2 u{1.0f, 0.0f};          // k's way (unit)
        float     kl = 0.0f, th0 = 0.0f;  // |k|; its phase where it was read, less omega t
    };
    // Every wave there (count as Derive's); returns the set-up (m). `depth`: the depth there (m;
    // 1e9 without the shore).
    float Locals(const Derived* d, int n, glm::vec2 rest, Local* out, float* depth = nullptr) const;
};

}  // namespace se
