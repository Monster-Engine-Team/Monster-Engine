#include "engine/audio/Acoustics.h"

#include <algorithm>
#include <cmath>

namespace se::acoustics {

float Bands::Max() const {
    return std::max({v[0], v[1], v[2]});
}

Bands GainsOf(const Bands& energy) {
    return {std::sqrt(std::max(energy[0], 0.0f)), std::sqrt(std::max(energy[1], 0.0f)), std::sqrt(std::max(energy[2], 0.0f))};
}

Bands EnergiesOf(const Bands& gain) {
    return gain * gain;
}

const std::vector<Material>& Materials() {
    // Steam Audio's set (absorption and transmission in its three bands, under 800 Hz, 800 Hz to
    // 8 kHz, over 8 kHz; taken here for ours), from the materials its Unity plugin ships with:
    // github.com/ValveSoftware/steam-audio, unity/src/project/SteamAudioUnity/Assets/Plugins/
    // SteamAudio/Resources/Materials. The last five are ours, from the usual tables of absorption
    // coefficients (grass and soil outdoors, still water, asphalt) and leaves that mostly let sound
    // through and scatter what they send back.
    static const std::vector<Material> kMaterials = {
        {"generic", {0.10f, 0.20f, 0.30f}, 0.05f, {0.100f, 0.050f, 0.030f}},
        {"brick", {0.03f, 0.04f, 0.07f}, 0.05f, {0.015f, 0.015f, 0.015f}},
        {"concrete", {0.05f, 0.07f, 0.08f}, 0.05f, {0.015f, 0.002f, 0.001f}},
        {"carpet", {0.24f, 0.69f, 0.73f}, 0.05f, {0.020f, 0.005f, 0.003f}},
        {"ceramic", {0.01f, 0.01f, 0.02f}, 0.05f, {0.060f, 0.044f, 0.011f}},
        {"glass", {0.06f, 0.03f, 0.02f}, 0.05f, {0.060f, 0.044f, 0.011f}},
        {"gravel", {0.60f, 0.70f, 0.80f}, 0.05f, {0.031f, 0.012f, 0.008f}},
        {"metal", {0.20f, 0.07f, 0.06f}, 0.05f, {0.200f, 0.025f, 0.010f}},
        {"plaster", {0.12f, 0.06f, 0.04f}, 0.05f, {0.056f, 0.056f, 0.004f}},
        {"rock", {0.13f, 0.20f, 0.24f}, 0.05f, {0.015f, 0.002f, 0.001f}},
        {"wood", {0.11f, 0.07f, 0.06f}, 0.05f, {0.070f, 0.014f, 0.005f}},
        {"grass", {0.20f, 0.55f, 0.75f}, 0.40f, {0.010f, 0.002f, 0.001f}},
        {"soil", {0.15f, 0.35f, 0.50f}, 0.30f, {0.010f, 0.002f, 0.001f}},
        {"water", {0.01f, 0.01f, 0.02f}, 0.05f, {0.010f, 0.002f, 0.001f}},
        {"asphalt", {0.02f, 0.03f, 0.05f}, 0.10f, {0.015f, 0.002f, 0.001f}},
        {"foliage", {0.05f, 0.10f, 0.20f}, 0.70f, {0.900f, 0.700f, 0.500f}},
    };
    return kMaterials;
}

int MaterialIndex(const std::string& name) {
    const auto& m = Materials();
    for (size_t i = 0; i < m.size(); ++i)
        if (m[i].name == name) return static_cast<int>(i);
    return -1;
}

const Material& MaterialAt(int index) {
    const auto& m = Materials();
    return index >= 0 && index < static_cast<int>(m.size()) ? m[static_cast<size_t>(index)] : m[0];
}

float AirAbsorptionDbPerMetre(float hz, float tempC, float humidity, float pressureKPa) {
    // ISO 9613-1:1993, equations (3) to (5) and annex B for the molar concentration of water vapour.
    const double T = tempC + 273.15, T0 = 293.15, T01 = 273.16;
    const double pa = pressureKPa / 101.325;  // the pressure against the reference
    const double f  = hz;
    const double C  = -6.8346 * std::pow(T01 / T, 1.261) + 4.6151;
    const double h  = humidity * std::pow(10.0, C) / pa;  // % of water vapour
    const double frO = pa * (24.0 + 4.04e4 * h * (0.02 + h) / (0.391 + h));
    const double frN = pa * std::pow(T / T0, -0.5) * (9.0 + 280.0 * h * std::exp(-4.170 * (std::pow(T / T0, -1.0 / 3.0) - 1.0)));
    const double a   = 8.686 * f * f *
                     (1.84e-11 / pa * std::sqrt(T / T0) +
                      std::pow(T / T0, -2.5) * (0.01275 * std::exp(-2239.1 / T) / (frO + f * f / frO) + 0.1068 * std::exp(-3352.0 / T) / (frN + f * f / frN)));
    return static_cast<float>(a);
}

Bands AirGains(float metres) {
    static const Bands perMetre{AirAbsorptionDbPerMetre(kBandHz[0]), AirAbsorptionDbPerMetre(kBandHz[1]), AirAbsorptionDbPerMetre(kBandHz[2])};
    const float d = std::max(metres, 0.0f);
    Bands       g;
    for (int b = 0; b < kBands; ++b) g[b] = std::pow(10.0f, -perMetre[b] * d / 20.0f);
    return g;
}

Bands DiffractionGains(float extra) {
    Bands g;
    for (int b = 0; b < kBands; ++b) {
        const float wavelength = 343.0f / kBandHz[b];
        const float N          = 2.0f * std::max(extra, 0.0f) / wavelength;
        const float db         = std::min(10.0f * std::log10(3.0f + 20.0f * N), 25.0f);
        g[b]                   = std::pow(10.0f, -db / 20.0f);
    }
    return g;
}

}  // namespace se::acoustics
