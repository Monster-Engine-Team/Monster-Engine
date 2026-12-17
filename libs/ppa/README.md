# ppa: procedural physics animation

A C++17 static library that keeps a physical humanoid on its feet: 21 rigid parts, 20 joints
(`HumanoidRigPreset::CreateStandardAdult`, about 79 kg and 1.76 m, Z up), and the controller that
drives them (`ProceduralCharacter`):

- the dynamic balancer: ankle and hip strategy, then steps to the capture point;
- gravity compensation per subtree (`PostureConfig`), soft limits on knees and elbows;
- behaviours on top: body balance, catch fall, relax, and others in `BehaviorTasks.h`.

It reaches a physics engine only through `IPhysicsAdapter` (`PhysicsAdapter.h`). The engine's
`se::BalanceBody` (`engine/physics/BalanceBody.h`) is that adapter for any physics that implements
`se::BalanceWorld`. `include/ppa/adapters` holds a header-only adapter for Bullet's `btMultiBody`
and a standalone solver for tests.

The engine builds it without its tests (`PPA_BUILD_TESTS` off). Built on its own:

```powershell
cmake -S libs/ppa -B build/ppa
cmake --build build/ppa --config Release
ctest --test-dir build/ppa -C Release
```
