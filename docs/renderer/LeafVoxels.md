# Leaf voxels

Simplifying a crown of small separate leaves takes leaves away, and the tree thins with distance. With `SE_LEAF_VOXELS=1` a plant keeps its leaves whole up close. Further off, each cell of a grid is drawn as one voxel, as large as what is in it covers from there.

## Which meshes

A model with a part made of 1,000 separate pieces or more, most of them smaller than 5 % of its radius. All parts of that model (leaves, branches, trunk) share the grid. Not meshes with baked light, bones or a texture that cuts holes. The rest stays [cluster geometry](ClusterGeometry.md) as it was.

## How it works

`LeafVoxels::BuildPlant` makes every level from the original triangles, so faults do not add up. Each level's cells are twice as large as the one before. A cell is one voxel of one part, with that part's material. It keeps:

- what is in it covers from any direction, as an ellipsoid of six numbers;
- the part, the texture coordinates and, for a box, the normal of one point in it, picked at random. What shows from outside the plant counts, not all there is (`SeenArea`): by area alone the branches inside the crown made far trees darker and redder.

Leaves are one triangle turned to the camera, of the size that covers as much. `SE_LEAF_CUBES=1` draws cubes instead: six times the triangles, for much the same picture. *Debug > Leaf voxels fill their cells* in the editor (`LeafVoxels::Whole`) draws each voxel of leaves, triangle or cube, as large as its cell from every side: the crown closes more than its leaves do.

A solid part, such as a trunk, is simplified as other meshes are for as long as that errs less. It gives way to voxels where they are fewer than its triangles, or where the triangles have lost a tenth of its surface. A thin branch loses that at once and is voxels from the first level. Where a trunk fills its cells, its voxels are boxes that meet, so nothing shows through. A cell with a thinner branch in it may become leaves. A thin branch alone in its cells would take a voxel in each and show little in any: where it shows less than a fifth of the cell from every side, one cell in so many keeps its voxel, as much larger, so that the plant covers the same with fewer (`SE_LEAF_THIN_WOOD=0`: a voxel in each).

With `SE_VOXEL_WOOD=1` (experimental, off by default), nodes sharing the plant's level decision pool the samples of each cell containing solid wood. A cell chooses one part. A solid winner gets a box inside that cell, even where it used to be a single triangle. The fit keeps the length of the stem and estimates each transverse width from its side projection. A box takes six triangles. The switch is part of the plant cache key.

The cluster lists choose the level. The error of a voxel is the side of its cell, and `LeafVoxels::Pixels()` says how many pixels that may be (2). Above 4, in the sun's maps too, a plant's triangles are chosen coarser by as much (`LeafVoxels::TriangleError`), so that they have given way where its voxels are drawn. `cluster_fetch.glsl` places the corners; the shadow maps use the same path, turned to the light.

## The same light on both

A tree must not change its look when its leaves give way to voxels:

- **Colour.** Leaves cut out of a sheet as geometry leave most of it unused, often black. `UsedTexels` makes the mip levels of the texels the mesh shows, by how much of it shows them, and reads none coarser than the triangles. `SE_USED_MIPS=0` turns it off. `used_texels_check` checks it.
- **Normal.** A voxel's is drawn from those of its leaves the eye can see (`seSeenNormal`), so it turns with the camera.
- **Highlights.** Leaves smaller than a pixel come out rougher (`specular_aa.glsl`). A voxel is made as rough by how many ways its leaves are turned.

Measured in a forest at 95, 150 and 270 m, from the sun's side and the shaded one, with `SE_EXPOSURE=1`: going from whole leaves to voxels of 2 pixels changes the light of the trees by -5 to +5 %, and red against green by 3 % at most. It was +16 to +88 %.

## Wind

