#pragma once
/**
 * Acoustics - how sound is changed on its way: by the air, by what it bounces off, by what it goes
 * through, by bending round an edge. In three bands, the ones the engine's voices can shape (see
 * SoundDesc::bands): OpenAL's filters turn down what is under 250 Hz and what is over 5 kHz, so the
 * bands are the low (round 250 Hz), the middle (round 1 kHz) and the high (round 5 kHz).
 */

#include <string>
#include <vector>

namespace se::acoustics {

enum Band { kLow = 0, kMid = 1, kHigh = 2, kBands = 3 };
// The frequency each band is measured at (Hz).
constexpr float kBandHz[kBands] = {250.0f, 1000.0f, 5000.0f};

// One value a band: a gain (amplitude, 1 = unchanged), an energy, a coefficient.
struct Bands {
    float v[kBands] = {1.0f, 1.0f, 1.0f};

    Bands() = default;
    constexpr Bands(float low, float mid, float high) : v{low, mid, high} {}
    static constexpr Bands All(float x) { return {x, x, x}; }
    float&       operator[](int b) { return v[b]; }
    const float& operator[](int b) const { return v[b]; }
    Bands        operator*(const Bands& o) const { return {v[0] * o.v[0], v[1] * o.v[1], v[2] * o.v[2]}; }
    Bands        operator*(float s) const { return {v[0] * s, v[1] * s, v[2] * s}; }
    Bands        operator+(const Bands& o) const { return {v[0] + o.v[0], v[1] + o.v[1], v[2] + o.v[2]}; }
    Bands&       operator*=(const Bands& o) { return *this = *this * o; }
    Bands&       operator+=(const Bands& o) { return *this = *this + o; }
    float        Max() const;
    float        Mean() const { return (v[0] + v[1] + v[2]) / 3.0f; }
};
// Gains (amplitude) from energies and back.
Bands GainsOf(const Bands& energy);
Bands EnergiesOf(const Bands& gain);

// What a surface does to sound that reaches it, by band: the share of the energy it takes in
// (absorption), how much of what it sends back goes every way instead of as a mirror (scattering),
// and the gain (amplitude) of what gets through it to the other side (transmission).
struct Material {
    std::string name;
    Bands       absorption{0.1f, 0.2f, 0.3f};
    float       scattering = 0.05f;
    Bands       transmission{0.1f, 0.05f, 0.03f};
    // kg a cubic metre of it weighs, for a wall of it of a known thickness (WallGains); 0 for one
    // that is not a solid wall (carpet, gravel, leaves): its `transmission` as it is.
    float density = 0.0f;
};
// The materials: Steam Audio's (Valve's measured set: generic, brick, concrete, carpet, ceramic,
// glass, gravel, metal, plaster, rock, wood), then grass, soil, water, asphalt and foliage. Index 0
// is "generic".
const std::vector<Material>& Materials();
int                          MaterialIndex(const std::string& name);  // -1: no such material
const Material&              MaterialAt(int index);                   // out of range: generic

// ISO 9613-1: the dB a metre of air takes at `hz`, at `tempC` and `humidity` (relative, %) and the
// pressure (kPa). 20 C, 50%, sea level by default.
float AirAbsorptionDbPerMetre(float hz, float tempC = 20.0f, float humidity = 50.0f, float pressureKPa = 101.325f);
// What `metres` of air leave of each band (amplitude), at 20 C and 50%.
Bands AirGains(float metres);

// The mass law, field incidence: the dB a single wall of `kgPerM2` takes at `hz` (20 log10(m f) - 47),
// six more each octave up and each time it is twice as heavy.
float MassLawDb(float kgPerM2, float hz);
// What gets through a wall of `m` `thickness` metres thick, by band (amplitude): the mass law for a
// solid one (density), its measured transmission otherwise.
Bands WallGains(const Material& m, float thickness);

// Sound that reaches the ear only round an edge, its way longer than the straight line by `extra`
// metres: what is left of each band (amplitude). Maekawa's screen: 10 log10(3 + 20 N) dB with the
// Fresnel number N = 2 extra / wavelength, at most 25 dB. The low bends round, the high does not.
Bands DiffractionGains(float extra);

}  // namespace se::acoustics
