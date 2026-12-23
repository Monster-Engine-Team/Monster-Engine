#pragma once
// Cuts the scene's surfaces into charts and lays them out in one map.
//
// A chart owns whole blocks of `block` x `block` texels, enough for every texel that `filter` reads
// from any point of it. So no read crosses into another chart and no compressed block mixes two. Its
// edges lie on the middles of texels: that costs one texel less a side than lying between them, and
// an edge read by the bilinear filter takes from the texels on the edge alone.
#include "engine/lightbake/Unwrap.h"
#include "engine/lightbake/Taps.h"

namespace se::bake {

struct LayoutAsk {
    float  texelsPerMetre = 10.0f;
    Filter filter         = Filter::Bicubic;
    int    block          = 4;  // 1: charts may share a block
    // The meshes that stay out of the map and are lit at their vertices. Those past its end are in it.
    std::vector<uint8_t> byVertex;
    std::vector<float>   density;  // of each mesh, texels a metre, where it is not the map's own; 0 or past its end: as above
};

// In texels.
struct LayoutCost {
    int    charts  = 0;
    double surface = 0.0;  // the surfaces themselves at the asked density
    size_t read    = 0;    // what a filter can read from a surface
    size_t owned   = 0;    // that and the rest of its blocks
    size_t map     = 0;    // width x height
};

Unwrap MakeUnwrap(const Scene& scene, const LayoutAsk& ask = {}, LayoutCost* cost = nullptr);

// How far a filter reads from a point, in texels.
inline float Reach(Filter filter) {
    return filter == Filter::Bilinear ? 1.0f : 2.0f;
}

// The chart of each triangle, meshes and triangles in the scene's order, numbered over the whole
// map. Two triangles are of one chart when they share a split vertex. -1 in a mesh lit at its vertices.
std::vector<std::vector<int>> ChartsOf(const Unwrap& unwrap, int* count = nullptr);

// Whether the open square of half side `half` around `middle` meets the triangle.
bool Meets(const vec2& middle, float half, const vec2& a, const vec2& b, const vec2& c);

}  // namespace se::bake
