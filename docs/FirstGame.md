# Your first game

A character that walks, with animations and a menu of your own. The editor has to be built first: [Editor and hub](Editor.md#start). It has a shorter guide too, in *Help > Getting started* (F1), in English and Portuguese.

## 1. Make the project

Open `monster_hub` and press *New project*. Pick **Third person**, write a name, and press *Create and open*.

![The hub's New project page, with the Third person template chosen](images/hub-new-project.png)

The editor opens and compiles the game code. The first time takes a little longer.

## 2. Look around

![The editor with the player selected](images/editor.jpg)

- **Hierarchy**, at the left: everything in the scene. Click *Player*.
- **Viewport**, in the middle: hold the right mouse button and fly with W A S D. F goes to what is selected.
- **Inspector**, at the right: the values of what is selected. Change *Run speed* of the *Player*.
- **Content Browser**, below: the project's files.

Press *Play*, or Ctrl+P. W A S D walks, Shift runs, Space jumps. Tab frees the mouse, and Ctrl+P stops the game.

![The game playing in the Viewport](images/editor-play.jpg)

What you change while it plays is lost on Stop.

## 3. Change the scene

1. *Create > Cube*. Drag its arrows; **E** turns it, **R** scales it.
2. *Add component > Box collider*, so that the character does not walk through it.
3. Save with Ctrl+S.

For a model of yours, press *Import* in the **Content Browser** and drag the file into the **Viewport**. A click on a file shows what is in it:

![A model in the Content Browser, and its preview in the Inspector](images/content-browser.jpg)

## 4. Walk and run by speed

The template chooses its animations in code. An [animation graph](systems/Animation.md#animation-graphs) does it without:

1. Right-click in `assets/`, *New animation graph*, name it `hero`, and double-click it.
2. In *Shown on*, choose `assets/models/bodykun/BodyKun.glb`.
3. *Node > Blend space 1D*, and click the node. In *By*, choose *New number*. The *...* beside it in *Parameters* changes its name to `speed`.
4. Write 0 and 6 in *Ends*. Drop `BodyKun.glb` on the line three times, and choose *Which*: idle at 0, walk at 2, sprint at 6.
5. Click along the line: the figure goes from standing to running. Save with Ctrl+S.

![A blend space with idle, walk and sprint on its line](images/animation-blend-space.png)

## 5. Tell it the speed

*Tools > Open the code project* opens the code in VS Code. Make `src/HeroAnimation.h`:

```cpp
#pragma once
#include "engine/ecs/AnimatorComponent.h"
#include "engine/ecs/Component.h"
#include "engine/gameplay/Character.h"

class HeroAnimation : public se::Component {
   public:
    void Update(float) override {
        auto& animator = GetEntity().GetComponent<se::AnimatorComponent>();
        if (auto* character = GetEntity().GetParent().FindComponent<se::Character>())
            animator.SetFloat("speed", glm::length(character->GetVelocity()));
    }
};
```

In `src/Game.cpp`, include it and register it inside `SE_GAME_MODULE`:

```cpp
registry.Register<HeroAnimation>("HeroAnimation");
```

Press Ctrl+B. Then select *Body*, the model inside *Player*: choose `hero.animgraph` in *Graph* of its **Animator**, and *Add component > Hero animation*. What comes from your code says *Game code*:

![The Animator with its graph, and the component from the game's code](images/inspector-game-code.png)

Play: the figure walks and runs with the speed that it has. An attack or a wave over it: [Animation](systems/Animation.md#animation-graphs).

## 6. Make a menu

In the **UI** tab, *Add > Panel*, and *Add > Text* and *Add > Button* for what is in it. Drag them into place.

![A menu with a title and two buttons in the UI panel](images/ui-panel.png)

What a button does: [Game interface](systems/GameUI.md#answer-a-button).

## 7. Give it to someone

*File > Build game...* makes a folder with the game, which runs without the engine. Send the whole folder. More in [Build the game](Editor.md#build-the-game).

## Next

- [Game code](GameCode.md): components, fields, errors.
- [Extend the editor](EditorExtensions.md): windows and menus of your own.
- [Scene and entities](ecs/Scene.md), [Physics](systems/Physics.md), [Audio](systems/Audio.md).
