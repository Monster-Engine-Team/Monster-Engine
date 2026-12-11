#pragma once
/**
 * AtmosphereModel.h - AtmospherePass's air worked out on the CPU, table for table
 *
 * The same transmittance (256 x 64), multiple scattering (32 x 32) and sky (192 x 108) tables
 * as the GPU's (atmosphere.glsl, atmosphere_*.frag), made with the same steps and read the same
 * way, so what is lit from them (the sky maps a renderer lights with, a light bake) sees the sky
 * that is drawn, with nothing read back from the GPU. Safe to use from any thread.
 */

#include "engine/renderer/AtmospherePass.h"
#include <glm.hpp>
#include <vector>

namespace se {

class AtmosphereModel {
public:
    // The two tables that hang on the air alone; `threads` share their rows.
    explicit AtmosphereModel(const AtmosphereSettings& air, int threads = 1);

    // The share of the light that gets out of the air from r (km from the planet's middle) at
    // cosine mu to the zenith (atmTransmittance).
    glm::vec3 Transmittance(float r, float mu) const;
    // The light scattered twice and more, per unit of scattering (atmMultiScatter).
    glm::vec3 MultiScatter(float r, float muS) const;

    // The sky as an eye at `altitudeKm` sees it (the GPU's sky table): the sun along its bearing,
    // the moon on its own, each light as the renderer has it (already scaled as wanted).
    struct Sky {
        static constexpr int   kW = 192, kH = 108;
        float                  r = 0.0f, bottom = 0.0f;
        glm::vec3              toSun{0.0f, 1.0f, 0.0f};
        std::vector<glm::vec3> rgb;
        // The light coming along `dir` (world, y up), read as skybox.frag reads it, the sun's
        // disc left out (the sun is a light of its own).
        glm::vec3 Radiance(const glm::vec3& dir) const;
    };
    Sky MakeSky(float altitudeKm, const glm::vec3& toSun, const glm::vec3& sunLight, const glm::vec3& toMoon, const glm::vec3& moonLight,
                int threads = 1) const;
    // The light that sky gives level ground (irradiance, luma), summed as AtmospherePass does to
    // match it (MatchSkyLight): the half of the sky above, each way by its cosine.
    static float SkyLight(const Sky& sky);
    // The scale AtmospherePass gives the scattered light: air.MatchSkyLight over the light of the
    // sky under the sun at air.MatchToSun (1 when there is nothing to match).
    float SkyGain(float altitudeKm, int threads = 1) const;

    const AtmosphereSettings& Air() const { return air_; }

private:
    struct Integral {
        glm::vec3 L{0.0f}, T{1.0f};
    };
    glm::vec3 SunAt(const glm::vec3& p, const glm::vec3& toSun) const;
    Integral  Integrate(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& toSun, int steps) const;

    AtmosphereSettings     air_;
    std::vector<glm::vec3> transmittance_, multi_;
};

}  // namespace se
