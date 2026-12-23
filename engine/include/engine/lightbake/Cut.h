#pragma once
// A floor that goes on under a wall thinner than the filter's reach has texels that both sides of the
// wall read. Whatever they hold is wrong on one of them. Cutting the floor along the middle of the
// wall gives each side a chart of its own.
#include "engine/lightbake/Layout.h"
#include "engine/lightbake/Bvh.h"

namespace se::bake {

struct CutCount {
    int walls = 0, before = 0, after = 0;  // cuts made; triangles
};

// The scene with those surfaces cut: the same shapes in more triangles, what is cut off in meshes of
// its own. Only for the map: rays go on using the scene as it was, whose edges still fit each other.
// `bvh` holds `scene`; `byVertex` is LayoutAsk's. The new meshes come after the old ones.
Scene CutAtWalls(const Scene& scene, const Bvh& bvh, float texelsPerMetre, Filter filter, const std::vector<uint8_t>& byVertex, CutCount* count = nullptr);

}  // namespace se::bake
