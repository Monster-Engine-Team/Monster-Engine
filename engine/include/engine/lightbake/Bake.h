#pragma once
// A scene from its triangles to a map that can be read, one call.
#include "engine/lightbake/Cut.h"
#include "engine/lightbake/Finish.h"
#include "engine/lightbake/Octree.h"
#include "engine/lightbake/Vertices.h"
#include "engine/lightbake/MapFile.h"
#include "engine/lightbake/Tracer.h"

namespace se::bake {

// The light and its harmonics over each range: a mean over the paths sent, however many. `run` numbers
// independent answers, `times` says how many times the usual paths these ranges are to get; 0: a first
// look, with a few.
using AskArriving = std::function<std::vector<Arriving>(std::span<const Place>, std::span<const Range>, uint32_t run, uint32_t times)>;
// The final texel pass can also return luminance variance. Other passes supply an empty span.
using AskMeasured = std::function<std::vector<Arriving>(std::span<const Place>, std::span<const Range>, uint32_t, uint32_t, std::span<float>)>;

struct Baked;
struct BakeAsk {
    float        texelsPerMetre = 10.0f;
    Filter       filter         = Filter::Bicubic;
    float        fine           = 1.0f;  // meshes of triangles smaller than this many texels are lit at their vertices. 0: none
    PlacementAsk placement;
    GatherAsk    gather;
    SettleAsk    settle;
    bool         seams = true;
    bool         cut   = true;  // surfaces that go on under a thin wall
    LevelAsk     levels;
    AskNear      near;          // what is close to a place. Without it every texel has the same size
    AskGlimpse   glimpse;       // the light there, roughly. Without it only what is close counts
    // With this there are two passes. The first takes a few paths a texel, and this is given its map; the
    // second may end its paths on it, for a map holds the mean of a great many.
    std::function<void(const Scene& drawn, const Unwrap&, const Lightmap& first, const std::vector<uint8_t>& locked)> keep;
    int          runs  = 1;     // independent maps: `each` holds them, `map` their mean
    bool         keepPlaces = true;  // false: `placement` and `vertices` end without their places, the most of the memory
    std::function<void(const char* done, double seconds, const Baked&)> told;  // after each step
};

struct Baked {
    Scene                  drawn;  // the scene as the map's coordinates see it: cut where it had to be
    MapFile                file;
    CutCount               cut;
    LevelCount             levels;
    std::vector<Lightmap>  each;
    Placement              placement;  // what was traced: one range a piece
    VertexPlacement        vertices;
    std::vector<SeamPoint> seams;
    std::vector<uint8_t>   locked;  // texels made dark for the sake of who reads them from across a wall
    LayoutCost             layout;
    GatherCount            gather;
    SettleReport           settle;
};

Baked BakeMap(const Scene& scene, const AskArriving& light, const BakeAsk& ask = {});
Baked BakeMeasuredMap(const Scene& scene, const AskMeasured& light, const BakeAsk& ask);

// The map as the tracer wants it: what was traced and is not dark for the sake of others.
KnownLight KnownOf(const Scene& drawn, const Unwrap& unwrap, const Lightmap& map, const std::vector<uint8_t>& locked);
// The light on what glows and is in no map, for KnownLight::glowing. The rim of a panel under a ceiling is
// small, bright and lights the ceiling beside it, that lights it back: paths that went on from there brought
// its glow several times over, a few in a million of them, and each left a spot. Only of one that sends back
// little beside its glow: a triangle has one light here, too coarse for a strip that glows as its room does.
std::vector<glm::vec4> LightOnGlowing(const Scene& scene, Tracer& tracer, uint32_t paths);

// The map as the camera sees it, runs x height x width, rows from the top. NaN where nothing is.
// `bvh` holds `scene`, and that is Baked::drawn.
std::vector<vec3> PictureOf(const Scene& scene, const Bvh& bvh, const Unwrap& unwrap, std::span<const Lightmap> maps, Filter filter);

}  // namespace se::bake
