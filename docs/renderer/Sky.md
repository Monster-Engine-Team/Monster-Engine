# Sky, clouds and air

For a scene, add a `SkyComponent` to an entity: a clear sky with the scene's directional light as its sun, that also lights the scene.

```cpp
Entity sky = scene->CreateEntity("Sky");
sky.AddComponent<SkyComponent>().Haze = 0.05f;   // 0.02 very clear, 0.2 hazy
```

The rest of this page is what it is made of, for a sky set by hand. Do not mix the two: the component sets the renderer every frame.

Three post passes draw the outdoors, in this order: atmosphere, volumetric air, clouds. All off by default.

## Physical sky

Sky color, sunset, haze over distance: worked out from Rayleigh, Mie and ozone scattering. Set the sun and moon each frame.

```cpp
#include "engine/renderer/AtmospherePass.h"

se::AtmosphereSettings air;
air.Enabled   = true;
air.ToSun     = glm::normalize(glm::vec3(0.3f, 0.5f, -0.8f));   // unit vector towards the sun
air.SunLight  = glm::vec3(3.0f);                              // same units as the sun light
air.ToMoon    = -air.ToSun;
air.MoonLight = glm::vec3(0.003f);
air.SeaLevel  = 0.0f;                                         // world y of the ground
renderer.SetAtmosphere(air);
renderer.SetStars(1.0f);                                      // visible once the sun is down
```

Keep `ToSun` the same as your `DirectionalLightComponent` (light goes along `-ToSun`).

Same sky on the CPU: `se::AtmosphereModel` builds the GPU's tables on the CPU. Use it to light with the sky that is drawn (IBL from `MakeSky(...).Radiance(dir)`, light bakes) without reading back from the GPU.

```cpp
#include "engine/renderer/AtmosphereModel.h"

se::AtmosphereModel model(air, 4);                                    // 4 threads
auto sky = model.MakeSky(0.002f, air.ToSun, air.SunLight, air.ToMoon, air.MoonLight);
glm::vec3 up = sky.Radiance({0.0f, 1.0f, 0.0f});                      // light from straight up
```

### A clear day in three lines

`se::ClearDay` is a sun and a haze; the engine makes the air and the light that go with them.

```cpp
#include "engine/renderer/SkyLight.h"

se::ClearDay day;
day.ToSun = {0.4f, 1.0f, 0.3f};
renderer.SetAtmosphere(se::ClearDayAir(day));                         // the sky that is drawn
renderer.SetEnvironmentLighting(se::MakeSkyIbl(day));                 // what it lights
```

In a scene file this is the `Sky` component. Its `lightReach` (m) makes the light's voxels reach further than their four levels do: `512` for forests seen from above, at 440 MB more; `0` for cities and rooms.

Add the sun as a `DirectionalLightComponent` with `day.SunLight`. For a sky of your own, `MakeSkyPanorama` gives the panorama and `SkyIrradiance` the nine irradiance numbers of any panorama. While the day moves, feed panoramas to `IBLRefresher` in place of calling `MakeSkyIbl` again.

## Clouds

A sky layer, local banks or smoke, ray-marched.

```cpp
#include "engine/renderer/CloudPass.h"

se::CloudSettings clouds;
clouds.Enabled  = true;
clouds.Layer    = true;          // layer over the whole sky, 900..1900 m
clouds.Coverage = 0.45f;         // 0 clear .. 1 overcast
clouds.Wind     = {6.0f, 0.0f, 2.5f};
clouds.Time     = gameTime;      // advance it yourself: clouds stand still when it does

se::CloudVolume smoke;           // a local column, up to 12 drawn
smoke.Min   = {-5.0f, 0.0f, -5.0f};
smoke.Max   = { 5.0f, 30.0f,  5.0f};
smoke.Smoke = true;
smoke.Color = glm::vec3(0.08f);  // soot
clouds.Volumes.push_back(smoke);

renderer.SetClouds(clouds);
```

`clouds.Shadows = true` (default) shades the ground under them.

## Fog and light shafts

```cpp
renderer.SetVolumetric(0.02f);                 // scattering per metre: sun shafts, lamp cones (0 = pass off)
renderer.SetHeightFog(0.01f, 0.2f, 0.0f);      // density at base, thinning per metre above it, base y
renderer.SetDust(1.0f);                        // dust specks seen inside beams (0 none, 1 dusty room)
```

Lamps scatter in the air by `PointLightData::Volumetric` (1 = full, 0 = none).

## Ocean

`se::OceanSurface::Create(waves)` builds a camera-following water grid from `se::OceanWaves` (physics module, so floating bodies feel the same waves). `SetUnderwater(...)` draws the view below the surface.

Headers: `engine/renderer/AtmospherePass.h`, `AtmosphereModel.h`, `SkyLight.h`, `CloudPass.h`, `OceanSurface.h`.
