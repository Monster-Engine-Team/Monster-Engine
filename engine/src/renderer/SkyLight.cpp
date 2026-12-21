#include "engine/renderer/SkyLight.h"

#include <algorithm>
#include <cmath>

#include "engine/renderer/IBLProcessor.h"

namespace se {

namespace {
constexpr float kEyeKm = 0.002f;  // the height the sky is seen from
}

glm::vec3 PanoramaDirection(int x, int y, int width, int height) {
    const float theta = ((static_cast<float>(y) + 0.5f) / static_cast<float>(height) - 0.5f) * 3.14159265f;
    const float phi   = ((static_cast<float>(x) + 0.5f) / static_cast<float>(width) - 0.5f) * 6.2831853f;
    return {std::cos(theta) * std::cos(phi), std::sin(theta), std::cos(theta) * std::sin(phi)};
}

void SkyIrradiance(const float* panorama, int width, int height, int channels, int step, float cap, glm::vec3 out[9]) {
    // The sky's light over all directions, weighed by each of nine simple shapes (one even, three
    // that lean one way, five with two lobes): spherical harmonics. Light falling on a surface is
    // that, blurred over the half of all directions the surface faces: the same nine numbers, each
    // shape's by its own factor (pi, 2 pi / 3, pi / 4).
    glm::dvec3 l[9];
    for (auto& v : l) v = glm::dvec3(0.0);
    step = std::max(step, 1);
    const double dTheta = 3.14159265358979 / height * step, dPhi = 6.28318530717959 / width * step;
    for (int y = step / 2; y < height; y += step) {
        const double theta = ((y + 0.5) / height - 0.5) * 3.14159265358979, solid = std::cos(theta) * dTheta * dPhi;
        for (int x = step / 2; x < width; x += step) {
            const float*     t = panorama + (static_cast<size_t>(y) * width + x) * channels;
            const glm::dvec3 c(std::min(std::max(t[0], 0.0f), cap), std::min(std::max(t[1], 0.0f), cap), std::min(std::max(t[2], 0.0f), cap));
            const glm::dvec3 d(PanoramaDirection(x, y, width, height));
            const double     shape[9] = {0.282095,           0.488603 * d.y,           0.488603 * d.z,           0.488603 * d.x,          1.092548 * d.y * d.x,
                                         1.092548 * d.y * d.z, 0.315392 * (3.0 * d.z * d.z - 1.0), 1.092548 * d.z * d.x, 0.546274 * (d.x * d.x - d.y * d.y)};
            for (int i = 0; i < 9; ++i) l[i] += c * (shape[i] * solid);
        }
    }
    const double pi = 3.14159265358979;
    const double factor[9] = {pi * 0.282095,
                              2.0 * pi / 3.0 * 0.488603, 2.0 * pi / 3.0 * 0.488603, 2.0 * pi / 3.0 * 0.488603,
                              pi / 4.0 * 1.092548, pi / 4.0 * 1.092548, pi / 4.0 * 0.315392, pi / 4.0 * 1.092548, pi / 4.0 * 0.546274};
    for (int i = 0; i < 9; ++i) out[i] = glm::vec3(l[i] * factor[i]);
}

glm::vec3 SkyIrradianceAt(const glm::vec3 nine[9], const glm::vec3& n) {
    return nine[0] + nine[1] * n.y + nine[2] * n.z + nine[3] * n.x + nine[4] * (n.y * n.x) + nine[5] * (n.y * n.z) + nine[6] * (3.0f * n.z * n.z - 1.0f) +
           nine[7] * (n.z * n.x) + nine[8] * (n.x * n.x - n.y * n.y);
}

SkyPanorama MakeSkyPanorama(const AtmosphereModel::Sky& sky, const glm::vec3& ground, int width, int height) {
    SkyPanorama out;
    out.width = std::max(width, 8), out.height = std::max(height, 4);
    out.rgb.assign(static_cast<size_t>(out.width) * out.height * 3, 0.0f);
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            const glm::vec3 dir = PanoramaDirection(x, y, out.width, out.height);
            glm::vec3       c   = sky.Radiance({dir.x, std::max(dir.y, 0.0f), dir.z});
            if (dir.y < 0.0f) c = glm::mix(c, ground, std::clamp(-dir.y * 8.0f, 0.0f, 1.0f));
            float* o = &out.rgb[(static_cast<size_t>(y) * out.width + x) * 3];
            o[0] = c.r, o[1] = c.g, o[2] = c.b;
        }
    }
    SkyIrradiance(out.rgb.data(), out.width, out.height, 3, 2, 8.0f, out.nine);
    return out;
}

void SetHaze(AtmosphereSettings& air, float turbidity) {
    // Extinction beta / H * lambda^-1.3 at 680, 550 and 440 nm (H the haze's height), nine tenths
    // of it scattered.
    const glm::vec3 ext = turbidity / air.MieHeightKm * glm::vec3(std::pow(0.68f, -1.3f), std::pow(0.55f, -1.3f), std::pow(0.44f, -1.3f));
    air.MieExtinct = ext;
    air.MieScatter = ext * 0.9f;
    air.MieG       = 0.76f;
}

AtmosphereSettings ClearDayAir(const ClearDay& day) {
    AtmosphereSettings air;
    air.Enabled = true;
    SetHaze(air, day.Haze);
    air.ToSun    = glm::normalize(day.ToSun);
    air.SunLight = day.SunLight / glm::max(AtmosphereTransmittance(air, kEyeKm, air.ToSun), glm::vec3(1e-4f));
    return air;
}

IBLData MakeSkyIbl(const ClearDay& day, int threads) {
    const AtmosphereSettings air = ClearDayAir(day);
    const auto               sky = AtmosphereModel(air, threads).MakeSky(kEyeKm, air.ToSun, air.SunLight, air.ToMoon, air.MoonLight, threads);
    // What the land sends up: the sun's and the sky's light on it, spread evenly.
    const glm::vec3   ground = day.Ground * (day.SunLight * std::max(air.ToSun.y, 0.0f) + AtmosphereModel::SkyLight(sky)) / 3.14159265f;
    const SkyPanorama seen   = MakeSkyPanorama(sky, ground);

    IBLData out;
    for (int i = 0; i < 9; ++i) out.SphericalHarmonics[i] = seen.nine[i];
    out.AmbientFloorCut = 1.0f;  // only light that is there
    out.SkyOpen         = 2.0f;  // the atmosphere is what is seen, not these maps
    out.SkyColor        = sky.Radiance({0.0f, 1.0f, 0.0f});
    out.GroundColor     = ground;
    if (const auto maps = IBLProcessor::ProcessEquirect(seen.rgb.data(), seen.width, seen.height); maps.Valid) {
        out.EnvironmentCubemap     = maps.EnvironmentCubemap;
        out.EnvironmentCubemapSize = maps.CubemapSize;
        out.IrradianceCubemap      = maps.IrradianceCubemap;
        out.PrefilteredCubemap     = maps.PrefilteredCubemap;
        out.PrefilteredMipLevels   = maps.PrefilteredMipLevels;
        out.DfgLut                 = maps.DfgLut;
    }
    return out;
}

}  // namespace se
