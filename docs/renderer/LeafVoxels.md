# Leaf voxels

Simplifying a crown of small separate leaves takes leaves away, and the tree thins with distance. With `SE_LEAF_VOXELS=1` a plant keeps its leaves whole up close. Further off, each cell of a grid is drawn as one voxel, as large as what is in it covers from there.

## Which meshes

A model with a part made of 1,000 separate pieces or more, most of them smaller than 5 % of its radius. All parts of that model (leaves, branches, trunk) share the grid. Not meshes with baked light, bones or a texture that cuts holes. The rest stays [cluster geometry](ClusterGeometry.md) as it was.

## How it works

`LeafVoxels::BuildPlant` makes every level from the original triangles, so faults do not add up. Each level's cells are twice as large as the one before. A cell is one voxel of one part, with that part's material. It keeps:

- what is in it covers from any direction, as an ellipsoid of six numbers;
- the normal and texture coordinates of one point in it, picked at random by area.

Leaves are one triangle turned to the camera, of the size that covers as much. `SE_LEAF_CUBES=1` draws cubes instead: six times the triangles, for much the same picture.

A solid part, such as a trunk, is simplified as other meshes are for as long as that errs less. It gives way to voxels where they are fewer than its triangles, or where the triangles have lost a tenth of its surface. A thin branch loses that at once and is voxels from the first level. Where a trunk fills its cells, its voxels are boxes that meet, so nothing shows through.

The cluster lists choose the level. The error of a voxel is the side of its cell, and `LeafVoxels::Pixels()` says how many pixels that may be (2). Above 4 a trunk's triangles may be drawn along with its voxels. `cluster_fetch.glsl` places the corners; the shadow maps use the same path, turned to the light.

## Look at them

In the editor, *Debug > Mesh clusters > Leaf voxels* paints voxels orange and triangles grey, and *Detail* has their size in pixels. `leaf_voxels_check <model>` compares what the voxels cover with what the plant does, and looks for holes in the trunk.
