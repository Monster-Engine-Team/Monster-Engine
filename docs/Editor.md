# Editor and hub

`monster_hub` lists your projects and makes new ones. `monster_editor` opens one. Step by step: [Your first game](FirstGame.md).

![The editor with the player selected](images/editor.jpg)

## Install

On a computer without this repository, run `MonsterEngine-<version>-Setup.exe`. It needs no administrator, and puts *Monster Engine* in the Start menu.

- Leave **C++ compiler** checked: game code needs it. The installer downloads Microsoft's Build Tools (some GB) and starts them; that part asks for an administrator. It is not shown when the computer has a Visual Studio 2022 with CMake and MSVC 14.44.
- To update, press *Update* in the [hub](#updates), or run a newer installer. Your projects compile again when you open them.
- Windows may warn of an unknown publisher, as the file is not signed: *More info*, then *Run anyway*.

Make the installer, with [Inno Setup](https://jrsoftware.org/isdl.php) installed. It ends up in `build/installer/`:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\make_installer.ps1 -Build
```

### Publish a version

1. Write a higher number in `ENGINE_VERSION` and commit it. The script refuses a version that was already released.
2. Make the installer. A `.sha256` file is written beside it.
3. On GitHub, make a release with the tag `v<version>`, such as `v0.3.0`, and attach both files with the names they have. The release's text is what the hub shows as its notes.

Hubs offer it from then on. They pass over a draft, a pre-release, and a release without both files.

## Start

To build the editor from the repository instead: game code needs the engine as a DLL, so use the DLL build:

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

![The hub's New project page](images/hub-new-project.png)

- **New project**: pick a template (Empty, Third person, Crowd), a name and a location. The editor opens and compiles the game code.
- **Getting started**: the guide, in English or Portuguese. The editor has it too, in *Help > Getting started* (F1).
- **Open folder**: a project made elsewhere, such as one just cloned.
- **Remove from the list** leaves the files alone. **Locate** finds a project whose folder moved.
- An older project says *Will be upgraded*: opening it writes this engine's version in its file.

### Updates

An installed hub asks GitHub at start if there is a newer version, and shows its notes. Nothing is downloaded until you press *Update*.

- The installer is run only if its SHA-256 is the published one. The hub closes, and opens again when it is done.
- It waits while an editor is open: save your work and close it. [MCP servers](Mcp.md) are closed, so restart the MCP client after it.
- The **...** button beside *New project* turns off the question at start, and asks now.
- A hub built from the repository does not ask.

The editor alone: `monster_editor --project <folder>`. Two projects can be open at once, each in its own editor.

## Panels

| Panel | Does |
|-------|------|
| Hierarchy | The scene's entities. Drag one onto another to make it a child, near a line's edge to change the order. |
| Viewport | The scene. Click to select, drag the arrows, drop models from the Content Browser. |
| UI | The game's menus and HUD, on a screen of any size: [Game interface](systems/GameUI.md). |
| Animation | An [animation graph](systems/Animation.md#animation-graphs): its nodes, its states, and the figure that plays it. Opens with a double-click on an `.animgraph`. |
| Inspector | The selected entity's components. **Game code** marks the project's own. With a file selected: its [preview](#assets) and facts. |
| Content Browser | The project's `assets/` and `src/`, with a [picture of each file](#assets). Double-click a scene or an animation graph to open it, code to open it [in VS Code](GameCode.md#write-it-in-vs-code). Delete sends files to the recycle bin. |
| Console | Log, compiler output, [console commands](core/Console.md). |

Windows, menus and inspectors of your own: [Extend the editor](EditorExtensions.md). Let an MCP client work in it: [MCP server](Mcp.md).

Drag a tab to move a panel, out of the window too: it gets a window of its own, for a second monitor. The *Layout* menu puts the panels back, saves where they are under a name, and loads it again in any project.

## Assets

The Content Browser shows what is in a file, and a folder shows the first files in it. Click a file to see more in the Inspector:

![A model in the Content Browser, and its preview in the Inspector](images/content-browser.jpg)

| File | Picture | In the Inspector |
|------|---------|------------------|
| `.fbx` `.gltf` `.glb` `.obj` | The model, or the skeleton of a file with only animations | Turn it by dragging, zoom with the wheel, double-click to reset; play its animations. Triangles, materials, size, bones |
| `.png` `.jpg` `.tga` `.bmp` `.psd` `.hdr` | The image | Size, channels |
| `.mstmat` | A ball of the material | Color, metallic, roughness, textures |
| `.wav` `.ogg` | The wave | Play it. Length, rate |
| `.mstscene` | The scene, as it was when last saved | Entities, *Open* |
| `.animgraph` | An icon | Its model, nodes, parameters, *Open* |
| `.txt` `.md`, code | An icon | The text |

Other files keep an icon. The slider beside the search sets the pictures' size; all the way to the left is a list. The arrows between the folders of the path list the folders inside.

The pictures are kept in the project's `saved/cache/preview/`, and made again when a file changes.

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
| Arrows, Enter, Backspace | In the Content Browser: choose, open, go up a folder. The mouse's side buttons go back and forward |
| Ctrl+P | Play, stop |
| Ctrl+B | Compile the [game code](GameCode.md#compile). It also compiles by itself when you come back from the code editor |
| F1 | The getting started guide |

While the Animation panel has the focus, Ctrl+S, Ctrl+Z, Ctrl+Y, Ctrl+D and Del are for its graph, F shows all of it, and Backspace goes back from the states.

## The viewport's camera

Its menu, *Perspective*, has the field of view, the speed, and what is drawn: *Draw from* and *Draw up to*, in meters. Surfaces that flicker far away want a larger *Draw from*.

The grid is on the ground and has no end. Its cells grow with the distance: 1 m, 10 m, 100 m...

### Debug views

*Debug*, beside *Snap*, shows one of the renderer's inner pictures in place of the final one, while editing and while playing: mesh clusters, overdraw, surfaces, light and shadow, voxels, global illumination and its probes. The button has the name of the view, and the bottom of the viewport says what its colours mean. *Final picture* goes back. A category that is grey is not in use; its tip says why.

*Detail* has what decides how fine they are, for the final picture too until *Reset* or the editor closes: how many pixels of the screen a cluster may stray from the full mesh, which sets the distance where coarser ones come in, how many pixels a voxel of a tree's leaves may cover (with `SE_LEAF_VOXELS=1`), and the size of the finest GI voxel.

*Picture meter* opens a window with a histogram, a waveform, a vectorscope and false colour, of the light before the grading or of the final picture (`debug_meter` in the console).

*Freeze the levels of detail* keeps the clusters and leaf voxels chosen from where the camera is, to look at them from near. *Freeze the GI voxels* does so with the voxels of global illumination and their light. In the console: `debug_freeze levels`, `gi` or `off`, and `debug_leaf_pixels`. A view is not kept with the project. In the console, `debug_view` lists the views, `debug_view clusters` shows one and `debug_view off` goes back. `debug_fly 12 30` takes the camera forward at 12 m/s for 30 seconds, to time frames while it moves (with `perf.log`).

## The game's camera

An entity with a `Camera` component: the first active one, tagged *Game camera* in the Hierarchy. To place it:

- *Look through the game's camera*, in the *Perspective* menu, shows what the game will show.
- Fly to the place, select the camera and press Ctrl+Shift+F.

A `PlayerController` moves that camera behind its pawn, with the lens it has. *No camera* above the viewport means that the game has nothing to look through; click it to add one.

## Play

![The game playing in the Viewport](images/editor-play.jpg)

Play runs a copy of the scene: physics, components, the scene's camera. **Stop throws the copy away**, so changes made while playing are lost. Pause holds it, the button beside it goes one frame on.

Ctrl+P stops it. The game hears the rest of the keyboard, Esc too, while the viewport has the focus. `NativeUi` screens cover the whole window, not only the viewport.

### The size of the screen

*Free aspect*, on the right of the toolbar, draws the scene as large as the panel. Choose a screen there, such as *Full HD* or *4K*, or type a size: the viewport draws at that many pixels and shows the whole picture in the panel, playing or not. A larger screen costs the graphics card more, as it will for the player. The choice is kept in the project's `saved/screen.txt`.

Scenes are `.mstscene` ([Scene files](ecs/SceneFiles.md)). `.mstmap` files of the map editor open too. *File > Open this scene at start* sets the project's `startScene`.

## Build the game

*File > Build game* makes a folder with the game, to run on a computer without the engine, the editor or a compiler. It compiles the game code first. `build/<name>/` of the project, unless you choose another folder:

```
MyGame.exe        opens the start scene
MyGame.mstproj    name and start scene
*.dll             the game's code, the engine, the C++ runtime
assets/           the project's, and the engine's shaders, fonts and config
```

Without a window, also while the project is open in an editor:

```powershell
monster_editor --build C:/Builds/MyGame --project C:/Games/MyGame
```

| Exit code | Means |
|-----------|-------|
| 0 | Done |
| 1 | Wrong arguments, or the project cannot be built there |
| 2 | The game code did not compile |
| 3 | The files cannot be written, such as when the game is running |

- An earlier build in the folder is replaced whole. A folder with anything else in it is refused.
- Scenes go in as they are in their files: save first.
- The code is compiled as the editor was, RelWithDebInfo or Release. A Debug editor does not build games.
- Everything in `assets/` goes along, used or not. `src/` and `saved/` stay out.
- A game starts at about 25 MB, the engine. The rest is `assets/`: keep music as `.ogg`, and delete what the game does not use.
- The player's cache, logs and settings go to `%LOCALAPPDATA%/<name>/`. A game that does not start says why, and `logs/engine.log` there has the rest.
- Esc and the ` key do nothing of their own. To let the player leave: `se::Application::Get().Close()`.
- The line with the frame rate is off. `se::perf::PerfOverlay::SetVisible(true)` shows it.
- It needs 64-bit Windows 10 or 11. The licences of the libraries (OpenAL Soft is LGPL) are not put in the folder: add them before you give the game to others.

### Test the built game

With `--frames` the game plays that many frames of 1/60 s without a window and without sound, as fast as it can, and ends. The same command gives the same game every time, if the game's random numbers start from a fixed seed:

```powershell
build/MyGame/MyGame.exe --frames 300 --key W@30-90 --click 640,400@120 --shot 120:menu.png --shot end.png | Out-Host
```

| Option | Does |
|--------|------|
| `--frames <n>` | Plays n frames and ends |
| `--scene <file>` | Opens this scene, such as `assets/scenes/menu.mstscene`, and not the first one |
| `--size <W>x<H>` | Size of the picture: 1280x720 without it. It may be larger than the screen. |
| `--shot [<frame>:]<file>` | Writes a PNG of that frame, or of the last one |
| `--key <key>@<from>[-<to>]` | Holds a key or a mouse button: `W`, `Space`, `MouseLeft` |
| `--click <x>,<y>@<frame>` | Clicks there |
| `--pad <name>[=<value>]@<from>[-<to>]` | Holds a button of a gamepad (`A`, `Start`) or an axis (`LeftX=-1`) |
| `--save <folder>` | Keeps the settings and saved games there |
| `--window`, `--real-time` | Shows the window; runs at the speed of the clock |
| `-- <anything>` | For the game's own code |

| Exit code | Means |
|-----------|-------|
| 0 | Played, with no error in the log |
| 1 | Wrong arguments, or the game cannot start |
| 2 | Played, with errors in the log |

- `--shot`, `--key`, `--click` and `--pad` may be repeated. Frames count from 1.
- Several tests may run at a time. Each has a folder of its own in `%LOCALAPPDATA%/<name>/tests/`, away from the player's.
- PowerShell does not wait for a program with windows: `| Out-Host` makes it wait and shows the text.
- The overlays that some programs, such as sound managers, put into every game stay out of a test.
- A slow computer changes nothing but the time it takes. The last line tells how long the frames took.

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
