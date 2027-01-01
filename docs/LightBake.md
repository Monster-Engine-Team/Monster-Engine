# Light bake

Works out the light of a place that does not move, before the program runs: from the sky, from what glows, from lamps and the sun, and off every surface in turn. Drawing the result traces nothing.

It traces paths on the graphics card (Vulkan ray queries) and answers with a `se::BakedScene`: the meshes, their materials and a map of the light on them. The meshes take the place of the ones you gave, because some triangles are cut along thin walls and where the map is finer.

## Bake and save

A 4 m plate of grey under a white sky:

```cpp
#include <cstdio>

#include "engine/lightbake/LightBake.h"

int main() {
    se::bake::Scene scene;
    scene.Add(se::bake::Material{.name = "grey", .albedo = glm::vec3(0.5f)});
    scene.SkyOf([](const glm::vec3&) { return glm::vec3(1.0f); });

    se::bake::Mesh plate;
    plate.name     = "plate";
    plate.position = {{-2, 0, 2}, {2, 0, 2}, {2, 0, -2}, {-2, 0, -2}};  // metres, y up
    plate.normal   = std::vector(4, glm::vec3(0, 1, 0));
    plate.uv       = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    plate.index    = {0, 1, 2, 0, 2, 3};  // counter-clockwise from outside
    scene.meshes.push_back(plate);

    se::BakedScene         baked;
    se::bake::BakeReport   report;
    se::bake::BakeSettings settings;
    settings.texelsPerMetre = 10.0f;
    if (!se::bake::Bake(scene, settings, baked, report)) {
        std::printf("no light: %s\n", report.failed.c_str());
        return 1;
    }
    for (const auto& step : report.steps) std::printf("%-7s %.2f s\n", step.name.c_str(), step.seconds);
    return se::WriteBakedScene(baked, "plate.bake") ? 0 : 1;
}
```

`se::ReadBakedScene("plate.bake", baked)` reads it back.

"Light" is irradiance over pi: what a white matt surface sends back. The plate holds 1 everywhere, and shows 0.5.

## What a scene is

`engine/lightbake/Scene.h`. Surfaces are matt and the same on both sides. Light is linear: radiance for the sky and for what glows, irradiance for the sun. Every vertex needs a normal and a uv.

What a game's level needs besides:

- `Mesh::mapped = false`: the mesh stands in the way and sends light back, but gets no texels and is not in the file. For the rest of a level round the part that is baked.
- `Material::through`: the share of the rays that cross a surface, for a tree's crown that is a simple shape.
- `Material::sheet`: a surface that shuts nothing in, such as a leaf of one triangle. Seeing its back does not count as being inside something.
- `JoinVertices`: one vertex for those that are the same. A mesh finer than the texels is lit at its vertices, and each one is traced.
- `Lamp`: a cone, a range, a least distance, and `pastGlow` for a lamp that what glows does not shade, as an engine draws its lamps. All off as they come.

`BakedMesh::source` says which of your meshes each one in the file was cut from.

## The air and the reflections

`engine/lightbake/Surroundings.h`, from the same `Scene`. `BakeProbes` gives the light on a grid of points, for what moves; `BakePictures` gives what is seen all round some points, for what mirrors.

```cpp
se::bake::BakedProbes probes;
if (se::bake::BakeProbes(scene, {.first = {-4, 0.5f, -4}, .spacing = {1, 1, 1}, .count = {9, 3, 9}}, probes, report)) {
    se::SceneRenderer::LightProbeVolume volume;
    volume.Min = probes.min, volume.Max = probes.max;
    volume.CountX = probes.count.x, volume.CountY = probes.count.y, volume.CountZ = probes.count.z;
    volume.Red = probes.red, volume.Green = probes.green, volume.Blue = probes.blue;
    renderer.SetLightProbes(volume);  // Reach: a picture of the tiles in `probes.reach`, side by side
}
```

