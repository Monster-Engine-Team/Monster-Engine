# Events

`se::EventBus`: typed publish/subscribe. Any struct is an event.
Events are queued and delivered on the next `dispatch()`, which the app runs once per frame before layers update.

## Listen

```cpp
#include "engine/events/EventBus.h"
#include "engine/events/Events.h"

auto& bus = se::Application::Get().GetEventBus();
auto id = bus.AddListener<se::WindowResizeEvent>([](const se::WindowResizeEvent& e) {
    SE_LOG_WARN("window now {}x{}", e.width, e.height);
});

bus.RemoveListener<se::WindowResizeEvent>(id);   // in OnDetach
```

## Your own event

```cpp
struct PlayerDied { uint32_t playerId; };

bus.AddListener<PlayerDied>([](const PlayerDied& e) { ShowRespawnScreen(e.playerId); });
bus.Invoke<PlayerDied>(PlayerDied{7});   // delivered next frame
```

## Built-in events

| Event | Fields |
|-------|--------|
| `WindowResizeEvent` | `width`, `height` |
| `WindowCloseEvent`, `WindowMinimizeEvent`, `WindowFocusEvent`, `WindowMovedEvent` | |
| `KeyPressedEvent`, `KeyReleasedEvent`, `KeyTypedEvent`, `TextInputEvent` | key / text |
| `MouseMovedEvent`, `MouseScrolledEvent`, `MouseButtonPressedEvent`, `MouseButtonReleasedEvent` | |
| `GamepadConnectedEvent`, `GamepadDisconnectedEvent` | |

For game input prefer [Input](Input.md) queries: same frame, no queue.

Header: `engine/events/EventBus.h`, `engine/events/Events.h`.
