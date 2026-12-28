# Animation

Skinned meshes, clips, blending, IK. Files: FBX, glTF and others through assimp.

## Play a clip

```cpp
#include "engine/animation/SkinnedModelManager.h"
#include "engine/animation/AnimationManager.h"
#include "engine/ecs/SkinnedModelComponent.h"
#include "engine/ecs/AnimatorComponent.h"

auto model = se::SkinnedModelManager::Load("assets/models/hero.fbx");
auto idle  = se::AnimationManager::Load("assets/anims/idle.fbx");
auto walk  = se::AnimationManager::Load("assets/anims/walk.fbx");
auto run   = se::AnimationManager::Load("assets/anims/run.fbx");

Entity hero = scene->CreateEntity("Hero");
hero.AddComponent<SkinnedModelComponent>(model);
auto& animComp = hero.AddComponent<AnimatorComponent>();
animComp.Init(model->GetModelData());
animComp.Play(idle);             // loops by default

// later:
animComp.CrossfadeTo(run, 0.25f); // blend over 0.25 s
animComp.speed = 1.2f;           // playback rate
```

`Stop()`, `Pause()`, `Resume()` as you would expect. Managers cache by path: loading the same file twice returns the same object.

The scene advances animators in `scene->OnUpdate(dt)`, after physics and before your components' `Update`.

## Many figures on the same clips: the pose bank

`se::PoseBank` works each clip's frames out once (30 a second by default) and hands every figure on the same frame the same matrices.

```cpp
#include "engine/animation/PoseBank.h"

se::PoseBank bank;                                                    // one for each skeleton
se::Animator maker(model->GetModelData().get());                      // makes its poses
figure.GetComponent<se::AnimatorComponent>().sharedPose = bank.At(maker, clip, seconds);
```

For poses from elsewhere, `At(key, duration, seconds, make)` calls `make` once a frame of the bank. See `apps/cluster_samples/src/crowd_sample.cpp`.

## Blend by a value: blend spaces

Walk to run by speed:

```cpp
#include "engine/animation/advanced/BlendSpace.h"

se::anim::BlendSpace1D locomotion("Locomotion");
locomotion.SetBounds(0.0f, 6.0f);
locomotion.AddSample(idle, 0.0f);
locomotion.AddSample(walk, 1.5f);
locomotion.AddSample(run,  6.0f);

se::anim::Pose pose;
pose.Resize(model->GetModelData()->Bones.size());
locomotion.Evaluate(currentSpeed, pose, clipTime, model->GetModelData().get());   // clipTime: seconds into the clips
animComp.animator->ApplyPose(pose);
```

`BlendSpace2D` takes a `glm::vec2` (strafe: x = right, y = forward).

## Reach a point: two-bone IK

Arm or leg (three bones) bent to put the end bone at a target:

```cpp
#include "engine/animation/ik/TwoBoneIKSolver.h"

se::anim::TwoBoneIKSolver hand({.rootBoneName = "upperarm_l", .midBoneName = "lowerarm_l",
                               .endBoneName = "hand_l", .poleVector = {0.0f, 0.0f, -1.0f}});
hand.Initialize(model->GetModelData().get());

animComp.animator->SampleCurrentPose(pose);
hand.Solve(pose, {.position = target, .weight = 1.0f});
animComp.animator->ApplyPose(pose);
```

The solver measures from the root bone's position in the pose, so give `target` in that bone's parent space. `poleVector` picks the bend direction (elbow, knee).

Also in `engine/animation/advanced/`: `LookAtController` (head and spine aim), `AnimationLayer` + `BoneMask` (upper body over lower body), `BodyRotationController`.

## Attach a prop to a bone

```cpp
Entity gun = scene->CreateEntity("Gun");
auto& att = gun.AddComponent<BoneAttachmentComponent>();
att.TargetEntity   = hero;
att.BoneName       = "hand_r";
att.PositionOffset = {0.05f, 0.0f, 0.02f};
att.RotationOffset = {0.0f, 90.0f, 0.0f};   // degrees
```

Updated every frame after animation.

## Animation graphs

A graph (`.animgraph`) says which clips play, how they mix, and when one gives way to another. The game only sets its parameters. It is made in the [editor](../Editor.md):

