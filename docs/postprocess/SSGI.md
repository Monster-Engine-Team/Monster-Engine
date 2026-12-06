# SSGI Pass

Light bounced off what is on the screen, out to `MaxDistance` (8 m). It is the same idea as the
2 m `BouncePass` (`SceneRenderer::SetScreenBounce`), further out, and takes its place while on.

---

## What it does

1. **Trace** (compute, at `ResolutionScale` of the screen). From each point `RayCount` rays go
   over its half-sphere, turned by a per-pixel angle so that neighbours look in other directions.
   Along a ray the depth buffer is tested at `StepsPerRay` points that grow apart with the
   distance. A point that has gone behind what the screen shows, by less than a surface there
   could be thick (0.3 m + 2 cm per metre away), has met it; one further behind is passing behind
   something nearer the eye and goes on.
2. **What comes back.** A surface met gives the light it sent out in the **last frame** (the
   picture before the lens, reprojected): shadowed parts dark, lit parts lit, lamps and emissive
   surfaces as drawn. It counts only if it faces the ray, is not a mirror, and its own bounce is
   **not baked** (G-buffer albedo alpha over 0.5): a baked surface's bounce is in the lightmap and
   the probes already. With the ground's bounce given whole (`SetGroundBounce`), what faces up is
   left out too.
3. **Kept as L1 spherical harmonics**: each ray weighs 2 pi / N (uniform over the half-sphere);
   rays that meet nothing add nothing.
4. **Resolve** (compute, at the screen size). Each pixel mixes the traced points around it that lie
   on its own surface (near in depth, facing the same way) and reads the light back with its own
   normal: E(n) = pi c0 Y0 + 2 pi / 3 sum c1m Y1m(n).

Output: irradiance / pi (`GetRadianceTexture`). The scene shaders add `diffuse colour x it` to the
indirect light (`uGIMap`, with `uGIIntensity` 1: `Intensity` is applied in the pass).

It needs last frame's picture: the renderer keeps one whenever SSGI or screen reflections are on.
Without it (the first frame) `Execute` returns false and nothing is added.

---

## Enabling

```cpp
sceneRenderer.SetSSGIEnabled(true);
se::SSGIConfig& config = sceneRenderer.GetSSGIConfig();
```

| Property          | Default | What it is                                                     |
|-------------------|---------|----------------------------------------------------------------|
| `Enabled`         | `false` | on / off                                                       |
| `ResolutionScale` | `0.5`   | the rays are traced at this fraction of the screen             |
| `RayCount`        | `8`     | rays from each traced point                                    |
| `StepsPerRay`     | `12`    | depth tests along each, closer together near the start         |
| `MaxDistance`     | `8.0`   | metres a ray goes                                              |
| `Intensity`       | `1.0`   | 1: as much light as the surfaces met sent out                  |
| `BlurRadius`      | `2`     | traced points (each way) mixed into a screen pixel             |
| `DebugMode`       | `0`     | 1: the SH coefficients; 2: the light it adds, x2               |

---

## What went wrong before (2026-12-05)

The pass this replaced lit every surface it met with the sun's colour times its albedo, shadowed
or not, plus a tenth of the albedo; divided by the rays that met something rather than by all of
them; took 0.5 m as the least thickness; and sent the same rays from every pixel. On a baked level
that came out as washed, blotched stairs and smears on the floor around a character, on top of the
baked bounce.

---

## See Also

- [Post-Processing Overview](Overview.md)
- [SSAO](SSAO.md)
- [SceneRenderer](../renderer/SceneRenderer.md)
