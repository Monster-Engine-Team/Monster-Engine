language: English
title: Getting started
copy: Copy
copied: Copied
next: Next:

# Your first project

1. Open **Monster Hub** and press *New project*.
2. Pick a template. **Empty** has a light and a ground, **Third person** has a character that walks, **Crowd** has hundreds of them.
3. Give it a name and a folder, and press *Create and open*.

The editor opens and compiles the game code. Press *Play* at the top, or Ctrl+P, to run the scene. Esc stops it.

## What is where

| Hierarchy | The scene's entities. Drag one onto another to make it a child. |
| Viewport | The scene. Click to select, drag the arrows to move. |
| UI | The game's menus and HUD. |
| Animation | What moves a character. Opens with a double-click on an animation graph. |
| Inspector | The components of the selected entity, or a preview of the selected file. |
| Content Browser | The project's files, each with its picture: `assets/` and the code in `src/`. |
| Console | Messages, errors and commands. |

Drag a panel's tab to move it, out of the window too (a second monitor, for example). *Layout > Default* puts the panels back in place.

# Edit a scene

1. *Create > Cube* puts a cube in the scene.
2. Drag its arrows. **W** moves, **E** rotates, **R** scales.
3. Change its values in the **Inspector**. *Add component* gives it more to do.
4. Save with Ctrl+S.

To use a model, press *Import* in the **Content Browser** and drag the file into the **Viewport**. Click a file to see it in the **Inspector**: turn a model, play an animation or a sound.

## The game's camera

The entity tagged *Game camera* in the **Hierarchy** is what the player sees. To place it, fly to where it should be, select it and press Ctrl+Shift+F. *Perspective > Look through the game's camera* shows its picture.

> What you change while the game plays is lost on Stop. Stop first, then edit.

## Keys

| Right mouse + W A S D | Fly. Shift is faster. |
| Middle mouse, wheel | Pan, zoom |
| F | Look at the selected entity |
| Ctrl+Shift+F | Move the selected entity to the view |
| Q W E R | Select, move, rotate, scale |
| Ctrl+Z, Ctrl+Y | Undo, redo |
| Ctrl+D, Del | Duplicate, delete |
| Ctrl+P, Esc | Play, stop |
| Ctrl+B | Compile the game code |
| F1 | This guide |

# Game code

The game's code is C++, in the project's `src/`. A class made from `se::Component` becomes a component of the **Inspector**. The **Empty** template comes with this one in `src/Game.cpp`:

```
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

1. *Tools > Open the code project* opens it in **VS Code**, ready to complete the engine's names. Change the code, and save.
2. Press *Compile game code*, or Ctrl+B. The editor stays open and loads the new code.
3. Select an entity, *Add component*, **Spin**. Play.

Errors go to the **Console**, and the code that was loaded stays.

To go to the code of a component, double-click its name in the **Inspector**. Another editor or IDE: *Tools > Code editor*.

# Animate a character

An animation graph says which animation plays, and when it gives way to another.

1. In the **Content Browser**, right-click in a folder of `assets/`, *New animation graph*. Give it a name and double-click it.
2. In the **Animation** panel, choose your character in *Shown on*.
3. *Node > State machine*. The first node goes to the *Output* by itself; for another, drag from its right side. Double-click it.
4. Drop an animation there for each state, such as Idle and Walk. In a file with several, choose *Which*.
5. Drag from the right side of Idle to Walk. In *When*, choose *New switch*. Do the same back, and choose *Off* in *Is*.
6. Turn the switch on and off under *Parameters*: the figure walks and stops. Save with Ctrl+S.
7. Select the character in the scene. In its **Animator**, choose the file in *Graph*.

The game sets the values by their names:

```
auto& animator = GetEntity().GetComponent<se::AnimatorComponent>();
animator.SetBool("Switch", true);
```

To go from walk to run by speed, use a *Blend space 1D* in place of the state machine.

# Game interface

Menus and HUDs are made with the mouse, in the **UI** tab beside the **Viewport**.

1. *Add > Button*. A canvas is made with it.
2. Drag it into place. *Anchors*, in the **Inspector**, hold it to a side of the screen.
3. Write `play` in the button's `action`.

A component on the button, or on anything above it, hears the click:

```
#include "engine/ecs/Component.h"
#include "engine/ui/scene/SceneUI.h"

class MainMenu : public se::Component {
   public:
    void OnUIEvent(const se::UIEvent& event) override {
        if (event.action == "play") SE_LOG_WARN("The game starts");
    }
};
```

Register it in `SE_GAME_MODULE`, compile with Ctrl+B, add it to the canvas and play.

# Build the game

A built game runs by itself, on a computer without the engine.

1. Save the scene. The game opens the one marked in *File > Open this scene at start*.
2. *File > Build game...*, choose the folder and press *Build*. The code is compiled first.
3. The folder opens when it is ready. Run the `.exe` with your project's name.

To give it to someone, send the whole folder, not only the `.exe`.

> An earlier build in the same folder is replaced. Close the game before you build again.

Errors go to the **Console**.

# Windows of your own

A project can add windows, menus and inspectors to this editor. Put this in `src/Editor.cpp` and press Ctrl+B:

```
#include <imgui.h>

#include "engine/editor/EditorExtensions.h"

class Notes : public se::EditorWindow {
   public:
    void OnGUI(se::EditorContext& editor) override {
        ImGui::TextUnformatted("Hello from my window");
        if (ImGui::Button("New entity")) editor.Changed(editor.GetScene().CreateEntity("New"));
    }
};

SE_GAME_EDITOR(editor) {
    editor.Window<Notes>("Notes");
}
```

It opens in *View > Notes*.

# MCP server

`monster_mcp` lets an MCP client work in this editor: build scenes and interfaces, write and compile game code, play, take pictures. What it does to the scene shows at once, and Ctrl+Z undoes it. Files that it writes have no undo.

## Connect

1. Press the button. It copies the configuration.
2. Paste it in the MCP client's configuration file.
3. Start the client again.

[Copy MCP setup](action:mcp)

The same is in the editor's menu: *Tools > Copy MCP setup*. A client that asks for a command instead of a file wants the path in `command`.

## Try it

Ask the client:

> Make a main menu with a title and a Play button, write the component that answers it, compile the code and show me a picture.

The editor does not have to be open: the client can open a project, or make a new one. With several editors open, say which project.

## Who can use it

- Only programs of your own user, on this computer.
- It reads and writes files only inside the project.
- *Tools > MCP server* turns it off, for every project.

# Learn more

The `docs/` folder of the engine has a page for each part:

| Editor.md | Editor and hub, building the game, templates of your own |
| GameCode.md | Components, compiling, an IDE |
| systems/GameUI.md | Every interface element |
| systems/Animation.md | Animation graphs, and animation in code |
| EditorExtensions.md | Windows, menus and inspectors |
| Mcp.md | The MCP server's tools |
| ecs/Scene.md | Entities and components |
| Wiki.md | The list of all pages |

[Show the docs folder](action:docs)
