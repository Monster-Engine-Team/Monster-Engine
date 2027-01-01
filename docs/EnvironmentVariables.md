# Environment variables

Read once at start. Unset = default. In PowerShell: `$env:SE_GFX = "gl"` to set, `Remove-Item env:SE_GFX` to clear.

## Graphics

| Variable | Default | Values |
|----------|---------|--------|
| `SE_GFX` | Vulkan if the GPU can | `gl` or `opengl`: OpenGL 4.3. [Backends](renderer/Backends.md) |
| `SE_VK_VALIDATION` | off | `1`: Vulkan validation layers; with `VK_LAYER_VALIDATE_SYNC=1` too, commands that should have waited for each other |
| `SE_VK_PROFILE` | off | `1`: GPU time per draw section |
| `SE_VK_TRACE` | off | `<frame>`: print that frame's commands. `read`: frame after the first screen read-back |
| `SE_VK_MEMORY` | off | `<frame>`: print what holds the card's memory at that frame, the most first |
| `SE_VK_SKIP` | none | `<program id>`: skip draws with that shader |
| `SE_VK_NO_D24` | off | `1`: draw as on a GPU without 24-bit depth (AMD) |
| `SE_VK_OVERLAP` | on | `0`: compute passes that may run at the same time (`vkgl::Overlap`) wait for each other |
| `SE_VK_HAZARDS` | on | `0`: each GPU command waits for all those before it, not only for those whose pictures and buffers it touches |
| `SE_VK_MEMORY_PRIORITY` | on | `0`: the driver is not told which memory to keep on the card when it is full |
| `SE_VK_IMAGE_USES` | on | `0`: an image is made for every use its format allows, not only for those it has |
| `SE_TEXTURE_ASYNC` | on | `0`: decode textures in place |

## Timing

| Variable | Default | Values |
|----------|---------|--------|
| `SE_EXPOSURE` | off | `<n>`: a scene with a sky keeps this exposure and has no local one, so that the light of two pictures can be compared |
| `SE_FRAME_LOG` | off | `<file>`: each frame's times on every thread and the GPU's passes, read by `tools/frame_log.py` ([Frame log](FrameLog.md)) |
| `SE_FRAME_DETAIL` | off | `1`: with `SE_FRAME_LOG`, every small part, its allocations and what the GPU ran in each pass (slower) |
| `SE_MEMORY_LOG` | off | `1`: with `SE_FRAME_LOG`, which function holds the RAM at the end (much slower to load) |
| `SE_OVERDRAW` | off | `1`, or a pass's label: how often each pixel is drawn, coloured and in numbers ([Overdraw](Overdraw.md)) |
| `SE_OVERDRAW_SHOW` | `shaded` | `layers`, `written`, `lanes`: what the overdraw view colours |
| `SE_OVERDRAW_FILE` | off | `<file>`: the last frame's overdraw as JSON, when the program ends |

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
| `SE_KEEP_SURFACES` | on | `0`: each triangle of a batch lit by itself, not each pixel once (`KeptSurfaces.cpp`) |
| `SE_FIXED_PASS` | off | `1`: what nearly every frame has is compiled into the scene pass, not asked at every pixel (`pass_facts.glsl`): 0.26 ms less in the bistro, 0.17 to 0.23 ms more in the city and the hall |
| `SE_TAA_LEAN` | on | `0`: the temporal pass over the picture also looks at the surfaces round each pixel, which only the indirect light needs (`TemporalResolve.cpp`) |
| `SE_FLARE_PICK` | on | `0`: a quad for every pixel of the small picture, and the lens flares' ghosts drawn with nothing in them (`FlarePixels.h`) |
| `SE_LEND_PICTURE` | on | `0`: the temporal pass's picture is copied twice, for the passes after it and for the next frame, not read where it is (`PictureHistory.h`) |
| `SE_STILL_BLOCKS` | on | `0`: every model is submitted part by part in every frame, also those of a block of 64 that stands still (`StillModels.h`) |
| `SE_STILL_FRONT` | on | `0`: the blocks of still models a frame begins with are copied, compared and counted again in every frame (`PlacedFront.h`) |
| `SE_CLUSTER_SEEN` | on | `0`: hidden triangles are drawn too, to compare |
| `SE_CLUSTER_WHOLE_SHADOWS` | off | `1`: test merging shadow casters with zero alpha cutoff, no fade and no impostor |
| `SE_CLUSTER_REAL_DISPATCH` | off | `1`: size list scattering and cluster occlusion dispatches from the GPU pair count |
| `SE_CLUSTER_PLANT_PAIR` | off | `1`: test two influences for swaying plant vertices in the current and previous pose |
| `SE_CLUSTER_BIG_VIEWS` | on | `0`: with more shadow clusters than views can be culled for, each sun map draws those of the whole scene, not only its own |
| `SE_CLUSTER_SHADOWS_ASKED` | on | `0`: the clusters for the shadow maps other than the sun's are chosen every frame, not only when one is drawn |
| `SE_SUN_CENSUS_TREES` | on | `0`: where trees sway, the four near sun maps are drawn whole, not only the tiles the picture can read |
| `SE_SUN_FAR` | 1600 | how far the sun's shadows go, in metres; `0`: no further than the near cascades |
| `SE_SUN_SWING` | on | `0`: the sun cache keeps a swaying plant's shadow by the most its bones can move it, not by its gusts alone |
| `SE_SUN_VOXELS` | 3 near, 2 far | how many times as large a plant's voxels may be in the sun's maps |
| `SE_WIND` | 4 | wind over plants made into voxels, in m/s; `0`: still |
| `SE_WIND_TIME` | off | test: the wind held at that second |
| `SE_CLUSTER_VIEW` | off | `triangles`, `clusters`, `groups`, `levels`, `voxels` |
| `SE_LEAF_LIGHT` | on | `0`: a glTF model's leaves are drawn as solid walls, one-sided and with no sun through them |
| `SE_LEAF_CUBES` | off | `1`: a voxel of leaves is a cube, not one triangle turned to the camera |
| `SE_VOXEL_WOOD` | off | `1` packs solid trunk voxels in non-overlapping grid cells. Changes the plant cache key. |
| `SE_LEAF_THIN_WOOD` | on | `0`: every cell with nothing but a thin branch in it has a voxel, not one in a few, as much larger |
| `SE_USED_MIPS` | on | `0`: the unused parts of a leaf sheet mix into its mip levels, and leaves cut out as geometry darken far off |
| `SE_LEAF_VOXELS` | off | `1`: crowns of many small leaves become voxels far off ([Leaf voxels](renderer/LeafVoxels.md)) |
| `SE_CLUSTER_CAPACITY` | per mesh | test: shorter cluster list |
| `SE_CLUSTER_SHADOW_PIXELS` | same as view | test: other error for shadows |

