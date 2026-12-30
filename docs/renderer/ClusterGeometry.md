# Cluster geometry

Per-piece level of detail. A mesh is cut into small clusters (up to 128 triangles). Each frame the GPU picks, cluster by cluster, the coarsest version whose error is under a pixel. Near parts of a mesh draw fine, far parts coarse, in one mesh, with no seams.

Same idea as the virtualized geometry Epic presented publicly for Nanite (SIGGRAPH 2021). Our code is our own.

## You do nothing

On by default for static meshes. The first time a mesh is drawn, a worker thread builds its clusters and saves them in the disk cache. Until they are ready it draws as a normal mesh.

Not made into clusters:

- meshes whose vertices change, or that have no index buffer;
- meshes drawn as glass, water, impostor cards or foliage (foliage uses [LodModel](LevelOfDetail.md)).

## How it works

Build, once per mesh:

1. Cut the triangles into clusters of 124-128, keeping each cluster compact (METIS graph partitioning).
2. Group neighbouring clusters, 8 to 32 per group.
3. Merge each group and simplify it to half its triangles. Lock the group border, so the next group still meets it with no crack.
4. Cut the result into new clusters. These are the next level up.
5. Repeat until one cluster is left.

Every cluster stores its error (how far it strays from the original, in mesh units) and a bounding sphere. Errors only grow going up.

Models that stand still are not submitted again part by part: a block of 64 that did not change for 8 frames is kept as
it was placed and placed again whole (`StillModels.h`, `StillParts.h`). A model that moves or changes undoes its own block
alone, one that comes or goes the last one too; a change of the wind's speed undoes them all. The kept blocks
are placed first; while they come in the order of the frame before, their part of the lists is not copied, compared or
counted again (`PlacedFront.h`).

Draw, every frame, one GPU thread per cluster:

- Error on screen = `error * scale / distance`, where `scale` comes from the field of view and screen height.
- Draw a cluster when its own error is under 1 pixel **and** its parent's error is not.

Because errors only grow upwards, exactly one version covers each spot on the surface. Neighbours meet at locked borders, so there are no cracks.

Clusters draw through the normal material shaders (hardware raster, one indirect draw per material) into every pass, shadows included.

A cluster behind what is drawn already is left out, and so is each triangle of the others that is hidden or lies between the pixels (`cluster_index.comp`). The first draws of a frame go by the depth of the last one. What that hid and shows after all is drawn next, so nothing is missing on the frame it comes into view.

Shadows choose their levels by distance to the eye. Each cascade of the sun chooses again: its projection is parallel, so an error may cover one texel of the map (`SE_CLUSTER_SUN_TEXELS`, 0 to go by the eye alone) where that is more than the eye would see. `ClusterRenderer::TakeSunReport` tells what each cascade chose and drew.

Copies that have stood where they are for 30 frames are drawn into the sun cache (`SceneRenderer`), chosen by the texel alone so that the choice holds wherever the eye goes; the others are drawn over it. A camera that moves costs the strip that scrolls in. A sun that moves keeps nothing.

## Switches

| Variable | Effect |
|----------|--------|
| `SE_CLUSTERS=0` | Cluster geometry off. |
| `SE_AUTO_CLUSTERS=0` | Do not convert meshes automatically. |
| `SE_AUTO_CLUSTER_MIN=<n>` | Skip meshes with fewer than n triangles (default 1). |
| `SE_AUTO_CLUSTER_THREADS=<n>` | Builder threads (default 2). |
| `SE_AUTO_CLUSTER_LOG=1` | Print each mesh built or refused, and why. |
| `SE_CLUSTER_SEEN=0` | Only whole clusters are left out when hidden, not their triangles, to compare: the picture must be the same. |
| `SE_CLUSTER_SUN_CACHE=0` | Every cluster drawn into the sun's maps in every frame. |
| `SE_SUN_CACHE=2` | What the sun cache keeps drawn anew in every frame, to compare: the picture must be the same. |
| `SE_SKINNED_CLUSTERS=1` | Experimental: skinned meshes too. |
| `SE_CLUSTER_VIEW=clusters` | Debug colors: `triangles`, `clusters`, `groups`, `levels`. |

## Samples

Both run from `build\apps\cluster_samples`. The panel has the debug colors and the drawn triangle count.

- `crowd_sample`: 400 animated figures (BodyKun, CC0) as skinned clusters. Figures on the same frame of the same clip share one pose. `--count 2000` for more.
- `sponza_sample`: 20 x 20 copies of Sponza, 105 million triangles. Its licence keeps the model out of the repository: download `Models/Sponza` from [glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets) into `assets/models/sponza` and build, or pass `--model <path to Sponza.gltf>`.

`--capture shot.bmp` saves the window after 8 seconds (`--after`), prints the counts and quits.

## Limits

- Simplifier is meshoptimizer: it keeps a subset of the original vertices, so a level has a bit more error per triangle than an optimal one.
- The whole cluster graph stays in memory (no streaming).
- No voxel fallback for many-piece meshes.

Headers: `engine/renderer/AutoClusters.h`, `ClusterMesh.h`, `ClusterRenderer.h`.
