# Built-in components

Add with `entity.AddComponent<T>(args...)`. Behaviour components (derive `se::Component`) marked **B**.

## Basics

| Component | Fields you set | Notes |
|-----------|----------------|-------|
| `TransformComponent` | `SetPosition`, `SetRotation` (degrees), `SetScale` | Every entity has one. `GetForward()` is -Z. |
| `NameComponent` | `Name` | Every entity has one. |
| `RelationshipComponent` | via `SetParent` | Parent and children. |

## Drawing

| Component | Fields | Page |
|-----------|--------|------|
| `MeshRenderComponent` | `vertex_array`, `material`, `Color`, `Metallic`, `Roughness`, `CastShadows`, `EmissiveColor`, `EmissiveFactor` | [Materials](../renderer/Materials.md) |
| `ModelComponent` | `model` (from `ModelManager::Load`), `IsVisible`, `CastShadows` | [Resources](../systems/Resources.md) |
| `SkinnedModelComponent` | `model` (from `SkinnedModelManager::Load`), `CastShadows` | [Animation](../systems/Animation.md) |
| `DirectionalLightComponent` | `Color`, `Intensity`, `CastShadows`, `Enabled` | Sun. Shines along the entity's -forward. First enabled one wins. |
| `SkyComponent` | `Enabled`, `Haze`, `Ground` | A clear sky around the scene's sun, and the light it gives. [Sky](../renderer/Sky.md) |
| `CameraComponent` | `FieldOfView`, `Near`, `Far`, `Active` | Draws the scene when no camera was set in code. |
| `WorldSpaceUIComponent` | `offset`, `AddElement<WorldSpaceText>()` | [UI](../systems/UI.md) |

## Interface

`UICanvasComponent`, `UIRectComponent`, `UIImageComponent`, `UIEffectsComponent`, `UITextComponent`, `UIButtonComponent`, `UISliderComponent`, `UIToggleComponent`, `UIInputFieldComponent`, `UILayoutComponent`, `UIScrollComponent`, `UITiltComponent`, `UIStyleComponent`, `UINavigationComponent`, `UIFocusGroupComponent`: [Game interface](../systems/GameUI.md).

## Animation

| Component | Use |
|-----------|-----|
| `AnimatorComponent` | `Init(modelData)`, `Play(clip)`, `CrossfadeTo(clip, 0.25f)` |
| `BoneAttachmentComponent` | `TargetEntity`, `BoneName`, `PositionOffset`: glue an entity to a bone |

## Physics

| Component | Use |
|-----------|-----|
| `BoxCollider`, `SphereCollider`, `CapsuleCollider` | Shape. Add before the rigidbody. |
| `RigidbodyComponent` **B** | Body in the Bullet world. `RigidbodyData{.mass = 0}` = static. |

## Gameplay and AI

| Component | Use |
|-----------|-----|
| `Character` **B** | Capsule + rigidbody + walk/jump movement. `GetMovementConfig().maxWalkSpeed` |
| `PlayerController` **B** | Drives a `Character` from input, third-person camera. |
| `AIController` **B** | Drives a `Character` with a state tree and pathfinding. [AI](../systems/AI.md) |
| `PathfindingAgentComponent` | Agent settings: `moveSpeed`, `stoppingDistance`. [Navigation](../systems/Navigation.md) |
| `NavigationObstacleComponent` | Blocks the nav grid: `size`, `shape`, `carve`. |

## Example: a walking player

`PlayerController` reads the actions `MoveForward`, `MoveRight`, `Jump`, `Sprint`, `CameraRotateX`, `CameraRotateY`. No keys are bound by default:

```cpp
auto& in = InputManager::Get();
in.BindAxis("MoveForward", Key::W, 1.0f);
in.BindAxis("MoveForward", Key::S, -1.0f);
in.BindAxis("MoveRight", Key::D, 1.0f);
in.BindAxis("MoveRight", Key::A, -1.0f);
in.BindAction("Jump", Key::Space);
in.BindAction("Sprint", Key::LeftShift);
in.BindAxis("CameraRotateX", Key::MouseX, 1.0f);
in.BindAxis("CameraRotateY", Key::MouseY, -1.0f);

Entity player = scene->CreateEntity("Player");
player.GetComponent<TransformComponent>().SetPosition({0.0f, 1.0f, 0.0f});
player.AddComponent<Character>();          // capsule, rigidbody, movement
player.AddComponent<PlayerController>();   // input + third-person camera
```

Headers: `engine/ecs/*.h`, `engine/physics/*.h`, `engine/gameplay/*.h`.
