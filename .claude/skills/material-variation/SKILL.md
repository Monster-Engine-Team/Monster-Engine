---
name: material-variation
description: Use when authoring, importing, generating or reviewing game materials, landscapes, ground, roads, rock, architecture and repeated props in Monster Engine. Includes texture repetition, blurry terrain, seams, UV density and map alignment. Skip unrelated lighting-only work.
---

# Materials without visible repeats

Inspect the existing material path before generating maps. Verify the shader variant actually used in the editor and player, including cluster geometry. Keep the source textures intact.

## Choose the mapping

- For landscapes start with engine/include/engine/renderer/LayeredMaterial.h and assets/shaders/include/layered.glsl. Use LayeredMaterialDesc and TextureMaterial::kShadingLayered. The renderer already samples three rotated hex cells with explicit gradients, consistent channel transforms and corrected tangent normals. Avoid a single baked colour map stretched over the level, including rings of different resolution.
- For normalized vertex weights use SetTerrainPaint in engine/include/engine/renderer/TerrainPaint.h before creating the material. Use the channel matching each layer index. For independent coverage masks use paint and paint2 directly.
- Set scale in metres from the photographed features. Keep detail in the layer textures. Paint broad placement in world space, mix by relief and slope, use overlapping paint thresholds and inverse cover along paths, and use triplanar rock on steep faces. Vary large patches independently of small detail. Check paint rectangle, channel order and layer order.
- For other tileable materials use a mapping appropriate to the surface. Preserve grain, brick courses and other directional structure with compatible offsets or authored variants. For unique UVs, leaf cards, masks, decals and trims preserve their registered UVs and vary repeated assets through compatible variants, transforms and placement. Never rotate a cutout away from its geometry.
- Keep albedo, normal, height, roughness, AO and opacity registered. Verify colour space, normal handedness, channel packing, mip coverage and source identity. Keep measured values when available. Report absent maps and defaults. Check for distinctive source motifs still visible after blending.

## Check the result

- Compare identical views at walking height, grazing angles, overhead across several tile periods, and on the steepest faces. Move across material and LOD boundaries. Check that features stay fixed in the world, with no regular motifs, smears, sudden changes of density, grid or lighting seams.
- Inspect layer weights, unlit colour and normals separately. For a suspected loading fault, check filenames, dimensions, cache identity, mip choice, UV derivatives and shader bindings. Compare the same camera with SE_TEXTURE_BC=0 and normal compression before attributing a fault to compression.
- For large flat surfaces compare autocorrelation at the source periods with nearby offsets on crops without shadows or vegetation. Check the final Vulkan picture and GPU time. Report unverified cases explicitly.
