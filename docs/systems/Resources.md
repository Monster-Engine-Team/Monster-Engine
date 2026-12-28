# Resources

Loaders cache by path: load the same file twice, get the same object. Paths are relative to the working directory (the app copies `assets/` next to the exe).

## Static model

```cpp
#include "engine/resources/ModelManager.h"
#include "engine/ecs/ModelComponent.h"

auto car = se::ModelManager::Load("assets/models/car.glb");   // fbx, obj, gltf, glb, dae, 3ds, blend
Entity e = scene->CreateEntity("Car");
e.AddComponent<se::ModelComponent>(car);
```

Materials and textures come from the file. Each sub-mesh gets [levels of detail](../renderer/LevelOfDetail.md) automatically.

Skinned (animated) models: `SkinnedModelManager::Load`, see [Animation](Animation.md).

## Textures

```cpp
#include "engine/resources/TextureManager.h"

auto albedo = se::TextureManager::Load("assets/textures/brick_albedo.png");
```

Decoded on worker threads: `Load` returns at once, the picture reaches the GPU on first use. `SE_TEXTURE_ASYNC=0` loads in place.

Compressed to BC7 the first time a file is read, then taken from the disk cache (a quarter of the memory). BC4 for one channel, BC5 for two. Textures under 64 texels a side, or with a side that is not a multiple of 4, stay as they are. `SE_TEXTURE_BC=0` turns it off; `TextureUse::Exact` keeps one texture as it is, `TextureUse::NormalXY` packs a normal map in BC5 for a shader that works out z.

## Primitives and default material

```cpp
auto cube   = se::MeshManager::GetPrimitive(se::PrimitiveMeshType::Cube);
auto sphere = se::MeshManager::GetPrimitive(se::PrimitiveMeshType::Sphere);
auto mat    = se::MaterialManager::GetDefaultMaterial();
```

Types: `Cube`, `Sphere`, `Capsule`, `Cylinder`, `Quad`, `Triangle`.

## Maps

Levels made in the map editor (`tools/map_editor`) are `.mstmap` files.

```cpp
#include "engine/resources/MapLoader.h"

auto map = se::MapLoader::Load(*scene, "assets/maps/editor/test.mstmap");
if (map.success && map.hasPlayerStart)
    player.GetComponent<TransformComponent>().SetPosition(map.playerStartPosition);
```

Creates an entity per map object (mesh, material, collider) and the sun if the map has one.

## Disk cache

Slow results (LOD levels, cluster geometry, compiled shaders) are saved under `cache/derived/` and reused next run. Your own data too:

```cpp
#include "engine/core/DiskCache.h"

uint64_t key = se::Hasher().Str(path).Pod(options).Value();
std::vector<uint8_t> bytes;
if (!se::DiskCache::Read("navgrid", 1, key, bytes)) {
    bytes = BuildNavGrid(path, options);                    // slow
    se::DiskCache::Write("navgrid", 1, key, bytes.data(), bytes.size());
}
```

Bump the version number (`1`) when the data format changes.

| Variable | Effect |
|----------|--------|
| `SE_CACHE=0` | Do not read or write. |
| `SE_CACHE=refresh` | Rebuild everything, write fresh. |
| `SE_CACHE_DIR=<path>` | Other folder. |

Headers: `engine/resources/*.h`, `engine/core/DiskCache.h`.
