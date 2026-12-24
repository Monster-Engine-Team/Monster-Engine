# Scene files

A scene saved as text, `.mstscene`: entities, parents, and every component the engine knows by name.

## Save and load

```cpp
#include "engine/ecs/SceneFile.h"

std::string error;
if (!SceneFile::Save(*scene, "assets/scenes/level1.mstscene", &error)) SE_LOG_ERROR("{}", error);

auto level = CreateScope<Scene>("Level 1");
if (!SceneFile::Load(*level, "assets/scenes/level1.mstscene", &error)) SE_LOG_ERROR("{}", error);
```

`Load` adds to the scene. A file it cannot read leaves the scene as it was.

```json
{
  "format": 1,
  "entities": [
    {
      "id": 1,
      "name": "Box",
      "components": {
        "Transform": { "position": [0, 1, 0], "rotation": [0, 45, 0], "scale": [1, 1, 1] },
        "MeshRenderer": { "mesh": "Cube", "material": "", "color": [0.8, 0.2, 0.1, 1] }
      }
    }
  ]
}
```

A field that is missing gets its default. A component of an unknown type is kept and written back; `Load` logs a warning.

## Your own components

Register the type, then its fields. It can then be saved, loaded and added by name.

```cpp
#include "engine/ecs/ComponentRegistry.h"

struct Health {
    float max         = 100.0f;
    bool  regenerates = false;
};

ComponentRegistry::Get()
    .Register<Health>("Health")
    .Field("max", &Health::max).Range(1, 1000)
    .Field("regenerates", &Health::regenerates);
```

| Field type | Extra |
|------------|-------|
| `bool`, integers, `float` | `.Range(min, max)`, `.Step(perPixel)` |
| `Vector2`, `Vector3`, `Vector4` | `.Color()` |
| `std::string` | `.Options({...})` to pick from, `.File(".fbx .gltf")` for a path, `.Multiline()` for several lines |
| enum | `.Options({"Calm", "Angry"})`: names for 0, 1, ... |
| `Entity` | saved as the entity's id in the file |

- The type needs a default constructor. A behaviour (`se::Component`) registers the same way: its fields are set before `Awake`.
- A value inside another: `.Field("mass", [](Body& b) -> float& { return b.data.mass; })`.
- `.OnChanged([](Entity e, Health& h) { ... })` runs after fields are written: load the file a path names, drop a cache.
- The names go into the files. Renaming one drops what was saved under the old name.

## By name

```cpp
const ComponentType* health = ComponentRegistry::Get().Find("Health");
void* value = health->add(entity, {});
for (const ComponentField& field : health->fields) SE_LOG_INFO("{}", field.name);
health->remove(entity);
```

## Scenes in an editor

```cpp
auto edited = CreateScope<Scene>("Level 1", SceneSettings{.EnablePhysics = false, .RunComponents = false});
```

Behaviours are held with their fields and none of their functions is called.

Headers: `engine/ecs/SceneFile.h`, `engine/ecs/ComponentRegistry.h`.
