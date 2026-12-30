# Lighting

Units: intensity is relative to the sun (sun at 1 = lamp of 1 seen at 1 m). Colors linear.

## Sun

One `DirectionalLightComponent` entity. Light travels along the entity's -forward.

```cpp
Entity sun = scene->CreateEntity("Sun");
sun.GetComponent<TransformComponent>().SetRotation({50.0f, 30.0f, 0.0f});   // 50 deg above horizon
auto& light = sun.AddComponent<DirectionalLightComponent>();
light.Color       = {1.0f, 0.95f, 0.9f};
light.Intensity   = 3.0f;
light.CastShadows = true;
```

Shadows: four cascaded shadow maps out to `SetCascadeDistance` metres (default 100), then two coarser ones out to `SetSunFar` (1600; 0 for none), each drawn every fourth frame or kept in the sun cache. `sun_cascades_check` tells whether each map holds what it is for.

## Lamps and spots

Up to 96. The list stays until you set it again.

```cpp
using Lamp = se::SceneRenderer::PointLightData;

Lamp bulb;
bulb.Position  = {2.0f, 2.5f, 0.0f};
bulb.Color     = {1.0f, 0.8f, 0.6f};
bulb.Intensity = 4.0f;
bulb.Range     = 8.0f;                         // metres, falls to zero here

Lamp torch;
torch.Position  = {0.0f, 1.6f, 0.0f};
torch.Direction = {0.0f, 0.0f, -1.0f};
torch.ConeCos   = std::cos(glm::radians(25.0f));   // spot: half angle 25 deg
torch.CoreCos   = std::cos(glm::radians(8.0f));    // bright core
torch.Spill     = 0.3f;                            // rest of the cone at 30%

renderer.SetPointLights({bulb, torch});
```

| Shadows | Who gets one |
|---------|--------------|
| Spot | First 8 spots in the list with `CastShadows = true`. 512 px maps. |
| Point (omni) | The 8 lamps nearest the camera. Cube maps, 256 px. |

`Bounce = true`: a cheap shadowless lamp standing for light bounced off a surface.

## Environment light (IBL)

Sky light and reflections from an HDR panorama.

```cpp
#include "engine/renderer/IBLProcessor.h"

se::IBLData ibl;
ibl.SetDefaultOutdoor();                                   // fallback when the file is missing
auto r = se::IBLProcessor::ProcessHDR("assets/textures/ibl/lilienstein_4k.hdr", 1024);
if (r.Valid) {
    ibl.EnvironmentCubemap     = r.EnvironmentCubemap;
    ibl.EnvironmentCubemapSize = r.CubemapSize;
    ibl.IrradianceCubemap      = r.IrradianceCubemap;
    ibl.PrefilteredCubemap     = r.PrefilteredCubemap;
    ibl.PrefilteredMipLevels   = r.PrefilteredMipLevels;
    ibl.DfgLut                 = r.DfgLut;
}
renderer.SetEnvironmentLighting(ibl);
```

With the [physical sky](Sky.md) on, a game can rebuild this from the sky itself as the hour changes (`IBLProcessor::ProcessEquirect`).

## Indoors: probes

The engine draws with baked data, and `engine/lightbake` bakes it from a scene's triangles, lamps and sky: see [the light bake](../LightBake.md).

| Call | Gives |
|------|-------|
| `SetLightProbes(LightProbeVolume)` | Grid of irradiance probes (SH), with visibility so light does not leak through walls. |
| `SetReflectionProbes({...})` | Up to 16 box-projected cubemaps: rooms reflect the room, not the sky. |
| `MakeBakedLight`, `MakeBakedMesh`, `PutBakedLight` | Baked light on the surfaces themselves, from a map or at the vertices (`BakedLight.h`). |
| `SetBakedLightScale(scale, on)` | All of the baked light times a colour: baked under one sun, dimmed as the day turns. |

## Bounce from moving lights

`SetLocalGi(patches, center, dt)`: patches lit by a torch or lamp send light on (up to 3 bounces), fed back into a probe volume around `center`. Call each frame while anything is lit.

## Screen-space

| Effect | Call | Default |
|--------|------|---------|
| Ambient occlusion | `SetSSAOEnabled`, `SetAORadius`, `SetAOStrength` | on |
| Screen-space GI | `SetSSGIEnabled` | off |
| Screen bounce | `SetScreenBounce(metres)` | 0 (off) |
| Screen reflections | `SetScreenReflections` | on |
| Contact shadows | `SetContactShadows(metres)` | 0 (off) |

Header: `engine/renderer/SceneRenderer.h`, `engine/renderer/IBLProcessor.h`.
