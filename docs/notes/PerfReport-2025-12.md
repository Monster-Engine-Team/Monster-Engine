# Performance Optimization Report

**Date**: 2025-12-28  
**Phase**: Priority A (safe, high-impact optimisations)

---

## Summary

**5 Priority A optimisations** done, aimed at fewer allocations in hot paths and better cache use.

---

## Changes

### A1: RenderSystem: reserve() for instanceBatches_
**File**: `engine/src/ecs/RenderSystem.cpp`

- **Problem**: `instanceBatches_[key].push_back(instanceData)` grew vectors with no reserve
- **Fix**: track the previous frame's counts (`lastFrameInstanceCounts_`) and reserve the vectors from them

```cpp
// Before
for (auto& [key, instances] : instanceBatches_) { instances.clear(); }

// After
for (auto& [key, instances] : instanceBatches_) {
    auto lastIt = lastFrameInstanceCounts_.find(key);
    if (lastIt != lastFrameInstanceCounts_.end() && lastIt->second > 0) {
        instances.reserve(lastIt->second);
    }
    instances.clear();
}
```

**Expected effect**: fewer vector reallocations per frame.

---

### A2: RenderSystem: cached uniform locations for bones
**Files**: `engine/include/engine/Shader.h`, `engine/src/Shader.cpp`, `engine/src/ecs/RenderSystem.cpp`

- **Problem**: `snprintf` called for every bone matrix (up to 256) every frame to build the uniform name
- **Fix**:
  1. `getUniformLocation()` with a cache in `Shader`
  2. `setMat4ByLocation()` to set uniforms by location
  3. Static location cache in RenderSystem

```cpp
// Before (per bone, per frame)
char uniformName[64];
snprintf(uniformName, sizeof(uniformName), "uBoneMatrices[%zu]", i);
shader->setMat4(uniformName, boneMatrices[i]);

// After
shader->setMat4ByLocation(boneUniformLocations_[i], boneMatrices[i]);
```

**Expected effect**:
- ~256 fewer snprintf calls per skinned model per frame
- ~256 fewer glGetUniformLocation calls per skinned model per frame

---

### A3: EventChannel: initial vector capacity
**File**: `engine/include/engine/events/EventChannel.h`

- **Problem**: event and listener vectors grew from zero capacity
- **Fix**: constructor reserves:
  - `current_events_`: 32
  - `next_events_`: 32
  - `current_listeners_`: 16
  - `pending_listeners_`: 8

**Expected effect**: fewer reallocations in normal EventBus use.

---

### A4: PhysicsDebugDraw: reserve() check
**File**: `engine/src/physics/PhysicsDebugDraw.cpp`

- **Status**: already has `vertices.reserve(lines_.size() * 6)` at line 72
- **Note**: per-frame VertexBuffer/VertexArray allocation found (lines 84-89): candidate for Priority B

---

### A5: RenderSystem: no linear search per material/VA
**Files**: `engine/include/engine/ecs/RenderSystem.h`, `engine/src/ecs/RenderSystem.cpp`

- **Problem**: the batch loop searched every entity (O(n)) for the `shared_ptr<Material>` and `shared_ptr<VertexArray>` matching the key
- **Fix**:
  1. `BatchResources` struct holds the shared_ptrs and emissive properties
  2. `batchResources_` cache filled while grouping (O(1) per entity)
  3. Search loop replaced by a hash map lookup (O(1))

```cpp
// Before (O(n) per batch)
for (auto entity : view) {
    if (meshRender.vertex_array.get() == key.va && ...) {
        material = meshRender.material;
        va = meshRender.vertex_array;
        break;
    }
}

// After (O(1))
auto resourceIt = batchResources_.find(key);
const auto& resources = resourceIt->second;
const auto& va = resources.va;
const auto& material = resources.material;
```

**Expected effect**:
- Cost from O(batches x entities) to O(batches + entities)
- No repeated pointer comparisons

---

## Priority B: medium risk

### B1: PerformanceProfiler: string_view
**File**: `engine/include/engine/core/PerformanceProfiler.h`

