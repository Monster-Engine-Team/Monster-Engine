# Physics

Bullet 3 under the hood. Fixed step 60 Hz, gravity -9.81. Runs inside `scene->OnUpdate(dt)` when the scene was made with `EnablePhysics = true` (default).

## Falling box on a floor

Add the collider **first**, then the rigidbody: the body is built from the collider when it is added.

```cpp
#include "engine/physics/Collider.h"
#include "engine/physics/RigidbodyComponent.h"

Entity floor = scene->CreateEntity("Floor");
floor.GetComponent<TransformComponent>().SetPosition({0.0f, -0.5f, 0.0f});
floor.AddComponent<BoxCollider>(Vector3{20.0f, 1.0f, 20.0f});              // full size, metres
floor.AddComponent<RigidbodyComponent>(RigidbodyData{.mass = 0.0f, .type = RigidbodyType::Static});

Entity box = scene->CreateEntity("Box");
box.GetComponent<TransformComponent>().SetPosition({0.0f, 5.0f, 0.0f});
box.AddComponent<BoxCollider>(Vector3{1.0f, 1.0f, 1.0f});
box.AddComponent<RigidbodyComponent>(RigidbodyData{.mass = 10.0f});
```

The physics step writes the body pose back into `TransformComponent`.

| Collider | Constructor | Also |
|----------|-------------|------|
| `BoxCollider` | `(Vector3 size)` | `Offset` |
| `SphereCollider` | `(float radius)` | `Offset` |
| `CapsuleCollider` | `(float radius, float height)` | `Offset` |

All colliders have `CollisionLayer`, `CollisionMask`, `IsTrigger`.

`RigidbodyData`:

| Field | Default | Note |
|-------|---------|------|
| `mass` | 1 | kg |
| `type` | `Dynamic` | `Static`, `Kinematic` (moved by you, pushes others) |
| `gravityScale` | 1 | 0 floats |
| `material` | friction 0.5, restitution 0 | also `LinearDamping`, `AngularDamping` |
| `freezeRotationX/Y/Z` | false | keep upright: freeze X and Z |

## Push it

```cpp
auto& body = box.GetComponent<RigidbodyComponent>();
body.AddImpulse(btVector3(0, 50, 0), btVector3(0, 0, 0));    // impulse, point relative to centre
body.AddForce(btVector3(10, 0, 0), btVector3(0, 0, 0));      // force, for this step
body.SetLinearVelocity(btVector3(0, 0, -3));
btVector3 v = body.GetLinearVelocity();
```

## Ray cast

```cpp
#include "engine/physics/PhysicsSystem.h"

glm::vec3 hit, normal;
auto* physics = scene->GetPhysicsSystem();
if (physics->Raycast(eye, eye + forward * 100.0f, hit, normal)) {
    // hit: world point, normal: surface normal
}
```

- `RaycastHitBody(...)` returns the `btRigidBody*` hit.
- `RaycastBatch(requests, results)` runs many rays under one lock.
- `OverlapAABB(min, max)` tells if any body is in a box.

Thread safe: physics calls lock a mutex.

## Character

`Character` (gameplay module) is a capsule + rigidbody + walk, run and jump. See [Components](../ecs/Components.md).

## Extras

| Type | Use |
|------|-----|
| `se::Rope` | Verlet rope: `Init(settings, path)`, `Pin(i, at)`, `Step(dt, capsules)`. Straps, cables. |
| `se::OceanWaves` | Wave field shared by the renderer's ocean and floating objects. |
| `se::BalanceBody` | A 21-part physical humanoid kept on its feet by `libs/ppa`: `Build(world, place)`, `Push(part, impulse)`, `Tick(dt)` (60 Hz inside), `Relax()`. The physics is the caller's, through `se::BalanceWorld`. |
| `PhysicsDebugDraw` | Draws colliders: `physics->RenderDebug(camera)`. |

No collision callbacks yet: query with ray casts and overlaps.

Headers: `engine/physics/*.h`.
