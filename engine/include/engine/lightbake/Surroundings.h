#pragma once
/**
 * Surroundings - What a still place gives to things that are not baked: the light at points in the air, for
 * whatever moves through it, and pictures of everything round a point, for what mirrors it. Traced on the
 * graphics card from the same Scene the bake takes. docs/LightBake.md says how they fit SceneRenderer.
 *
 * Here "light" is irradiance, not over pi: what SceneRenderer::LightProbeVolume holds.
 */
#include <span>
#include <vector>

#include "engine/lightbake/LightBake.h"
#include "engine/lightbake/ProbeBrick.h"

namespace se::bake {

struct ProbeSettings {
    glm::vec3  first{0.0f}, spacing{1.0f};  // the first probe and the metres between two, each way
    glm::ivec3 count{1};
    // False, for closed places: a probe holds all the light but what comes straight from the sun and the lamps.
    // True, for open ones: it holds what surfaces send, and apart from it how much of the sky it sees, so
    // that a program may go on drawing a sky that changes.
    bool       open      = false;
    uint32_t   paths     = 4096;   // a probe, half of them upwards: about 1 % of noise
    uint32_t   bounces   = 32;
    int        tile      = 8;      // directions a side of a probe's reach
    float      farthest  = 0.0f;   // metres its reach goes. 0: 1.75 times the way across a cell
    float      buried    = 0.25f;  // a probe with more than this share of its rays ending on the backs of faces is inside something, or with nine in ten leaving more things than they enter
    float      ground    = -1e30f;  // a probe lower than this is in the ground, as inside something: the void under a thin floor looks open
};
constexpr size_t kMostProbes = 160000;  // more are refused

// Probe (x, y, z) is number x + count.x * (y + count.y * z).
struct BakedProbes {
    glm::vec3          min{0.0f}, max{0.0f};  // the first and the last probe
    glm::ivec3         count{0};
    // Four numbers a probe: the light from all round, and how it leans to +x, +y and +z. A surface that
    // faces n gets the first plus dot(the rest, n).
    std::vector<float> red, green, blue;
    std::vector<float> sky;             // open places: the same of the sky's luminance
    glm::vec4          skyOpen{0.0f};   // and those of a probe with nothing round it. Closed places too
    // Two numbers a direction, tile * tile directions a probe (Octahedral in Tracer.h): the mean distance
    // to what stands there and the mean of its square. -1 for a probe inside something: its light is
    // that of the nearest that are not.
    std::vector<float> reach;
    int                tile = 0, buried = 0;
    float              farthest = 0.0f;
};

// False, with the reason in `report` and `probes` as they were: as Bake.
bool BakeProbes(const Scene& scene, const ProbeSettings& settings, BakedProbes& probes, BakeReport& report);

// Trace the same local lattice for either state. The scene supplies the corresponding geometry.
bool BakeProbeBricks(const Scene& scene, std::span<ProbeBrick> bricks, bool alternate, uint32_t paths, BakeReport& report);

struct PictureSettings {
    int      width = 128, height = 64;
    uint32_t paths   = 256;  // a pixel
    uint32_t bounces = 32;
    bool     clean   = false;  // the light's noise taken out (CleanLight): a room lit through a window by few paths is mostly noise
};
// One picture a point: radiance, the pixels laid out as PanoramaDirection (SkyLight.h) says. It shows all
// the light, the sun's and the lamps' too, but neither of these themselves.
bool BakePictures(const Scene& scene, std::span<const glm::vec3> points, const PictureSettings& settings, std::vector<std::vector<glm::vec3>>& pictures, BakeReport& report);

}  // namespace se::bake
