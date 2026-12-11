# Level of detail

Far things drawn with fewer triangles, switched where the difference is under a pixel. You do nothing: it is automatic.

## Automatic (every mesh)

Each mesh you draw gets coarser levels the first time it is seen: same vertices, shorter index lists (meshoptimizer). Saved in the disk cache, so the next run loads them.

Each frame the renderer picks the coarsest level whose error covers under 1 pixel from the camera. Skinned meshes too: they cross-fade between levels over 0.35 s, so no pop.

| Variable | Effect |
|----------|--------|
| `SE_AUTO_LOD=0` | Off. |
| `SE_AUTO_LOD_FADE=0` | Skinned meshes switch at once, no fade. |
| `SE_AUTO_LOD_LOG=1` | Prints what LOD saved, about every 2 s. |
| `SE_AUTO_LOD_SHOW_FADE=1` | Holds every mesh half way through a fade, to look at it. |

From code: `AutoLod::Pixels() = 2.0f;` (allowed error in pixels), `AutoLod::Stats()` (counts for this frame).

Static meshes with enough triangles go further: [Cluster geometry](ClusterGeometry.md) picks detail per piece of the mesh, not per mesh.

## Trees and plants: LodModel and impostors

Foliage is many small separate pieces (leaves). Simplifying them melts the tree. `LodModel` thins them instead: fewer leaves per level, each grown to cover the same area. Past the last level an `Impostor` draws a camera-facing card with pictures of the model from 16 directions.

```cpp
#include "engine/renderer/LodModel.h"
#include "engine/renderer/Impostor.h"

se::LodPartDesc trunk{.name = "trunk", .vertices = trunkVerts, .indices = trunkIdx, .look = bark};
se::LodPartDesc leaves{.name = "leaves", .vertices = leafVerts, .indices = leafIdx, .look = leafMat,
                       .pieces = true};                  // thin, do not simplify

auto tree = se::LodModel::Build({trunk, leaves});
tree->SetImpostor(se::Impostor::Bake(*tree));            // card past the last level: 16 views, 256 px each

// per frame, from a submit hook:
tree->Submit(renderer, material, transform);
```

`vertices`: 8 floats per vertex (position, normal, uv).

## Ground cover

`GroundCover` draws tens of thousands of grass blades and small plants in a few batches. Past a distance it drops copies by a fixed rank and grows the rest, so the screen density stays even. Dropped copies sink into the ground, they never pop. Header: `engine/renderer/GroundCover.h`.

## Check a model offline

```
cmake --build build --config RelWithDebInfo --target se_lod_tool
se_lod_tool car.glb --ratios 0.5,0.25,0.12 --pixels 1 --height 1080 --fov 60 --out lods/
```

Prints for each mesh and level: triangles, error, and the distance from which that level can replace the original. `--out` writes each level as `.obj`.

Headers: `engine/renderer/AutoLod.h`, `MeshLod.h`, `LodModel.h`, `Impostor.h`.
