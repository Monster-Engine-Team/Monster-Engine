# Navigation

Grid pathfinding: A* on a grid of walkable cells, baked from the physics world. Paths are computed off the main thread.

## Set up

```cpp
#include "engine/navigation/NavigationSystem.h"

auto navSystem = std::make_unique<se::nav::NavigationSystem>(scene.get());
navSystem->Initialize();

se::nav::NavigationGridSettings grid;
grid.worldOrigin = {-100.0f, 0.0f, -100.0f};   // corner of the grid
grid.width       = 400;                        // cells along X
grid.height      = 400;                        // cells along Z
grid.cellSize    = 0.5f;                       // metres: 400 * 0.5 = 200 m square
grid.agentRadius = 0.5f;                       // walls grow by this
grid.agentHeight = 1.8f;
navSystem->CreateGrid(grid);
navSystem->BakeObstacles();                    // ray casts against physics colliders: needs them in place

// each frame:
navSystem->Update(dt);
```

Bake after the level's colliders exist. `RebakeObstacles()` after the level changes.

## Ask for a path

```cpp
uint32_t id = navSystem->RequestPath(start, goal, [](const se::nav::PathResult& r) {
    if (!r.success) return;
    for (const auto& p : r.path) { /* waypoints, world space */ }
});
```

Or poll: `navSystem->IsPathReady(id)` then `navSystem->GetPathResult(id)`.

`PathResult`: `path`, `success`, `pathLength`, `nodesExplored`, `computeTimeMs`.

## Moving obstacles

```cpp
auto& block = crate.AddComponent<se::nav::NavigationObstacleComponent>();
block.size  = {1.0f, 1.0f, 1.0f};   // half extents
block.carve = true;                 // cells under it become blocked
```

`navSystem->RegisterAgent(npc)`: characters that walk the grid are not counted as obstacles.

## Walk a character along it

Use `AIController` on a `Character`: `MoveToLocation(goal)` requests the path and drives the character. See [AI](AI.md).

Agent settings live in `aiController.GetPathfindingAgent()`: `moveSpeed`, `stoppingDistance`, `waypointRadius`, `autoRepath`, `repathInterval`.

Debug view: `navSystem->GetDebug()`. Counters: `navSystem->GetStats()`.

Headers: `engine/navigation/*.h`.
