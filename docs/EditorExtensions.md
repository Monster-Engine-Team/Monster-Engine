# Extend the editor

A project adds its own windows, menu entries and inspectors to the [editor](Editor.md), from its [game code](GameCode.md), with Dear ImGui. *Compile game code* (Ctrl+B) puts them in place with the editor open.

`src/Editor.cpp`:

```cpp
#include <imgui.h>

#include "engine/ecs/SimpleComponents.h"
#include "engine/editor/EditorExtensions.h"

// A window: View > Row of boxes.
class RowOfBoxes : public se::EditorWindow {
   public:
    void OnGUI(se::EditorContext& editor) override {
        ImGui::SliderInt("Count", &count_, 1, 50);
        ImGui::SliderFloat("Gap", &gap_, 0.5f, 5.0f);
        if (!ImGui::Button("Create")) return;
        for (int i = 0; i < count_; ++i) {
            se::Entity box = editor.GetScene().CreateEntity("Box " + std::to_string(i));
            box.GetComponent<se::TransformComponent>().SetPosition({i * gap_, 0.5f, 0.0f});
            box.AddComponent<se::MeshRenderComponent>().Mesh = "Cube";
            editor.Changed(box);
        }
    }

   private:
    int   count_ = 5;
    float gap_   = 1.5f;
};

SE_GAME_EDITOR(editor) {
    editor.Window<RowOfBoxes>("Row of boxes");

    editor.Menu(
        "Tools/Move to the ground",
        [](se::EditorContext& e) {
            auto&             transform = e.Selected().GetComponent<se::TransformComponent>();
            const se::Vector3 at        = transform.Position;
            transform.SetPosition({at.x, 0.0f, at.z});
            e.Changed();
        },
        "Ctrl+G", [](const se::EditorContext& e) { return e.Selected().IsValid(); });
}
```

![The window Row of boxes in the editor, and the boxes it made](images/editor-extension.jpg)

One `SE_GAME_EDITOR` in the whole project.

## Menu entries

`Menu(path, action, shortcut, enabled)`. The first part of the path is one of the editor's menus or a new one: `"Level/Spawn/Enemy"` makes *Level*. The last two are optional.

## An inspector

Draws a component in place of its fields. The name is the registered one.

```cpp
editor.Inspector<Health>("Health", [](se::EditorContext& e, Health& health) {
    e.DrawField("max");  // as the editor draws it; e.DrawFields() for all
    ImGui::ProgressBar(health.now / health.max);
    if (ImGui::Button("Fill")) {
        health.now = health.max;
        e.Changed();
    }
});
```

## Rules

- `Changed()` after each change to the scene: what changes in a frame is one step to undo. `Changed(entity)` also loads the meshes and files its fields name.
- An undo makes the entities again: do not keep a `se::Entity` between frames, ask `Selected()` or the scene.
- To destroy the entity or remove the component being drawn, use `e.Later([] { ... })`.
- A window lives while it is open. Which ones are open is remembered in the project's `saved/`; its members start again each time the code is compiled.
- An exception shows in the window, with *Try again*, and in the Console. The editor goes on. A crash (a null pointer) takes the editor down.
- A program without the editor never calls `SE_GAME_EDITOR`.

Header: `engine/editor/EditorExtensions.h`.
