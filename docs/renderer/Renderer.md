# Renderer

Deferred PBR renderer: `se::SceneRenderer`. One per app.

```cpp
auto& renderer = se::Application::Get().GetRenderer().GetSceneRenderer();
```

You rarely call it to draw: `scene->OnRender()` walks the scene, submits every mesh, model and skinned model, and runs all passes. You call it to **configure**: lights, sky, effects.

## What a frame does

| Step | Pass | Toggle |
|------|------|--------|
| 1 | Sun shadow cascades, spot shadows, omni (point) shadows | `SetCSMEnabled`, `SetSpotShadowsEnabled` |
| 2 | G-buffer: position, normal, albedo, emissive | |
| 3 | SSAO, SSGI, screen bounce, local GI | `SetSSAOEnabled`, `SetSSGIEnabled`, `SetScreenBounce`, `SetLocalGiEnabled` |
| 4 | Lit scene (sun, up to 96 lamps, IBL, probes, reflections) | |
| 5 | Sky, glass, particles | |
| 6 | Post chain | see [Post-process](PostProcess.md) |

## Configure

```cpp
renderer.SetExposure(1.0f);
renderer.SetPhysicalShading(true);        // highlights may exceed white and bloom (off: older capped look)
renderer.SetCascadeDistance(150.0f);      // sun shadows reach, metres (default 100)
renderer.SetShadowMapSize(4096, 4096);
renderer.SetContactShadows(0.25f);        // small shadows where things touch, metres (default 0)
renderer.SetScreenReflections(true);      // on by default
renderer.SetDebugMode(2);                 // 0 off, 1 AO, 2 normals, 3 roughness, 4 metallic
```

Most of these are also in the in-game render settings panel (`RenderSettingsSystem`).

## Draw your own meshes each frame

For terrain tiles, foliage, anything you pick per frame. The hook runs after the scene submits, before passes draw.

```cpp
renderer.SetSubmitHook([&](se::SceneRenderer& r) {
    for (auto& tile : visibleTiles)
        r.Submit(tile.mesh, tile.material, tile.transform);   // casts and receives shadows by default
});
```

## Numbers

```cpp
se::RenderStats s = renderer.GetStats();
// s.DrawCalls, s.TriangleCount, s.VisibleObjects, s.FrustumCulled, s.OcclusionCulled, s.InstancedBatches
```

`perf.stats` in the [Console](../core/Console.md) prints CPU timing per stage.

## More

- [Materials](Materials.md): how surfaces look.
- [Lighting](Lighting.md): sun, lamps, shadows, IBL, probes, GI.
- [Sky and air](Sky.md): physical sky, clouds, fog.
- [Level of detail](LevelOfDetail.md) and [Cluster geometry](ClusterGeometry.md), with [Leaf voxels](LeafVoxels.md): drawing far things cheap.
- [Graphics backends](Backends.md): Vulkan and OpenGL.

Header: `engine/renderer/SceneRenderer.h`.
