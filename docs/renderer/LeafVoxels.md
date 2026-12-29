# Leaf voxels

Simplifying a crown of small separate leaves takes leaves away, and the tree thins with distance. With `SE_LEAF_VOXELS=1` such a mesh keeps its leaves whole up close. Further off, a cell of a grid is drawn as one small triangle turned to the camera, as large as what the leaves in it cover from there.

## Which meshes

Static meshes of 1,000 separate pieces or more, most of them smaller than 5 % of the mesh's radius. Not meshes with baked light, bones or a texture that cuts holes. The rest stays [cluster geometry](ClusterGeometry.md) as it was.

## How it works

`LeafVoxels::Build` makes every level from the original triangles, so faults do not add up. Each level's cells are twice as large as the one before. A cell keeps:

- what its leaves cover from any direction, as an ellipsoid of six numbers;
- the normal and texture coordinates of one of its leaf points, picked at random by area.

The cluster lists choose the level. The error of a voxel is the side of its cell, and `LeafVoxels::Pixels()` says how many pixels that may be (1). `cluster_fetch.glsl` turns and sizes the triangle; the shadow maps use the same path, turned to the light.

## Look at them

In the editor, *Debug > Mesh clusters > Leaf voxels* paints voxels orange and triangles grey, and *Detail* has their size in pixels. `leaf_voxels_check <model>` compares what the voxels cover with what the leaves do.
