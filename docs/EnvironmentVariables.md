# Environment variables

Read once at start. Unset = default. In PowerShell: `$env:SE_GFX = "gl"` to set, `Remove-Item env:SE_GFX` to clear.

## Graphics

| Variable | Default | Values |
|----------|---------|--------|
| `SE_GFX` | Vulkan if the GPU can | `gl` or `opengl`: OpenGL 4.3. [Backends](renderer/Backends.md) |
| `SE_VK_VALIDATION` | off | `1`: Vulkan validation layers |
| `SE_VK_PROFILE` | off | `1`: GPU time per draw section |
| `SE_VK_TRACE` | off | `<frame>`: print that frame's commands. `read`: frame after the first screen read-back |
| `SE_VK_SKIP` | none | `<program id>`: skip draws with that shader |
| `SE_VK_NO_D24` | off | `1`: draw as on a GPU without 24-bit depth (AMD) |
| `SE_TEXTURE_ASYNC` | on | `0`: decode textures in place |

## Level of detail and clusters

| Variable | Default | Values |
|----------|---------|--------|
| `SE_AUTO_LOD` | on | `0`: off |
| `SE_AUTO_LOD_FADE` | 0.35 s | `0`: skinned meshes switch at once |
| `SE_AUTO_LOD_LOG` | off | `1`: print savings every ~2 s |
| `SE_AUTO_LOD_SHOW_FADE` | off | `1`: hold meshes mid fade |
| `SE_CLUSTERS` | on | `0`: cluster geometry off |
| `SE_AUTO_CLUSTERS` | on | `0`: do not convert meshes |
| `SE_AUTO_CLUSTER_MIN` | 1 | fewest triangles to convert |
| `SE_AUTO_CLUSTER_THREADS` | 2 | builder threads |
| `SE_AUTO_CLUSTER_LOG` | off | `1`: print each mesh built or refused |
| `SE_SKINNED_CLUSTERS` | off | `1`: skinned meshes too (experimental) |
| `SE_CLUSTER_VIEW` | off | `triangles`, `clusters`, `groups`, `levels` |
| `SE_CLUSTER_CAPACITY` | per mesh | test: shorter cluster list |
| `SE_CLUSTER_SHADOW_PIXELS` | same as view | test: other error for shadows |

## Global illumination

| Variable | Default | Values |
|----------|---------|--------|
| `SE_GI_BOUNCE` | on | `0`: no light from surface to surface in the voxels |
| `SE_GI_VOXEL` | 0.25 m | finest voxel's size |
| `SE_GI_VOXEL_RES` | 128 | voxels along a level's side, 16 to 256 |
| `SE_GI_VOXEL_SURFACE` | on | `0`: light voxels at their centre, not at the surface |

## Sky

| Variable | Default | Values |
|----------|---------|--------|
| `SE_ATM_DUMP` | off | `<folder>`: write the atmosphere tables on frame 120 |
| `SE_CLOUD_SHADE_NEAR` | on | `0`: cloud shadows without the local volumes |
| `SE_CLOUD_THROUGH` | off | `1`: show light through clouds instead of the picture |

## Other

| Variable | Default | Values |
|----------|---------|--------|
| `SE_CACHE` | on | `0`/`off`: no disk cache. `refresh`: rebuild all |
| `SE_CACHE_DIR` | `cache/derived`, or `saved/cache` in a [project](core/Project.md) | folder |
| `SE_USER_DIR` | `%APPDATA%\MonsterEngine` | folder of the hub's project list |
| `SE_UPDATE_URL` | the last release on GitHub | address the hub asks for [updates](Editor.md#updates), for tests: `https`, or `http://127.0.0.1` |
| `SE_CONSOLE_OPEN` | off | `1`: console open at start |
