#pragma once
/**
 * SkyLight.h - what a scene is lit with under the atmosphere's sky
 *
 * AtmospherePass draws the sky; this makes the maps that light the scene from the same air, so
 * the two agree. ClearDay is the short way: a sun, a haze, and the air and light they give.
 * All but MakeSkyIbl run on any thread.
 */

#include <glm.hpp>
#include <vector>

#include "engine/renderer/AtmosphereModel.h"
#include "engine/renderer/PBRMaterial.h"

namespace se {

// The way texel (x, y) of a panorama looks, as IBLProcessor::ProcessEquirect takes them: the first
// row the lowest, u from -180 to 180 degrees about +Y starting at -X.
glm::vec3 PanoramaDirection(int x, int y, int width, int height);

// The light a sky gives a surface, whichever way it faces, as the nine numbers the shaders'
// irradianceSH adds up (IBLData::SphericalHarmonics): out[0] + out[1] n.y + out[2] n.z + out[3] n.x + ...
// From a panorama (`channels` floats a texel, the first three its colour; every `step`th texel is
// read). No texel counts for more than `cap`: the sun's disc in a photographed sky is the sun,
// which is a light of its own.
void SkyIrradiance(const float* panorama, int width, int height, int channels, int step, float cap, glm::vec3 out[9]);
// What those nine numbers say falls on a surface facing n.
glm::vec3 SkyIrradianceAt(const glm::vec3 nine[9], const glm::vec3& n);

struct SkyPanorama {
    int                width = 0, height = 0;
    std::vector<float> rgb;  // as IBLProcessor::ProcessEquirect takes it
    glm::vec3          nine[9]{};
};
// The atmosphere's sky as a panorama, without the sun's disc; under the horizon it goes over into
// the light `ground` sends up.
SkyPanorama MakeSkyPanorama(const AtmosphereModel::Sky& sky, const glm::vec3& ground, int width = 512, int height = 256);

// Haze by its Angstrom turbidity: 0.02 very clear, 0.05 clear, 0.2 hazy.
void SetHaze(AtmosphereSettings& air, float turbidity);

struct ClearDay {
    glm::vec3 ToSun{0.4f, 1.0f, 0.3f};
    glm::vec3 SunLight = glm::vec3(1.0f, 0.93f, 0.82f) * 3.6f;  // on a surface facing it, at the ground
    float     Haze = 0.05f;
    glm::vec3 Ground{0.2f};  // the colour of the land under the horizon
};
// The air of that day, for SceneRenderer::SetAtmosphere: its sun as bright at the ground as asked.
AtmosphereSettings ClearDayAir(const ClearDay& day);
// Its light, for SceneRenderer::SetEnvironmentLighting (on the graphics thread: it makes the maps).
IBLData MakeSkyIbl(const ClearDay& day, int threads = 4);

}  // namespace se