`PlantBones::Build` finds the branches in the mesh and gives up to 96 of them a bone. A leaf moves whole, with the wood nearest to it, and a voxel with the bones of what is in it, so near and far move alike. `Wind` bends each bone as a beam of green wood: the steady wind holds it over, the gusts swing it. Copies of a tree move each in their own time, and a pose follows from the time alone.

`Wind::Speed()` is in m/s, 10 m above the ground (4 at the start, 0 stills everything), `Wind::Way()` where it blows to. A plant whose top the wind would move by less than `Wind::StillUnder()` pixels on the picture (1 at the start) is not posed and stands as it grew; up to twice that it sways in part, so that none jumps. *Debug > Detail > Still under, pixels* sets it, 0 poses them all. In the editor: *Debug > Mesh clusters*, or `wind <m/s> [degrees]` in the console. `plant_bones_check <model>` tells the bones found and how far the top moves.

The GPU works out the poses (`SwayPass`, `plant_sway.comp`); `PlantSway::Pose` is the same sum on the CPU, for the check. `SE_WIND_TIME=<s>` holds the wind at one moment, to compare pictures.

The sun cache keeps a swaying tree's shadow in each cascade where its gusts move it half a texel at most (`PlantSway::Swing`: the steady wind's bend stands still and is in the shadow kept), so mostly in the far ones; in the near ones it is drawn again. What is hidden is told from the box of a cluster posed by its own bones (`ClusterRenderer::BonesIn`).

In the sun's maps a voxel may be larger again: three times in the first three cascades, twice in the others (`SE_SUN_VOXELS` sets one number for all). Against maps drawn with a quarter of the error, in and above a forest with the sun at two angles, the light on the ground is within 0.1 % and on the trees within 0.2 %. Three times in the fourth cascade too made the trees seen from above 1.8 % lighter.

## On the GPU

A voxel is 24 bytes (`VoxelRecord`), six words in `ClusterRenderer`'s index buffer:

| Word | Bits from the lowest |
|---|---|
| 0 | place in the cluster's sphere, the lower 10 bits of x, y and z; kind (0 leaves, 1 box, 2 cube) 2 |
| 1 | normal on an octahedron 12 + 12; the tangent's angle about it 8 |
| 2 | texture coordinates, two half floats |
| 3 | bones 22 (`PlantBones::Pack`); side of the bitangent 1; the upper 3 bits of x, y and z |
| 4 | what is covered, xx, yy and zz 8 each; their scale 8. A box: half its size in x and y, 16 each |
| 5 | xy, xz and yz 8 each, signed; the share of one leaf 8. A box: z 16 |

For a box with bit 31 of word 5 set, word 4 holds the low ten bits of each grid coordinate and word 5 holds three ten-bit half lengths minus one. The ordinary 13-bit position selects the nearest matching grid point. The decoder in `voxel_record.glsl` and `VoxelRecord::Unpack` use the same power-of-two spacing.

A cluster of voxels begins with a word that says how many of them are of one triangle; those come first, then the ones of six. `VoxelRecord::Pack` and `seVoxelAt` in `cluster_fetch.glsl` must agree. `leaf_voxels_check` says what the packing loses.

## In the light's voxels

The GI keeps the scene in voxels round the eye (`gi/VoxelLighting.h`). A plant fills them with leaf voxels of half their side at most (`ClusterRenderer::ClustersIn`), not with all of its leaves. In a forest of 200,000 trees the worst frame of a walk went from 1.2 s to 0.11 s. `SE_GI_FILL_WHOLE=1` takes every leaf again.

## Look at them

In the editor, *Debug > Mesh clusters > Leaf voxels* paints voxels orange and triangles grey, and *Detail* has their size in pixels. `leaf_voxels_check <model>` compares what the voxels cover with what the plant does, tells how much shows of the bark and of the leaves, and looks for holes in the trunk. Add `--wood` for the whole-plant checks including cell ownership and containment after packing. With grid wood enabled the check also tests the trunk alone from six directions and reports how many directions have measurable interior.
