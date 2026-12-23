#pragma once
// What each texel sees of each lamp and of the sun, 0 to 1, in the four channels of one map (BC7, 1
// byte a texel). A lamp owns one channel for the whole map, so nothing says which lamp a texel holds.
//
// At run time the lamp is worked out as if nothing stood in the way (shaders/lamp.glsl) and
// multiplied by its channel. It is worked out only inside its box: outside it nothing sees it.
//
// Two lamps may share a channel only where no reading can take one for the other. Lamps that cannot
// be told apart in four channels are baked whole into the light, the weakest first, and named.
#include <string>
#include <vector>

#include "engine/lightbake/Light.h"
#include "engine/lightbake/Scene.h"
#include "engine/lightbake/Taps.h"

namespace se::bake {

constexpr int kSunLight = -1;  // the sun's number among the lights; a lamp's is its place in Scene::lamps

// Light over pi with nothing in the way.
vec3 Unshadowed(const Scene& scene, int light, const vec3& at, const vec3& n);

struct ShadowLight {
    int   light   = 0;
    int   channel = -1;           // -1: baked whole
    vec3  low{0.0f}, high{0.0f};  // its box; empty when nothing sees it
    float power = 0.0f;           // the light it gives, summed over the texels
};

struct ShadowMap {
    int                      width = 0, height = 0;
    std::vector<vec4>        share;
    std::vector<std::vector<vec4>> vertices;  // of the meshes that keep their light at their vertices, as in Lightmap
    std::vector<ShadowLight> lights;
};

// What is known of the map before lamps get channels, one entry a texel.
struct ShadowInput {
    int                             width = 0, height = 0;
    float                           texel = 0.1f;  // metres
    std::vector<vec3>               at, normal;
    std::vector<int>                chart;   // -1: nothing there. A reading takes texels of one chart only
    std::vector<int>                lights;  // the scene's, as Unshadowed takes them
    std::vector<std::vector<float>> share;   // [light][texel]
};
// Lights that come back with channel -1 have to be baked with the rest.
ShadowMap MakeShadows(const Scene& scene, const ShadowInput& input, int channels = 4);

// Light over pi that comes straight from the lamps and the sun, as the shader works it out.
vec3 ReadShadows(const Scene& scene, const ShadowMap& map, const vec2& uv, const vec3& at, const vec3& n, Filter filter);
vec3 ReadShadows(const Scene& scene, const ShadowMap& map, const vec4& share, const vec3& at, const vec3& n);  // with what the map holds there

std::string LightName(const Scene& scene, int light);  // "lamp 3 at (1.00, 2.00, 0.50)" or "the sun"

// Colours for a graph so that no two joined nodes match. Nodes come strongest first; one that cannot
// be coloured beside the stronger ones that were gets -1. Earlier nodes change colour to make room,
// up to `steps` tries a node.
std::vector<int> Colour(const std::vector<std::vector<uint8_t>>& joined, int colours, int steps = 100000);

}  // namespace se::bake
