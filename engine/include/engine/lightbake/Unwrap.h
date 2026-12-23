#pragma once
// The lightmap's own coordinates and the points its texels stand for. Written by the atlas,
// read by the tracer and by whoever draws or checks the map.
#include <cstdint>
#include <vector>

#include "engine/lightbake/Light.h"
#include "engine/lightbake/Scene.h"

namespace se::bake {

// One mesh of the scene with lightmap coordinates. Vertices are split at the charts' edges, so it
// has its own: `source` names the scene's vertex each one copies.
struct UnwrappedMesh {
    std::vector<uint32_t> source, index;  // `index` keeps the order of the scene's triangles
    std::vector<vec2>     uv;             // 0 to 1 over the whole map
    // Its triangles are finer than a texel: it is not in the map, its light is at its vertices
    // (Lightmap::vertices). `uv` is empty, `source` is the identity, `index` is the mesh's own.
    bool byVertex = false;
    float texelsPerMetre = 0.0f;  // where it is not the map's own; 0: as Unwrap says
};

struct Unwrap {
    int                        width = 0, height = 0;
    float                      texelsPerMetre = 10.0f;
    std::vector<UnwrappedMesh> meshes;  // the scene's order

    float Density(size_t mesh) const {
        return meshes[mesh].texelsPerMetre > 0.0f ? meshes[mesh].texelsPerMetre : texelsPerMetre;
    }
};

// The texels to trace. Texel i of the list is at (x, y) and stands for places[first .. first + count).
struct Texels {
    int                width = 0, height = 0;
    std::vector<int>   x, y;
    std::vector<Range> ranges;
    std::vector<Place> places;
};

}  // namespace se::bake
