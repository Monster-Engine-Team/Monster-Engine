# Game code

A project's `src/` is compiled into a DLL that the [editor](Editor.md) loads. Its components then show in the inspector and are saved in scenes, like the engine's.

## A component

`src/Game.cpp`:

```cpp
#include "engine/core/GameModule.h"
#include "engine/ecs/Component.h"
#include "engine/ecs/SimpleComponents.h"

class Spin : public se::Component {
   public:
    float speed = 90.0f;  // degrees a second

    void Update(float dt) override {
        auto& transform = GetEntity().GetComponent<se::TransformComponent>();
        transform.SetRotation(transform.Rotation + se::Vector3(0.0f, speed * dt, 0.0f));
    }
};

SE_GAME_MODULE(registry) {
    registry.Register<Spin>("Spin").Field("speed", &Spin::speed).Range(-720, 720);
}
```

`SE_LOG_WARN` and `SE_LOG_ERROR` write to the editor's Console. `SE_LOG_INFO` is left out of release builds.

Buttons and menus of the game: [Game interface](systems/GameUI.md). Windows in the editor: [Extend the editor](EditorExtensions.md).

One `SE_GAME_MODULE` in the whole project. Field types and options: [Scene files](ecs/SceneFiles.md).

## Compile

`CMakeLists.txt` at the project's root (templates have it):

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyGame LANGUAGES CXX)
include("${MONSTER_ENGINE}/MonsterEngine.cmake")
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp src/*.h)
monster_game(MyGame ${SOURCES})
```

The name is the project's.

Save a file of `src/` and go back to the editor: it compiles by itself and loads the new code. While the game plays it waits for Stop. *Tools > Compile when the code changes* turns that off; *Compile game code* (Ctrl+B) does it by hand. Errors go to the Console, and the code that was loaded stays.

The first time compiles everything, and takes longer. After that, only the files that changed and those that include them:

- Put what changes often in a `.cpp`, not in a header that many files include.
- The engine's most used headers are precompiled (`engine/game_pch.h`): including them costs nothing. A file still includes what it uses.

In the Inspector, *Game code* marks what comes from it:

![A component of the game in the Inspector](images/inspector-game-code.png)

## Write it in VS Code

Double-click a *Game code* component in the Inspector: its class opens. *Tools > Open the code project* opens the whole project, a double-click in the Content Browser one file.

The editor writes `.vscode/` in the project, so completion and *Go to definition* work without a setup. VS Code needs its C/C++ extension (it offers it), and asks once whether you trust the folder. Those files name folders of your computer: do not commit them. To keep your own version of one, delete its first line.

*Tools > Code editor* takes another program.

## Build by hand

Pass the engine's SDK folder, `sdk/` in its DLL build:

```powershell
cmake -S . -B saved/build -G "Visual Studio 17 2022" -A x64 -T v143,version=14.44 -DMONSTER_ENGINE=C:/Monster-Engine/build/dll/sdk
```

## Reload

New code is loaded with the editor open. The scene is written down, the code swapped, the scene read back: fields keep their values, new ones get their default. If the game is playing, it stops first.

- An engine built after the game's code has it compiled again when the project opens.
- Same configuration as the editor (Debug with Debug). Another one is refused.
- A scene that uses a component whose code is not loaded keeps its values and says so.
- Statics and singletons of the game start again with each load.

## Load it in a program of your own

```cpp
#include "engine/core/GameModule.h"

se::GameModule game;
std::string    error;
if (!game.Load("saved/build/bin/RelWithDebInfo/MyGame.dll", "saved/game", "MyGame", &error)) SE_LOG_ERROR("{}", error);
```

The second argument is where a copy of the DLL is made, so that the code can be compiled again meanwhile. Empty loads the DLL itself. To give a game to others there is no program to write: [build it](Editor.md#build-the-game).

The program needs the engine as a DLL ([Getting started](GettingStarted.md#engine-as-a-dll)). Destroy the scenes before `Unload`.
