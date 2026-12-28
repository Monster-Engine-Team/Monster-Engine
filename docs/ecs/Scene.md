# Scene and entities

Scene = list of entities (EnTT registry) + physics world + active camera.
Entity = id. Components = data or behaviour attached to it.

## Make a scene

```cpp
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
using namespace se;

auto scene = CreateScope<Scene>("Level 1", SceneSettings{.EnablePhysics = true});
Application::Get().SetActiveScene(scene.get());
scene->SetActiveCamera(&camera);

// each frame, from your layer:
scene->OnUpdate(dt);    // OnUpdate(float)
scene->OnRender();      // OnRender()
```

## Entities

```cpp
Entity box = scene->CreateEntity("Box");          // gets TransformComponent + NameComponent
auto& t = box.GetComponent<TransformComponent>();
t.SetPosition({0.0f, 1.0f, 0.0f});
t.SetRotation({0.0f, 90.0f, 0.0f});                 // degrees
t.SetScale({2.0f, 2.0f, 2.0f});

Entity found = scene->FindEntityByName("Box");
scene->DestroyEntity(box);                         // its children too
```

Change transforms with `SetPosition` / `SetRotation` / `SetScale`. Writing the fields directly skips the cache refresh.

## Two kinds of components

**Data component**: plain struct. Systems read it.

```cpp
struct Health { float value = 100.0f; };

box.AddComponent<Health>();
box.GetComponent<Health>().value -= 10.0f;
if (box.HasComponent<Health>()) { /* ... */ }
box.RemoveComponent<Health>();
```

**Behaviour component**: derives `se::Component`, gets callbacks.

```cpp
class Spinner : public se::Component {
public:
    explicit Spinner(float degreesPerSecond) : speed_(degreesPerSecond) {}
    void Start() override { angle_ = 0.0f; }
    void Update(float dt) override {
        angle_ += speed_ * dt;
        GetComponent<TransformComponent>().SetRotation({0.0f, angle_, 0.0f});
    }
private:
    float speed_, angle_ = 0.0f;
};

box.AddComponent<Spinner>(90.0f);   // same call, engine picks the kind
```

Order per frame, inside `scene->OnUpdate(dt)`:

1. `Start()` for components added since last frame (`Awake()` already ran on add).
2. Physics step.
3. Animation.
4. `Update(dt)` for all components, then `LateUpdate(dt)` for all.
5. Transforms, then bone attachments.

`OnEnable` / `OnDisable` on `SetEnabled(bool)`. `OnDestroy` on removal.
`FixedUpdate(dt)` runs before each physics step (60 Hz). A scene without physics does not call it.
An entity destroyed from a component goes after the `Update` and `LateUpdate` of that frame.

Inside a behaviour: `GetEntity()`, `GetScene()`, `GetComponent<T>()`.

`entity.FindComponent<Spinner>()` returns a behaviour or `nullptr`. It works only for behaviour components; for data use `HasComponent` first.

## Query many entities

```cpp
std::vector<entt::entity> dead;
auto view = scene->GetAllEntitiesWith<TransformComponent, Health>();
for (auto e : view) {
    if (view.get<Health>(e).value <= 0.0f) dead.push_back(e);
}
for (auto e : dead) scene->DestroyEntity({e, scene.get()});   // destroy after the loop
```

`GetRegistry()` gives the raw `entt::registry` for anything else.

## Parent and child

```cpp
Entity gun = scene->CreateEntity("Gun");
gun.SetParent(player);                 // gun follows player
gun.GetComponent<TransformComponent>().SetPosition({0.3f, 1.2f, 0.5f});   // local to parent
glm::mat4 world = gun.ComputeWorldMatrix();
auto kids = player.GetChildren();
gun.SetSiblingIndex(0);                // first among them
auto roots = scene->GetRootEntities(); // in the order of the Hierarchy
```

`SetSiblingIndex` also orders the entities without a parent. The scene file keeps the order.

## Camera

`SetActiveCamera` sets one from code. Without it the scene draws through the first entity with an active `CameraComponent`, along that entity's forward (-Z).

Next: [Built-in components](Components.md), [Scene files](SceneFiles.md).
