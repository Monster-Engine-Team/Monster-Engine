# Projects

A project is a game's own folder, apart from the engine's.

```
MyGame/
  MyGame.mstproj   name, engine version, first scene
  assets/          scenes, models, materials
  src/             game code
  saved/           this machine only: cache, logs, layout, key bindings
```

`MyGame.mstproj`:

```json
{
  "format": 1,
  "name": "MyGame",
  "engine": "0.2.0",
  "startScene": "assets/scenes/main.mstscene"
}
```

`startScene` may be empty. Do not commit `saved/` and `.vscode/`: `Create` writes a `.gitignore` for them.

## Open

Before the `Application`:

```cpp
#include "engine/core/Project.h"

int main(int argc, char** argv) {
    std::string error;
    if (!se::Project::OpenFromArgs(argc, argv, &error)) {   // --project <folder or file>
        std::cerr << error << std::endl;
        return 1;
    }
    // ... create the Application
}
```

The project's folder becomes the working directory, so `"assets/..."` is the project's. Without `--project` nothing changes.

A project opens in one program at a time. A second one gets an error. Two different projects can be open at once.

A program that runs where it cannot write gives another folder in place of `saved/`:

```cpp
se::Project::Open("C:/Program Files/MyGame", &error, "C:/Users/me/AppData/Local/MyGame");
```

## Create and read

```cpp
se::ProjectInfo info;
info.name       = "MyGame";                    // a letter, then letters, digits, '_'
info.startScene = "assets/scenes/main.mstscene";
se::Project::Create("C:/Games/MyGame", info, &error);

se::Project::Read("C:/Games/MyGame", info, &error);   // does not open it
```

Another first scene for the open project, also writing this engine's version in the file:

```cpp
se::Project::SetStartScene("assets/scenes/menu.mstscene", &error);
```

The [hub](../Editor.md) makes projects with a scene and game code to start from.

## Engine files

Shaders, fonts and config that the engine reads for itself come from the project when it has them, else from the engine's `assets/`. To replace one, put a file with the same path in the project.

```cpp
auto path = se::ResolveAsset("assets/shaders/core/model.vert");
```

Models, textures and maps are not looked up there: a project holds its own.

Header: `engine/core/Project.h`.