![An animation graph: a blend space and a state machine meet in a layer](../images/animation-graph.png)

1. In the Content Browser, right-click in a folder of `assets/` and choose *New animation graph*. Double-click it.
2. Choose the model in *Shown on*, or drop a clip on the graph.
3. Add nodes with the right button. Drag from the right side of a node to where its pose goes. What reaches the *Output* is what the figure does.
4. *Parameters* are the values that the game sets. Change them there to try the graph.
5. Save with Ctrl+S, and choose the file in `graph`, in the figure's `Animator`. A scene that plays takes the new graph at once.

| Node | Does |
|------|------|
| Clip | Plays an animation |
| Blend | Mixes two poses by a weight, or by a parameter from 0 to 1 |
| Blend space 1D, 2D | Clips along a line or on a plane, by one or two parameters: idle, walk, run, by speed |
| State machine | One clip at a time. Double-click it to see the states |
| Layer | A pose over another, from a bone down: wave while walking |

![A state machine: Idle, Walk, and Attack from any state](../images/animation-states.png)

In a state machine, drag from the right side of a state to another to make a transition. Click its arrow to say when it is followed: a parameter, and *After the clip*. *Any state* starts the ones that may happen at any moment, such as a hit.

A transition takes a switch, a number above or below a value, or a trigger. A trigger is off again once a transition followed it.

Three common ones:

- **Walk to run by speed**: a *Blend space 1D* by a number, with *Ends* 0 and the top speed. Drop each clip on its line, at the speed it is made for. A click on the line plays that value (picture below).
- **An attack, once**: a state with *Repeats* off, a transition to it from *Any state* on a trigger, and one back as it comes, at the end of the clip.
- **Wave while walking**: a *Layer* with the walk first and the wave second, *From the bone* the spine.

![A blend space with idle, walk and sprint on its line](../images/animation-blend-space.png)

In code:

```cpp
#include "engine/ecs/AnimatorComponent.h"

auto& animator = hero.GetComponent<se::AnimatorComponent>();
animator.PlayGraph("assets/hero.animgraph");  // not needed when `graph` is set in the scene

animator.SetFloat("speed", 2.5f);
animator.SetBool("grounded", true);
animator.SetTrigger("jump");
```

The file is JSON. A clip is `file`, or `file#name` for one of several in it:

```json
{
  "animgraph": 1,
  "model": "assets/models/bodykun/BodyKun.glb",
  "parameters": [{ "name": "moving", "type": "switch", "value": 0 }],
  "nodes": [
    { "id": 1, "kind": "output", "place": [400, 100], "inputs": [2] },
    { "id": 2, "kind": "stateMachine", "name": "Moves", "place": [100, 100], "start": 1,
      "states": [
        { "id": 1, "name": "Idle", "clip": "assets/models/bodykun/BodyKun.glb#idle", "place": [0, 0] },
        { "id": 2, "name": "Walk", "clip": "assets/models/bodykun/BodyKun.glb#walk", "place": [300, 0] }
      ],
      "transitions": [
        { "from": 1, "to": 2, "when": "on", "parameter": "moving", "duration": 0.2 },
        { "from": 2, "to": 1, "when": "off", "parameter": "moving", "duration": 0.2 }
      ] }
  ]
}
```

| Of | Values |
|----|--------|
| `type` of a parameter | `number`, `switch`, `trigger` |
| `kind` of a node | `output`, `clip`, `blend`, `blendSpace1D`, `blendSpace2D`, `stateMachine`, `layer` |
| `when` of a transition | `always`, `on`, `off`, `above`, `below` (these two with `value`); `from` 0 is any state; `waits` and `exitTime` for *After the clip* |
| `clip` | `clip`, `speed`, `loop` |
| `blend`, `layer` | `inputs` (two), `weight` or `parameter`; `bone` of a layer |
| `blendSpace1D`, `blendSpace2D` | `parameter`, `parameterY`, `low`, `high`, `samples` of `{ "clip": ..., "at": [x, y] }` |

## State machine in code

`AnimatorController` holds states (clip, loop, speed) and transitions at a normalized time. `animComp.SetController(ctrl)` and the component follows it by itself.

Headers: `engine/animation/*.h`, `engine/animation/graph/GraphAsset.h`, `engine/ecs/AnimatorComponent.h`.
