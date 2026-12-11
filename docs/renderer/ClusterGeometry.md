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

Draw, every frame, one GPU thread per cluster:

- Error on screen = `error * scale / distance`, where `scale` comes from the field of view and screen height.
- Draw a cluster when its own error is under 1 pixel **and** its parent's error is not.

Because errors only grow upwards, exactly one version covers each spot on the surface. Neighbours meet at locked borders, so there are no cracks.

Clusters draw through the normal material shaders (hardware raster, one indirect draw per material) into every pass, shadows included.

## Switches

| Variable | Effect |
|----------|--------|
| `SE_CLUSTERS=0` | Cluster geometry off. |
| `SE_AUTO_CLUSTERS=0` | Do not convert meshes automatically. |
| `SE_AUTO_CLUSTER_MIN=<n>` | Skip meshes with fewer than n triangles (default 1). |
| `SE_AUTO_CLUSTER_THREADS=<n>` | Builder threads (default 2). |
| `SE_AUTO_CLUSTER_LOG=1` | Print each mesh built or refused, and why. |
| `SE_SKINNED_CLUSTERS=1` | Experimental: skinned meshes too. |
| `SE_CLUSTER_VIEW=clusters` | Debug colors: `triangles`, `clusters`, `groups`, `levels`. |

## Limits

- Simplifier is meshoptimizer: it keeps a subset of the original vertices, so a level has a bit more error per triangle than an optimal one.
- The whole cluster graph stays in memory (no streaming).
- No voxel fallback for many-piece meshes.

Headers: `engine/renderer/AutoClusters.h`, `ClusterMesh.h`, `ClusterRenderer.h`.
