# Technical brief: procedural animation system

## Goal
Build a procedural animation system on par with AAA titles (GTA V, The Last of Us, Arc Raiders), aimed at smooth, natural motion and good performance, and ready to grow into IK and motion matching.

## Theory

### 1. Hierarchical state machines
- **Sub-state machines**: complex states hold their own inner state machines
- **Context inheritance**: child states inherit properties and transitions from the parent state
- **Transition priority**: more specific transitions override general ones
- **State layering**: several state machines run at once at different levels of abstraction

### 2. Interpolation and blending maths

#### Quaternion slerp (spherical linear interpolation)
- **Basis**: interpolation on the surface of a 4D hypersphere gives smooth rotations
- **Over Euler**: no gimbal lock, shorter paths
- **Optimisation**: use nlerp (normalised lerp) when the angle is under 10 degrees
- **Double cover**: always take the shorter path between quaternions (dot product check)

#### Blend space triangulation (Delaunay)
- **Idea**: split the 2D space into triangles for barycentric interpolation
- **Algorithm**: for a point P inside triangle ABC, compute weights (α, β, γ) with α+β+γ=1
- **Extrapolation**: a point outside the samples is projected onto the nearest triangle
- **Caching**: keep the last triangle used as a hint for the next search (temporal coherence)

#### Cross-fade quality
- **Linear blending**: simple, but can cause "dead zones" (lost energy)
- **Synchronised blending**: align the phases of cyclic animations before interpolating
- **Inertial blending**: keep angular and linear velocity through the transition (no pops)
- **Ease functions**: sigmoid curves (smoothstep, smootherstep) for natural transitions

### 3. Bone masks

#### Efficient representations
- **Bitset**: one bit per bone, operations are bitwise AND/OR
- **Hierarchical masks**: masks propagate down the skeleton hierarchy
- **Soft masks**: graded weights (0-1) instead of binary, for soft borders
- **Precomputed masks**: build common masks at start-up

#### Multi-layer blending
- **Override mode**: full replacement (weight 1.0 = 100% new pose)
- **Additive mode**: delta applied on the base (final = base + delta * weight)
- **Blend mode**: linear interpolation (final = lerp(base, overlay, weight))
- **Order of operations**: apply layers in increasing priority

### 4. Look-at and aim offset

#### Distributed rotation
- **Principle**: spread the total rotation over several bones so it looks natural
- **Weight per bone**: from real anatomical mobility (cervical > thoracic > lumbar)
- **Constraint cone**: each bone has a cone of maximum rotation
- **Damping**: a restoring force proportional to the deviation from the centre

#### Aim offset as a pose correction
- **Idea**: an aim offset is an additive delta, not an absolute pose
- **Reference pose**: always start from a neutral pose (looking forward)
- **Decomposition**: split horizontal and vertical rotation and interpolate them separately
- **Clamping**: limit in input space (angles) or in output space (rotations)

### 5. Torso rotation and body orientation

#### Hysteresis
- **Idea**: different thresholds to switch a behaviour on and off (no flicker)
- **Dead zone**: a region with no change (stability)
- **Attack/release**: different speeds to start and to end a rotation

#### Lazy follow
- **Spring-damper**: the torso follows the camera like a mass on a spring
- **Stiffness**: how fast the body reacts to a change of direction
- **Damping**: prevents overshoot and oscillation
- **Max angular velocity**: caps rotation speed for realism

#### Foot pivot detection
- **Heuristic**: if the angle is above a threshold and the speed below epsilon, trigger a pivot
- **Timing**: sync with the foot plant in the animation
- **Blend out**: blend in the new orientation while the foot stays planted

### 6. Strafe and directional movement

#### 8-direction blending
- **Input mapping**: map analogue input to a normalised (forward/right) space
- **Radial blending**: angle as the main parameter, magnitude second
- **Diagonal synthesis**: interpolate between adjacent cardinal directions instead of separate diagonal clips
- **Speed warping**: adjust the playback rate so animation speed matches real movement

#### Camera-relative strafe
- **Reference frame**: movement relative to the camera, not to the character
- **Decoupling**: movement direction separate from where the character looks
- **Smooth transitions**: leaving strafe, blend back to the movement orientation
- **Momentum**: keep the velocity vector through the change of mode

