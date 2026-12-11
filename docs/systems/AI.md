# AI

An NPC = `Character` (body) + `AIController` (brain). The brain runs a state tree: states with enter/tick/exit, and transitions with conditions.

## Guard that patrols and chases

```cpp
#include "engine/gameplay/AIController.h"
#include "engine/ai/AI.h"

Entity guard = scene->CreateEntity("Guard");
guard.GetComponent<TransformComponent>().SetPosition({10.0f, 1.0f, 10.0f});
guard.AddComponent<se::Character>().GetMovementConfig().maxWalkSpeed = 3.0f;

auto& brain = guard.AddComponent<se::AIController>();
brain.SetNavigationSystem(navSystem.get());            // see Navigation
navSystem->RegisterAgent(guard);

auto tree = std::make_unique<se::StateTree>();
auto* patrol = tree->AddState<se::ai::PatrolState>("Patrol");
auto* chase  = tree->AddState<se::ai::ChaseState>("Chase");
patrol->SetWaypoints({{10, 0, 10}, {-10, 0, 10}, {-10, 0, -10}});

using namespace se::ai::Conditions;
patrol->AddTransition(chase).When(All({HasTarget(), DistanceLessThan(15.0f)}));
chase->AddTransition(patrol).When(DistanceGreaterThan(25.0f));

tree->SetInitialState("Patrol");
brain.SetStateTree(std::move(tree));
brain.GetBlackboard().SetTarget(player);         // who to watch
```

Each frame the controller writes `TargetPosition`, `DistanceToTarget` and `CanSeeTarget` into the blackboard, ticks the state, then checks its transitions.

`CanSeeTarget` is only `distance < 20` today: no line-of-sight test.

## Built-in states (`se::ai`)

| State | Does |
|-------|------|
| `IdleState` | Nothing. |
| `WaitState(seconds)` | Waits, then succeeds. |
| `PatrolState` | Walks waypoints: `SetWaypoints`, `SetWaitTime`, `SetLoop`. |
| `MoveToState(point)` | Walks to a point. |
| `ChaseState` | Follows the target. |
| `FleeState` | Runs from the target. |

## Conditions (`se::ai::Conditions`)

`DistanceLessThan(m)`, `DistanceGreaterThan(m)`, `CanSeeTarget()`, `CannotSeeTarget()`, `HasTarget()`, `AfterSeconds(s)`, `BlackboardHas(key)`, `BlackboardEquals(key, value)`, `All({...})`, `Any({...})`, `Not(c)`.

Your own: any `bool(const se::StateTreeContext&)`.

```cpp
patrol->AddTransition(chase).When([](const se::StateTreeContext& ctx) {
    return ctx.blackboard->Get<bool>("HeardShot", false);
});
```

## Your own state

```cpp
class Shout : public se::StateNode {
public:
    void OnEnter(se::StateTreeContext& ctx) override { ctx.controller->StopMovement(); }
    se::NodeStatus OnTick(se::StateTreeContext& ctx) override {
        return ctx.stateTime > 2.0f ? se::NodeStatus::Success : se::NodeStatus::Running;
    }
};
tree->AddState<Shout>("Shout");
```

`ctx` gives `blackboard`, `controller`, `deltaTime`, `stateTime`.

## Blackboard

```cpp
auto& bb = brain.GetBlackboard();
bb.Set("Ammo", 30);
int ammo = bb.Get<int>("Ammo", 0);           // default if missing
float d;
if (bb.TryGet("DistanceToTarget", d)) { /* ... */ }
```

## Move by hand

`MoveToLocation(point)`, `MoveToEntity(e)`, `StopMovement()`, `IsMoving()`, `HasReachedDestination()`, `GetRemainingDistance()`.

Headers: `engine/ai/*.h`, `engine/gameplay/AIController.h`.