`ProbeSettings::open` is for streets and fields: how much of the sky each point sees goes in `sky`, apart from what surfaces send. A point is inside something, and takes its neighbours' light, when more than a quarter of its rays end on the backs of faces, or when nine in ten leave more shut things than they enter. What rays may cross (`Material::through`) does not count. One lower than `ProbeSettings::ground` counts as inside too: give it where a grid goes under a thin floor, for the points in the void there look open, and their dark gets onto what stands at the floor's edge.

| Setting | Value | What it limits |
|---------|-------|----------------|
| `ProbeSettings::paths` | 4096 | paths a point, about 1 % of noise |
| `ProbeSettings::tile` | 8 | directions a side of what each point sees. Walls thinner than a tenth of the spacing want 16 or 32, or light from behind them shows in streaks at their foot |
| `kMostProbes` | 160000 | points of one grid; more are refused |
| `PictureSettings::paths` | 256 | paths a pixel |

## Limits

All in `BakeSettings`, so a bake always ends. Those with a star are the numbers of Unreal 5.7's GPU Lightmass.

| Setting | Value | What it limits |
|---------|-------|----------------|
| `texelsPerMetre` | 20 | size of a texel |
| `levels` | 2 | times a texel halves near other surfaces and where the light changes fast |
| `coarser` | 3 | times it doubles where nothing is near and the light does not bend: a floor in the open. 0 for one size there |
| `paths` | 512 * | paths a texel of the largest size, doubled at each finer level |
| `noise` | 0.02 | share of its light a texel may be off by; where it and those beside it are off by more, up to 16 times the paths |
| `mostPaths` | 8192 | paths a texel of any size |
| `bounces` | 32 * | surfaces one path meets |
| `firstPaths` | 64 | paths a texel of the first map, which later paths end on |
| `glimpsePaths` | 128 * | paths a point of the quick look that says where texels halve |
| `settlePasses`, `settleRounds` | 4, 12 | least squares over the map: passes in a round, rounds |

`straight = false` leaves out of the map what comes straight from the sun and the lamps, for a program that draws those itself with their shadows. What they light, and what bounces off it, stays.

`lean` says how a texel holds the way the light comes, for normal maps: `LumaSh` (one RGBA8 map more), `RgbSh` (three), `Ahd` (one) or `None`.

## While a program runs

A bake answers when it is done. To go on meanwhile, start it on a thread with an `Aside` (`Aside.h`):

```cpp
std::atomic<bool> stop = false;
auto job = std::async(std::launch::async, [&] {
    const se::bake::Aside aside(stop);
    return se::bake::Bake(scene, settings, baked, report);
});
```

Its threads let the program's go first. Once `stop` is true the bake gives up, within a second on a free machine, and `report.failed` is `stopped`. The graphics card gets the work in steps of 20 ms on a queue of low priority, so frames get longer: 6.6 ms became 11 ms in a game on an RTX 3070, with some of 40 ms and more.

## Without the engine, without Vulkan

The library is `se_lightbake`. `simple_engine` links it. A tool that only bakes adds it alone:

```cmake
add_subdirectory(Monster-Engine/engine/src/lightbake se_lightbake)
target_link_libraries(my_tool PRIVATE se_lightbake)
```

Built without the Vulkan SDK, or run without a card that has ray queries, `Bake` answers false and `report.failed` says why. Reading a file needs neither.

## How it goes

1. Surfaces are cut where they go on under a thin wall, and by an octree of texel sizes (`Cut.h`, `Octree.h`). Time and memory go with the number of texels, not with that of meshes: a bare floor of 40 x 40 m is most of a simple map, and gets texels of 40 cm.
2. They are unwrapped by xatlas and laid out so that no read of the map mixes two charts (`Layout.h`).
3. Each texel gets up to 64 points on the surface it covers, none inside anything (`Placement.h`).
4. A first map takes a few paths a texel. The paths of the second end on it, and rays are sent to its brightest texels, or what is small and bright would leave spots (`Tracer.h`).
5. Texels move, by least squares, to what makes the cubic filter read the traced light, the same on both sides of a seam (`Finish.h`).

Read the map with the cubic B-spline and the lean with `engine/src/lightbake/shaders/shape.glsl`.