### 7. Animation layering

#### Additive animation
- **Idea**: an additive animation = the difference between an animated pose and a reference pose
- **Extraction**: ref_pose (usually the T-pose or the first frame) stored separately
- **Application**: final_pose = base_pose + (additive_pose - ref_pose) * weight
- **Advantage**: several small corrections can be combined

#### Layer order
- **Bottom-up**: process layers from the base up
- **Early out**: skip a layer with weight 0
- **Partial skeleton updates**: compute only the bones a layer touches
- **Deferred blending**: accumulate operations and run them once at the end

### 8. Performance

#### Pose caching
- **Idea**: intermediate poses can be reused across frames
- **Invalidation**: detect when the cache must be cleared (state change, input)
- **Granularity**: cache per layer, per blend space, per state
- **Memory vs speed**: more cache = less CPU, more RAM

#### LOD heuristics
- **Distance**: the farther away, the lower the update rate and the fewer bones
- **Importance**: the main character always high LOD, NPCs vary
- **Bone reduction**: drop non-essential bones (fingers, toes) at low LODs
- **Update rate**: high LOD = 60 fps, medium = 30 fps, low = 15 fps

#### SIMD
- **Batches**: process 4 quaternions at once (SSE/AVX)
- **Structure of arrays**: x, y, z, w in parallel arrays for vectorisation
- **Alignment**: 16-byte alignment for SIMD
- **Horizontal operations**: keep cross-lane sums and reductions to a minimum (they are slow)

#### Multi-threading
- **Phases**: input gathering, state update, pose blending, application
- **Job system**: split skeleton updates across workers (one character = one job)
- **Lock-free**: atomics and double buffering instead of mutexes
- **Temporal coherence**: use the previous frame's result as a hint

### 9. Transition quality

#### Motion matching lite
- **Idea**: find the best entry point into the target animation from the current pose
- **Feature vector**: key joint positions + velocities as the pose signature
- **Distance metric**: weighted sum of position and rotation differences
- **Search window**: search only valid ranges of the animation (not in the middle of critical keyframes)

#### Inertial blending
- **Problem**: abrupt transitions cause visible pops
- **Fix**: compute each joint's velocity and keep it through the blend
- **Implementation**: velocity = (current_pos - previous_pos) / dt
- **Decay**: damp it gradually to converge on the new animation

#### Synchronised transitions
- **Phase matching**: align walk cycles by phase (heel strike to heel strike)
- **Time warping**: speed up or slow down slightly to line up key moments
- **Event triggers**: wait for a notify in the animation (foot plant, hand reach, etc.)
- **Predictive blending**: start the transition before the trigger to cover the blend time

### 10. Root motion

#### Extraction
- **In place vs locomotion**: animations may or may not move the root bone
- **Velocity**: derive velocity from frame-to-frame position deltas
- **Rotation**: take the root's yaw for steering, keep pitch and roll in the animation
- **Gravity**: separate Y movement (gravity) from XZ movement (locomotion)

#### Application
- **Full root motion**: movement comes 100% from the animation (cinematic)
- **Partial root motion**: blend between animation and physics input (more control)
- **Warping**: adjust root motion to reach a target without changing the animation
- **Prediction**: extrapolate the future path for pathfinding

### 11. Groundwork for IK

#### Forward kinematics
- **Idea**: propagate transforms from the root to the end effectors
- **Local vs world space**: each bone's transform is local to its parent
- **Accumulation**: world transform = parent_world * local
- **Dirty flags**: mark the hierarchy as needing an update, cheaply

#### Two-bone IK (simplified FABRIK)
- **Use**: arms and legs (shoulder-elbow-hand, hip-knee-foot)
- **Law of cosines**: solve the triangle of upper bone, lower bone and distance to target
- **Pole vector**: the plane the elbow or knee stays in (no twist)
- **Constraints**: limit angles to avoid hyperextension

#### Full-body IK
- **Chains**: identify the kinematic chains (spine, arms, legs)
- **Priority**: some effectors outrank others (hands > elbows)
- **Iteration**: several passes to converge
- **Soft constraints**: allow deviation when a constraint cannot be met (graceful degradation)

### 12. Data-driven configuration

