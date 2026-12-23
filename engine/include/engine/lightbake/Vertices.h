#pragma once
// Light at the vertices, for meshes whose triangles are finer than a texel: there the map would be
// coarser than the mesh, and a chart of a few texels still has to own whole blocks.
#include <span>

#include "engine/lightbake/Placement.h"

namespace se::bake {

// Whether four fifths of the mesh's area is in triangles with no edge over `longest` texels.
bool FinerThanTexels(const Mesh& mesh, float texelsPerMetre, float longest);

// One range for each vertex of the meshes with UnwrappedMesh::byVertex: a point in each triangle
// around it (up to 8), close to it, along the vertex's normal.
struct VertexPlacement {
    std::vector<uint32_t> mesh, vertex;
    std::vector<Range>    ranges;
    std::vector<Place>    places;
    size_t                buried = 0;  // vertices with every point inside something: they have no range
};
VertexPlacement PlaceVertices(const Scene& scene, const Unwrap& unwrap, const Bvh& bvh, const PlacementAsk& ask = {});

// Lightmap::vertices from the answers to those ranges. A vertex without one takes the mean of those it
// shares edges with, as far as edges lead; a part of a mesh with none stays dark.
std::vector<std::vector<Arriving>> GatherVertices(const Scene& scene, const Unwrap& unwrap, const VertexPlacement& placement, std::span<const Arriving> answers, bool dropInside = true);

}  // namespace se::bake
