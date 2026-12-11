# UI

Three ways to put things on screen:

| Want | Use |
|------|-----|
| Game HUD and menus | Native UI: a tree of controls (`se::ui`). |
| Labels over things in the world | `WorldSpaceUIComponent`. |
| Debug and tool panels | Dear ImGui in `OnImGuiRender()`. |

## Native UI: a small menu

Your layer drives it: init once, then poll, update and render each frame.

```cpp
#include "engine/ui/native/UISystem.h"
#include "engine/ui/native/UIBoxContainer.h"
#include "engine/ui/native/widgets/UIButton.h"
#include "engine/ui/native/widgets/UILabel.h"

void OnAttach() override {
    auto& w = se::Application::Get().GetWindow();
    se::ui::Initialize(float(w.GetWidth()), float(w.GetHeight()));

    auto menu = std::make_unique<se::ui::UIVBoxContainer>();
    menu->SetPosition(40.0f, 40.0f);
    menu->SetSize(220.0f, 0.0f);
    menu->SetSeparation(8);

    auto title = std::make_unique<se::ui::UILabel>("Paused");
    auto resume = std::make_unique<se::ui::UIButton>("Resume");
    resume->SetOnPressed([this] { paused_ = false; });
    auto quit = std::make_unique<se::ui::UIButton>("Quit");
    quit->SetOnPressed([] { se::Application::Get().Close(); });

    menu->AddChild(std::move(title));
    menu->AddChild(std::move(resume));
    menu->AddChild(std::move(quit));
    se::ui::SetRoot(std::move(menu));
}

void OnUpdate(float dt) override {
    se::ui::PollInput();   // mouse and keys: hover, press
    se::ui::Update();      // layout
}

void OnRender() override {
    scene_->OnRender();
    se::ui::Render();      // after the scene, on top
}

void OnDetach() override { se::ui::Shutdown(); }
```

Widgets in `engine/ui/native/widgets/`: `UIButton`, `UILabel`, `UIPanel`, `UICheckBox`, `UISlider`, `UIProgressBar`, `UITextureRect`. Containers: `UIVBoxContainer`, `UIHBoxContainer`, `UIMarginContainer`. Anchors: `SetAnchorsPreset(...)`.

Ready-made HUD: `se::ui::HUDController` (crosshair, health bar, ability slots). `Initialize(w, h)`, then `SetRoot(hud.GetRoot())`, then `hud.SetHealth(75, 100)`.

## Labels in the world

```cpp
#include "engine/ui/native/world/WorldSpaceUIComponent.h"
#include "engine/ui/native/world/WorldSpaceUIRenderer.h"

auto& ui = enemy.AddComponent<se::WorldSpaceUIComponent>();
ui.offset = {0.0f, 2.2f, 0.0f};                 // above the head
auto name = ui.AddElement<se::WorldSpaceText>();
name->text     = "Guard";
name->color    = {1.0f, 0.2f, 0.2f, 1.0f};
name->fontSize = 18.0f;
name->centered = true;

// in OnRender, after the scene:
se::WorldSpaceUIRenderer::Get().Render(*scene->GetActiveCamera(), scene->GetRegistry());
```

## Draw directly

Rectangles and text, no widgets:

```cpp
#include "engine/ui/native/NativeUiRenderer.h"

auto& r = se::ui::NativeUiRenderer::Get();
r.BeginFrame();
r.DrawFilledRect(20, 20, 200, 12, {0.1f, 0.1f, 0.1f, 0.8f});
r.DrawFilledRect(20, 20, 200 * health, 12, {0.8f, 0.1f, 0.1f, 1.0f});
r.DrawText("HP", 24, 36, {1, 1, 1, 1});
r.EndFrame();
r.Render();
```

Pixels from the top-left corner.

Headers: `engine/ui/native/*.h`. An RmlUi layer (`RmlUiLayer`, HTML/CSS documents) is also built.
