# MCP server

`monster_mcp` lets an MCP (Model Context Protocol) client work in the [editor](Editor.md): build scenes and game interfaces, write and compile game code, play, look at the result. Changes to the scene show at once and can be undone, like your own.

## Set up

Build it. It ends up beside `monster_editor.exe`:

```powershell
cmake --build build/dll --config RelWithDebInfo --target monster_mcp monster_hub monster_editor
```

In the editor, *Tools > Copy MCP setup* copies the configuration for the open project. The *Getting started* guide (F1) has the same button and these steps, in English and Portuguese. Paste it in your client's:

```json
{
  "mcpServers": {
    "monster-engine": {
      "command": "C:/Monster-Engine/build/dll/tools/editor/RelWithDebInfo/monster_mcp.exe",
      "args": ["--project", "C:/Games/MyGame"]
    }
  }
}
```

Without `--project` it works in the only open editor, or in the one that the client chooses with `open_project`.

## Try it

Ask the client:

> Make a main menu with a title and a Play button, write the component that answers it, compile the code and show me a picture.

## Tools

| Area | Tools |
|------|-------|
| Projects | `editor_status`, `list_projects`, `open_project`, `create_project` |
| Scene | `get_scene`, `get_entities`, `list_component_types`, `create_entities`, `update_entities`, `delete_entities`, `duplicate_entity`, `select_entity`, `scene_file`, `undo` |
| Animation | `animation_graph` |
| Play | `play`, `click_ui`, `screenshot` |
| Code | `engine_docs`, `list_files`, `read_file`, `write_file`, `compile_game_code`, `build_game` |
| Editor | `read_console`, `run_console_command`, `editor_extensions` |

[Game interfaces](systems/GameUI.md) are made with the scene tools. New [windows and menus of the editor](EditorExtensions.md) are game code: the client writes them, compiles, and opens them with `editor_extensions`.

## What it may do

- Only programs of your own user, on this computer, reach the editor. *Tools > MCP server* turns that off, for every project.
- Files: only inside the project, without `saved/` and `.git/`. Compiling runs the project's code, as Ctrl+B does.
- `play` with `step` plays frames of 1/60 s, up to 3600 at a time, with the `keys` that you name held.
- `build_game` writes [the game](Editor.md#build-the-game) to `build/<name>/`, or to another folder of the project. That game [tests itself](Editor.md#test-the-built-game) from a command.
- It does not throw away unsaved changes unless the client says so (`discard`).

## Add a tool

Describe it in `tools/editor/mcp/ToolList.cpp`, and do it in `RemoteTools::Run` (`tools/editor/src/remote/RemoteTools.cpp`).
