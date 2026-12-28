# Input

`se::InputManager::Get()`: keyboard, mouse, gamepad. Updated by the app once per frame, before layers.

## Raw keys and mouse

```cpp
#include "engine/input/InputManager.h"
using namespace se;

auto& in = InputManager::Get();
if (in.IsKeyDown(Key::W))               { /* held */ }
if (in.IsKeyJustPressed(Key::Space))     { /* this frame only */ }
if (in.IsKeyPressedOrRepeated(Key::Backspace)) { /* again and again while held, for text */ }
if (in.IsMouseButtonDown(Mouse::ButtonLeft)) { /* firing */ }

Vector2 look = in.GetMouseDelta();       // pixels moved this frame
float  wheel = in.GetScrollDelta();
in.SetCursorMode(CursorMode::Locked);    // FPS-style mouse
```

## Actions and axes

Name the intent, bind keys to it. Rebinding never touches game code.

```cpp
auto& in = InputManager::Get();
in.BindAction("Jump", Key::Space);
in.BindGamepadAction("Jump", Gamepad::A);
in.BindAxis("MoveForward", Key::W, 1.0f);
in.BindAxis("MoveForward", Key::S, -1.0f);

if (in.IsActionJustPressed("Jump")) Jump();
float forward = in.GetAxis("MoveForward");   // -1..1
```

## Action maps

Group bindings per context (on foot, in car, menu). Top of the stack wins.

```cpp
in.CreateActionMap("Driving");
in.BindAction("Driving", "Handbrake", Key::Space);
in.BindAxis("Driving", "Throttle", Key::W, 1.0f);
in.BindAxisGamepad("Driving", "Steer", Gamepad::LeftX);

in.PushContext("Driving");    // enter car
in.PopContext("Driving");     // leave car
```

`CreateActionMap(name, enabled, consumeLowerPriority)`: with `consumeLowerPriority = true` the maps below see nothing while this one is on top.

## Gamepad

```cpp
float lx = in.GetGamepadAxis(Gamepad::LeftX);
if (in.IsGamepadButtonPressed(Gamepad::RightBumper)) Reload();
```

## Notes

- Console open = input suppressed for every layer except the console.
- Bindings load from `assets/config/input_bindings.json` at start and save there at exit. `input.list` and `input.reset` in the [Console](Console.md).

Headers: `engine/input/InputManager.h`, `KeyCodes.h`, `MouseCodes.h`, `GamepadCodes.h`.
