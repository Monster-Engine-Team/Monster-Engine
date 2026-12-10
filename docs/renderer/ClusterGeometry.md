# Cluster geometry (continuous level of detail)

A mesh is cut into clusters of up to 128 triangles, and the clusters are simplified in groups,
level after level, into a graph (a DAG) that ends in one cluster. Each frame, each copy of the
mesh draws the cut through that graph whose error is under a pixel everywhere: near parts fine,
far parts coarse, in the same mesh, with no seam and no visible change of level.

This follows the logic of Unreal Engine 5.7's Nanite builder and culling, read from the engine
installed on this machine (paths below are under `UE_5.7/Engine`). No code was taken from it: the
steps are written here in our words, and our code is written from them. The parts we do
differently are listed at the end.

## Build (offline, once per mesh, cached)

1. **Clusters from triangles** (`Source/Developer/NaniteBuilder/Private/ClusterDAG.cpp`,
   `FClusterDAG::AddMesh`, lines 17-225).
   - Two triangles are adjacent when they share an edge by position (not by vertex index), so a
     seam in the texture coordinates does not split the surface.
   - Graph: one node per triangle; a shared edge costs 260 to cut. Triangles not joined to the
     rest (separate pieces) get "locality links" of cost 1 to the 5 nearest triangles of other
     pieces, found in Morton order (`GraphPartitioner.h`, `BuildLocalityLinks`, lines 75-217); for
     triangles only between triangles of the same material.
   - Partition into parts of 124 to 128 triangles (`FCluster::ClusterSize` = 128) by recursive
     bisection with METIS (`GraphPartitioner.cpp`, `BisectGraph`, lines 126-282): each split
     aims at a whole number of parts on each side; the tolerance is loose while many parts remain
     (UFACTOR 200) and strict near the end (1).
   - Each cluster records, per edge, how many triangles outside it touch that edge ("external
     edges", `Cluster.cpp` lines 135-147). A leaf cluster's error is 0 and its LOD sphere is its
     own bounding sphere (`FCluster::Bound`, lines 1016-1052).

2. **Levels** (`FClusterDAG::ReduceMesh`, lines 639-852). Repeat until a level is one cluster:
   - **Group** the level's clusters (`GroupTriangleClusters`, lines 367-454): 32 or fewer form one
     group; otherwise partition the cluster graph into groups of 8 to 32. Two clusters are
     adjacent when they share external edges; the cost of cutting them apart is
     `shared edges x 16 + 4`, but `x 12` when both came from the same group one level down, so
     that a group's boundary is not the boundary of the group above it (a boundary locked at
     every level would never be simplified). Locality links of cost 1 as above.
   - **Reduce each group** (`ReduceGroup`, lines 894-1088):
     - The group's error is the largest error of its clusters; its bounding sphere encloses its
       clusters' spheres and its LOD sphere encloses their LOD spheres ("force monotonic
       nesting").
     - Parents: `ceil(group triangles / 256)` clusters, i.e. half the triangles.
     - Merge the group's clusters into one mesh (vertices welded), recount the external edges:
       an edge is external to the group if triangles outside the group touch it
       (`Cluster.cpp` lines 511-543).
     - Simplify to `parents x 126` triangles (`FCluster::Simplify`, lines 549-743): the two ends
       of every external edge are locked (the group's border with the rest of the mesh does not
       move, so neighbouring groups at other levels still meet it); the mesh's own open edges are
       **not** locked. Normals weigh 1, texture coordinates `1 / (128 x mean triangle UV size)`;
       a mirrored UV edge counts as a discontinuity. Returns the largest error of the collapses,
       in the mesh's units.
     - Split the simplified mesh into the parents by the same graph partition (124-128). If that
       needs more parts than planned, simplify again from the original group with 2 fewer
       triangles per parent, down to half a cluster.
     - The group's parent error = max(group error, simplification error). Every parent gets the
       group's LOD sphere and that error: they are all chosen or not together.
   - The new parents are the next level.

3. **Root**: the last cluster gets a group of its own with parent error 1e10 (always taken).

4. **Hierarchy** (`Encode/NaniteEncodeHierarchy.cpp`): a BVH over the groups, each leaf entry the
   group's LOD sphere and parent error, each inner node the sphere enclosing its children, the
   largest parent error and the smallest error under it. It only speeds up the search below.

## Choosing what to draw (each frame, per copy, per view)

`Shaders/Private/Nanite/NaniteClusterCulling.usf`, lines 233-335.

- `LODScale = 0.5 x P[1][1] x viewport height / pixels per edge` (`NaniteShared.cpp` line 94;
  `r.Nanite.MaxPixelsPerEdge` = 1). An error `e` seen from depth `z` covers `e x LODScale / z`
  pixels.
- The depth of a sphere is taken as its nearest view depth corrected for the angle off the view
  axis (`GetProjectedEdgeScales`, `.x`); a sphere through the near plane counts as at the near
  plane.
- **Go into a group** when `depth(group LOD sphere) <= LODScale x scale x group parent error`:
  the coarser version would show its error, so its finer clusters are needed.
- **Draw a cluster** of that group when `depth(cluster LOD sphere) > LODScale x scale x cluster
  error`: its own error is under the pixel.
- `scale` is the copy's smallest axis scale. Because spheres and errors grow monotonically up
  the graph, exactly one cluster covers each part of the surface, and the clusters drawn meet
  without cracks (shared borders were locked when they were made).

## What we do the same, and what differs

Same: cluster size (128, built 124-128), group size (8-32), halving per level, external edges
locked and open edges free, the error and sphere nesting, the two tests above, `LODScale`, the
root's error.

Different, for now:
- **Simplifier**: meshoptimizer (MIT, `third_party/meshoptimizer`) instead of Unreal's own. It
  keeps a subset of the original vertices instead of moving them to the best place, so a level has
  a somewhat larger error for the same triangles and is drawn from a little nearer. Its error is
  measured the same way (largest distance, in the mesh's units, normals and UVs weighed in).
- **Partitioner**: METIS 5.2.1 (Apache 2.0) as Unreal uses it, linked from the build in the
  Unreal install (`Source/ThirdParty/metis`), copied into `third_party/metis` with its licence.
- **Search**: every cluster of a copy is tested (a flat list, one GPU thread each) instead of
  walking the BVH. Same answer; more threads for meshes with many clusters.
- **Raster**: clusters are drawn by the hardware rasteriser through the scene's own material
  shaders (one indirect draw per material), not Nanite's software rasteriser and visibility
  buffer.
- No streaming of clusters: the whole graph stays in memory.
- No voxel levels: leaves and other many-piece meshes keep `MeshLod::Thin` and impostors.
