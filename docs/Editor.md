# Editor and hub

`monster_hub` lists your projects and makes new ones. `monster_editor` opens one.

## Start

Game code needs the engine as a DLL, so build them in the DLL build:

```powershell
cmake -S . -B build/dll -G "Visual Studio 17 2022" -A x64 -T v143,version=14.44 -DSE_ENGINE_SHARED=ON
cmake --build build/dll --config RelWithDebInfo --target monster_hub monster_editor
build\dll\tools\editor\RelWithDebInfo\monster_hub.exe
```

For a shortcut on the desktop. With `-Build` it runs the two CMake commands first, as on a new computer:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\create_shortcut.ps1 -Build
```

In a static build both run, but the editor does not load game code.

## Hub

- **New project**: pick a template (Empty, Third person, Crowd), a name and a location. The editor opens and builds the game code.
- **Getting started**: the guide, in English or Portuguese. The editor has it too, in *Help > Getting started* (F1).
- **Open folder**: a project made elsewhere, such as one just cloned.
- **Remove from the list** leaves the files alone. **Locate** finds a project whose folder moved.
- An older project says *Will be upgraded*: opening it writes this engine's version in its file.

The editor alone: `monster_editor --project <folder>`. Two projects can be open at once, each in its own editor.

## Panels

| Panel | Does |
|-------|------|
| Hierarchy | The scene's entities. Drag one onto another to make it a child, near a line's edge to change the order. |
| Viewport | The scene. Click to select, drag the arrows, drop models from the Content Browser. |
| UI | The game's menus and HUD, on a screen of any size: [Game interface](systems/GameUI.md). |
| Inspector | The selected entity's components. **Game code** marks the project's own. |
| Content Browser | The project's `assets/` and `src/`. Double-click a scene to open it, code to open it [in VS Code](GameCode.md#write-it-in-vs-code). Delete sends files to the recycle bin. |
| Console | Log, build output, [console commands](core/Console.md). |

Windows, menus and inspectors of your own: [Extend the editor](EditorExtensions.md). Let an MCP client work in it: [MCP server](Mcp.md).

Drag a tab to move a panel, out of the window too: it gets a window of its own, for a second monitor. The *Layout* menu puts the panels back, saves where they are under a name, and loads it again in any project.

## Keys

| Key | Does |
|-----|------|
| Right mouse + W A S D, Q E | Fly; Shift is faster, the wheel sets the speed |
| Middle mouse, wheel | Pan, zoom. A drag goes on outside the viewport until the button is released |
| F | Look at the selected entity |
| Ctrl+Shift+F | Move the selected entity to where the view is |
| Up, down | In the Hierarchy: the entity above, below |
| Q W E R | Select, move, rotate, scale |
| X | World or local axes |
| Ctrl+S, Ctrl+O, Ctrl+N | Save, open, new scene |
| Ctrl+Z, Ctrl+Y | Undo, redo |
| Ctrl+D | Duplicate |
| F2, Del | Rename, delete: the selected entity, or the file when the Content Browser has the focus |
| Ctrl+P, Esc | Play, stop |
| Ctrl+B | Build the game code |
| F1 | The getting started guide |

## The viewport's camera

Its menu, *Perspective*, has the field of view, the speed, and what is drawn: *Draw from* and *Draw up to*, in meters. Surfaces that flicker far away want a larger *Draw from*.

The grid is on the ground and has no end. Its cells grow with the distance: 1 m, 10 m, 100 m...

## The game's camera

An entity with a `Camera` component: the first active one, tagged *Game camera* in the Hierarchy. To place it:

- *Look through the game's camera*, in the *Perspective* menu, shows what the game will show.
- Fly to the place, select the camera and press Ctrl+Shift+F.

A `PlayerController` moves that camera behind its pawn, with the lens it has. *No camera* above the viewport means that the game has nothing to look through; click it to add one.

## Play

Play runs a copy of the scene: physics, components, the scene's camera. **Stop throws the copy away**, so changes made while playing are lost. Pause holds it, the button beside it goes one frame on.

The game hears the keyboard while the viewport has the focus. `NativeUi` screens cover the whole window, not only the viewport.

Scenes are `.mstscene` ([Scene files](ecs/SceneFiles.md)). `.mstmap` files of the map editor open too. *File > Open this scene at start* sets the project's `startScene`.

## The guide

One Markdown file a language in `tools/editor/guide/`: `en.md`, `pt.md`. Each `# ` starts a page. Change every language in the same commit; another file there is another language. It opens in the system's language, and remembers the one you choose.

## A template of your own

A folder in `tools/editor/templates/`:

```
my_template/
  template.json   name, about, order, assets
  files/          copied into the new project
  preview.png     320 x 180
```

```json
{ "name": "My template", "about": "What it has.", "order": 4, "assets": ["assets/models/bodykun"] }
```

`assets` are engine files to copy. `@PROJECT@` in a text file becomes the project's name.