#### Serialisation
- **Human readable**: JSON/YAML that designers can edit without code
- **Hot reload**: detect file changes and reload at run time
- **Validation**: check consistency (valid references, correct ranges)
- **Versioning**: support several schema versions for compatibility

#### Parameters
- **Exposed**: what designers need to tune (blend times, thresholds, weights)
- **Hidden**: complex algorithms stay in code, not in config
- **Defaults**: the system works reasonably with no configuration
- **Override order**: global defaults < per character < per instance

### 13. Debugging and visualisation

#### Debug features
- **Skeleton**: draw bones and joints as lines and spheres
- **State**: show the current state, active transitions, blend weights
- **Blend space**: plot the current position on a 2D grid
- **Bone highlighting**: colour bones by layer, mask or change
- **Trajectory**: draw the future path from the current velocity

#### Profiling
- **Per character**: animation time per character
- **Per layer**: find the most expensive layers
- **Cache hit rate**: how often cached poses are reused
- **LOD distribution**: how many characters at each LOD level

## Rules for AAA quality

### Natural motion
1. **No rotation is instant**: always interpolate, even if fast
2. **Spread movement**: never rotate one bone alone, involve its neighbours
3. **Respect physics**: keep momentum
4. **Subtle variation**: add light procedural noise so it does not look robotic

### Responsiveness
1. **Input buffering**: accept input during a transition, act on it when possible
2. **Cancelling**: high-priority animations can cancel long ones
3. **Predictive blending**: anticipate the player's intent from recent input
4. **Latency hiding**: start visual feedback at once, even if gameplay lags

### Performance
1. **Temporal coherence**: frame N+1 is like frame N, use that
2. **Aggressive culling**: if it is not visible, do not compute it
3. **Batching**: group similar operations for better cache use
4. **Lazy evaluation**: compute only what is used

### Scalability
1. **Modularity**: each system works on its own
2. **Graceful degradation**: a reasonable fallback when a resource is missing
3. **Data driven**: logic in code, parameters in data
4. **Extension points**: inject custom behaviour without changing the core

## Ideas from commercial engines

### Unreal Engine Anim Blueprint
- **Node graph**: visual data flow, not imperative code
- **Cached poses**: reuse the result of expensive sub-graphs
- **State machine aliasing**: several states can share one animation
- **Anim notifies**: events synced with the animation timeline

### Unity Animator
- **Any State transitions**: a special state that can transition from anywhere
- **Sub-state machines**: hide complexity, expose only the needed interface
- **Blend trees**: blend spaces nested in a hierarchy
- **Avatar masks**: animation retargeting between different rigs

### RAGE engine (GTA/RDR)
- **Context-aware transitions**: read the surroundings and pick a fitting transition
- **Partial body IK**: IK only on the limbs that need it
- **Dynamic reachability**: check that the character can reach a target before starting the animation
- **Procedural overlays**: add reactions (stumble, flinch) over the base animation

### Naughty Dog (The Last of Us)
- **Motion matching database**: pick the best animation from the full context
- **Trajectory prediction**: plan the future path and choose animations that fit it
- **Dynamic obstacles**: adjust movement procedurally to avoid collisions
- **Emotional states**: modulate animations by the character's emotional state

## Suggested order

### Foundation (most important)
1. Complete quaternion type with every operation needed
2. Generic state machine with hierarchy and transitions
3. Skeleton and Pose as the core data structures
4. Basic blending (linear interpolation)

### Middle layer
5. 1D and 2D blend spaces with triangulation
6. Bone masks and layers
7. Clip playback with correct sampling
8. Root motion extraction and application

### Advanced features
9. Look-at controller with distributed rotation
10. Torso rotation with hysteresis
11. Camera-relative strafe blending
12. Transition quality (phase matching, inertial blending)

### Polish and optimisation
13. Distance-based LOD
14. Multi-threaded animation pipeline
15. Debug visualisation and profiling tools
16. Architectural groundwork for IK

## Success criteria

- **Smoothness**: no visible pop or discontinuity in transitions
- **Responsiveness**: input shows in the animation in < 100 ms
- **Performance**: 60 fps with 10+ animated characters at high LOD
- **Natural look**: animations that cannot be told from real motion capture
- **Configurability**: designers can tune behaviour without touching code

This system is meant as the base for a character controller of AAA quality.
