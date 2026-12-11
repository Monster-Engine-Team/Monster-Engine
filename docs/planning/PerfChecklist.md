# Performance Optimization Task Checklist

**Goal**: analyse and optimise the engine's performance and memory use.

**Platform**: Windows (Visual Studio / CMake)  
**Language**: C++23  
**Build script**: `scripts/generate_visual_studio_files_and_build.bat`

---

## Phase 0: Module inventory

### Repository layout

| Module | Location | Status | Findings |
|--------|----------|--------|----------|
| **Core** | `engine/include/engine/core/` | [ ] Pending | PerformanceProfiler.h, ThreadPool.h, ServiceLocator.h, Time.h |
| **ECS** | `engine/include/engine/ecs/` + `engine/src/ecs/` | [ ] Pending | RenderSystem (575 lines), Scene, Entity, Components |
| **Renderer** | `engine/src/renderer/` | [ ] Pending | SceneRenderer (1032 lines), GI passes, Instancing |
| **Resources** | `engine/src/resources/` | [ ] Pending | ModelManager, TextureManager, MaterialManager, MapLoader |
| **Physics** | `engine/src/physics/` | [ ] Pending | PhysicsSystem (514 lines), PhysicsDebugDraw, Bullet integration |
| **Animation** | `engine/src/animation/` | [ ] Pending | Animator, SkinnedModel, AnimationLoader |
| **Events** | `engine/include/engine/events/` | [ ] Pending | EventBus, EventChannel (std::function allocations) |
| **Input** | `engine/include/engine/input/` | [ ] Pending | InputManager |
| **UI** | `engine/src/ui/` | [ ] Pending | RmlUI integration, Canvas |
| **Application** | `engine/src/Application.cpp` | [ ] Pending | Main loop (216 lines) |

---

## Phase 1: Hot paths

### Hot paths found

#### 1. RenderSystem::Render(): `engine/src/ecs/RenderSystem.cpp:154-572`
- **Problem A**: `instanceBatches_[key].push_back(instanceData)` (line 229) without `reserve()`
- **Problem B**: `snprintf` in a loop for uniform names (lines 287-288, 384-387)
- **Problem C**: linear search for material/VA in each batch (lines 505-513)
- **Problem D**: `std::make_shared<InstancedMesh>` inside the frame loop (lines 531, 541)

#### 2. SceneRenderer::EndScene(): `engine/src/renderer/SceneRenderer.cpp:173-301`
- **Problem**: submissions vector manipulation, shader state changes

#### 3. PhysicsSystem::Update(): `engine/src/physics/PhysicsSystem.cpp:182-256`
- **Problem A**: iteration over `bodies_` every frame
- **Problem B**: mutex contention on `physics_mutex_`

#### 4. EventBus/EventChannel: `engine/include/engine/events/`
- **Problem**: `std::function` allocations, vector swap/clear per frame

#### 5. PhysicsDebugDraw: `engine/src/physics/PhysicsDebugDraw.cpp`
- **Problem**: repeated `push_back` in a loop (lines 75-86)

#### 6. TransformComponent: `engine/include/engine/ecs/SimpleComponents.h`
- **Note**: already has dirty-flag caching

---

## Phase 2: Optimisation checklist

### Priority A: high impact, low risk

- [x] **A1**: RenderSystem: add `reserve()` for `instanceBatches_`
- [x] **A2**: RenderSystem: cache uniform location IDs instead of snprintf per bone
- [x] **A3**: RenderSystem: avoid the linear search per material (use a cache or a direct map)
- [x] **A4**: PhysicsDebugDraw: `reserve()` for the `vertices` vector
- [x] **A5**: EventChannel: pre-allocate event vectors with an initial capacity
- [ ] **A6**: ThreadPool: consider `std::move_only_function` (C++23) or function_ref

### Priority B: medium risk, high gain

- [ ] **B1**: add a frame allocator (per-frame arena) for temporaries
- [ ] **B2**: replace `std::shared_ptr` with raw pointers where ownership is clear
- [x] **B3**: cache uniform locations for all shaders (partial: bones only)
- [x] **B4**: pool InstancedMesh instead of reallocating (done through instancedMeshCache_)
- [x] **B5**: PhysicsDebugDraw: reuse the VBO/VAO instead of allocating per frame
- [x] **B6**: PerformanceProfiler: string_view for section names

### Priority C: build and advanced optimisations

- [x] **C1**: check Release build flags (LTO, /O2): already set
- [x] **C2**: remove logs from hot paths (gated by constexpr): already uses a periodic log pattern
- [ ] **C3**: check the cost of RTTI and exceptions

---

## Phase 3: Metrics and validation

### Baseline to collect

- [ ] Mean frame time, p95, p99
- [ ] Draw calls per frame
- [ ] Allocations per frame (instrument the allocator if needed)
- [ ] CPU hotspots (profiler)

### Build and run commands

```batch
# Build
scripts\generate_visual_studio_files_and_build.bat

# Run (third_person_game)
build\Debug\third_person_game.exe
# or
build\Release\third_person_game.exe
```

---

## Phase 4: Final reports

- [ ] `docs/perf/baseline.md`: metrics before the optimisations
- [x] `docs/notes/PerfReport-2025-12.md`: before/after comparison
- [ ] `docs/perf/allocations.md`: memory strategy

---

## Technical notes

### Allocation patterns found

1. **shared_ptr everywhere**: MeshRenderComponent, Materials, VertexArrays
2. **std::vector without reserve**: `instanceBatches_`, `lines_` (debug draw)
3. **String formatting in loops**: snprintf for uniforms (bones)
4. **std::function**: EventChannel, ThreadPool

### Data structures

- `TransformComponent`: 116 bytes (cached Matrix4 + Quaternion + dirty flags): **OK**
- `MeshRenderComponent`: ~80 bytes (2x shared_ptr + Vector4 + bools + emissive)
- `DirectionalLightComponent`: ~20 bytes: **OK**

### Concurrency

- PhysicsSystem: Bullet MT internal threading
- ThreadPool: shared task queue with a mutex
- EventBus: dispatch on the main thread
