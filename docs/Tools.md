# Tools

All build with the engine (`cmake --build build --config RelWithDebInfo --target <name>`). Run from `build\tools\<name>` so the copied `assets/` folder is found.

`monster_hub` and `monster_editor` have [a page of their own](Editor.md). They run from any folder.

The other two editors take `--project <folder>` to work in a [project](core/Project.md). `map_editor` then opens its start scene.

| Target | What it edits | Files |
|--------|---------------|-------|
| `monster_hub` | The list of projects; makes new ones. `--new <name> --template <name> --in <folder>` makes one without a window. | `.mstproj` |
| `monster_editor` | Scenes, [animation graphs](systems/Animation.md#animation-graphs) and interfaces of a project, with its game code. `--build <folder> --project <folder>` [builds the game](Editor.md#build-the-game) without a window. | `.mstscene`, `.animgraph` |
| `monster_player` | Nothing: it is the program of a built game. | |
| `monster_mcp` | What the editor does, for an [MCP client](Mcp.md). | |
| `map_editor` | Levels: place meshes and models, materials, colliders, sun, player start. | `.mstmap`, `.mstmat` |
| `ui_editor` | RmlUi screens: a `.rml` and the `.rcss` of the same name beside it. `ui_editor menu.rml` opens one. | `.rml`, `.rcss` |
| `se_lod_tool` | Prints the LOD levels of a model, writes them as `.obj`. Not built by default. | see [Level of detail](renderer/LevelOfDetail.md) |

Load a map in a game with `MapLoader::Load(scene, path)` ([Resources](systems/Resources.md)).

## Samples

| Target | Shows |
|--------|-------|
| `third_person_game` | Character, camera, AI enemy on a nav grid, HUD, map loading. |
| `animation_test` | Blend spaces, aim offsets, IK, props on bones. |
| `ssgi_test` | Screen-space GI. |

## Scripts

| Script | Does |
|--------|------|
| `scripts/create_shortcut.ps1 [-Build]` | Puts a shortcut to the hub on the desktop. `-Build` builds the hub and the editor first. |
| `scripts/make_installer.ps1 [-Build]` | Makes the [installer](Editor.md#install) and its SHA-256 file. `-Build` builds the engine first. |
| `scripts/publish_wiki.py --out <wiki clone> [--push]` | Builds the GitHub wiki from `docs/`. |
| `tools/frame_log.py` | Reads what a frame costs ([Frame log](FrameLog.md)). |
| `tools/picture_diff.py <a> <b>` | How far two pictures, or two folders of them, are from each other. |
| `tools/vulkan_check.py --out <folder> -- <game> --frames 120 --shot {shot}` | Whether a frame is right on [Vulkan](renderer/Backends.md): validation layers, run to run, no 24-bit depth. |
| `tools/gpu_capture/gpu_capture.py` | Takes one frame through RenderDoc; lists its events by GPU time and saves what they wrote. |
| `scripts/format-all-project.bat` | clang-format on every source file. |
