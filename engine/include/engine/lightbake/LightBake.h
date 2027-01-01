#pragma once
/**
 * LightBake - Works out the light of a place that does not move, before the program runs: from its
 * surfaces, lamps, sun and sky to a BakedScene, by path tracing on the graphics card. docs/LightBake.md
 * has an example.
 */
#include <string>
#include <vector>

#include "engine/lightbake/BakedScene.h"
#include "engine/lightbake/Scene.h"

namespace se::bake {

// Every number here is a limit, so a bake always ends. Where Unreal 5.7's GPU Lightmass has the same limit
// the number is its own: 512 paths a texel, 65536 at most, 32 bounces, 128 paths for the glimpse.
struct BakeSettings {
    float     texelsPerMetre = 20.0f;
    int       levels         = 2;      // texels halve up to this many times where surfaces are close or the light changes fast. 0: one size
    int       coarser        = 3;      // and double up to this many times where nothing is near and the light does not bend. 0: none
    uint32_t  paths          = 512;    // a texel of the largest size, doubled at each finer level
    float     noise          = 0.02f;  // the share of its light a texel may be off by: up to 16 times the paths where it is more. 0: all alike
    uint32_t  mostPaths      = 8192;   // a texel of any size
    uint32_t  bounces        = 32;     // of one path; at least 1
    uint32_t  firstPaths     = 64;     // a texel, for the light that later paths end on. 0: every path goes its whole way
    uint32_t  glimpsePaths   = 128;    // a point, for the quick look at the light that says where texels halve
    int       settlePasses   = 4;      // of least squares over the whole map, in each round
    int       settleRounds   = 12;
    BakedLean lean           = BakedLean::LumaSh;
    // False: the map holds everything but what comes straight from the sun and the lamps, for a program that
    // draws those itself with their shadows. What they light and what bounces off it is in the map either way.
    bool      straight       = true;
    size_t    maxPlacementPoints = 0;  // total subtexel positions in the final pass, 0 leaves the sampling pattern unchanged
};

struct BakeStep {
    std::string name;
    double      seconds = 0.0;
};
struct BakeReport {
    std::vector<BakeStep> steps;   // in the order they ran
    std::string           failed;  // why there is no light. Empty when there is
};

// False, with the reason in `report` and `baked` as it was: no card with ray queries, a build without the
// Vulkan SDK, or a scene that is not whole. It takes seconds to minutes and answers when it is done.
bool Bake(const Scene& scene, const BakeSettings& settings, BakedScene& baked, BakeReport& report);

// Throws std::runtime_error, with what is wrong, when a bake would refuse the scene.
void CheckScene(const Scene& scene);

}  // namespace se::bake