## Global illumination

| Variable | Default | Values |
|----------|---------|--------|
| `SE_GI_BOUNCE` | on | `0`: no light from surface to surface in the voxels |
| `SE_GI_BOUNCE_STEADY` | on | `0`: the bounce's rays change each time while the light changes too |
| `SE_GI_SUN_WHOLE` | off | `1`: whole voxels stop the sun, one ray a side |
| `SE_GI_VOXEL` | 0.25 m, or what the scene asks for (`SetSceneGiVoxel`) | finest voxel's size |
| `SE_GI_CONE_LEVELS` | 4 | how many levels of light voxels a wide ray reads the mean light of |
| `SE_GI_FOLLOW_FINEST` | off | `1`: the finest level of light voxels goes after the camera first, not the one furthest behind |
| `SE_GI_FILL_WHOLE` | off | `1`: light voxels filled from the original triangles at every level, not from simpler ones further off |
| `SE_GI_VOXEL_LEVELS` | 6 | levels of light voxels, 1 to 6, each twice as wide as the one before: 4 reach 128 m from the eye, 6 reach 512 m |
| `SE_GI_VOXEL_RES` | 128 | voxels along a level's side, 16 to 256 |
| `SE_GI_VOXEL_SURFACE` | on | `0`: light voxels at their centre, not at the surface |
| `SE_GI_GATHER_LEAN` | on | `0`: the screen probes' textures for debug views, for the world's rays and for the unsplit probes are made at once, asked for or not |
| `SE_GI_BORROW_WHOLE` | off | `1`: history lost behind something is looked for on all five rings, also where the first finds none |
| `SE_GI_SPLIT` | on | `0`: screen probes without the split radiance cascades |
| `SE_GI_SPLIT_TILE` | 10 | pixels between probes |
| `SE_GI_SPLIT_EVERY` | 2 | `1`: every ray each frame, `2`: half of them |
| `SE_GI_SPLIT_FAR` | 2 | `2`: half of those stop where the last cascade begins |
| `SE_GI_SPLIT_KEPT` | 32 | frames of the first cascade's light kept, `0`: none |
| `SE_GI_SPLIT_FIRST` | 1.6 | where the first cascade ends, in probe spacings |
| `SE_GI_SPLIT_PLANE` | 0.25 | how far off a probe's plane another still counts, a share of the distance where its stretch begins |
| `SE_GI_SPLIT_NEAR` | 1.0 | how near one counts whatever its plane, a share of the same distance |
| `SE_RENDER_SCALE` | 1 | the share of the picture's width and height the scene is drawn with, 0.5 to 1; under 1 the picture is put together from several frames (needs the temporal anti-aliasing) |
| `SE_GI_SPLIT_FOLLOW` | on | `0`: light that changes is not read again to correct what was kept |
| `SE_GI_WORLD` | off | `1`: the cascades' probes stand in the world (`gi::WorldCascades`), not on the screen |
| `SE_GI_WORLD_CELL` | 14 | pixels across a cell, at the most |
| `SE_GI_WORLD_SMALLEST` | 0.04 | the smallest cell, m |
| `SE_GI_WORLD_FIRST` | 3.2 | where the first cascade ends, in cells |
| `SE_GI_WORLD_APART` | 2 | pixels between rays |
| `SE_GI_WORLD_KEPT` | 32 | frames of a probe's light kept |
| `SE_GI_WORLD_TURNING` | 8 | the same while the light changes |
| `SE_GI_WORLD_LIFE` | 60 | frames a probe out of sight is remembered |
| `SE_GI_WORLD_BOUNCE` | on | `0`: no second grid where the rays land; the voxels keep their own light of the further bounces |
| `SE_GI_WORLD_SECOND` | 2 | how many times a cell is doubled in that second grid |
| `SE_GI_WORLD_MIRROR` | on | `0`: no ray a pixel for what smooth surfaces mirror; they show the whole sky |
| `SE_GI_SHAPES` | on | `0`: the rays of the voxels' bounce and of the grid meet what stands still as the voxels have it, not its exact shapes (`SceneRenderer::SetStaticOccluders`) |
| `SE_GI_DIRECT_SHARE` | 32 | the sun's and lamps' shadow rays of a voxel block are sent again in one of this many of its turns (and where something changed); `1`: every turn |
| `SE_GI_LIGHT_BUDGET`, `SE_GI_BOUNCE_BUDGET` | 256, 2048 | most blocks of voxels lit, and block sides whose bounce is traced, an update |
| `SE_GI_CARRY` | on | `0`: a level of voxels that goes after the eye is filled and lit anew, all of it at once |
| `SE_GI_HURRY` | 60 | updates that what a changed lamp, a moved glowing thing or a door reaches comes first; `0`: every block in its turn |
| `SE_GI_HURRY_EVERY` | 1 | updates between two turns of a block in that reach |
| `SE_GI_HURRY_BUDGET` | 16384 | most block sides in that reach whose bounce is traced an update; an eighth as many blocks are lit |
| `SE_GI_HURRY_BOUNCES` | 4 | bounces in one update in the first 10 after such a change |
| `SE_GI_HURRY_STEADY` | 1 | the same where the change goes on: a lamp or a door that moves |
| `SE_GI_HURRY_FILL` | on | `0`: a level of voxels filled where nothing was lit before does not count as a change |
| `SE_GI_PLAIN_PARTS` | 1 | 0: a standing mesh that comes or goes has every voxel level filled again whole, not its own place alone |
| `SE_GI_ASK_BURIED` | 0 | 1: the sides of voxels inside walls are traced again after each fill of a level |
| `SE_GI_BY_PLACE` | 1 | 0: a standing mesh is another one to the voxels with each level of detail and each place in its batch: they were filled again without it for half a second |
| `SE_GI_SWAY` | 1 | 0: a lamp that sways (under 0.25 m, 10 degrees and a tenth of its light since the last rush), or is carried about past the second level, sets the voxels' rush off too, as one switched does |
| `SE_GI_ROUND` | 4 | frames that this frame's light on the same surface round about counts as, where a pixel has just come into view. 0: it begins from its own light alone |
| `SE_GI_CLUMP` | 2 | m along a probe's ray from where a voxel full of leaves or small things stops it whole, without a look at each surface in it. 0: never |
| `SE_GI_SINCE`, `SE_GI_SINCE_LAST` | 2, 1 | fewest frames the probes' and the pixels' histories keep near such a change; they grow to half the frames since. `SE_GI_SINCE=0`: the histories do not look at it |
| `SE_GI_UNLIT` | 16 | updates no history is kept after a level was lit from nothing |
| `SE_FOG_GI_CACHE` | off | `1`: the rays of the fog's light go on in a radiance cache of its own |
| `SE_GI_VOXEL_SKIP_NEAR` | on | `0`: the rays that start on a surface go through empty voxels one by one |
| `SE_GI_REFERENCE` | off | `1`: each pixel's light from rays of its own, gathered over frames (slow, to compare with) |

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
| `SE_TEXTURE_BC` | on | `0`: PNG, JPG and TGA textures stay uncompressed |
| `SE_TEXTURE_STREAM` | on | `0`: every mip level stays on the graphics card, seen or not (Vulkan only; needs the disk cache) |
| `SE_TEXTURE_POOL` | `512` | MB of the textures whose levels come and go; when what is seen needs more, all of them lose a level |
| `SE_TEXTURE_BC_SKINNED` | on | skinned models' textures compressed with the encoder's best effort, normal maps as BC5 with z worked out in the shader. `maps`: normal maps left exact; `0`: all left exact |
| `SE_COMPACT_VERTICES` | on | `0`: the vertices of skinned meshes in floats and 32-bit integers, 88 bytes each instead of 40 or 44 |
| `SE_SHARE_SKINS` | on | `0`: each skinned model has its own copy of its vertices and indices, alike or not |
| `SE_PARK_BUFFERS` | on | `0`: the vertices and indices of meshes drawn as cluster geometry stay in GPU memory |
| `SE_CONSOLE_OPEN` | off | `1`: console open at start |
