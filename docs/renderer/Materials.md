# Materials

Physically based shading (metal/roughness, Filament-style BRDF). A surface gets its look one of three ways.

## 1. Plain primitive: color only

`MeshRenderComponent` without textures. Drawn instanced: all copies of one mesh + material go in one draw.

```cpp
auto& mesh = crate.AddComponent<MeshRenderComponent>(MeshManager::GetPrimitive(PrimitiveMeshType::Cube),
                                                     MaterialManager::GetDefaultMaterial());
mesh.Color          = {0.8f, 0.1f, 0.1f, 1.0f};   // linear RGB
mesh.EmissiveColor  = {1.0f, 0.6f, 0.2f};
mesh.EmissiveFactor = 0.0f;                        // > 0 glows
```

- Roughness and metalness are fixed on this path.
- Emissive is per batch (mesh + material): the first entity's value wins. Give glowing things their own material: `MaterialManager::CreateMaterial(shader)`.

## 2. Textured primitive: full PBR

Set `customTextureMaterial` with at least one texture.

```cpp
#include "engine/renderer/TextureMaterial.h"
#include "engine/resources/TextureManager.h"

auto gold = std::make_shared<TextureMaterial>();
const std::string dir = "assets/textures/samples/fancy-scaled-gold-unity/";
gold->Albedo          = TextureManager::Load(dir + "fancy-scaled-gold_albedo.png");
gold->Normal          = TextureManager::Load(dir + "fancy-scaled-gold_normal-ogl.png");
gold->AO              = TextureManager::Load(dir + "fancy-scaled-gold_ao.png");
gold->MetallicFactor  = 1.0f;
gold->RoughnessFactor = 0.35f;

mesh.customTextureMaterial = gold;
```

`TextureMaterial` fields worth knowing:

| Field | Range | Look |
|-------|-------|------|
| `Albedo`, `Normal`, `Roughness`, `Metallic`, `AO`, `Emissive` | texture | The usual maps. |
| `MetallicFactor`, `RoughnessFactor` | 0..1 | Used where no map is set. |
| `Reflectance` | 0..1 | Non-metal F0. 0.5 = 4%. |
| `ClearCoat`, `ClearCoatRoughness` | 0..1 | Car paint, lacquer. |
| `Anisotropy` | -1..1 | Brushed metal. |
| `Glass` | 0..1 | Share of the background let through (window glass ~0.9). Drawn last, blended, casts no shadow. |
| `AlphaCutoff` | 0..1 | Cut where albedo alpha is below it: leaves, grass, fences. Shadows cut too. |
| `Translucency` | 0..1 | Sun through the back face, over what the front reflects: leaves (`kLeafTranslucency`, 0.6), paper. |

`TextureMaterial` is marked `[[deprecated]]` (a `MaterialInstance` system will replace it), so using it raises warning C4996. It is still what the renderer reads for primitives and models.

## 3. Model files

`ModelManager::Load("model.glb")` builds materials from the file (glTF, FBX, OBJ through assimp). See [Resources](../systems/Resources.md).

## Ground: layered material

`LayeredMaterial` stacks layers (sand, grass, rock) by height, slope and noise, each with color, height, normal and ARM maps. Tiles are laid in random rotated hexagons so no repeat shows. Header: `engine/renderer/LayeredMaterial.h`.

## Not read by the renderer

`MeshRenderComponent::Metallic`, `Roughness`, `Reflectance`, `AO`, `UseCustomPBR`: the map loader fills them, nothing draws with them. Use path 2.

Headers: `engine/renderer/TextureMaterial.h`, `engine/resources/MaterialManager.h`, `engine/resources/TextureManager.h`.
