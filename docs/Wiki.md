# Monster Engine

C++23 game engine. Windows, Visual Studio 2022, CMake.
Draws with Vulkan 1.4 by default, OpenGL 4.3 as fallback. Physics on Bullet, sound on OpenAL Soft, entities on EnTT.

![Hundreds of animated characters running in the editor](images/crowd.jpg)

## Start here

1. [Getting Started](GettingStarted.md): build, run a sample, write a first app.
2. [Architecture](Architecture.md): folders, modules, one frame step by step.
3. [Your first game](FirstGame.md): step by step, with pictures.
4. [Editor and hub](Editor.md): make a project, edit a scene, play it.
5. [Scene and entities](ecs/Scene.md): how game objects work.

## Pages

| Area | Pages |
|------|-------|
| Editor | [Your first game](FirstGame.md), [Editor and hub](Editor.md), [Game code](GameCode.md), [Extend the editor](EditorExtensions.md), [MCP server](Mcp.md) |
| Core | [Application and layers](core/Application.md), [Projects](core/Project.md), [Input](core/Input.md), [Events](core/Events.md), [Console](core/Console.md) |
| ECS | [Scene and entities](ecs/Scene.md), [Built-in components](ecs/Components.md), [Scene files](ecs/SceneFiles.md) |
| Rendering | [Renderer](renderer/Renderer.md), [Materials](renderer/Materials.md), [Lighting](renderer/Lighting.md), [Sky and air](renderer/Sky.md), [Post-process](renderer/PostProcess.md), [Level of detail](renderer/LevelOfDetail.md), [Cluster geometry](renderer/ClusterGeometry.md), [Light bake](LightBake.md), [Graphics backends](renderer/Backends.md) |
| Systems | [Animation](systems/Animation.md), [Physics](systems/Physics.md), [Audio](systems/Audio.md), [Navigation](systems/Navigation.md), [AI](systems/AI.md), [Game interface](systems/GameUI.md), [UI](systems/UI.md), [Resources](systems/Resources.md) |
| Reference | [Environment variables](EnvironmentVariables.md), [Tools](Tools.md), [Decision records](adr/ADR-001-native-ui-consolidation.md) |

## Smallest app

```cpp
#include "engine/Application.h"
#include "engine/Layer.h"

class HelloLayer : public se::Layer {
public:
    HelloLayer() : Layer("Hello") {}
    void OnUpdate(float dt) override { /* game logic */ }
};

int main() {
    se::ApplicationSpecification spec;
    spec.Name = "Hello";
    se::Application app(spec);
    app.PushLayer<HelloLayer>();
    return app.Run();
}
```

Window opens, `OnUpdate` runs every frame, Escape closes.
