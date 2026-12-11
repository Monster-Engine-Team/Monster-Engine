# Console

In-game developer console. Toggle with the backtick key (`` ` ``). `SE_CONSOLE_OPEN=1` opens it at start.
While open, game layers get no input.

## Add a command

```cpp
#include "engine/console/ConsoleSystem.h"

auto& console = se::ConsoleSystem::Get();
console.RegisterCommand("spawn", "Spawn an enemy", "spawn <count>",
    [](const std::vector<std::string>& args) {
        int count = args.empty() ? 1 : std::stoi(args[0]);
        SpawnEnemies(count);
    });
```

Type `spawn 3`.

## Add a variable (cvar)

```cpp
console.RegisterFloatCVar("player.speed", 5.0f, "Walk speed in m/s", /*archive*/ true,
    [](const se::ConsoleVar& v) { SE_LOG_WARN("speed is now {}", std::get<float>(v.value)); });
```

Type `set player.speed 7`, `toggle`, `inc`, `dec`, `reset`. Archived cvars are saved by `writeconfig`.
Also: `RegisterBoolCVar`, `RegisterIntCVar`, `RegisterStringCVar`.

Run from code: `console.Execute("set player.speed 7");`

## Built-in commands

| Command | Does |
|---------|------|
| `find <text>` | List commands and cvars matching |
| `exec <file>` | Run a `.cfg` file |
| `writeconfig` | Save archived cvars and input bindings |
| `perf.stats`, `perf.reset` | CPU frame timing |
| `input.list`, `bind`, `bind_axis`, `unbind`, `input.save`, `input.load`, `input.reset` | Input bindings |
| `context.push`, `context.pop`, `context.list` | Input action maps |
| `console.capture_logs 1` | Show the log in the console |
| `clear`, `quit` | |

## Files

| File | When |
|------|------|
| `assets/config/console.cfg` | Loaded at start, saved at exit |
| `assets/config/autoexec.cfg` | Loaded at start, after `console.cfg` |
| `assets/config/input_bindings.json` | Loaded at start, saved at exit |

Header: `engine/console/ConsoleSystem.h`.