- **Problem**: `BeginSection`/`EndSection` took `const std::string&`, which could allocate
- **Problem**: `ScopedTimer` copied a std::string in its constructor
- **Fix**:
  - Changed to `std::string_view`
  - `ScopedTimer` now takes `const char*`

**Expected effect**: no string allocations for profiling sections.

### B2: ThreadPool: std::function allocation (backlog)
**Status**: analysed, kept in the backlog

The current pattern (`std::make_shared<std::packaged_task>` + a lambda capturing a shared_ptr) needs a large refactor. Options:
- `std::move_only_function` (C++23)
- A pool of reusable tasks
- A custom type-erased callable

### B3: PhysicsDebugDraw: reuse the VBO/VAO
**Files**: `engine/include/engine/physics/PhysicsDebugDraw.h`, `engine/src/physics/PhysicsDebugDraw.cpp`

- **Problem**: `std::make_shared<VertexBuffer>` and `std::make_shared<VertexArray>` created every frame in `Flush()`
- **Fix**:
  1. Dynamic VBO and VAO allocated in the constructor with room for 512 lines
  2. Reused through `SetData()`
  3. Reallocated only when the capacity is exceeded (growth factor 1.5x)
  4. Added a simple wrapper (`SetDebugDrawEnabled`, `SetMode`, `DebugDrawMode` enum)

```cpp
// Before (per frame)
auto vb = std::make_shared<VertexBuffer>(vertices.data(), size);
auto va = std::make_shared<VertexArray>();
va->AddVertexBuffer(vb);

// After (reuse)
if (requiredSize > bufferCapacity_) {
    bufferCapacity_ = static_cast<uint32_t>(requiredSize * 1.5f);
    vertex_buffer_ = std::make_shared<VertexBuffer>(bufferCapacity_);
    // ... layout setup
}
vertex_buffer_->SetData(vertices.data(), requiredSize);
```

**Expected effect**: no VBO/VAO allocations per frame while physics debug draw is on.

---

## Priority C: build

### C1: Release build flags
**File**: `scripts/generate_visual_studio_files_and_build.bat`

- **Status**: already set
- `BUILD_TYPE=Release` (line 28)
- MSVC Release has `/O2` and `/DNDEBUG` by default

---

## Files changed

| File | Change |
|------|--------|
| `engine/include/engine/Shader.h` | +uniform location cache, +setMat4ByLocation |
| `engine/src/Shader.cpp` | +getUniformLocation, setMat4ByLocation |
| `engine/include/engine/ecs/RenderSystem.h` | +boneUniformLocations_, +lastFrameInstanceCounts_, +BatchResources cache |
| `engine/src/ecs/RenderSystem.cpp` | +reserve from the previous frame, +cached bone uniforms, +O(1) batch resource lookup |
| `engine/include/engine/events/EventChannel.h` | +constructor with reserve |
| `engine/include/engine/core/PerformanceProfiler.h` | +string_view, ScopedTimer const char* |
| `engine/include/engine/physics/PhysicsDebugDraw.h` | +DebugDrawMode enum, +wrapper API, +buffer capacity tracking |
| `engine/src/physics/PhysicsDebugDraw.cpp` | +pre-allocated VBO/VAO, +buffer reuse, +wrapper, +drawContactPoint |

---

## Verification

- Release build succeeds
- Application starts
- Physics debug draw works in Wireframe mode
- Performance baseline: pending (no profiler set up)

---

## Next steps (Priority B/C)

1. **ThreadPool**: compare `std::move_only_function` (C++23) with a task pool
2. **Full baseline**: set up a profiler (Tracy/Superluminal) for before/after numbers
3. **InstancedMesh pooling**: avoid `std::make_shared<InstancedMesh>` in the render loop

---

## Technical notes

### Known limits

- The bone uniform location cache is global (the first shader to initialise sets the locations)
- Projects with several shaders laid out differently for bones will need a cache per shader

### Recommendations

1. Set up Tracy or another profiler for accurate measurement
2. Benchmark a scene with many instanced objects and animated models
3. Compare frame times before and after
