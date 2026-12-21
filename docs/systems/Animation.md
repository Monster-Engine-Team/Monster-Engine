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

## State machine

`AnimatorController` holds states (clip, loop, speed) and transitions at a normalized time. `animComp.SetController(ctrl)` and the component follows it by itself.

Headers: `engine/animation/*.h`, `engine/ecs/AnimatorComponent.h`.
