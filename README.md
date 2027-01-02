<img width="256" height="256" alt="monster-engine-logo" src="https://github.com/user-attachments/assets/3a69a114-9cda-4435-a4f4-d361b343986b" />

# Monster Engine

3D game engine in C++23. Deferred PBR renderer on Vulkan or OpenGL, EnTT scenes, Bullet physics, OpenAL Soft audio, skeletal animation, navigation and AI.

Documentation: [wiki](https://github.com/Monster-Engine-Team/Monster-Engine/wiki) (built from [`docs/`](docs/Wiki.md)).

## Build (Windows)

Needs Visual Studio 2022 with the MSVC 14.44 toolset, CMake 3.16+ and the Vulkan SDK (`VULKAN_SDK` set).

```powershell
git checkout dev
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -T v143,version=14.44
cmake --build build --config RelWithDebInfo --target third_person_game
cd build\apps\third_person_game
.\RelWithDebInfo\third_person_game.exe
```

To give the editor to a computer without any of this, make an installer: [Install](docs/Editor.md#install).

A game in the editor, step by step: [Your first game](docs/FirstGame.md). Editor and project hub: [Editor](docs/Editor.md). Your first app in code: [Getting started](docs/GettingStarted.md).

## Layout

| Folder | Holds |
|--------|-------|
| `engine/` | The library (`simple_engine`): headers in `include/engine/`, sources in `src/` with the same folders, `third_party/`, `tools/lod_tool`. |
| `apps/` | Samples: `third_person_game`, `animation_test`, `ssgi_test`, `cluster_samples` (`crowd_sample`, `sponza_sample`), `impostor_lab` (a tree photographed into an octahedral atlas). |
| `tools/` | `editor` (`monster_editor`, `monster_hub`, `monster_mcp`, `monster_player`), and `map_editor`, `ui_editor`. |
| `assets/` | Shaders, fonts, textures and maps shared by every app. |
| `libs/` | `mmath`. |
| `docs/` | Wiki source. |
